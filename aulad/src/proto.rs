//! Custom firmware commands (cable). Numbers and layouts as in aula-rgb / patch/fx.c:
//!   04 E9 status, 04 E2 colour, 04 E4 mode list / select, 04 E3 custom mode slots.

use crate::hid::{pk, Wired};
use serde_json::{json, Map, Value};
use std::io;
use std::sync::atomic::{AtomicU64, Ordering};
use std::thread::sleep;
use std::time::Duration;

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
    // the main loop takes the command: up to 4 x 400 ms (a busy one left the echo for > 0.4 s, which 40 quick resends
    // did not cover: "did not answer" for a mode change that was made)
    if w.xfer_wait(&pk(&[0x04, 0xE4, 0, 0, 2, m, 0]), 4, Duration::from_millis(400), |_| true)?.is_none() {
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
    fn settings_check() {
        let reply = |scan: u8, bright: u8| {
            let mut r = [0u8; 64];
            r[8] = b'S';
            r[9] = b'T';
            r[15] = bright;
            r[23] = scan;
            r
        };
        let p = settings_packet(&json!({"scan": "12k", "brightness": 3})).unwrap();
        assert!(settings_not_applied(&p, &reply(2, 3)).is_empty());
        assert_eq!(settings_not_applied(&p, &reply(0, 3)), ["scan"]);
        assert_eq!(settings_not_applied(&p, &reply(1, 0)), ["brightness", "scan"]);
        // fields not asked for (scan, brightness) are not checked
        let p = settings_packet(&json!({"speed": 2})).unwrap();
        assert_eq!(settings_not_applied(&p, &reply(2, 0)), ["speed"]);
        let mut r = reply(0, 0);
        r[16] = 2;
        assert!(settings_not_applied(&p, &r).is_empty());
    }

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
        assert_eq!(settings_packet(&json!({"scan": "16k"})).unwrap()[16], 3);
        assert_eq!(settings_packet(&json!({"scan": 3})).unwrap()[16], 3);
        assert!(settings_packet(&json!({"scan": 4})).is_err());
        assert_eq!(settings_packet(&json!({"socd": true})).unwrap()[5], 0);
    }
}

// ---------------------------------------------------------------- v67 settings (04 D2) and latency test (04 EC)

pub const CONN: [&str; 5] = ["switch", "cable", "bt", "2.4g", "auto"];
pub const SCAN: [&str; 4] = ["4k", "8k", "12k", "16k"];

/// 04 D2 packet from {"debounce": 1-30, "socd": bool, "rt": 0-6, "music": bool (v105e and later: the F-key song switch; before: music mode), "brightness": 0-5, "speed": 0-5,
/// "latency_reset": true, "connection": "switch|cable|bt|2.4g|auto", "scan": "4k|8k|12k|16k"}; Err names the bad field.
/// scan (firmware v98): 8k keeps LEDs and screen, 12k turns the LEDs off; 16k (firmware v106, lean tick from RAM)
/// also runs with the LEDs off. Not saved, every replug starts at 4k. A firmware that cannot run the speed stays
/// where it was (v106 falls back to 12k when the lean tick does not arm): the reply's scan field says which.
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
        let i = CONN.iter().position(|x| *x == s).ok_or("connection must be switch, cable, bt, 2.4g or auto")?;
        mask |= 128;
        p[15] = i as u8;
    }
    if let Some(c) = set.get("scan") {
        let s = c.as_str().map(str::to_lowercase).or_else(|| c.as_u64().map(|n| n.to_string())).unwrap_or_default();
        let i = SCAN.iter().position(|x| *x == s).or_else(|| s.parse::<usize>().ok().filter(|n| *n < SCAN.len()));
        p[5] = 1;
        p[16] = i.ok_or("scan must be 4k, 8k, 12k or 16k")? as u8;
    }
    p[4] = mask;
    Ok(p)
}

/// firmware version text at 04 D2 reply [24..34] (v105e-p8f on: auto connection); older firmware leaves zeros -> null
fn fw_version(b: &[u8]) -> Value {
    let n = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    match std::str::from_utf8(&b[..n]) {
        Ok(t) if !t.is_empty() && t.bytes().all(|c| c.is_ascii_graphic()) => json!(t),
        _ => Value::Null,
    }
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
        "firmware": fw_version(&o[16..27]),
    });
    if let Some(l) = lat {
        let a = &l[8..];
        let u = |i: usize| u32::from_le_bytes([a[8 + i * 4], a[9 + i * 4], a[10 + i * 4], a[11 + i * 4]]);
        let hist: Vec<u16> = (0..8).map(|i| u16::from_le_bytes([a[28 + i * 2], a[29 + i * 2]])).collect();
        v["latency"] = json!({"keys": u(0), "avg_us": u(1), "min_us": u(2), "max_us": u(3), "scan_us": u(4), "measuring_s": a[5],
                              "hist": hist, "hist_ms": ["<1", "1-2", "2-3", "3-5", "5-8", "8-12", "12-20", ">=20"]});
        if a[54] == 0xE2 {
            let h = |i: usize| u16::from_le_bytes([a[i], a[i + 1]]);
            let avg = u32::from_le_bytes([a[44], a[45], a[46], a[47]]);
            v["latency"]["pc"] = json!({"avg_us": avg, "keys": h(48), "min_us": h(50), "max_us": h(52)});
        }
    }
    v
}

/// Cable connection (`Wired::epoch`) that last answered 04 D2 with 'ST'. On that connection a missing answer means
/// a busy keyboard, not a firmware older than v67.
static ST_EPOCH: AtomicU64 = AtomicU64::new(0);

/// Fields of the 04 D2 packet `p` the settled reply `r` does not show. Only fields the firmware reports back as
/// they were sent: debounce (reported as a threshold), music (its meaning changed in v105e), connection and the
/// latency reset are left out.
pub fn settings_not_applied(p: &[u8; 64], r: &[u8; 64]) -> Vec<&'static str> {
    let mut v = Vec::new();
    let m = p[4];
    if m & 2 != 0 && (p[9] != 0) != (r[12] != 0) {
        v.push("socd");
    }
    for (bit, k, pi, ri) in [(4u8, "rt", 10, 13), (16, "brightness", 12, 15), (32, "speed", 13, 16)] {
        if m & bit != 0 && p[pi] != r[ri] {
            v.push(k);
        }
    }
    if p[5] & 1 != 0 && p[16] != r[23] {
        v.push("scan");
    }
    v
}

/// No 'ST' to the first packet. A scan-speed change re-arms the scan timers and the RAM scan inside the command, and
/// the main loop then runs behind the faster scan interrupt, so the answer can come late. Ask again with the read
/// packet only (04 D2, nothing set: the change is never sent twice) for up to ~1.5 s.
fn settings_wait(w: &Wired, ok: impl Fn(&[u8; 64]) -> bool + Copy) -> io::Result<Option<[u8; 64]>> {
    let read = pk(&[0x04, 0xD2]);
    for _ in 0..8 {
        sleep(Duration::from_millis(60));
        if let Some(r) = w.xfer(&read, 10, ok)? {
            return Ok(Some(r));
        }
    }
    Ok(None)
}

fn settings_silent(w: &Wired, why: Option<io::Error>) -> Value {
    let error = match why {
        Some(e) => format!("the keyboard did not answer ({e}); try again"),
        None if ST_EPOCH.load(Ordering::Relaxed) == w.epoch => "the keyboard did not answer; try again".into(),
        None => "firmware older than v67".into(),
    };
    json!({"ok": false, "error": error})
}

/// read (and change) the settings over the cable; waits until the keyboard's main loop has made the changes
pub fn settings(w: &Wired, set: Option<&Value>) -> io::Result<Value> {
    let p = match set {
        Some(s) => match settings_packet(s) {
            Ok(p) => p,
            Err(e) => return Ok(json!({"ok": false, "error": e})),
        },
        None => pk(&[0x04, 0xD2]),
    };
    let ok = |r: &[u8; 64]| &r[8..10] == b"ST";
    let first = w.xfer(&p, 30, ok)?;
    let late = first.is_none();
    let mut r = match first {
        Some(r) => r,
        None => match settings_wait(w, ok) {
            Ok(Some(r)) => r,
            Ok(None) => return Ok(settings_silent(w, None)),
            Err(e) => return Ok(settings_silent(w, Some(e))),
        },
    };
    ST_EPOCH.store(w.epoch, Ordering::Relaxed);
    let read = pk(&[0x04, 0xD2]);
    for _ in 0..20 {
        if r[19] == 0 {
            break;
        }
        sleep(Duration::from_millis(30));
        r = w.xfer(&read, 30, ok)?.unwrap_or(r);
    }
    // firmware r4: the latency counter runs only on request, 20 s ("latency_arm": true; also clears it)
    let arm = set.and_then(|s| s.get("latency_arm")).and_then(|v| v.as_bool()) == Some(true);
    // byte 7 = E2: also scan -> PC (time until the host read the report): firmware r5 over bulk, s16 over the normal way too
    let lat_pk = if arm { pk(&[0x04, 0xEC, 0, 0, 0xA5, 0, 0xA7, 0xE2]) } else { pk(&[0x04, 0xEC, 0, 0, 0, 0, 0, 0xE2]) };
    let lat = w.xfer(&lat_pk, 30, |r| &r[8..10] == b"LT")?;
    w.set(&pk(&[0x04, 0xE9]))?; // harmless last packet
    w.get()?;
    let mut v = settings_parse(&r, lat.as_ref());
    // the scan speed is changed inside the command, so even the first answer shows it: a speed this firmware cannot
    // run (16k before v106, or the lean tick did not arm) leaves the old one
    if p[5] & 1 != 0 && r[23] != p[16] {
        let want = SCAN.get(p[16] as usize).copied().unwrap_or("?");
        let now = SCAN.get(r[23] as usize).copied().unwrap_or("?");
        let hint = if want == "16k" { " (16k needs firmware v106 or later)" } else { "" };
        v["ok"] = json!(false);
        v["error"] = json!(format!("the keyboard stayed at {now} instead of {want}{hint}"));
        return Ok(v);
    }
    if late {
        // the change itself was never confirmed: only the read back shows whether it was made
        let missing = settings_not_applied(&p, &r);
        if r[19] != 0 {
            v["ok"] = json!(false);
            v["error"] = json!("the keyboard is still applying the change; read the settings again");
            return Ok(v);
        }
        if !missing.is_empty() {
            v["ok"] = json!(false);
            v["error"] = json!(format!("the keyboard answered late and did not take: {}; try again", missing.join(", ")));
            return Ok(v);
        }
    }
    v["ok"] = json!(true);
    Ok(v)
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
