//! `aulad daemon`: the only program that talks to the keyboard. Clients connect to $XDG_RUNTIME_DIR/aulad.sock and
//! send JSON lines: {"cmd": "...", "id": any, ...}. Each request gets one reply line carrying "reply": id.
//! {"cmd": "watch"} also makes the connection receive a status line (no "reply" key) now and on every change,
//! so one connection serves a UI completely: live state plus commands.
//!
//! One worker thread owns the hidraw fd: requests run one after another, never interleaved with the status poll.

use crate::hid::{flashing, runtime_dir, Wired};
use crate::music::{self, Music};
use crate::link::Link;
use crate::{dongle, extras::Extras, ops, proto};
use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::sync::mpsc::{channel, Receiver, RecvTimeoutError, Sender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

pub fn socket_path() -> PathBuf {
    runtime_dir().join("aulad.sock")
}

type Out = Arc<Mutex<UnixStream>>;

enum Job {
    Req(Value, Sender<Value>),
    Watch(Out),
    Cover(String, Option<music::Cover>),
}

fn send_line(out: &Out, v: &Value) -> bool {
    let mut s = v.to_string();
    s.push('\n');
    out.lock().map(|mut o| o.write_all(s.as_bytes()).is_ok()).unwrap_or(false)
}

/// the open keyboard, (re)opened when needed; None while flashing or unplugged
fn open_dev(dev: &mut Option<Wired>) -> Option<&Wired> {
    if flashing() {
        *dev = None;
        return None;
    }
    if dev.as_ref().is_some_and(|d| !d.alive()) {
        eprintln!("aulad: keyboard left the cable");
        *dev = None;
        crate::dongle::fw_forget();
        // most likely being plugged in again: a write to the 2.4G receiver now would hold up its setup
        crate::dongle::rest(Duration::from_secs(30));
    }
    if dev.is_none() && !crate::hid::held() {
        *dev = Wired::open().ok();
        if let Some(d) = dev.as_ref() {
            eprintln!("aulad: keyboard on the cable at {}", d.path.display());
            crate::dongle::fw_forget(); // it may be flashed now: ask its version again on the radio
        }
    }
    dev.as_ref()
}

/// the cable when it is there, else the 2.4G tunnel (v66 firmware), else nothing
fn open_link<'a>(dev: &'a mut Option<Wired>, tun: &'a mut Option<dongle::Tunnel>) -> Option<Link<'a>> {
    if let Some(w) = open_dev(dev) {
        return Some(Link::Cable(w));
    }
    if flashing() {
        return None;
    }
    if crate::dongle::resting() || !dongle::present() || dongle::fw_check().is_err() {
        return None;
    }
    if tun.as_ref().is_some_and(|t| !t.alive()) {
        *tun = None;
    }
    if tun.is_none() && dongle::present() {
        *tun = dongle::Tunnel::open().ok();
    }
    tun.as_mut().map(Link::Radio)
}

struct Worker {
    dev: Option<Wired>,
    tun: Option<dongle::Tunnel>,
    extras: Extras,
    link_kind: Option<u64>,   // Link::epoch of the last music send
    watchers: Vec<Out>,
    last: Option<Value>,
    interval: Duration,
    music: Music,
    fetch: Sender<String>,
    bat: Option<u8>,          // 2.4G battery, read once a minute
    bat_t: Option<Instant>,
    light: Option<dongle::Lighting>, // 2.4G: mode, brightness, speed as last read from the keyboard
    light_t: Option<Instant>,
    keys: Activity,
}

/// When a key was last pressed, from the input nodes (nothing is sent to the keyboard for it).
#[derive(Default)]
struct Activity {
    nodes: Vec<crate::trfix::dev::Keyboard>,
    looked: Option<Instant>,
    last_us: u64,
}

impl Activity {
    fn idle(&mut self) -> Duration {
        if self.nodes.is_empty() && self.looked.is_none_or(|t| t.elapsed() > Duration::from_secs(5)) {
            self.nodes = crate::trfix::dev::find(false).keyboards;
            self.looked = Some(Instant::now());
        }
        let mut ev = vec![];
        let mut gone = false;
        for k in &self.nodes {
            gone |= k.read(&mut ev).is_err();
        }
        if gone {
            self.nodes.clear();
        }
        self.last_us = ev.iter().map(|e| e.2).max().unwrap_or(0).max(self.last_us);
        Duration::from_micros(crate::trfix::dev::now_us().saturating_sub(self.last_us))
    }
}

/// Read the lighting over the radio? Every 2 s in the minute after typing (not while keys are coming: a report on
/// the radio can hold a key back a few ms), else once a minute like the battery, so the keyboard can sleep.
fn light_due(idle: Duration, since: Option<Duration>, answered: bool) -> bool {
    let Some(since) = since else { return true };
    let active = answered && idle > Duration::from_millis(400) && idle < Duration::from_secs(60);
    since >= if active { Duration::from_millis(1900) } else { Duration::from_secs(60) }
}

impl Worker {
    fn device(&mut self) -> Option<&Wired> {
        open_dev(&mut self.dev)
    }

    fn request(&mut self, req: &Value) -> Value {
        let id = req.get("id").cloned().unwrap_or(Value::Null);
        let mut ans = if let Some(v) = ops::run_local(req) {
            v
        } else {
            match self.device() {
                None if flashing() => json!({"connected": false, "flashing": true}),
                None if dongle::usable() => ops::run_dongle(req).unwrap_or_else(|e| json!({"connected": false, "dongle": true, "error": e.to_string()})),
                None if dongle::present() => json!({"connected": false, "dongle": true, "error": "the 2.4G receiver is not answering; trying again shortly"}),
                None => json!({"connected": false}),
                Some(w) => match ops::run(w, req) {
                    Ok(v) => v,
                    Err(e) => {
                        self.dev = None;
                        json!({"connected": false, "error": e.to_string()})
                    }
                },
            }
        };
        if let Some(o) = ans.as_object_mut() {
            o.insert("reply".into(), id);
        } else {
            ans = json!({"value": ans, "reply": id});
        }
        ans
    }

    fn poll(&mut self) -> Value {
        let st = match self.device() {
            None if flashing() => json!({"connected": false, "flashing": true}),
            None if dongle::present() => {
                let idle = self.keys.idle();
                let mut why = None;
                let wanted = light_due(idle, self.light_t.map(|t| t.elapsed()), self.light.is_some());
                let bat = self.bat_t.is_none_or(|t| t.elapsed() > Duration::from_secs(60));
                if !dongle::resting() && (wanted || bat) {
                    match dongle::fw_check() {
                        Ok(()) => {
                            // the battery over 2.4G costs a radio round trip: once a minute
                            if bat {
                                self.bat = dongle::battery().or(self.bat);
                                self.bat_t = Some(Instant::now());
                            }
                            if wanted {
                                self.light = dongle::lighting();
                                self.light_t = Some(Instant::now());
                                if let Some(l) = &self.light {
                                    ops::sync_lighting(l);
                                }
                            }
                        }
                        Err(e) => why = Some(e.to_string()),
                    }
                }
                let mut v = json!({"connected": false, "dongle": true, "battery": self.bat});
                if let Some(l) = &self.light {
                    v["mode"] = json!(l.mode);
                    v["brightness"] = json!(l.brightness);
                    v["speed"] = json!(l.speed);
                    v["own_colour"] = json!(l.own_colour);
                }
                if let Some(e) = why {
                    v["error"] = json!(e);
                }
                v
            }
            None => json!({"connected": false}),
            Some(w) => {
                let r = crate::hid::Lock::take().and_then(|_l| proto::status(w));
                match r {
                    Ok(Some(s)) => s,
                    Ok(None) => json!({"connected": false, "stock_firmware": true}),
                    Err(_) => {
                        self.dev = None;
                        json!({"connected": false})
                    }
                }
            }
        };
        st
    }

    fn broadcast(&mut self, force_to: Option<&Out>) {
        let st = self.poll();
        let changed = self.last.as_ref() != Some(&st);
        if changed {
            self.watchers.retain(|o| send_line(o, &st));
        } else if let Some(o) = force_to {
            if !send_line(o, &st) {
                self.watchers.retain(|w| !Arc::ptr_eq(w, o));
            }
        }
        self.last = Some(st);
    }

    fn music_tick(&mut self) {
        let l = open_link(&mut self.dev, &mut self.tun);
        let kind = l.as_ref().map(|l| l.epoch());
        if kind.is_some() && kind != self.link_kind {
            self.music.relink();
        }
        self.link_kind = kind.or(self.link_kind);
        self.music.tick(l, &self.fetch);
    }

    fn extras_tick(&mut self) {
        let l = open_link(&mut self.dev, &mut self.tun);
        self.extras.tick(l);
    }

    fn run(mut self, rx: Receiver<Job>) {
        let mut next_poll = Instant::now();
        let mut next_extra = Instant::now();
        loop {
            if Instant::now() >= next_extra {
                self.extras_tick();
                next_extra = Instant::now() + Duration::from_secs(5);
            }
            let connected = self.last.as_ref().and_then(|v| v.get("connected")).and_then(|v| v.as_bool()).unwrap_or(false);
            let period = if connected { self.interval } else { Duration::from_secs(2) };
            let mut until = if self.watchers.is_empty() { Instant::now() + Duration::from_secs(3600) } else { next_poll };
            if let Some(m) = self.music.due() {
                until = until.min(m);
            }
            until = until.min(next_extra);
            if self.music.due().is_some_and(|m| m <= Instant::now()) {
                self.music_tick();
                continue;
            }
            match rx.recv_timeout(until.saturating_duration_since(Instant::now())) {
                Ok(Job::Req(req, tx)) => {
                    let a = if req.get("cmd").and_then(|v| v.as_str()) == Some("music") {
                        self.music.update(&req);
                        json!({"ok": true, "reply": req.get("id").cloned().unwrap_or(Value::Null)})
                    } else {
                        let a = self.request(&req);
                        if req.pointer("/set/fkey_song").is_some() {
                            self.music.poke();
                        }
                        a
                    };
                    let _ = tx.send(a);
                    next_poll = Instant::now();          // show the effect of the command at once
                }
                Ok(Job::Cover(url, c)) => self.music.cover_done(&url, c),
                Ok(Job::Watch(out)) => {
                    self.watchers.push(out.clone());
                    self.broadcast(Some(&out));
                    next_poll = Instant::now() + period;
                }
                Err(RecvTimeoutError::Timeout) => {
                    if !self.watchers.is_empty() && Instant::now() >= next_poll {
                        self.broadcast(None);
                        next_poll = Instant::now() + period;
                    }
                }
                Err(RecvTimeoutError::Disconnected) => return,
            }
            if self.watchers.is_empty() {
                self.last = None;                         // the next watcher gets a fresh line
            }
        }
    }
}

fn client(stream: UnixStream, jobs: Sender<Job>) {
    let out: Out = match stream.try_clone() {
        Ok(s) => Arc::new(Mutex::new(s)),
        Err(_) => return,
    };
    for line in BufReader::new(stream).lines() {
        let Ok(line) = line else { break };
        if line.trim().is_empty() {
            continue;
        }
        let req: Value = match serde_json::from_str(&line) {
            Ok(v) => v,
            Err(e) => {
                if !send_line(&out, &json!({"ok": false, "error": format!("bad JSON: {e}"), "reply": null})) {
                    break;
                }
                continue;
            }
        };
        if req.get("cmd").and_then(|v| v.as_str()) == Some("watch") {
            if jobs.send(Job::Watch(out.clone())).is_err() {
                break;
            }
            continue;
        }
        let (tx, rx) = channel();
        if jobs.send(Job::Req(req, tx)).is_err() {
            break;
        }
        match rx.recv() {
            Ok(a) => {
                if !send_line(&out, &a) {
                    break;
                }
            }
            Err(_) => break,
        }
    }
}

pub fn serve(interval: Duration) -> std::io::Result<()> {
    let path = socket_path();
    if UnixStream::connect(&path).is_ok() {
        return Err(std::io::Error::other(format!("already running ({})", path.display())));
    }
    let _ = std::fs::remove_file(&path);                // stale socket of a dead daemon
    let listener = UnixListener::bind(&path)?;
    eprintln!("aulad: listening on {}", path.display());
    let (tx, rx) = channel();
    // cover downloads: one at a time, newest wins, never on the worker (the keyboard must not wait for the network)
    let (ftx, frx) = channel::<String>();
    let back = tx.clone();
    thread::spawn(move || {
        while let Ok(mut url) = frx.recv() {
            while let Ok(newer) = frx.try_recv() {
                url = newer;
            }
            let c = music::fetch(&url).map_err(|e| eprintln!("aulad: cover: {e}")).ok();
            if back.send(Job::Cover(url, c)).is_err() {
                break;
            }
        }
    });
    crate::trfix::spawn();                              // idles unless the tr_fix preference is on
    let w = Worker { dev: None, tun: None, extras: Extras::default(), link_kind: None, watchers: vec![], last: None, interval, music: Music::new(), fetch: ftx, bat: None, bat_t: None, light: None, light_t: None, keys: Activity::default() };
    thread::spawn(move || w.run(rx));
    for s in listener.incoming() {
        match s {
            Ok(s) => {
                let tx = tx.clone();
                thread::spawn(move || client(s, tx));
            }
            Err(e) => eprintln!("aulad: accept: {e}"),
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::light_due;
    use std::time::Duration;
    #[test]
    fn radio_reads_are_rare_when_idle() {
        let s = Duration::from_secs;
        assert!(light_due(s(1000), None, false));                          // first look
        assert!(light_due(s(5), Some(s(2)), true));                        // just typed
        assert!(!light_due(Duration::from_millis(50), Some(s(2)), true));  // typing now
        assert!(!light_due(s(300), Some(s(2)), true));                     // idle: once a minute
        assert!(light_due(s(300), Some(s(61)), true));
        assert!(!light_due(s(5), Some(s(2)), false));                      // no answer last time
    }
}
