//! aulad: Aula F75 Max (custom firmware) daemon + command line client.
//!
//!   aulad daemon [--interval SEC]     own the keyboard, serve $XDG_RUNTIME_DIR/aulad.sock
//!   aulad status                       live state, JSON (same keys as `aula-rgb --status`)
//!   aulad battery                      battery percent (cable or 2.4G)
//!   aulad watch                        status now and on every change, one JSON line each
//!   aulad color RRGGBB | own           host colour, or the effect's own colours (index 8)
//!   aulad select ID                    switch mode (ids as listed by `aulad modes`)
//!   aulad modes [--lang tr|en]         mode list + custom slots (restores saved slots after a flash)
//!   aulad custom-get N | custom-set N JSON | custom-delete N | custom-restore
//!   aulad cpu [--reset]                LED / key scan interrupt load (04 DF)
//!   aulad clock                        set the keyboard clock now
//!   aulad prefs [JSON]                 host preferences (scan_on_plug: "8k" | "12k" | "16k" | null, theme: "light" | "dark" | null)
//!   aulad info                         flashing / ROM / cable / receiver, without touching the keyboard
//!   aulad raw '{"cmd": ...}'          any request as JSON (still only the commands above reach the keyboard)
//!   aulad tr [on | off]                Turkish letters for Turkish typed on the US layout (state, or turn on / off)
//!   aulad tr test TEXT                 what typing TEXT would turn into, without touching anything
//!   aulad tr run                       the corrector in this terminal, showing each correction (daemon stopped)
//!
//! Client commands go through the daemon when it runs, otherwise they open the keyboard themselves.
//! Without the cable, color / select / battery go over the 2.4G receiver (no live state there).

use aulad::{daemon, music};

use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::process::ExitCode;
use std::time::Duration;

fn usage() -> ExitCode {
    eprintln!("usage: aulad daemon [--interval SEC] | status | battery | settings [JSON] | watch | color RRGGBB|own | select ID | modes [--lang tr|en]\n       \
               | custom-get N | custom-set N JSON | custom-delete N | custom-restore | cpu [--reset] | clock | prefs [JSON] | info | raw JSON\n       \
               | tr [on|off] | tr test TEXT | tr run");
    ExitCode::from(2)
}

fn request(args: &[String]) -> Option<Value> {
    let a = |i: usize| args.get(i).map(String::as_str);
    let num = |i: usize| a(i).and_then(|s| s.parse::<u64>().ok());
    Some(match a(0)? {
        "status" => json!({"cmd": "status"}),
        "battery" => json!({"cmd": "battery"}),
        "settings" => match args.get(1) {
            None => json!({"cmd": "settings"}),
            Some(s) => json!({"cmd": "settings", "set": serde_json::from_str::<Value>(s).ok()?}),
        },
        "color" | "colour" => match a(1)? {
            "own" => json!({"cmd": "color", "own": true}),
            h => json!({"cmd": "color", "hex": h}),
        },
        "select" => json!({"cmd": "select", "mode": num(1)?}),
        "modes" => match (a(1), a(2)) {
            (Some("--lang"), Some(l)) => json!({"cmd": "modes", "lang": l}),
            _ => json!({"cmd": "modes"}),
        },
        "custom-get" => json!({"cmd": "custom_get", "slot": num(1)?}),
        "custom-set" => json!({"cmd": "custom_set", "slot": num(1)?, "data": serde_json::from_str::<Value>(a(2)?).ok()?}),
        "custom-delete" => json!({"cmd": "custom_delete", "slot": num(1)?}),
        "custom-restore" => json!({"cmd": "custom_restore"}),
        "cpu" => json!({"cmd": "cpu", "reset": a(1) == Some("--reset")}),
        "clock" => json!({"cmd": "clock"}),
        "info" => json!({"cmd": "info"}),
        "prefs" => match args.get(1) {
            None => json!({"cmd": "prefs"}),
            Some(s) => json!({"cmd": "prefs", "set": serde_json::from_str::<Value>(s).ok()?}),
        },
        "raw" => serde_json::from_str(a(1)?).ok()?,
        "tr" => match a(1) {
            None | Some("status") => json!({"cmd": "trfix"}),
            Some("on") => json!({"cmd": "prefs", "set": {"tr_fix": true}}),
            Some("off") => json!({"cmd": "prefs", "set": {"tr_fix": false}}),
            _ => return None,
        },
        _ => return None,
    })
}

fn ok_code(v: &Value) -> ExitCode {
    let bad = v.get("ok") == Some(&json!(false)) || v.get("connected") == Some(&json!(false));
    if bad { ExitCode::FAILURE } else { ExitCode::SUCCESS }
}

fn print(mut v: Value) {
    if let Some(o) = v.as_object_mut() {
        o.remove("reply");
    }
    println!("{v}");
}

use aulad::client::direct;

fn watch_direct(interval: Duration) {
    let mut last = String::new();
    loop {
        let st = direct(&json!({"cmd": "status"}));
        let line = st.to_string();
        if line != last {
            println!("{line}");
            last = line;
        }
        let up = st.get("connected") == Some(&json!(true));
        std::thread::sleep(if up { interval } else { Duration::from_secs(2) });
    }
}

fn main() -> ExitCode {
    unsafe { libc::signal(libc::SIGPIPE, libc::SIG_DFL) };   // `aulad modes | head` ends quietly
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        None | Some("-h" | "--help") => return usage(),
        Some("daemon") => {
            let iv = match (args.get(1).map(String::as_str), args.get(2)) {
                (Some("--interval"), Some(s)) => s.parse::<f64>().unwrap_or(0.25),
                _ => 0.25,
            };
            return match daemon::serve(Duration::from_secs_f64(iv.clamp(0.05, 10.0))) {
                Ok(()) => ExitCode::SUCCESS,
                Err(e) => {
                    eprintln!("aulad: {e}");
                    ExitCode::FAILURE
                }
            };
        }
        Some("cover-preview") => {
            // debug: aulad cover-preview IN OUT.ppm -> the 64x64 / 16-colour picture the keyboard would get
            let (Some(i), Some(o)) = (args.get(1), args.get(2)) else { return usage() };
            let c = match std::fs::read(i).map_err(|e| e.to_string()).and_then(|b| music::convert(&b)) {
                Ok(c) => c,
                Err(e) => { eprintln!("aulad: {e}"); return ExitCode::FAILURE; }
            };
            let pal: Vec<[u8; 3]> = c.pal.chunks(2).map(|b| {
                let v = u16::from_le_bytes([b[0], b[1]]);
                [((v >> 11) << 3) as u8, (((v >> 5) & 63) << 2) as u8, ((v & 31) << 3) as u8]
            }).collect();
            let mut out = b"P6\n64 64\n255\n".to_vec();
            for b in &c.pix {
                out.extend_from_slice(&pal[(b >> 4) as usize]);
                out.extend_from_slice(&pal[(b & 15) as usize]);
            }
            let _ = std::fs::write(o, out);
            println!("{{\"accent\": \"#{:02x}{:02x}{:02x}\"}}", c.accent[0], c.accent[1], c.accent[2]);
            return ExitCode::SUCCESS;
        }
        Some("tr") if matches!(args.get(1).map(String::as_str), Some("test" | "run")) => {
            if args[1] == "test" {
                println!("{}", aulad::trfix::test(&args[2..].join(" ")));
            } else {
                eprintln!("aulad: correcting in this terminal (both Shift keys pause it, Ctrl+C stops)");
                aulad::trfix::run(true);
                return ExitCode::FAILURE;
            }
            return ExitCode::SUCCESS;
        }
        Some("watch") => {
            if let Ok(mut s) = UnixStream::connect(daemon::socket_path()) {
                if s.write_all(b"{\"cmd\":\"watch\"}\n").is_ok() {
                    for line in BufReader::new(s).lines() {
                        let Ok(line) = line else { break };
                        println!("{line}");
                    }
                    return ExitCode::FAILURE;            // daemon went away
                }
            }
            watch_direct(Duration::from_millis(250));
            return ExitCode::SUCCESS;
        }
        _ => {}
    }
    let Some(req) = request(&args) else { return usage() };
    let mut ans = aulad::client::request(&req);
    if let Some(o) = ans.as_object_mut() {
        o.remove("via");
    }
    let code = ok_code(&ans);
    print(ans);
    code
}
