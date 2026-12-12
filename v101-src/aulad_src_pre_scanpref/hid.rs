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

/// tools/flash_guard.py is reprogramming the keyboard (a stale lock counts for 15 minutes at most).
pub fn flashing() -> bool {
    let p = runtime_dir().join("aula-flash.lock");
    match std::fs::metadata(&p).and_then(|m| m.modified()) {
        Ok(t) => SystemTime::now().duration_since(t).map(|d| d.as_secs() < 900).unwrap_or(true),
        Err(_) => false,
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
        let mut buf = [0u8; 65];
        let n = payload.len().min(64);
        buf[1..1 + n].copy_from_slice(&payload[..n]);
        let r = unsafe { libc::ioctl(self.f.as_raw_fd(), HIDIOCSFEATURE as _, buf.as_mut_ptr()) };
        if r < 0 {
            return Err(io::Error::last_os_error());
        }
        sleep(Duration::from_millis(3));
        Ok(())
    }

    pub fn get(&self) -> io::Result<[u8; 64]> {
        let mut buf = [0u8; 65];
        let r = unsafe { libc::ioctl(self.f.as_raw_fd(), HIDIOCGFEATURE as _, buf.as_mut_ptr()) };
        if r < 0 {
            return Err(io::Error::last_os_error());
        }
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

/// 64-byte packet from a prefix
pub fn pk(prefix: &[u8]) -> [u8; 64] {
    let mut p = [0u8; 64];
    p[..prefix.len()].copy_from_slice(prefix);
    p
}
