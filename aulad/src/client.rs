//! Talking to aulad from another program (the command line tool, the quill window): through the daemon's socket
//! when it runs, otherwise by opening the keyboard in this process. Both ways answer the same JSON.

use crate::{daemon, dongle, hid, ops};
use serde_json::{json, Value};
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::time::Duration;

pub fn daemon_running() -> bool {
    UnixStream::connect(daemon::socket_path()).is_ok()
}

/// one request to the daemon, one reply line (`timeout` per read: a custom slot write takes ~2 s)
pub fn ask_daemon(req: &Value, timeout: Duration) -> io::Result<Value> {
    let mut s = UnixStream::connect(daemon::socket_path())?;
    s.set_read_timeout(Some(timeout))?;
    let mut line = req.to_string();
    line.push('\n');
    s.write_all(line.as_bytes())?;
    let mut r = String::new();
    if BufReader::new(&s).read_line(&mut r)? == 0 {
        return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "aulad closed the connection"));
    }
    serde_json::from_str(&r).map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))
}

/// without a daemon: run the request in this process
pub fn direct(req: &Value) -> Value {
    if let Some(v) = ops::run_local(req) {
        return v;
    }
    match hid::Wired::open() {
        Ok(w) => ops::run(&w, req).unwrap_or_else(|e| json!({"connected": false, "error": e.to_string()})),
        Err(_) if hid::flashing() => json!({"connected": false, "flashing": true}),
        Err(_) if dongle::present() => ops::run_dongle(req).unwrap_or_else(|e| json!({"connected": false, "dongle": true, "error": e.to_string()})),
        Err(_) => json!({"connected": false}),
    }
}

/// an older aulad that is still running answers commands added since with "unknown command"
pub fn unknown_command(v: &Value) -> bool {
    v.get("error").and_then(|e| e.as_str()).is_some_and(|e| e.starts_with("unknown command"))
}

/// through the daemon when it runs, else direct; the answer says which ("via": "daemon" | "direct").
/// A command the running daemon does not know yet (it was installed before this version) runs here instead,
/// under the same aula-hid.lock, and the answer carries "daemon_outdated": true.
pub fn request(req: &Value) -> Value {
    let (mut v, via) = match UnixStream::connect(daemon::socket_path()) {
        Ok(_) => match ask_daemon(req, Duration::from_secs(8)) {
            Ok(v) if unknown_command(&v) => {
                let mut d = direct(req);
                if let Some(o) = d.as_object_mut() {
                    o.insert("daemon_outdated".into(), json!(true));
                }
                (d, "direct")
            }
            Ok(v) => (v, "daemon"),
            Err(_) => (direct(req), "direct"),
        },
        Err(_) => (direct(req), "direct"),
    };
    if let Some(o) = v.as_object_mut() {
        o.remove("reply");
        o.insert("via".into(), json!(via));
    }
    v
}

/// status lines from the daemon's watch, one per change, until it goes away (Err at once when it does not run)
pub fn watch(mut each: impl FnMut(Value) -> bool) -> io::Result<()> {
    let mut s = UnixStream::connect(daemon::socket_path())?;
    s.write_all(b"{\"cmd\":\"watch\"}\n")?;
    for line in BufReader::new(s).lines() {
        let Ok(v) = serde_json::from_str::<Value>(&line?) else { continue };
        if v.get("reply").is_some() {
            continue;
        }
        if !each(v) {
            break;
        }
    }
    Ok(())
}
