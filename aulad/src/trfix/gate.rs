//! When not to correct: a game is running, the focused window is one we leave alone, or the desktop layout is not
//! Turkish (Alt-Q) (then AltGr + c would not give ç). Asks the compositor where it can (Hyprland, niri, sway,
//! KDE Plasma, GNOME); elsewhere these checks just say "unknown" and do not block.

use serde_json::Value;
use std::io::{Read, Write};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::time::Duration;

use crate::hid::runtime_dir;

const TIMEOUT: Duration = Duration::from_millis(150);

fn ask(sock: &Path, msg: &[u8]) -> Option<Vec<u8>> {
    let mut s = UnixStream::connect(sock).ok()?;
    s.set_read_timeout(Some(TIMEOUT)).ok()?;
    s.set_write_timeout(Some(TIMEOUT)).ok()?;
    s.write_all(msg).ok()?;
    let mut out = vec![];
    let _ = s.read_to_end(&mut out);
    (!out.is_empty()).then_some(out)
}

fn hyprland_socket() -> Option<PathBuf> {
    let base = runtime_dir().join("hypr");
    if let Some(sig) = std::env::var_os("HYPRLAND_INSTANCE_SIGNATURE") {
        let p = base.join(sig).join(".socket.sock");
        if p.exists() {
            return Some(p);
        }
    }
    let mut dirs: Vec<(std::time::SystemTime, PathBuf)> = std::fs::read_dir(&base).ok()?.flatten()
        .map(|e| e.path().join(".socket.sock")).filter(|p| p.exists())
        .filter_map(|p| Some((std::fs::metadata(p.parent()?).ok()?.modified().ok()?, p))).collect();
    dirs.sort();
    dirs.pop().map(|d| d.1)
}

fn prefixed_socket(prefix: &str) -> Option<PathBuf> {
    std::fs::read_dir(runtime_dir()).ok()?.flatten().map(|e| e.path())
        .find(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with(prefix) && n.ends_with(".sock")))
}

fn niri_socket() -> Option<PathBuf> {
    std::env::var_os("NIRI_SOCKET").map(PathBuf::from).filter(|p| p.exists()).or_else(|| prefixed_socket("niri."))
}

fn sway_socket() -> Option<PathBuf> {
    std::env::var_os("SWAYSOCK").map(PathBuf::from).filter(|p| p.exists()).or_else(|| prefixed_socket("sway-ipc."))
}

fn hypr(cmd: &str) -> Option<Value> {
    serde_json::from_slice(&ask(&hyprland_socket()?, cmd.as_bytes())?).ok()
}

fn niri(req: &str) -> Option<Value> {
    let out = ask(&niri_socket()?, format!("\"{req}\"\n").as_bytes())?;
    let v: Value = serde_json::from_slice(out.split(|&b| b == b'\n').next()?).ok()?;
    v.get("Ok")?.get(req).cloned()
}

fn sway(ty: u32) -> Option<Value> {
    let mut msg = b"i3-ipc".to_vec();
    msg.extend(0u32.to_ne_bytes());
    msg.extend(ty.to_ne_bytes());
    let mut s = UnixStream::connect(sway_socket()?).ok()?;
    s.set_read_timeout(Some(TIMEOUT)).ok()?;
    s.write_all(&msg).ok()?;
    let mut head = [0u8; 14];
    s.read_exact(&mut head).ok()?;
    let len = u32::from_ne_bytes(head[6..10].try_into().ok()?) as usize;
    let mut body = vec![0u8; len];
    s.read_exact(&mut body).ok()?;
    serde_json::from_slice(&body).ok()
}

/// the focused window's app id / class, and whether it is fullscreen; None when the compositor cannot tell us
pub fn focused() -> Option<(String, bool)> {
    if let Some(w) = hypr("j/activewindow") {
        let class = w.get("class").and_then(|v| v.as_str()).unwrap_or("").to_string();
        let full = w.get("fullscreen").and_then(|v| v.as_i64().or(v.as_bool().map(i64::from))).unwrap_or(0) != 0;
        return Some((class, full));
    }
    if let Some(w) = niri("FocusedWindow") {
        let id = w.get("app_id").and_then(|v| v.as_str()).unwrap_or("").to_string();
        return Some((id, false));
    }
    None
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Layout {
    Ok,
    Wrong(String),
    Unknown,
}

const ALT_Q: &str = "Turkish (Alt-Q)";

fn running(names: &[&str]) -> bool {
    let Ok(rd) = std::fs::read_dir("/proc") else { return false };
    rd.flatten().any(|e| std::fs::read_to_string(e.path().join("comm")).is_ok_and(|c| names.contains(&c.trim())))
}

/// is the desktop's keyboard layout Turkish (Alt-Q), i.e. tr(alt)?
pub fn layout() -> Layout {
    if let Some(v) = hypr("j/devices") {
        let kbs = v.get("keyboards").and_then(|k| k.as_array()).cloned().unwrap_or_default();
        let main = kbs.iter().find(|k| k.get("main").and_then(|m| m.as_bool()) == Some(true)).or(kbs.first());
        let km = main.and_then(|k| k.get("active_keymap")).and_then(|v| v.as_str()).unwrap_or("").to_string();
        return if km == ALT_Q { Layout::Ok } else { Layout::Wrong(km) };
    }
    if let Some(v) = niri("KeyboardLayouts") {
        let i = v.get("current_idx").and_then(|i| i.as_u64()).unwrap_or(0) as usize;
        let name = v.get("names").and_then(|n| n.get(i)).and_then(|n| n.as_str()).unwrap_or("").to_string();
        return if name == ALT_Q { Layout::Ok } else { Layout::Wrong(name) };
    }
    if let Some(Value::Array(inputs)) = sway(100) {
        if let Some(name) = inputs.iter().filter(|i| i.get("type").and_then(|t| t.as_str()) == Some("keyboard"))
            .find_map(|i| i.get("xkb_active_layout_name").and_then(|n| n.as_str())) {
            return if name == ALT_Q { Layout::Ok } else { Layout::Wrong(name.to_string()) };
        }
    }
    let home = std::env::var_os("HOME").map(PathBuf::from).unwrap_or_default();
    let cfg = std::env::var_os("XDG_CONFIG_HOME").map(PathBuf::from).unwrap_or_else(|| home.join(".config"));
    if running(&["kwin_wayland", "kwin_x11"]) {
        let Ok(rc) = std::fs::read_to_string(cfg.join("kxkbrc")) else { return Layout::Wrong("us".into()) };
        let get = |k: &str| rc.lines().find_map(|l| l.strip_prefix(k)).map(|v| v.split(',').next().unwrap_or("").trim().to_string());
        let (l, v) = (get("LayoutList=").unwrap_or_default(), get("VariantList=").unwrap_or_default());
        return if l == "tr" && v == "alt" { Layout::Ok } else { Layout::Wrong(format!("{l}({v})")) };
    }
    if running(&["gnome-shell"]) {
        if let Ok(o) = std::process::Command::new("gsettings").args(["get", "org.gnome.desktop.input-sources", "sources"]).output() {
            let s = String::from_utf8_lossy(&o.stdout);
            let first = s.split("('xkb', '").nth(1).and_then(|r| r.split('\'').next()).unwrap_or("").to_string();
            return if first == "tr+alt" { Layout::Ok } else { Layout::Wrong(first) };
        }
    }
    Layout::Unknown
}

/// a game seems to be running: a Steam / Lutris game, gamescope, or a Windows program under Wine / Proton
pub fn game_running() -> Option<String> {
    let me = unsafe { libc::getuid() };
    let rd = std::fs::read_dir("/proc").ok()?;
    for e in rd.flatten() {
        let p = e.path();
        if !p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.bytes().all(|b| b.is_ascii_digit())) {
            continue;
        }
        use std::os::unix::fs::MetadataExt;
        if std::fs::metadata(&p).map(|m| m.uid()).ok() != Some(me) {
            continue;
        }
        let comm = std::fs::read_to_string(p.join("comm")).unwrap_or_default();
        let comm = comm.trim();
        if comm.starts_with("gamescope") || comm.to_ascii_lowercase().ends_with(".exe") {
            return Some(comm.to_string());
        }
        if let Ok(env) = std::fs::read(p.join("environ")) {
            for kv in env.split(|&b| b == 0) {
                let kv = String::from_utf8_lossy(kv);
                for key in ["SteamGameId=", "STEAM_COMPAT_APP_ID=", "LUTRIS_GAME_UUID="] {
                    if let Some(v) = kv.strip_prefix(key) {
                        if !v.is_empty() && v != "0" {
                            return Some(comm.to_string());
                        }
                    }
                }
            }
        }
    }
    None
}

/// apps whose windows are left alone by default: games and password managers
pub const SKIP_APPS: &[&str] = &["steam_app_", "gamescope", "org.keepassxc.keepassxc", "keepassxc", "1password", "bitwarden", "com.bitwarden.desktop"];

pub fn skipped(class: &str, extra: &[String]) -> bool {
    let c = class.to_ascii_lowercase();
    SKIP_APPS.iter().any(|s| c.starts_with(s)) || extra.iter().any(|s| !s.is_empty() && c.starts_with(&s.to_ascii_lowercase()))
}
