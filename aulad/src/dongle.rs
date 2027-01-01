//! 2.4G receiver (05ac:024f, raw interface usage page 0xFF60): what works without the cable.
//! Same reports as aula-rgb / VitalyArt's driver: `05 10` LED preset (mode, colour, brightness, speed, direction,
//! colourful) after a `0F` commit, `20 01` battery query. No live state, no mode list, no custom slots, no music.

use std::fs::OpenOptions;
use std::io::{self, Read, Write};
use std::os::fd::AsRawFd;
use std::path::PathBuf;
use std::thread::sleep;
use std::time::{Duration, Instant};

const VID: u32 = 0x05AC;
const PID: u32 = 0x024F;
const USAGE_PAGE_RAW: [u8; 3] = [0x06, 0x60, 0xFF]; // "Usage Page (0xFF60)" in the report descriptor

/// hidraw nodes of the receiver; only the 0xFF60 raw interface when present, so nothing is ever written to
/// the dongle's keyboard interfaces
pub fn nodes() -> Vec<PathBuf> {
    let (mut raw, mut other) = (vec![], vec![]);
    let Ok(rd) = std::fs::read_dir("/sys/class/hidraw") else { return raw };
    let mut v: Vec<_> = rd.flatten().map(|e| e.path()).collect();
    v.sort();
    for h in v {
        let Ok(ue) = std::fs::read_to_string(h.join("device/uevent")) else { continue };
        let Some(id) = ue.lines().find_map(|l| l.strip_prefix("HID_ID=")) else { continue };
        let p: Vec<_> = id.split(':').collect();
        if p.len() != 3 {
            continue;
        }
        let (Ok(v), Ok(d)) = (u32::from_str_radix(p[1], 16), u32::from_str_radix(p[2], 16)) else { continue };
        if (v, d) != (VID, PID) {
            continue;
        }
        let desc = std::fs::read(h.join("device/report_descriptor")).unwrap_or_default();
        let node = PathBuf::from("/dev").join(h.file_name().unwrap());
        if desc.windows(3).any(|w| w == USAGE_PAGE_RAW) {
            raw.push(node);
        } else {
            other.push(node);
        }
    }
    if raw.is_empty() { other } else { raw }
}

pub fn present() -> bool {
    !nodes().is_empty()
}

fn checksum(r: &mut [u8], idx: usize) {
    if idx < r.len() {
        r[idx] = 0;
        r[idx] = r.iter().fold(0u8, |a, &b| a.wrapping_add(b));
    }
}

fn commit_report() -> [u8; 32] {
    let mut r = [0u8; 32];
    r[0] = 0x0F;
    checksum(&mut r, 31);
    r
}

pub struct Led {
    pub mode: u8,
    pub brightness: u8,
    pub speed: u8,
    pub direction: u8,
    pub colourful: bool,
    pub colour: u32, // calibrated
}

fn led_report(l: &Led) -> [u8; 32] {
    let mut r = [0u8; 32];
    r[..4].copy_from_slice(&[0x05, 0x10, 0x00, l.mode]);
    if l.mode != 0 {
        r[4] = (l.colour >> 16) as u8;
        r[5] = (l.colour >> 8) as u8;
        r[6] = l.colour as u8;
        r[11] = l.colourful as u8;
        r[12] = l.brightness;
        r[13] = l.speed;
        r[14] = l.direction;
    }
    r[17] = 0xAA;
    r[18] = 0x55;
    checksum(&mut r, 31);
    r
}

/// A write to the receiver is an output report on its interrupt OUT endpoint: the kernel waits up to 5 s for it
/// (keyboard not on the radio, e.g. on the cable or being replugged) and holds the hidraw lock all that time,
/// which also stops the kernel from adding any new hidraw device, the replugged keyboard's included (each of
/// its interfaces then waits for the write in progress). So a slow write puts the receiver to rest for a while.
static REST_UNTIL: std::sync::Mutex<Option<Instant>> = std::sync::Mutex::new(None);
static BACKOFF: std::sync::Mutex<Duration> = std::sync::Mutex::new(Duration::from_secs(60));
const SLOW: Duration = Duration::from_millis(800);

/// leave the receiver alone for at least this long
pub fn rest(d: Duration) {
    let t = Instant::now() + d;
    let mut r = REST_UNTIL.lock().unwrap();
    if r.is_none_or(|x| x < t) {
        *r = Some(t);
    }
}

pub fn resting() -> bool {
    REST_UNTIL.lock().unwrap().is_some_and(|t| Instant::now() < t)
}

/// the receiver is plugged in and may be written to now
pub fn usable() -> bool {
    !resting() && present()
}

fn slow_write(took: Duration) {
    let mut b = BACKOFF.lock().unwrap();
    let d = *b;
    *b = (d * 2).min(Duration::from_secs(600));
    rest(d);
    eprintln!(
        "aulad: the 2.4G receiver took {:.1} s to take a report (keyboard not on the radio?); leaving it alone for {} s",
        took.as_secs_f32(),
        d.as_secs()
    );
}

/// Quill 105e-p.. to 105e-r5b: on 2.4G every report the keyboard gets ran over other firmware data, and the keyboard
/// then wrote radio bytes to its settings page in flash, an erase each time. Nothing goes over the radio to those.
#[derive(Clone, PartialEq)]
enum Fw {
    Unknown(Option<Instant>), // when to ask (again)
    Ok,
    Bad(String),
}
static FW: std::sync::Mutex<Fw> = std::sync::Mutex::new(Fw::Unknown(None));

fn fw_unsafe(v: &str) -> bool {
    let Some(r) = v.strip_prefix("105e-") else { return false };
    r.starts_with('p') || r.strip_prefix('r').is_some_and(|n| {
        n.chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse::<u32>().is_ok_and(|n| n < 6)
    })
}

/// the version read over the cable (None: older than p8f, which never had the fault)
pub fn fw_seen(v: Option<&str>) {
    *FW.lock().unwrap() = match v {
        Some(v) if fw_unsafe(v) => Fw::Bad(v.to_string()),
        _ => Fw::Ok,
    };
}

/// the keyboard was or is on the cable: it may have been flashed, ask again
pub fn fw_forget() {
    *FW.lock().unwrap() = Fw::Unknown(None);
}

/// Err = why nothing may be sent over the radio now. Asks the keyboard for its version when it is not known yet:
/// one settings read; a keyboard that answers only the stock battery query runs a firmware without 04 D2.
pub fn fw_check() -> io::Result<()> {
    const ASLEEP: &str = "keyboard did not answer over 2.4G (asleep? press a key)";
    let st = FW.lock().unwrap().clone();
    match st {
        Fw::Ok => return Ok(()),
        Fw::Bad(_) => return Err(io::Error::other(
            "this firmware damages its own settings over 2.4G: radio is off until it is updated over the cable")),
        Fw::Unknown(Some(t)) if Instant::now() < t => return Err(io::Error::other(ASLEEP)),
        Fw::Unknown(_) => {}
    }
    let r = Tunnel::open()?.ask(&crate::hid::pk(&[0x04, 0xD2]))?;
    match r {
        Some(r) if &r[8..10] == b"ST" => {
            let v = crate::proto::settings_parse(&r, None);
            fw_seen(v["firmware"].as_str());
            if let Fw::Bad(v) = &*FW.lock().unwrap() {
                eprintln!("aulad: firmware {v} writes radio data to its flash on 2.4G: radio off until it is updated");
            }
            fw_check()
        }
        _ if battery().is_some() => {
            fw_seen(None);
            Ok(())
        }
        _ => {
            *FW.lock().unwrap() = Fw::Unknown(Some(Instant::now() + Duration::from_secs(30)));
            Err(io::Error::other(ASLEEP))
        }
    }
}

/// lighting state of the keyboard, read over the radio
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Lighting {
    pub mode: Option<u8>, // same numbering as the cable status (firmware mode + 1), None = per-key custom
    pub brightness: u8,
    pub speed: u8,
    pub own_colour: bool,
}

/// the stock settings struct at 0x20000150: [0] colour, [2] mode, [0x11] brightness, [0x13] speed
fn lighting_parse(b: &[u8]) -> Option<Lighting> {
    // all zero: a firmware before v74, which answers but does not know the read
    if b.len() < 20 || b[..20].iter().all(|&x| x == 0) || b[2] > 30 || b[0x11] > 5 || b[0x13] > 5 {
        return None;
    }
    Some(Lighting { mode: (b[2] != 20).then_some(b[2] + 1), brightness: b[0x11], speed: b[0x13], own_colour: b[0] == 8 })
}

/// v74+ firmware: 04 E8 reads 27 bytes of keyboard RAM over the radio (only this address is ever asked for)
pub fn lighting() -> Option<Lighting> {
    let a = Tunnel::open().ok()?.ask(&crate::hid::pk(&[0x04, 0xE8, 0, 0, 0x50, 0x01, 0x00, 0x20])).ok()??;
    lighting_parse(&a[8..35])
}

/// plain write first, then with a 0x00 report-id prefix (same fallback as the driver); nothing while resting
fn try_write(f: &mut std::fs::File, data: &[u8]) -> bool {
    if resting() || matches!(*FW.lock().unwrap(), Fw::Bad(_)) {
        return false;
    }
    let mut once = |d: &[u8]| {
        let t = Instant::now();
        let ok = f.write_all(d).is_ok();
        (ok, t.elapsed())
    };
    let (mut ok, mut took) = once(data);
    if !ok && took <= SLOW {
        let mut b = vec![0u8];
        b.extend_from_slice(data);
        (ok, took) = once(&b);
    }
    if took > SLOW {
        slow_write(took);
        return false;
    }
    if ok {
        *BACKOFF.lock().unwrap() = Duration::from_secs(60);
    }
    ok
}

pub fn send_led(l: &Led) -> io::Result<()> {
    let mut last = io::Error::new(io::ErrorKind::NotFound, "2.4G receiver not found");
    for p in nodes() {
        let mut f = match OpenOptions::new().write(true).open(&p) {
            Ok(f) => f,
            Err(e) => {
                last = e;
                continue;
            }
        };
        if try_write(&mut f, &commit_report()) {
            sleep(Duration::from_millis(50));
            if try_write(&mut f, &led_report(l)) {
                return Ok(());
            }
        }
        last = io::Error::other(format!("write failed on {}", p.display()));
    }
    Err(last)
}

fn battery_query(with_id: bool, len: usize) -> Vec<u8> {
    let mut p = vec![0u8; len];
    let idx = if with_id {
        p[1] = 0x20;
        p[2] = 0x01;
        32
    } else {
        p[0] = 0x20;
        p[1] = 0x01;
        31
    };
    checksum(&mut p, idx);
    p
}

fn parse_battery(b: &[u8]) -> Option<u8> {
    if b.len() >= 4 && b[0] == 0x20 && b[1] == 0x01 && (1..=100).contains(&b[3]) {
        return Some(b[3]);
    }
    if b.len() >= 5 && b[1] == 0x20 && b[2] == 0x01 && (1..=100).contains(&b[4]) {
        return Some(b[4]);
    }
    None
}

fn readable(f: &std::fs::File, ms: i32) -> bool {
    let mut p = libc::pollfd { fd: f.as_raw_fd(), events: libc::POLLIN, revents: 0 };
    unsafe { libc::poll(&mut p, 1, ms) > 0 }
}

/// battery percent (None = keyboard asleep / off)
pub fn battery() -> Option<u8> {
    for p in nodes() {
        let Ok(mut f) = OpenOptions::new().read(true).write(true).open(&p) else { continue };
        let mut buf = [0u8; 512];
        while readable(&f, 0) {
            // drain old input
            if f.read(&mut buf).map(|n| n == 0).unwrap_or(true) {
                break;
            }
        }
        for len in [64usize, 33, 32] {
            for with_id in [false, true] {
                if resting() {
                    return None;
                }
                if !try_write(&mut f, &battery_query(with_id, len)) {
                    continue;
                }
                let end = Instant::now() + Duration::from_millis(250);
                loop {
                    let left = end.saturating_duration_since(Instant::now()).as_millis() as i32;
                    if left <= 0 || !readable(&f, left) {
                        break;
                    }
                    match f.read(&mut buf) {
                        Ok(n) => {
                            if let Some(b) = parse_battery(&buf[..n]) {
                                return Some(b);
                            }
                        }
                        Err(_) => break,
                    }
                }
            }
        }
    }
    None
}

/// v66 firmware: our own packets through the receiver. The keyboard's 2.4G frame handler (stock 0x5862, hooked at
/// 0x4b62) takes reports E0 (write a chunk into a 64-byte buffer) and E1 (run that buffer as if it came over the
/// cable: 04 D0 clock, 04 D1 Claude usage, 04 E5 music). One-way: the receiver gives no answer, so the buffer
/// carries its own byte sum and a lost chunk only loses that packet.
pub struct Tunnel {
    f: std::fs::File,
    path: PathBuf,
}

/// no answer to the last wake query: do not wait for replies until then (shared by every Tunnel)
static DEAF_UNTIL: std::sync::Mutex<Option<Instant>> = std::sync::Mutex::new(None);
/// last time the keyboard answered over the radio: within 3 s the link is awake, no wake query needed
static LAST_OK: std::sync::Mutex<Option<Instant>> = std::sync::Mutex::new(None);

fn mark_ok() {
    *LAST_OK.lock().unwrap() = Some(Instant::now());
    *DEAF_UNTIL.lock().unwrap() = None;
}

/// v73 echoes the whole report; v69-v72 only its first 3 bytes (then 3..8 are zero)
fn echo_matches(a: &[u8; 32], r: &[u8; 32]) -> bool {
    a[3..8] == r[3..8] || a[3..8].iter().all(|&b| b == 0)
}

// v68: the receiver drops report types it does not know, so the tunnel rides in an LED report (05) with a
// sub-command stock does not use: 05 E2 packet[0..28] (one report: D0 / D1 / D2), or for longer packets
// 05 E0 off len data[26] chunks and 05 E1 n sum to run them. Byte 31 = sum of 0..30, like the stock reports.
const CHUNK: usize = 26;

pub fn tunnel_reports(p: &[u8; 64]) -> Vec<[u8; 32]> {
    let mut n = 64;
    while n > 2 && p[n - 1] == 0 {
        n -= 1;
    }
    let mut out = vec![];
    if n <= 29 {
        let mut r = [0u8; 32];
        r[0] = 0x05;
        r[1] = 0xE2;
        r[2..2 + n].copy_from_slice(&p[..n]);
        checksum(&mut r, 31);
        out.push(r);
        return out;
    }
    let mut off = 0;
    while off < n {
        let k = (n - off).min(CHUNK);
        let mut r = [0u8; 32];
        r[..4].copy_from_slice(&[0x05, 0xE0, off as u8, k as u8]);
        r[4..4 + k].copy_from_slice(&p[off..off + k]);
        checksum(&mut r, 31);
        out.push(r);
        off += k;
    }
    let mut r = [0u8; 32];
    r[..4].copy_from_slice(&[0x05, 0xE1, n as u8, p[..n].iter().fold(0u8, |a, &b| a.wrapping_add(b))]);
    checksum(&mut r, 31);
    out.push(r);
    out
}

impl Tunnel {
    pub fn open() -> io::Result<Tunnel> {
        let mut last = io::Error::new(io::ErrorKind::NotFound, "2.4G receiver not found");
        for p in nodes() {
            match OpenOptions::new().read(true).write(true).open(&p) {
                Ok(f) => return Ok(Tunnel { f, path: p }),
                Err(e) => last = e,
            }
        }
        Err(last)
    }

    pub fn alive(&self) -> bool {
        self.path.exists() && nodes().contains(&self.path)
    }

    fn drain(&mut self) {
        let mut buf = [0u8; 64];
        while readable(&self.f, 0) {
            if self.f.read(&mut buf).map(|n| n == 0).unwrap_or(true) {
                break;
            }
        }
    }

    /// wait up to ms for an input report starting with these 3 bytes
    fn wait_for(&mut self, head: &[u8], ms: u64) -> bool {
        self.wait_reply(head, ms).is_some()
    }

    /// the input report starting with these 3 bytes (report-id byte stripped), if one comes within ms
    fn wait_reply(&mut self, head: &[u8], ms: u64) -> Option<[u8; 32]> {
        let end = Instant::now() + Duration::from_millis(ms);
        let mut buf = [0u8; 64];
        loop {
            let left = end.saturating_duration_since(Instant::now()).as_millis() as i32;
            if left <= 0 || !readable(&self.f, left) {
                return None;
            }
            let mut out = [0u8; 32];
            match self.f.read(&mut buf) {
                Ok(n) if n >= 3 && buf[..3] == *head => {
                    let k = n.min(32);
                    out[..k].copy_from_slice(&buf[..k]);
                    return Some(out);
                }
                Ok(n) if n >= 4 && buf[0] == 0 && buf[1..4] == *head => {
                    let k = (n - 1).min(32);
                    out[..k].copy_from_slice(&buf[1..1 + k]);
                    return Some(out);
                }
                Ok(_) => {}
                Err(_) => return None,
            }
        }
    }

    /// v73 firmware: a packet that fits one report (05 E2) and the keyboard's answer: the cable-style reply bytes
    /// 8.. of the command, as a 64-byte packet (None: no answer)
    pub fn ask(&mut self, p: &[u8; 64]) -> io::Result<Option<[u8; 64]>> {
        self.drain();
        let r = tunnel_reports(p);
        if r.len() != 1 {
            return Err(io::Error::other("packet too long for one radio report"));
        }
        for _ in 0..4 {
            if !try_write(&mut self.f, &r[0]) {
                return Err(io::Error::other(format!("write failed on {}", self.path.display())));
            }
            if let Some(a) = self.wait_reply(&r[0][..3], 300) {
                if a[3] != p[1] {
                    return Ok(None); // older firmware: plain echo
                }
                mark_ok();
                let mut out = [0u8; 64];
                out[0] = p[0];
                out[1] = p[1];
                out[8..35].copy_from_slice(&a[4..31]);
                return Ok(Some(out));
            }
        }
        Ok(None)
    }

    /// one cable-style 64-byte packet. Like the vendor app: a battery query first wakes the link, then every
    /// report is sent until the keyboard echoes its first 3 bytes (v69 firmware), at most 4 times. Returns
    /// whether every report was confirmed (older firmware never answers: then it is just sent 4 times).
    pub fn send(&mut self, p: &[u8; 64]) -> io::Result<bool> {
        self.drain();
        if DEAF_UNTIL.lock().unwrap().is_some_and(|t| Instant::now() < t) {
            // the receiver did not answer a moment ago: write without waiting, so the daemon stays responsive
            for r in tunnel_reports(p) {
                if !try_write(&mut self.f, &r) {
                    return Err(io::Error::other(format!("write failed on {}", self.path.display())));
                }
                sleep(Duration::from_millis(30));
            }
            return Ok(false);
        }
        let recent = LAST_OK.lock().unwrap().is_some_and(|t| t.elapsed() < Duration::from_secs(3));
        let awake = recent || {
            let wake = battery_query(false, 32);
            if !try_write(&mut self.f, &wake) {
                return Err(io::Error::other(format!("write failed on {}", self.path.display())));
            }
            self.wait_for(&wake[..3], 300)
        };
        if awake {
            mark_ok();
        } else {
            *DEAF_UNTIL.lock().unwrap() = Some(Instant::now() + Duration::from_secs(60));
        }
        let mut all = true;
        for r in tunnel_reports(p) {
            let mut ok = false;
            for _ in 0..(if awake { 4 } else { 1 }) {
                if !try_write(&mut self.f, &r) {
                    return Err(io::Error::other(format!("write failed on {}", self.path.display())));
                }
                // answers of earlier tries / packets may still come: take only the one for this very report
                let end = Instant::now() + Duration::from_millis(300);
                while let Some(a) = self.wait_reply(&r[..3], end.saturating_duration_since(Instant::now()).as_millis() as u64) {
                    if echo_matches(&a, &r) {
                        ok = true;
                        break;
                    }
                }
                if ok {
                    mark_ok();
                    break;
                }
            }
            all &= ok;
            if !ok {
                sleep(Duration::from_millis(35));
            }
        }
        Ok(all)
    }
}

#[cfg(test)]
#[path = "dongle_vec.rs"]
mod vec;

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn packets_match_python() {
        let l = Led { mode: 7, brightness: 4, speed: 2, direction: 1, colourful: true, colour: crate::proto::calibrate(0x5689bf) };
        assert_eq!(led_report(&l), vec::LED);
        assert_eq!(commit_report(), vec::COMMIT);
        assert_eq!(battery_query(false, 64), vec::BQ64);
        assert_eq!(battery_query(true, 33), vec::BQ33ID);
    }
    #[test]
    fn radio_gate_versions() {
        for v in ["105e-p8f", "105e-p9y", "105e-r1", "105e-r5", "105e-r5b"] {
            assert!(fw_unsafe(v), "{v}");
        }
        for v in ["105e-r6", "105e-r10", "105f", "106", ""] {
            assert!(!fw_unsafe(v), "{v}");
        }
    }
    #[test]
    fn lighting_from_ram() {
        // read from the keyboard on 2026-12-27: mode 2, brightness 5, speed 3
        let b = [0xff, 7, 1, 1, 0, 0, 0, 1, 1, 0xff, 8, 0, 0, 0, 0, 0, 7, 5, 0xff, 3, 0x96, 0, 1, 0x40, 0x80, 0, 7];
        assert_eq!(lighting_parse(&b), Some(Lighting { mode: Some(2), brightness: 5, speed: 3, own_colour: false }));
        assert_eq!(lighting_parse(&[0; 27]), None);
        let mut c = b;
        c[2] = 20;
        assert_eq!(lighting_parse(&c).unwrap().mode, None);
        c[2] = 0x81;
        assert_eq!(lighting_parse(&c), None);
    }
    #[test]
    fn tunnel_chunks() {
        let mut p = [0u8; 64];
        for (i, b) in p.iter_mut().enumerate().take(57) {
            *b = i as u8 + 1;
        }
        let r = tunnel_reports(&p);
        assert_eq!(r.len(), 4); // 26 + 26 + 5, exec
        assert_eq!((r[0][1], r[0][2], r[0][3], r[1][2], r[2][2], r[2][3]), (0xE0, 0, 26, 26, 52, 5));
        assert_eq!((r[3][0], r[3][1], r[3][2]), (0x05, 0xE1, 57));
        assert_eq!(r[3][3], p[..57].iter().fold(0u8, |a, &b| a.wrapping_add(b)));
        let short = tunnel_reports(&crate::hid::pk(&[0x04, 0xD0, 0, 0, 26, 12]));
        assert_eq!((short.len(), short[0][0], short[0][1], short[0][3], short[0][7]), (1, 0x05, 0xE2, 0xD0, 12));
        for x in &r {
            assert_eq!(x[31], x[..31].iter().fold(0u8, |a, &b| a.wrapping_add(b)));
        }
    }
}
