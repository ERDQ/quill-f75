//! v66 firmware extras, over the cable or the 2.4G tunnel:
//!   04 D0 clock: local time into the keyboard's RTC, when a link appears and then every 6 h (2.4G: 30 min, it
//!        has no answer, so a lost packet is only fixed by the next one)
//!   04 D1 Claude Code usage: 5-hour and weekly limit from $XDG_RUNTIME_DIR/claude-usage.json, which the Claude
//!        Code status line script writes ({"rate_limits": {"five_hour": {"used_percentage", "resets_at"},
//!        "seven_day": {...}}}); sent when it changes. The keyboard counts the time to the resets down itself.
//!   04 D2 scan speed (v98+), only when the user turned on prefs `scan_on_plug`: set once per cable connection,
//!        after the keyboard has been up for 30 s and never within 10 minutes of a flash (the flash guard's
//!        "press a key" check must see the keyboard as the new image left it).

use crate::hid::{pk, runtime_dir};
use crate::link::Link;
use serde_json::Value;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

#[derive(Default)]
pub struct Extras {
    kind: Option<u64>, // link of the last send (Link::epoch)
    clock_at: Option<Instant>,
    usage: Option<(u8, u8, u8, i64, i64)>,
    usage_at: Option<Instant>,
    seen_at: Option<Instant>, // this link appeared
    scan_done: bool,          // scan_on_plug handled for this link
}

/// the flash lock was there within the last 10 minutes (or is there now)
fn flashed_recently() -> bool {
    std::fs::metadata(crate::hid::flash_lock()).and_then(|m| m.modified()).ok()
        .and_then(|t| t.elapsed().ok()).is_some_and(|a| a < Duration::from_secs(600))
}

pub fn usage_path() -> std::path::PathBuf {
    runtime_dir().join("claude-usage.json")
}

fn now_s() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0)
}

pub fn clock_packet() -> [u8; 64] {
    let t = now_s() as libc::time_t;
    let mut tm: libc::tm = unsafe { std::mem::zeroed() };
    unsafe { libc::localtime_r(&t, &mut tm) };
    pk(&[
        0x04, 0xD0, 0, 0,
        (tm.tm_year % 100) as u8, (tm.tm_mon + 1) as u8, tm.tm_mday as u8,
        tm.tm_hour as u8, tm.tm_min as u8, tm.tm_sec.min(59) as u8, tm.tm_wday as u8,
    ])
}

/// (flags, 5-hour %, weekly %, 5-hour reset epoch, weekly reset epoch); a window whose reset has passed counts as 0 %
pub fn usage_read() -> Option<(u8, u8, u8, i64, i64)> {
    let v: Value = serde_json::from_slice(&std::fs::read(usage_path()).ok()?).ok()?;
    let rl = v.get("rate_limits")?;
    let now = now_s();
    let win = |k: &str| -> Option<(u8, i64)> {
        let w = rl.get(k)?;
        let p = w.get("used_percentage")?.as_f64()?;
        let r = w.get("resets_at").and_then(|x| x.as_i64().or_else(|| x.as_f64().map(|f| f as i64))).unwrap_or(0);
        let p = if r > 0 && r <= now { 0.0 } else { p };
        Some((p.round().clamp(0.0, 100.0) as u8, r))
    };
    let (a, b) = (win("five_hour"), win("seven_day"));
    let flags = a.is_some() as u8 | (b.is_some() as u8) << 1;
    let (p5, r5) = a.unwrap_or((0, 0));
    let (p7, r7) = b.unwrap_or((0, 0));
    Some((flags, p5, p7, r5, r7))
}

pub fn usage_packet(u: (u8, u8, u8, i64, i64)) -> [u8; 64] {
    let now = now_s();
    let left = |r: i64| if r > now { (r - now).min(u32::MAX as i64) as u32 } else { 0 };
    let mut p = pk(&[0x04, 0xD1, 0, 0, u.0, u.1, u.2]);
    p[8..12].copy_from_slice(&left(u.3).to_le_bytes());
    p[12..16].copy_from_slice(&left(u.4).to_le_bytes());
    p
}

impl Extras {
    /// every few seconds from the worker
    pub fn tick(&mut self, link: Option<Link>) {
        let Some(mut l) = link else {
            self.kind = None;
            return;
        };
        let radio = l.radio();
        if self.kind != Some(l.epoch()) {
            self.kind = Some(l.epoch());
            self.clock_at = None;
            self.usage = None;
            self.seen_at = Some(Instant::now());
            self.scan_done = false;
        }
        let _lock = if radio { None } else { crate::hid::Lock::take().ok() };
        let mut sent = false;
        let period = Duration::from_secs(if radio { 1800 } else { 6 * 3600 });
        if self.clock_at.is_none_or(|t| t.elapsed() > period) {
            match l.cmd(&clock_packet(), b"HX") {
                Ok(_) => {
                    self.clock_at = Some(Instant::now());
                    sent = true;
                }
                Err(e) => eprintln!("aulad: clock: {e}"),
            }
        }
        if let Some(u) = usage_read() {
            // radio: the same values again every 10 min (a lost packet), while the file is fresh
            let fresh = std::fs::metadata(usage_path()).and_then(|m| m.modified()).ok()
                .and_then(|m| m.elapsed().ok()).is_some_and(|a| a < Duration::from_secs(1800));
            let again = radio && fresh && self.usage_at.is_some_and(|t| t.elapsed() > Duration::from_secs(600));
            if self.usage != Some(u) || again {
                match l.cmd(&usage_packet(u), b"HX") {
                    Ok(_) => {
                        self.usage = Some(u);
                        self.usage_at = Some(Instant::now());
                        sent = true;
                    }
                    Err(e) => eprintln!("aulad: usage: {e}"),
                }
            }
        }
        if !radio && !self.scan_done && self.seen_at.is_some_and(|t| t.elapsed() > Duration::from_secs(30)) {
            if let Some(3) = crate::prefs::scan_on_plug() {
                if let (false, Link::Cable(w)) = (flashed_recently(), &l) {
                    match crate::proto::k16_set(w, true) {
                        Ok(Ok(())) => eprintln!("aulad: scan speed 16k set (scan_on_plug)"),
                        Ok(Err(e)) => eprintln!("aulad: scan_on_plug 16k: {e}"),
                        Err(e) => eprintln!("aulad: scan_on_plug 16k: {e}"),
                    }
                    sent = true;
                }
            } else if let Some(i) = crate::prefs::scan_on_plug() {
                if !flashed_recently() {
                    let p = crate::proto::settings_packet(&serde_json::json!({"scan": i})).expect("valid scan");
                    match l.cmd(&p, b"ST") {
                        Ok(_) => {
                            eprintln!("aulad: scan speed {} set (scan_on_plug)", crate::proto::SCAN[i as usize]);
                            sent = true;
                        }
                        Err(e) => eprintln!("aulad: scan_on_plug: {e}"),
                    }
                }
            }
            self.scan_done = true;
        }
        if sent {
            let _ = l.park();
        }
    }
}
