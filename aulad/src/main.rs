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
//!   aulad raw '{"cmd": ...}'          any request as JSON
//!
//! Client commands go through the daemon when it runs, otherwise they open the keyboard themselves.
//! Without the cable, color / select / battery go over the 2.4G receiver (no live state there).

mod daemon;
mod dongle;
mod extras;
mod hid;
mod link;
mod music;
mod ops;
mod proto;

use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::process::ExitCode;
use std::time::Duration;

fn usage() -> ExitCode {
    eprintln!("usage: aulad daemon [--interval SEC] | status | battery | settings [JSON] | watch | color RRGGBB|own | select ID | modes [--lang tr|en]\n       \
               | custom-get N | custom-set N JSON | custom-delete N | custom-restore | raw JSON");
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
        "raw" => serde_json::from_str(a(1)?).ok()?,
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

/// without a daemon: run the request in this process
fn direct(req: &Value) -> Value {
    match hid::Wired::open() {
        Ok(w) => ops::run(&w, req).unwrap_or_else(|e| json!({"connected": false, "error": e.to_string()})),
        Err(_) if hid::flashing() => json!({"connected": false, "flashing": true}),
        Err(_) if dongle::present() => ops::run_dongle(req).unwrap_or_else(|e| json!({"connected": false, "dongle": true, "error": e.to_string()})),
        Err(_) => json!({"connected": false}),
    }
}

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
    let ans = match UnixStream::connect(daemon::socket_path()) {
        Ok(mut s) => {
            let mut line = req.to_string();
            line.push('\n');
            let mut r = String::new();
            match s.write_all(line.as_bytes()).and_then(|_| BufReader::new(&s).read_line(&mut r)) {
                Ok(n) if n > 0 => serde_json::from_str(&r).unwrap_or_else(|_| json!({"ok": false, "error": "bad reply"})),
                _ => direct(&req),
            }
        }
        Err(_) => direct(&req),
    };
    let code = ok_code(&ans);
    print(ans);
    code
}
