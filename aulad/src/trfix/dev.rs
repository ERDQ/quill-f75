//! Linux input: reading the keyboard's evdev nodes (never grabbed: the desktop gets every key directly, so this adds
//! no latency), and a uinput virtual keyboard that types the corrections.

use super::keys::{self, KEY_A, KEY_SPACE};
use std::ffi::CString;
use std::io;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::path::PathBuf;
use std::time::Duration;

pub const VKBD_NAME: &str = "Quill Turkish fix";
/// AULA F75 Max on the cable, and its 2.4G receiver
pub const AULA_IDS: &[(u16, u16)] = &[(0x0c45, 0x800a), (0x05ac, 0x024f)];

const EV_SYN: u16 = 0;
const EV_KEY: u16 = 1;

const fn ioc(dir: u32, ty: u8, nr: u32, size: u32) -> libc::c_ulong {
    ((dir << 30) | (size << 16) | ((ty as u32) << 8) | nr) as libc::c_ulong
}
const R: u32 = 2;
const W: u32 = 1;

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct InputId {
    bustype: u16,
    vendor: u16,
    product: u16,
    version: u16,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct InputEvent {
    sec: libc::time_t,
    usec: libc::suseconds_t,
    ty: u16,
    code: u16,
    value: i32,
}

#[repr(C)]
struct UinputSetup {
    id: InputId,
    name: [u8; 80],
    ff_effects_max: u32,
}

fn open(path: &str, flags: libc::c_int) -> io::Result<OwnedFd> {
    let c = CString::new(path).unwrap();
    let fd = unsafe { libc::open(c.as_ptr(), flags | libc::O_CLOEXEC | libc::O_NONBLOCK) };
    if fd < 0 { Err(io::Error::last_os_error()) } else { Ok(unsafe { OwnedFd::from_raw_fd(fd) }) }
}

fn ioctl_ptr<T>(fd: &OwnedFd, req: libc::c_ulong, arg: *mut T) -> io::Result<i32> {
    let r = unsafe { libc::ioctl(fd.as_raw_fd(), req as _, arg) };
    if r < 0 { Err(io::Error::last_os_error()) } else { Ok(r) }
}

fn ioctl_int(fd: &OwnedFd, req: libc::c_ulong, arg: libc::c_ulong) -> io::Result<i32> {
    let r = unsafe { libc::ioctl(fd.as_raw_fd(), req as _, arg) };
    if r < 0 { Err(io::Error::last_os_error()) } else { Ok(r) }
}

/// CLOCK_MONOTONIC in µs: the clock the keyboard's events carry (EVIOCSCLOCKID below)
pub fn now_us() -> u64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
    ts.tv_sec as u64 * 1_000_000 + ts.tv_nsec as u64 / 1000
}

pub struct Keyboard {
    pub fd: OwnedFd,
    pub path: PathBuf,
    pub name: String,
}

pub struct Found {
    pub keyboards: Vec<Keyboard>,
    /// AULA nodes we could not open (no permission: the udev rule is missing)
    pub denied: Vec<PathBuf>,
}

fn bit(bits: &[u8], n: u16) -> bool {
    bits.get(n as usize / 8).is_some_and(|b| b & (1 << (n % 8)) != 0)
}

/// the keyboards to watch: the AULA's (or every keyboard with `all`), never our own virtual one
pub fn find(all: bool) -> Found {
    let mut f = Found { keyboards: vec![], denied: vec![] };
    let Ok(rd) = std::fs::read_dir("/dev/input") else { return f };
    let mut paths: Vec<PathBuf> = rd.flatten().map(|e| e.path())
        .filter(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with("event"))).collect();
    paths.sort();
    for p in paths {
        // the ids come from sysfs, so nodes we cannot open still tell us whose they are
        let sys = PathBuf::from("/sys/class/input").join(p.file_name().unwrap()).join("device/id");
        let rd_hex = |f: &str| std::fs::read_to_string(sys.join(f)).ok().and_then(|s| u16::from_str_radix(s.trim(), 16).ok());
        let id = (rd_hex("vendor").unwrap_or(0), rd_hex("product").unwrap_or(0));
        let is_aula = AULA_IDS.contains(&id);
        if !all && !is_aula {
            continue;
        }
        let fd = match open(p.to_str().unwrap_or(""), libc::O_RDONLY) {
            Ok(fd) => fd,
            Err(e) => {
                if is_aula && e.raw_os_error() == Some(libc::EACCES) {
                    f.denied.push(p);
                }
                continue;
            }
        };
        let mut name = [0u8; 128];
        let _ = ioctl_ptr(&fd, ioc(R, b'E', 0x06, 128), name.as_mut_ptr());
        let name = String::from_utf8_lossy(&name).trim_end_matches('\0').to_string();
        if name == VKBD_NAME {
            continue;
        }
        let mut keybits = [0u8; 96];
        if ioctl_ptr(&fd, ioc(R, b'E', 0x20 + EV_KEY as u32, 96), keybits.as_mut_ptr()).is_err() {
            continue;
        }
        if !bit(&keybits, KEY_A) || !bit(&keybits, KEY_SPACE) {
            continue;                                       // the knob, the media keys, the mouse part
        }
        let _ = ioctl_int(&fd, ioc(W, b'E', 0xa0, 4), libc::CLOCK_MONOTONIC as libc::c_ulong);
        f.keyboards.push(Keyboard { fd, path: p, name });
    }
    f
}

/// a key event: code, value (0 up, 1 down, 2 repeat), time in µs (CLOCK_MONOTONIC)
pub type Key = (u16, i32, u64);

impl Keyboard {
    /// everything waiting on the node; Err when the node is gone (unplugged)
    pub fn read(&self, out: &mut Vec<Key>) -> io::Result<()> {
        let mut buf = [InputEvent { sec: 0, usec: 0, ty: 0, code: 0, value: 0 }; 64];
        loop {
            let n = unsafe { libc::read(self.fd.as_raw_fd(), buf.as_mut_ptr().cast(), std::mem::size_of_val(&buf)) };
            if n < 0 {
                let e = io::Error::last_os_error();
                return if e.kind() == io::ErrorKind::WouldBlock { Ok(()) } else { Err(e) };
            }
            if n == 0 {
                return Err(io::Error::from(io::ErrorKind::UnexpectedEof));
            }
            for ev in &buf[..n as usize / std::mem::size_of::<InputEvent>()] {
                if ev.ty == EV_KEY {
                    out.push((ev.code, ev.value, ev.sec as u64 * 1_000_000 + ev.usec as u64));
                }
            }
        }
    }
}

pub struct VirtualKeyboard {
    fd: OwnedFd,
}

impl VirtualKeyboard {
    pub fn create() -> io::Result<VirtualKeyboard> {
        let fd = open("/dev/uinput", libc::O_WRONLY)?;
        ioctl_int(&fd, ioc(W, b'U', 100, 4), EV_KEY as libc::c_ulong)?;
        ioctl_int(&fd, ioc(W, b'U', 100, 4), EV_SYN as libc::c_ulong)?;
        for k in keys::all_output_keys() {
            ioctl_int(&fd, ioc(W, b'U', 101, 4), k as libc::c_ulong)?;
        }
        let mut setup = UinputSetup { id: InputId { bustype: 0x06 /* BUS_VIRTUAL */, vendor: 0, product: 0, version: 1 }, name: [0; 80], ff_effects_max: 0 };
        setup.name[..VKBD_NAME.len()].copy_from_slice(VKBD_NAME.as_bytes());
        ioctl_ptr(&fd, ioc(W, b'U', 3, std::mem::size_of::<UinputSetup>() as u32), &mut setup)?;
        ioctl_int(&fd, ioc(0, b'U', 1, 0), 0)?;
        Ok(VirtualKeyboard { fd })
    }

    fn emit(&self, code: u16, value: i32) -> io::Result<()> {
        let evs = [
            InputEvent { sec: 0, usec: 0, ty: EV_KEY, code, value },
            InputEvent { sec: 0, usec: 0, ty: EV_SYN, code: 0, value: 0 },
        ];
        let n = unsafe { libc::write(self.fd.as_raw_fd(), evs.as_ptr().cast(), std::mem::size_of_val(&evs)) };
        if n < 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
    }

    fn tap(&self, code: u16, shift: bool, altgr: bool) -> io::Result<()> {
        if altgr {
            self.emit(keys::KEY_RIGHTALT, 1)?;
        }
        if shift {
            self.emit(keys::KEY_LEFTSHIFT, 1)?;
        }
        self.emit(code, 1)?;
        self.emit(code, 0)?;
        if shift {
            self.emit(keys::KEY_LEFTSHIFT, 0)?;
        }
        if altgr {
            self.emit(keys::KEY_RIGHTALT, 0)?;
        }
        Ok(())
    }

    /// Backspace n times, then type `text` on the tr(alt) layout; `gap` between keys
    pub fn type_edit(&self, backspaces: usize, text: &str, gap: Duration) -> io::Result<()> {
        let plan: Vec<(u16, bool, bool)> = text.chars().map(keys::keys_for).collect::<Option<_>>()
            .ok_or_else(|| io::Error::other("a character with no key"))?;
        for _ in 0..backspaces {
            self.tap(keys::KEY_BACKSPACE, false, false)?;
            std::thread::sleep(gap);
        }
        for (k, s, a) in plan {
            self.tap(k, s, a)?;
            std::thread::sleep(gap);
        }
        Ok(())
    }
}

impl Drop for VirtualKeyboard {
    fn drop(&mut self) {
        let _ = ioctl_int(&self.fd, ioc(0, b'U', 2, 0), 0);
    }
}
