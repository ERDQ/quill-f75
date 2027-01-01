//! One request (JSON object with "cmd") -> one answer, on an open keyboard. Used by the daemon and, when no
//! daemon runs, directly by the command line client.

use crate::hid::{Lock, Wired};
use crate::proto::{self, custom_decode, custom_encode};
use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::io;
use std::path::PathBuf;

fn home() -> PathBuf {
    std::env::var_os("HOME").map(PathBuf::from).unwrap_or_else(|| PathBuf::from("/"))
}
fn custom_file() -> PathBuf {
    home().join(".config/aula-f75max/custom-modes.json")
}
/// aula-rgb's cache (mode, colour, ... for the 2.4G path): kept in step so the Python tool still agrees
fn state_file() -> PathBuf {
    std::env::var_os("XDG_CACHE_HOME").map(PathBuf::from).unwrap_or_else(|| home().join(".cache")).join("aula-rgb.json")
}

fn custom_load() -> BTreeMap<u8, Value> {
    let s = std::fs::read_to_string(custom_file()).unwrap_or_default();
    let v: Value = serde_json::from_str(&s).unwrap_or(Value::Null);
    let mut out = BTreeMap::new();
    if let Some(o) = v.as_object() {
        for (k, d) in o {
            if let Ok(n) = k.parse::<u8>() {
                if n < 16 && !d.is_null() {
                    out.insert(n, d.clone());
                }
            }
        }
    }
    out
}
fn custom_save(m: &BTreeMap<u8, Value>) -> io::Result<()> {
    let p = custom_file();
    std::fs::create_dir_all(p.parent().unwrap())?;
    let o: Map<String, Value> = m.iter().map(|(k, v)| (k.to_string(), v.clone())).collect();
    let tmp = p.with_extension("json.tmp");
    std::fs::write(&tmp, serde_json::to_string_pretty(&Value::Object(o)).unwrap())?;
    std::fs::rename(tmp, p)
}
fn state_update(f: impl FnOnce(&mut Map<String, Value>)) {
    let p = state_file();
    let mut o = std::fs::read_to_string(&p).ok().and_then(|s| serde_json::from_str::<Value>(&s).ok())
        .and_then(|v| v.as_object().cloned()).unwrap_or_default();
    f(&mut o);
    let _ = std::fs::write(&p, Value::Object(o).to_string());
}

fn err(msg: impl Into<String>) -> Value {
    json!({"ok": false, "error": msg.into()})
}

fn slot_of(req: &Value) -> Result<u8, Value> {
    match req.get("slot").and_then(|v| v.as_u64()) {
        Some(s) if s < 16 => Ok(s as u8),
        _ => Err(err("slot must be 0-15")),
    }
}

fn all_custom(w: &Wired) -> io::Result<Map<String, Value>> {
    let mut m = Map::new();
    for s in 0..16u8 {
        m.insert(s.to_string(), custom_decode(proto::custom_read(w, s)?.as_ref()));
    }
    Ok(m)
}

/// commands that need no keyboard: answered before any device is opened (daemon and direct alike)
pub fn run_local(req: &Value) -> Option<Value> {
    match req.get("cmd").and_then(|v| v.as_str())? {
        "prefs" => Some(crate::prefs::cmd(req)),
        "info" => Some(info()),
        "trfix" => Some(crate::trfix::status()),
        _ => None,
    }
}

/// what is there right now, without touching the keyboard
pub fn info() -> Value {
    json!({
        "version": env!("CARGO_PKG_VERSION"),
        "flashing": crate::hid::flashing(),
        "flash_lock": crate::hid::flash_lock().exists(),
        "rom_mode": crate::hid::rom_mode(),
        "cable": crate::hid::wired_node().is_some(),
        "dongle": crate::dongle::present(),
    })
}

/// run one command; `None` = unknown command
pub fn run(w: &Wired, req: &Value) -> io::Result<Value> {
    let cmd = req.get("cmd").and_then(|v| v.as_str()).unwrap_or("");
    let _lock = Lock::take()?;
    Ok(match cmd {
        "status" => proto::status(w)?.unwrap_or_else(|| json!({"connected": false, "stock_firmware": true})),
        "battery" => match proto::status(w)? {
            Some(s) => json!({"battery": s["battery"]}),
            None => json!({"connected": false, "stock_firmware": true}),
        },
        "color" | "colour" => {
            let own = req.get("own").and_then(|v| v.as_bool()).unwrap_or(false);
            let hex = req.get("hex").and_then(|v| v.as_str());
            let rgb = match hex.map(proto::parse_hex) {
                Some(Some(c)) => c,
                Some(None) => return Ok(err("colour must be 6 hex digits")),
                None if own => 0xffffff,
                None => return Ok(err("give hex or own")),
            };
            let ok = proto::colour(w, rgb, own)?;
            if ok && hex.is_some() {
                state_update(|o| { o.insert("color".into(), json!(rgb)); });
            }
            json!({"ok": ok})
        }
        "select" => {
            let id = match req.get("mode").or_else(|| req.get("id")).and_then(|v| v.as_u64()) {
                Some(i) if i >= 1 && i < 256 => i as u32,
                _ => return Ok(err("id must be 1-255")),
            };
            match proto::select(w, id)? {
                proto::Select::Done => {
                    state_update(|o| { o.insert("mode".into(), json!(id)); });
                    json!({"ok": true, "id": id})
                }
                // taken but not yet reported: the next status read shows where it landed
                proto::Select::Sent => {
                    state_update(|o| { o.insert("mode".into(), json!(id)); });
                    json!({"ok": true, "id": id, "confirmed": false})
                }
                proto::Select::NoAnswer => json!({"ok": false, "id": id, "error": "the keyboard did not answer the mode change"}),
            }
        }
        "modes" => {
            let lang = match req.get("lang").and_then(|v| v.as_str()) {
                Some("en") => Some(1),
                Some("tr") => Some(0),
                _ => None,
            };
            let mut ms = match proto::modes(w, lang)? {
                Some(m) => m,
                None => return Ok(json!({"connected": false})),
            };
            let mut cust = all_custom(w)?;
            // a firmware flash wipes the slots (they live in the MCU flash image): put the saved ones back
            let saved = custom_load();
            if !saved.is_empty() && cust.values().all(|v| v.is_null()) {
                let mut done = vec![];
                for (s, d) in &saved {
                    if let Ok(b) = custom_encode(d) {
                        if proto::custom_write(w, *s, &b)? {
                            done.push(*s);
                        }
                    }
                }
                if let Some(m2) = proto::modes(w, lang)? {
                    ms = m2;
                }
                cust = all_custom(w)?;
                ms["restored"] = json!(done);
            }
            ms["custom"] = Value::Object(cust);
            ms
        }
        "settings" => proto::settings(w, req.get("set"))?,
        "cpu" => {
            let reset = req.get("reset").and_then(|v| v.as_bool()).unwrap_or(false);
            match proto::cpu(w, reset)? {
                Some(mut v) => { v["ok"] = json!(true); v }
                None => err("no CPU report (firmware older than v55)"),
            }
        }
        "clock" => {
            let mut l = crate::link::Link::Cable(w);
            let r = l.cmd(&crate::extras::clock_packet(), b"HX")?;
            l.park()?;
            json!({"ok": r.is_some_and(|r| r[11] == 1)})
        }
        "custom_get" => match slot_of(req) {
            Ok(s) => custom_decode(proto::custom_read(w, s)?.as_ref()),
            Err(e) => e,
        },
        "custom_set" | "custom_delete" => {
            let s = match slot_of(req) {
                Ok(s) => s,
                Err(e) => return Ok(e),
            };
            let data = if cmd == "custom_set" {
                match req.get("data").map(custom_encode) {
                    Some(Ok(b)) => Some(b),
                    Some(Err(e)) => return Ok(err(e)),
                    None => return Ok(err("data missing")),
                }
            } else {
                None
            };
            let ok = proto::custom_write(w, s, &data.unwrap_or([0xff; 48]))?;
            if ok {
                let mut saved = custom_load();
                match data {
                    Some(b) => { saved.insert(s, custom_decode(Some(&b))); }
                    None => { saved.remove(&s); }
                }
                custom_save(&saved)?;
            }
            json!({"ok": ok, "slot": s})
        }
        "custom_restore" => {
            let mut res = Map::new();
            for (s, d) in custom_load() {
                let ok = match custom_encode(&d) {
                    Ok(b) => proto::custom_write(w, s, &b)?,
                    Err(_) => false,
                };
                res.insert(s.to_string(), json!(ok));
            }
            json!({"restored": res})
        }
        _ => err(format!("unknown command {cmd:?}")),
    })
}

// ---------------------------------------------------------------- 2.4G receiver (no cable)

fn state_get() -> Map<String, Value> {
    std::fs::read_to_string(state_file()).ok().and_then(|s| serde_json::from_str::<Value>(&s).ok())
        .and_then(|v| v.as_object().cloned()).unwrap_or_default()
}

/// the keyboard's own mode / brightness / speed (changed with Fn or the knob on 2.4G): the next colour push repeats
/// them, so without this it put the old ones back
pub fn sync_lighting(l: &crate::dongle::Lighting) {
    let st = state_get();
    let differs = |k: &str, v: u8| st.get(k).and_then(|x| x.as_u64()) != Some(v as u64);
    if l.mode.is_some_and(|m| differs("mode", m)) || differs("brightness", l.brightness) || differs("speed", l.speed) {
        state_update(|o| {
            if let Some(m) = l.mode {
                o.insert("mode".into(), json!(m));
            }
            o.insert("brightness".into(), json!(l.brightness));
            o.insert("speed".into(), json!(l.speed));
        });
    }
}

/// a preset report carries everything: mode, brightness, speed, direction and colour come from aula-rgb's cache
fn dongle_led(st: &Map<String, Value>, own: bool) -> io::Result<()> {
    let g = |k: &str, def: u64, lo: u64, hi: u64| st.get(k).and_then(|v| v.as_u64()).unwrap_or(def).clamp(lo, hi) as u8;
    let colour = st.get("color").and_then(|v| v.as_u64()).unwrap_or(0xffffff) as u32 & 0xffffff;
    crate::dongle::send_led(&crate::dongle::Led {
        mode: g("mode", 1, 0, 31),
        brightness: g("brightness", 5, 0, 5), // 0 = lights off: must stay off
        speed: g("speed", 3, 0, 5),
        direction: g("direction", 0, 0, 3),
        colourful: own,
        colour: proto::calibrate(colour),
    })
}

pub fn run_dongle(req: &Value) -> io::Result<Value> {
    let cmd = req.get("cmd").and_then(|v| v.as_str()).unwrap_or("");
    let _lock = Lock::take()?;
    crate::dongle::fw_check()?;
    Ok(match cmd {
        "status" | "battery" => json!({"connected": false, "dongle": true, "battery": crate::dongle::battery()}),
        // 2.4G (v73 firmware): the keyboard answers 04 D2 over the radio too; latency stats stay cable-only
        "settings" => {
            let p = match req.get("set") {
                Some(s) => match proto::settings_packet(s) {
                    Ok(p) => p,
                    Err(e) => return Ok(json!({"ok": false, "error": e})),
                },
                None => crate::hid::pk(&[0x04, 0xD2]),
            };
            let mut t = crate::dongle::Tunnel::open()?;
            match t.ask(&p)? {
                None => json!({"ok": false, "dongle": true, "error": "keyboard did not answer over 2.4G (asleep? press a key)"}),
                Some(mut r) => {
                    let read = crate::hid::pk(&[0x04, 0xD2]);
                    for _ in 0..10 {
                        if &r[8..10] != b"ST" || r[19] == 0 {
                            break;
                        }
                        std::thread::sleep(std::time::Duration::from_millis(60));
                        if let Some(x) = t.ask(&read)? {
                            r = x;
                        }
                    }
                    if &r[8..10] != b"ST" {
                        json!({"ok": false, "dongle": true, "error": "unexpected answer"})
                    } else {
                        let mut v = proto::settings_parse(&r, None);
                        v["ok"] = json!(true);
                        v["dongle"] = json!(true);
                        v
                    }
                }
            }
        }
        "color" | "colour" => {
            let own = req.get("own").and_then(|v| v.as_bool()).unwrap_or(false);
            let mut st = state_get();
            if let Some(h) = req.get("hex").and_then(|v| v.as_str()) {
                match proto::parse_hex(h) {
                    Some(c) => { st.insert("color".into(), json!(c)); }
                    None => return Ok(err("colour must be 6 hex digits")),
                }
            } else if !own {
                return Ok(err("give hex or own"));
            }
            dongle_led(&st, own)?;
            state_update(|o| { if let Some(c) = st.get("color") { o.insert("color".into(), c.clone()); } });
            json!({"ok": true, "dongle": true})
        }
        "select" => {
            let id = match req.get("mode").or_else(|| req.get("id")).and_then(|v| v.as_u64()) {
                Some(i) if i <= 31 => i,
                _ => return Ok(err("over 2.4G the mode id must be 0-31")),
            };
            let mut st = state_get();
            st.insert("mode".into(), json!(id));
            dongle_led(&st, false)?;
            state_update(|o| { o.insert("mode".into(), json!(id)); });
            json!({"ok": true, "id": id, "dongle": true})
        }
        "clock" => {
            let mut t = crate::dongle::Tunnel::open()?;
            json!({"ok": t.send(&crate::extras::clock_packet())?, "dongle": true})
        }
        _ => json!({"connected": false, "dongle": true, "error": format!("{cmd:?} needs the cable")}),
    })
}
