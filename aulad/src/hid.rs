//! Cable connection to the F75 Max: hidraw of USB interface 3 (0c45:800a), 64-byte feature reports.
//! Same locks as the Python tools (aula-rgb, aula_music.py), so both can run while the move to aulad goes on.

use std::fs::{File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};
use std::thread::sleep;
use std::time::{Duration, SystemTime};

const WIRED: &str = "0C45:800A";

/// `_IOC(dir, 'H', nr, 65)`: HIDIOCSFEATURE(65) = nr 6, HIDIOCGFEATURE(65) = nr 7, both read+write.
const fn ioc(nr: u64) -> u64 {
    (3 << 30) | (65 << 16) | ((b'H' as u64) << 8) | nr
}
const HIDIOCSFEATURE: u64 = ioc(6);
const HIDIOCGFEATURE: u64 = ioc(7);

pub fn runtime_dir() -> PathBuf {
    std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(format!("/run/user/{}", unsafe { libc::getuid() })))
}

/// The flash tools' lock: while it is there (and younger than 15 minutes) nothing of ours touches the keyboard.
/// On 2026-12-09 a status poll that came during flashing broke the ROM handshake.
pub fn flash_lock() -> PathBuf {
    runtime_dir().join("aula-flash.lock")
}

/// the keyboard is in the ROM bootloader (0c45:7140): only the flash / rescue tools may talk to it
pub fn rom_mode() -> bool {
    let Ok(rd) = std::fs::read_dir("/sys/bus/usb/devices") else { return false };
    rd.flatten().any(|e| {
        let r = |f: &str| std::fs::read_to_string(e.path().join(f)).map(|s| s.trim().to_lowercase()).unwrap_or_default();
        r("idVendor") == "0c45" && r("idProduct") == "7140"
    })
}

/// Firmware is being written or the keyboard sits in the ROM bootloader: stay away. tools/flash_guard.py holds the
/// lock (a stale one counts for 15 minutes at most); the ROM device covers a flash tool that takes no lock.
pub fn flashing() -> bool {
    let locked = match std::fs::metadata(flash_lock()).and_then(|m| m.modified()) {
        Ok(t) => SystemTime::now().duration_since(t).map(|d| d.as_secs() < 900).unwrap_or(true),
        Err(_) => false,
    };
    locked || rom_mode()
}

/// The only commands aulad and quill ever send over the cable (byte 0 = 0x04, byte 1 = one of these):
/// D0 clock, D1 Claude usage, D2 settings, DF CPU report, E2 host colour, E3 custom slots, E4 mode list / select,
/// E5 music, E9 status, EC latency report. Stock commands, the firmware's debug and RAM commands and anything that
/// could start a flash or the ROM bootloader are refused here, whoever asks.
pub const ALLOWED: [u8; 10] = [0xD0, 0xD1, 0xD2, 0xDF, 0xE2, 0xE3, 0xE4, 0xE5, 0xE9, 0xEC];

pub fn allowed(p: &[u8]) -> bool {
    if p.len() >= 2 && p[0] == 0x04 && p[1] == 0xDE {
        return p.len() >= 7 && de_allowed(p[4], p[5], p[6]);
    }
    p.len() >= 2 && p[0] == 0x04 && ALLOWED.contains(&p[1])
}

/// 04 DE is the firmware's RAM / debug command (it can also write RAM and run code there). Only the steps of the
/// 16 kHz scan (Quill v105b and later, same as tools/k16.py) go through: AA report only, D5 the latency switches
/// (set, without zeroing the counters), A9 RAM scan with settle 1-40, B8 fast tick every 50-255 us with the LEDs off,
/// A0 back to the stock scan.
fn de_allowed(op: u8, b5: u8, b6: u8) -> bool {
    match op {
        0xAA | 0xA0 => true,
        0xD5 => b5 == 0 || b5 & 0xE0 == 0x80,
        0xA9 => (1..=40).contains(&b5) && b6 == 0,
        0xB8 => b5 >= 50 && b6 == 0,
        _ => false,
    }
}

/// hidraw node of the keyboard's vendor interface (3) when it is on the cable.
pub fn wired_node() -> Option<PathBuf> {
    let mut v: Vec<_> = std::fs::read_dir("/sys/class/hidraw").ok()?.flatten().map(|e| e.path()).collect();
    v.sort();
    for h in v {
        let dev = match std::fs::canonicalize(h.join("device")) {
            Ok(d) => d,
            Err(_) => continue,
        };
        let s = dev.to_string_lossy().to_uppercase();
        let parent = dev.parent().and_then(|p| p.file_name()).map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        if s.contains(WIRED) && parent.ends_with(":1.3") {
            return Some(Path::new("/dev").join(h.file_name()?));
        }
    }
    None
}

/// Exclusive use of the keyboard for one transaction (the stock colour upload is several packets; any other
/// packet in between was taken as data). Shared with aula-rgb through $XDG_RUNTIME_DIR/aula-hid.lock.
pub struct Lock(File);
impl Lock {
    pub fn take() -> io::Result<Lock> {
        let f = OpenOptions::new().read(true).write(true).create(true).truncate(false).open(runtime_dir().join("aula-hid.lock"))?;
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX) } != 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(Lock(f))
    }
}
impl Drop for Lock {
    fn drop(&mut self) {
        unsafe { libc::flock(self.0.as_raw_fd(), libc::LOCK_UN) };
    }
}

pub struct Wired {
    f: File,
    pub path: PathBuf,
    pub epoch: u64, // counts opens: a new one can be a rebooted keyboard (flash, replug) with empty RAM
}

static OPENS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);

/// A keyboard that is still starting up (or busy) can leave a feature report unanswered; the kernel then waits
/// 5 s for it. Retrying at once only queues more 5 s waits behind it, so after one of those nothing goes to the
/// keyboard for HOLD, and every caller gets an error at once instead.
const HOLD: Duration = Duration::from_secs(3);
static HOLD_UNTIL: std::sync::Mutex<Option<std::time::Instant>> = std::sync::Mutex::new(None);

pub fn held() -> bool {
    HOLD_UNTIL.lock().ok().and_then(|h| *h).is_some_and(|t| std::time::Instant::now() < t)
}

/// one feature-report ioctl, timed: a timeout or a very slow answer starts the hold
fn timed(what: &str, f: impl FnOnce() -> libc::c_int) -> io::Result<()> {
    let t = std::time::Instant::now();
    let r = f();
    let took = t.elapsed();
    let err = (r < 0).then(io::Error::last_os_error);
    let timeout = err.as_ref().is_some_and(|e| e.raw_os_error() == Some(libc::ETIMEDOUT));
    if timeout || took > Duration::from_secs(1) {
        if let Ok(mut h) = HOLD_UNTIL.lock() {
            *h = Some(std::time::Instant::now() + HOLD);
        }
        eprintln!("aulad: keyboard {what} took {:.1} s{}; waiting {} s before the next packet",
            took.as_secs_f64(), err.as_ref().map(|e| format!(" ({e})")).unwrap_or_default(), HOLD.as_secs());
    }
    match err {
        Some(e) => Err(e),
        None => Ok(()),
    }
}

impl Wired {
    pub fn open() -> io::Result<Wired> {
        if flashing() {
            return Err(io::Error::other("firmware is being flashed"));
        }
        let path = wired_node().ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "keyboard not on the cable"))?;
        let f = OpenOptions::new().read(true).write(true).open(&path)?;
        Ok(Wired { f, path, epoch: OPENS.fetch_add(1, std::sync::atomic::Ordering::Relaxed) })
    }

    /// still the same device node (unplugged keyboards leave a dead fd behind)
    pub fn alive(&self) -> bool {
        self.path.exists() && wired_node().as_deref() == Some(self.path.as_path())
    }

    pub fn set(&self, payload: &[u8]) -> io::Result<()> {
        if !allowed(payload) {
            return Err(io::Error::new(io::ErrorKind::PermissionDenied, format!("command {:02x?} is not allowed", &payload[..payload.len().min(2)])));
        }
        if flashing() {
            return Err(io::Error::other("firmware is being flashed"));
        }
        if held() {
            return Err(io::Error::new(io::ErrorKind::WouldBlock, "the keyboard is not answering yet"));
        }
        let mut buf = [0u8; 65];
        let n = payload.len().min(64);
        buf[1..1 + n].copy_from_slice(&payload[..n]);
        timed("set", || unsafe { libc::ioctl(self.f.as_raw_fd(), HIDIOCSFEATURE as _, buf.as_mut_ptr()) })?;
        sleep(Duration::from_millis(3));
        Ok(())
    }

    pub fn get(&self) -> io::Result<[u8; 64]> {
        let mut buf = [0u8; 65];
        timed("get", || unsafe { libc::ioctl(self.f.as_raw_fd(), HIDIOCGFEATURE as _, buf.as_mut_ptr()) })?;
        let mut out = [0u8; 64];
        out.copy_from_slice(&buf[1..]);
        Ok(out)
    }

    /// send `pk` and read replies until `ok` accepts one (the firmware answers some commands from its main loop,
    /// so the first reply can still be the plain echo)
    pub fn xfer(&self, pk: &[u8], tries: usize, ok: impl Fn(&[u8; 64]) -> bool) -> io::Result<Option<[u8; 64]>> {
        for _ in 0..tries {
            self.set(pk)?;
            let r = self.get()?;
            if r[1] == pk[1] && r[3] == 1 && ok(&r) {
                return Ok(Some(r));
            }
            sleep(Duration::from_millis(5));
        }
        Ok(None)
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn only_quill_commands() {
        for c in super::ALLOWED {
            assert!(super::allowed(&[0x04, c]));
        }
        // stock / debug / bootloader paths stay closed
        for c in [0x00u8, 0x01, 0x18, 0xDE, 0xE7, 0xE8, 0xEB, 0xEE, 0xA0, 0xFF] {
            assert!(!super::allowed(&[0x04, c]), "{c:02x}");
        }
        assert!(!super::allowed(&[0x05, 0xE9]));
        // 04 DE: only the 16 kHz steps
        for ok in [[0xAA, 0, 0], [0xD5, 0, 0], [0xD5, 0x90, 0], [0xA9, 8, 0], [0xB8, 57, 0], [0xA0, 0, 0]] {
            assert!(super::allowed(&[0x04, 0xDE, 0, 0, ok[0], ok[1], ok[2]]), "{ok:02x?}");
        }
        for bad in [[0xA5, 0, 4], [0xA6, 0, 0], [0xC1, 0, 0], [0xAC, 0, 0], [0xD5, 0xC0, 0], [0xA9, 8, 3], [0xB8, 0, 0], [0xB8, 57, 2]] {
            assert!(!super::allowed(&[0x04, 0xDE, 0, 0, bad[0], bad[1], bad[2]]), "{bad:02x?}");
        }
        assert!(!super::allowed(&[0x04]));
    }
}

/// 64-byte packet from a prefix
pub fn pk(prefix: &[u8]) -> [u8; 64] {
    let mut p = [0u8; 64];
    p[..prefix.len()].copy_from_slice(prefix);
    p
}
