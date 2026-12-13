//! Custom firmware commands (cable). Numbers and layouts as in aula-rgb / patch/fx.c:
//!   04 E9 status, 04 E2 colour, 04 E4 mode list / select, 04 E3 custom mode slots.

use crate::hid::{pk, Wired};
use serde_json::{json, Map, Value};
use std::io;
use std::thread::sleep;
use std::time::{Duration, Instant};

const PAL_NAMES: [&str; 9] = ["red", "orange", "yellow", "green", "cyan", "blue", "purple", "white", "own"];

/// Keyboard LEDs drift: green and blue are scaled down right before sending (same as aula-rgb).
pub fn calibrate(rgb: u32) -> u32 {
    let r = (rgb >> 16) & 0xff;
    let g = (((rgb >> 8) & 0xff) as f64 * 0.85).round() as u32;
    let b = ((rgb & 0xff) as f64 * 0.72).round() as u32;
    (r << 16) | (g << 8) | b
}

pub fn parse_hex(s: &str) -> Option<u32> {
    let h = s.trim().trim_start_matches('#');
    if h.len() != 6 {
        return None;
    }
    u32::from_str_radix(h, 16).ok()
}

fn cstr(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}

/// 04 E9: live state (None = stock firmware / no answer). Same JSON as `aula-rgb --status`.
pub fn status(w: &Wired) -> io::Result<Option<Value>> {
    let r = match w.xfer(&pk(&[0x04, 0xE9]), 40, |r| &r[8..10] == b"F7")? {
        Some(r) => r,
        None => return Ok(None),
    };
    let o = &r[8..];
    let col = o[4];
    let colour = match col {
        0xff => json!("custom"),
        c if (c as usize) < PAL_NAMES.len() => json!(PAL_NAMES[c as usize]),
        c => json!(c),
    };
    Ok(Some(json!({
        "connected": true,
        "mode": if o[3] == 0xff { Value::Null } else { json!(o[3] as u32 + 1) },
        "mode_name": cstr(&o[14..48]),
        "modes": o[13],
        "colour": colour,
        "colour_hex": if col == 0xff { json!(format!("#{:02x}{:02x}{:02x}", o[48], o[49], o[50])) } else { Value::Null },
        "own_colour": col == 8,
        "os": if o[5] == 3 { "android" } else { "linux" },
        "connection": match o[6] { 0 => json!("usb"), 1 => json!("bluetooth"), 2 => json!("2.4g"), n => json!(n) },
        "battery": o[8],
        "charging": o[9] != 0,
        "caps_lock": o[10] & 2 != 0,
        "screen_page": o[11],
        "language": if o[12] != 0 { "tr" } else { "en" },
    })))
}

/// 04 E2 R G B flags (v51+): host colour in one packet; `own` = colour index 8 (the effect's own colours,
/// rainbow in stock modes). `rgb` is sent calibrated.
pub fn colour(w: &Wired, rgb: u32, own: bool) -> io::Result<bool> {
    let c = calibrate(rgb);
    let p = pk(&[0x04, 0xE2, 0, 0, (c >> 16) as u8, (c >> 8) as u8, c as u8, 0, own as u8]);
    Ok(w.xfer(&p, 30, |r| &r[8..10] == b"CL")?.is_some())
}

fn e4(w: &Wired, op: u8, m: u8, lang: u8, ok: impl Fn(&[u8; 64]) -> bool) -> io::Result<Option<[u8; 64]>> {
    w.xfer(&pk(&[0x04, 0xE4, 0, 0, op, m, lang]), 40, ok)
}

/// every user mode with its firmware name; id = firmware mode + 1 (same numbering as status)
pub fn modes(w: &Wired, lang: Option<u8>) -> io::Result<Option<Value>> {
    let info = match e4(w, 0, 0, 0, |r| r[8] == b'M')? {
        Some(i) => i,
        None => return Ok(None),
    };
    let (first, count, cur, ncust, fwlang) = (info[9], info[10], info[11], info[12], info[13]);
    let lang = lang.unwrap_or(fwlang);
    let mut out = vec![];
    for m in 0..first.saturating_add(count) {
        let r = match e4(w, 1, m, lang, |r| r[8] == m)? {
            Some(r) => r,
            None => return Ok(None),
        };
        let kind = match r[9] { 0 => "builtin", 1 => "custom", 2 => "empty", 3 => "stock", 4 => "off", _ => "?" };
        out.push(json!({"id": m as u32 + 1, "mode": m, "name": cstr(&r[12..60]), "kind": kind,
                        "slot": if r[10] == 0xff { Value::Null } else { json!(r[10]) }}));
    }
    Ok(Some(json!({"current": cur as u32 + 1, "language": if fwlang != 0 { "en" } else { "tr" },
                   "custom_slots": ncust, "modes": out})))
}

/// what became of a mode change
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Select {
    /// the keyboard reports the new mode
    Done,
    /// the keyboard took the request but has not reported the new mode yet (the stock code that switches modes
    /// also saves the choice to flash, which can keep the main loop busy for a while)
    Sent,
    /// the keyboard never answered the request
    NoAnswer,
}

pub fn select(w: &Wired, id: u32) -> io::Result<Select> {
    let m = id.saturating_sub(1) as u8;
    if e4(w, 2, m, 0, |_| true)?.is_none() {
        return Ok(Select::NoAnswer);
    }
    // the switch happens in the firmware's main loop, not in the USB handler: give it up to 3 s
    let until = std::time::Instant::now() + Duration::from_secs(3);
    while std::time::Instant::now() < until {
        sleep(Duration::from_millis(40));
        // a busy keyboard can drop a read now and then; that is not an answer either way
        if let Ok(Some(i)) = e4(w, 0, 0, 0, |r| r[8] == b'M') {
            if i[11] == m {
                return Ok(Select::Done);
            }
        }
    }
    Ok(Select::Sent)
}

pub fn custom_read(w: &Wired, slot: u8) -> io::Result<Option<[u8; 48]>> {
    Ok(w.xfer(&pk(&[0x04, 0xE3, 0, 0, slot, 0]), 40, |_| true)?.map(|r| {
        let mut b = [0u8; 48];
        b.copy_from_slice(&r[8..56]);
        b
    }))
}

pub fn custom_write(w: &Wired, slot: u8, data: &[u8; 48]) -> io::Result<bool> {
    let mut p = pk(&[0x04, 0xE3, 0, 0, slot, 1]);
    p[8..56].copy_from_slice(data);
    w.set(&p)?;
    w.get()?;
    for _ in 0..80 {
        // the main loop writes the flash page
        sleep(Duration::from_millis(20));
        if custom_read(w, slot)?.as_ref() == Some(data) {
            return Ok(true);
        }
    }
    Ok(false)
}

// ---- custom mode slots: 48 bytes, same encoding as aula-rgb (fx_custom.c) ----
const PATTERNS: [&str; 18] = ["wave_x", "wave_y", "diagonal", "rings", "spiral", "vortex", "plasma", "clouds", "flames",
    "kaleidoscope", "checker", "stripes", "breathe", "solid", "radar", "scanner", "sparkle", "rain"];
const COLOURS: [&str; 3] = ["palette", "rainbow", "palette_cycle"];
const REACTIONS: [&str; 4] = ["none", "glow", "ripple", "burst"];

fn idx(list: &[&str], v: Option<&Value>, def: &str) -> Result<u8, String> {
    let s = v.and_then(|v| v.as_str()).unwrap_or(def);
    list.iter().position(|x| *x == s).map(|i| i as u8).ok_or_else(|| format!("unknown value {s:?}"))
}

pub fn custom_encode(d: &Value) -> Result<[u8; 48], String> {
    let num = |k: &str, def: i64, lo: i64, hi: i64| d.get(k).and_then(|v| v.as_i64()).unwrap_or(def).clamp(lo, hi) as u8;
    let flag = |k: &str| d.get(k).and_then(|v| v.as_bool()).unwrap_or(false);
    let mut b = [0u8; 48];
    b[0] = 0xC5;
    b[1] = idx(&PATTERNS, d.get("pattern"), "wave_x")?;
    b[2] = idx(&COLOURS, d.get("colour"), "palette")?;
    b[3] = num("speed", 64, 1, 255);
    b[4] = num("scale", 64, 1, 255);
    b[5] = flag("reverse") as u8 | (flag("mirror_x") as u8) << 1 | (flag("mirror_y") as u8) << 2 | (flag("invert") as u8) << 3;
    b[6] = num("floor", 0, 0, 255);
    b[7] = idx(&REACTIONS, d.get("keys"), "none")?;
    let mut pal: Vec<u32> = d.get("palette").and_then(|v| v.as_array())
        .map(|a| a.iter().filter_map(|x| x.as_str().and_then(parse_hex)).take(4).collect())
        .unwrap_or_default();
    if pal.is_empty() {
        pal = vec![0xff0000, 0xffff00, 0x00ff88, 0x0044ff];
    }
    while pal.len() < 4 {
        pal.push(*pal.last().unwrap());
    }
    for (i, c) in pal.iter().enumerate() {
        b[8 + i * 3] = (c >> 16) as u8;
        b[9 + i * 3] = (c >> 8) as u8;
        b[10 + i * 3] = *c as u8;
    }
    let name = d.get("name").and_then(|v| v.as_str()).unwrap_or("");
    let mut n = name.len().min(23);
    while !name.is_char_boundary(n) {
        n -= 1;
    }
    b[24..24 + n].copy_from_slice(&name.as_bytes()[..n]);
    Ok(b)
}

pub fn custom_decode(b: Option<&[u8; 48]>) -> Value {
    let b = match b {
        Some(b) if b[0] == 0xC5 && (b[1] as usize) < PATTERNS.len() => b,
        _ => return Value::Null,
    };
    let mut m = Map::new();
    m.insert("pattern".into(), json!(PATTERNS[b[1] as usize]));
    m.insert("colour".into(), json!(COLOURS.get(b[2] as usize).copied().unwrap_or("palette")));
    m.insert("speed".into(), json!(b[3]));
    m.insert("scale".into(), json!(b[4]));
    m.insert("reverse".into(), json!(b[5] & 1 != 0));
    m.insert("mirror_x".into(), json!(b[5] & 2 != 0));
    m.insert("mirror_y".into(), json!(b[5] & 4 != 0));
    m.insert("invert".into(), json!(b[5] & 8 != 0));
    m.insert("floor".into(), json!(b[6]));
    m.insert("keys".into(), json!(REACTIONS.get(b[7] as usize).copied().unwrap_or("none")));
    m.insert("palette".into(), json!((0..4).map(|i| format!("#{:02x}{:02x}{:02x}", b[8 + i * 3], b[9 + i * 3], b[10 + i * 3])).collect::<Vec<_>>()));
    m.insert("name".into(), json!(cstr(&b[24..48])));
    Value::Object(m)
}

#[cfg(test)]
#[path = "test_vec.rs"]
mod test_vec;

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn custom_matches_python() {
        let d: Value = serde_json::from_str(test_vec::IN).unwrap();
        let b = custom_encode(&d).unwrap();
        assert_eq!(b, test_vec::OUT);
        let want: Value = serde_json::from_str(test_vec::DEC).unwrap();
        assert_eq!(custom_decode(Some(&b)), want);
    }
    #[test]
    fn calibrate_matches_python() {
        assert_eq!(calibrate(0x5689bf), 0x56748a);
    }
    #[test]
    fn scan_setting() {
        let p = settings_packet(&json!({"scan": "12k"})).unwrap();
        assert_eq!((p[4], p[5], p[16]), (0, 1, 2));
        assert_eq!(settings_packet(&json!({"scan": 1})).unwrap()[16], 1);
        assert!(settings_packet(&json!({"scan": "10k"})).is_err());
        assert_eq!(settings_packet(&json!({"socd": true})).unwrap()[5], 0);
    }
}

// ---------------------------------------------------------------- v67 settings (04 D2) and latency test (04 EC)

pub const CONN: [&str; 4] = ["switch", "cable", "bt", "2.4g"];
pub const SCAN: [&str; 3] = ["4k", "8k", "12k"];

/// 04 D2 packet from {"debounce": 1-30, "socd": bool, "rt": 0-6, "music": bool (v105e and later: the F-key song switch; before: music mode), "brightness": 0-5, "speed": 0-5,
/// "latency_reset": true, "connection": "switch|cable|bt|2.4g", "scan": "4k|8k|12k"}; Err names the bad field
/// ("scan": "16k" is handled by settings(), with 04 DE).
/// scan (firmware v98): 8k keeps LEDs and screen, 12k turns the LEDs off; not saved, every replug starts at 4k
pub fn settings_packet(set: &Value) -> Result<[u8; 64], String> {
    let mut p = crate::hid::pk(&[0x04, 0xD2]);
    let mut mask = 0u8;
    let num = |k: &str, lo: u64, hi: u64| -> Result<Option<u8>, String> {
        match set.get(k) {
            None | Some(Value::Null) => Ok(None),
            Some(v) => match v.as_u64().or_else(|| v.as_bool().map(|b| b as u64)) {
                Some(n) if n >= lo && n <= hi => Ok(Some(n as u8)),
                _ => Err(format!("{k} must be {lo}-{hi}")),
            },
        }
    };
    let fields: [(&str, u64, u64); 6] = [("debounce", 1, 30), ("socd", 0, 1), ("rt", 0, 6), ("music", 0, 1), ("brightness", 0, 5), ("speed", 0, 5)];
    for (i, (k, lo, hi)) in fields.iter().enumerate() {
        if let Some(v) = num(k, *lo, *hi)? {
            mask |= 1 << i;
            p[8 + i] = v;
        }
    }
    if set.get("latency_reset").and_then(|v| v.as_bool()) == Some(true) {
        mask |= 64;
    }
    if let Some(c) = set.get("connection") {
        let s = c.as_str().unwrap_or("").to_lowercase();
        let i = CONN.iter().position(|x| *x == s).ok_or("connection must be switch, cable, bt or 2.4g")?;
        mask |= 128;
        p[15] = i as u8;
    }
    if let Some(c) = set.get("scan") {
        let s = c.as_str().map(str::to_lowercase).or_else(|| c.as_u64().map(|n| n.to_string())).unwrap_or_default();
        let i = SCAN.iter().position(|x| *x == s).or_else(|| s.parse::<usize>().ok().filter(|n| *n < 3));
        p[5] = 1;
        p[16] = i.ok_or("scan must be 4k, 8k or 12k")? as u8;
    }
    p[4] = mask;
    Ok(p)
}

pub fn settings_parse(r: &[u8; 64], lat: Option<&[u8; 64]>) -> Value {
    let o = &r[8..];
    let scan = u16::from_le_bytes([o[9], o[10]]) as f64;
    let db = o[3];
    let mut v = json!({
        "debounce": db, "debounce_instant": db == 1,
        "debounce_ms": if db > 1 && scan > 0.0 { json!(((db as f64 - 1.0) * scan / 100.0).round() / 10.0) } else { Value::Null },
        "socd": o[4] != 0, "rt": o[5], "music": o[6] != 0, "brightness": o[7], "speed": o[8],
        "scan_us": scan, "pending": o[11] != 0,
        "connection": CONN.get(o[12] as usize).copied().unwrap_or("switch"),
        "connection_now": match o[13] { 0 => "cable", 1 => "bt", 2 => "2.4g", _ => "?" },
        "switch": match o[14] { 0 => "cable", 1 => "2.4g", 2 => "bt", _ => "?" },
        "scan": SCAN.get(o[15] as usize).copied().unwrap_or("4k"),
    });
    if let Some(l) = lat {
        let a = &l[8..];
        let u = |i: usize| u32::from_le_bytes([a[8 + i * 4], a[9 + i * 4], a[10 + i * 4], a[11 + i * 4]]);
        let hist: Vec<u16> = (0..8).map(|i| u16::from_le_bytes([a[28 + i * 2], a[29 + i * 2]])).collect();
        v["latency"] = json!({"keys": u(0), "avg_us": u(1), "min_us": u(2), "max_us": u(3), "scan_us": u(4),
                              "hist": hist, "hist_ms": ["<1", "1-2", "2-3", "3-5", "5-8", "8-12", "12-20", ">=20"]});
    }
    v
}

/// read (and change) the settings over the cable; waits until the keyboard's main loop has made the changes
pub fn settings(w: &Wired, set: Option<&Value>) -> io::Result<Value> {
    // "scan": "16k" is not a 04 D2 setting: the 16 kHz steps (04 DE) run after the other changes
    let want = set.and_then(|s| s.get("scan")).and_then(|v| v.as_str()).map(str::to_lowercase);
    let mut set = set.cloned();
    if want.as_deref() == Some("16k") {
        if let Some(o) = set.as_mut().and_then(|s| s.as_object_mut()) {
            o.remove("scan");
        }
    } else if want.is_some() && k16_known(w) && k16_read(w)? == Some(true) {
        // another scan speed: leave 16 kHz first
        if let Err(e) = k16_set(w, false)? {
            return Ok(json!({"ok": false, "error": e}));
        }
    }
    let set = set.as_ref();
    let p = match set {
        Some(s) => match settings_packet(s) {
            Ok(p) => p,
            Err(e) => return Ok(json!({"ok": false, "error": e})),
        },
        None => crate::hid::pk(&[0x04, 0xD2]),
    };
    let ok = |r: &[u8; 64]| &r[8..10] == b"ST";
    let Some(mut r) = w.xfer(&p, 30, ok)? else { return Ok(json!({"ok": false, "error": "firmware older than v67"})) };
    let read = crate::hid::pk(&[0x04, 0xD2]);
    for _ in 0..20 {
        if r[19] == 0 {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(30));
        r = w.xfer(&read, 30, ok)?.unwrap_or(r);
    }
    if want.as_deref() == Some("16k")
        && let Err(e) = k16_set(w, true)?
    {
        return Ok(json!({"ok": false, "error": e}));
    }
    let k16 = if k16_known(w) { k16_read(w)? == Some(true) } else { false };
    // the latency report is not measured right while the 16 kHz tick runs
    let lat = if k16 { None } else { w.xfer(&crate::hid::pk(&[0x04, 0xEC]), 30, |r| &r[8..10] == b"LT")? };
    w.set(&crate::hid::pk(&[0x04, 0xE9]))?; // harmless last packet
    w.get()?;
    let mut v = settings_parse(&r, lat.as_ref());
    if k16 {
        v["scan"] = json!("16k");
        v["latency_off"] = json!("not measured at 16 kHz");
    }
    v["ok"] = json!(true);
    Ok(v)
}

// ---------------------------------------------------------------- 16 kHz (Quill v105b and later, 04 DE)

/// The 16 kHz scan is the firmware's lean fast tick, the same steps as tools/k16.py: the RAM-only tick (04 DE D5,
/// latency switch bit 4), the RAM key scan with settle 8 (04 DE A9) and the fast tick with the LEDs off every 57 us
/// (04 DE B8). RAM only: every replug or reset starts at 4 kHz again. Off: 04 DE A0, then switch bit 4 off.
pub const K16_SETTLE: u8 = 8;
pub const K16_WAIT_US: u8 = 57;

/// the keyboard connection (Wired::epoch) that has shown it can do 16 kHz: only then does a settings read ask about
/// it, so a firmware without these commands never gets a 04 DE packet unasked
static K16_CAP: std::sync::Mutex<Option<u64>> = std::sync::Mutex::new(None);

fn k16_known(w: &Wired) -> bool {
    *K16_CAP.lock().unwrap() == Some(w.epoch)
}

/// 04 DE op: the reply carrying `tag` at bytes 8..10. At 16 kHz the keyboard may still be writing its reply when it
/// is read, so a reply counts only when two reads 20 ms apart agree.
fn de(w: &Wired, op: u8, b5: u8, tag: &[u8; 2]) -> io::Result<Option<[u8; 64]>> {
    let p = pk(&[0x04, 0xDE, 0, 0, op, b5, 0]);
    for _ in 0..3 {
        w.set(&p)?;
        let end = Instant::now() + Duration::from_millis(600);
        while Instant::now() < end {
            let r = w.get()?;
            if r[1] == 0xDE && &r[8..10] == tag {
                sleep(Duration::from_millis(20));
                if w.get()? == r {
                    return Ok(Some(r));
                }
                continue;
            }
            sleep(Duration::from_millis(5));
        }
    }
    Ok(None)
}

/// whether the 16 kHz tick runs now (None: the keyboard did not say)
pub fn k16_read(w: &Wired) -> io::Result<Option<bool>> {
    let Some(lt) = de(w, 0xD5, 0, b"LT")? else { return Ok(None) };
    if lt[14] < 3 {
        return Ok(None);
    }
    let Some(rs) = de(w, 0xAA, 0, b"RS")? else { return Ok(None) };
    Ok(Some(lt[10] & 0x10 != 0 && lt[60] != 0 && rs[60] & 1 != 0))
}

/// turn the 16 kHz scan on or off; Ok(Err) says why it did not happen
pub fn k16_set(w: &Wired, on: bool) -> io::Result<Result<(), String>> {
    let no = |op: u8| format!("the keyboard did not answer 04 DE {op:02X} (16 kHz needs Quill firmware v105b or later)");
    let Some(lt) = de(w, 0xD5, 0, b"LT")? else { return Ok(Err(no(0xD5))) };
    if lt[14] < 3 {
        return Ok(Err(format!("16 kHz needs Quill firmware v105b or later (latency version {})", lt[14])));
    }
    if on {
        *K16_CAP.lock().unwrap() = Some(w.epoch);
        if de(w, 0xD5, 0x80 | (lt[10] & 0x0f) | 0x10, b"LT")?.is_none() {
            return Ok(Err(no(0xD5)));
        }
        let Some(lt) = de(w, 0xD5, 0, b"LT")? else { return Ok(Err(no(0xD5))) };
        if lt[60] == 0 {
            return Ok(Err(format!("the fast scan code did not load (copy result {})", lt[61])));
        }
        if de(w, 0xA9, K16_SETTLE, b"RS")?.is_none() {
            return Ok(Err(no(0xA9)));
        }
        if de(w, 0xB8, K16_WAIT_US, b"RS")?.is_none() {
            return Ok(Err(no(0xB8)));
        }
        sleep(Duration::from_millis(300));
    } else {
        if de(w, 0xA0, 0, b"RS")?.is_none() {
            return Ok(Err(no(0xA0)));
        }
        if de(w, 0xD5, 0x80 | (lt[10] & 0x0f), b"LT")?.is_none() {
            return Ok(Err(no(0xD5)));
        }
    }
    Ok(Ok(()))
}

// ---------------------------------------------------------------- 04 DF CPU report (v55+, 7th word v102)

/// 04 DF: how much of the CPU the LED / key scan interrupt takes. `reset` starts a new window after this read.
/// Reply 'C' 'P', then u32: window us, LED IRQ count, IRQ us sum, IRQ max us, scan passes, scan us sum and (v102)
/// scan ticks skipped while the main loop was busy.
pub fn cpu(w: &Wired, reset: bool) -> io::Result<Option<Value>> {
    let p = pk(&[0x04, 0xDF, 0, 0, if reset { 0xA5 } else { 0 }]);
    let Some(r) = w.xfer(&p, 30, |r| &r[8..10] == b"CP")? else { return Ok(None) };
    w.set(&pk(&[0x04, 0xE9]))?; // a re-run of the last report must not reset again
    w.get()?;
    Ok(Some(cpu_parse(&r)))
}

pub fn cpu_parse(r: &[u8; 64]) -> Value {
    let o = &r[8..];
    let u = |i: usize| u32::from_le_bytes([o[4 + i * 4], o[5 + i * 4], o[6 + i * 4], o[7 + i * 4]]);
    let (win, n, sum, max, sn, ssum, skips) = (u(0), u(1), u(2), u(3), u(4), u(5), u(6));
    let pct = |a: u32| if win > 0 { (a as f64 * 1000.0 / win as f64).round() / 10.0 } else { 0.0 };
    json!({
        "window_us": win,
        "irq_count": n, "irq_avg_us": if n > 0 { sum / n } else { 0 }, "irq_max_us": max, "irq_load": pct(sum),
        "irq_per_s": if win > 0 { (n as f64 * 1e6 / win as f64).round() } else { 0.0 },
        "scan_passes": sn, "scan_avg_us": if sn > 0 { ssum / sn } else { 0 },
        "scan_per_s": if win > 0 { (sn as f64 * 1e6 / win as f64).round() } else { 0.0 },
        "skips": skips,
    })
}

#[cfg(test)]
mod cpu_tests {
    use super::*;
    #[test]
    fn cpu_report() {
        let mut r = [0u8; 64];
        r[8] = b'C';
        r[9] = b'P';
        for (i, v) in [1_000_000u32, 4000, 490_000, 140, 4000, 360_000, 7].iter().enumerate() {
            r[12 + i * 4..16 + i * 4].copy_from_slice(&v.to_le_bytes());
        }
        let v = cpu_parse(&r);
        assert_eq!(v["irq_load"], json!(49.0));
        assert_eq!(v["irq_avg_us"], json!(122));
        assert_eq!(v["scan_per_s"], json!(4000.0));
        assert_eq!(v["skips"], json!(7));
    }
}
