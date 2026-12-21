//! Host-side preferences, ~/.config/aula-f75max/quill.json. Only things the keyboard does not keep itself:
//!   scan_on_plug: "8k" | "12k" | "16k" | null  the firmware starts every power-up at 4 kHz on purpose (a scan speed that
//!                                       goes wrong cannot come back by itself); aulad can set this one again each
//!                                       time the keyboard appears on the cable. Off unless the user turns it on.
//!   theme: "light" | "dark" | null      look of the quill window (null: follow the desktop)
//!   fkey_song: false | null             false: no song progress on Esc, F1..F12 (null / missing: shown)
//!   tr_fix: true | false | null         Turkish letters for Turkish typed on the US layout (off unless turned on)
//!   tr_fix_keyboards: "all" | null      watch every keyboard, not only the AULA
//!   tr_fix_games: false | null          false: keep correcting while a game runs (null: pause)
//!   tr_fix_skip_apps: [..] | null       more window classes / app ids to leave alone (prefix, any case)
//!   tr_fix_key_delay_us: N | null       pause between the corrector's keys, µs (default 500)

use serde_json::{json, Map, Value};
use std::io;
use std::path::PathBuf;

pub fn path() -> PathBuf {
    let home = std::env::var_os("HOME").map(PathBuf::from).unwrap_or_else(|| PathBuf::from("/"));
    std::env::var_os("XDG_CONFIG_HOME").map(PathBuf::from).unwrap_or_else(|| home.join(".config"))
        .join("aula-f75max/quill.json")
}

pub fn load() -> Map<String, Value> {
    std::fs::read_to_string(path()).ok().and_then(|s| serde_json::from_str::<Value>(&s).ok())
        .and_then(|v| v.as_object().cloned()).unwrap_or_default()
}

fn save(m: &Map<String, Value>) -> io::Result<()> {
    let p = path();
    std::fs::create_dir_all(p.parent().unwrap())?;
    let tmp = p.with_extension("json.tmp");
    std::fs::write(&tmp, serde_json::to_string_pretty(&Value::Object(m.clone())).unwrap())?;
    std::fs::rename(tmp, p)
}

/// the scan speed to set again on every plug-in: 1 = 8 kHz, 2 = 12 kHz, 3 = 16 kHz, None = leave the keyboard at 4 kHz
pub fn scan_on_plug() -> Option<u8> {
    match load().get("scan_on_plug").and_then(|v| v.as_str()) {
        Some("8k") => Some(1),
        Some("12k") => Some(2),
        Some("16k") => Some(3),
        _ => None,
    }
}

/// whether the playing song's progress goes on Esc, F1..F12 (on unless turned off)
pub fn fkey_song() -> bool {
    load().get("fkey_song").and_then(|v| v.as_bool()) != Some(false)
}

/// {"cmd": "prefs"} reads, {"cmd": "prefs", "set": {...}} changes the known keys (null removes one)
pub fn cmd(req: &Value) -> Value {
    let mut m = load();
    if let Some(set) = req.get("set").and_then(|v| v.as_object()) {
        for (k, v) in set {
            let ok = match k.as_str() {
                "scan_on_plug" => v.is_null() || matches!(v.as_str(), Some("8k" | "12k" | "16k")),
                "theme" => v.is_null() || matches!(v.as_str(), Some("light" | "dark")),
                "fkey_song" | "tr_fix" | "tr_fix_games" => v.is_null() || v.is_boolean(),
                "tr_fix_keyboards" => v.is_null() || v.as_str() == Some("all"),
                "tr_fix_skip_apps" => v.is_null() || v.as_array().is_some_and(|a| a.iter().all(|s| s.is_string())),
                "tr_fix_key_delay_us" => v.is_null() || v.as_u64().is_some_and(|n| n <= 20_000),
                _ => false,
            };
            if !ok {
                return json!({"ok": false, "error": format!("bad preference {k}: {v}")});
            }
            if v.is_null() {
                m.remove(k);
            } else {
                m.insert(k.clone(), v.clone());
            }
        }
        if let Err(e) = save(&m) {
            return json!({"ok": false, "error": e.to_string()});
        }
        if set.keys().any(|k| k.starts_with("tr_fix")) {
            crate::trfix::reload();
        }
    }
    let mut v = Value::Object(m);
    v["ok"] = json!(true);
    v
}
