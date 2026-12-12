//! One worker thread does every request, one after another, so the window never waits for the keyboard and two
//! requests never run at once. Requests go through aulad when it runs, otherwise straight to the keyboard
//! (aulad::client::request): either way only the commands in aulad::hid::ALLOWED can reach it, and nothing is sent
//! while firmware is being flashed or the keyboard sits in the ROM bootloader.

use aulad::{client, hid, ops};
use serde_json::{json, Value};
use std::collections::HashSet;
use std::sync::mpsc::{channel, Receiver, Sender};
use std::thread;
use std::time::{Duration, Instant};

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub enum Tag {
    // reads, repeated on a timer: at most one of each kind waits at a time
    Info,
    Status,
    Settings,
    Modes,
    Cpu,
    Prefs,
    // changes the user asked for
    Select,
    Colour,
    SettingsSet,
    CustomSet(u8),
    CustomDelete(u8),
    CustomRestore,
    Clock,
    PrefsSet,
    CpuReset,
}

impl Tag {
    fn is_read(self) -> bool {
        matches!(self, Tag::Info | Tag::Status | Tag::Settings | Tag::Modes | Tag::Cpu | Tag::Prefs)
    }
    /// needs no keyboard (host files, sysfs)
    fn local(self) -> bool {
        matches!(self, Tag::Info | Tag::Prefs | Tag::PrefsSet)
    }
}

pub struct Backend {
    jobs: Sender<(Tag, Value)>,
    done: Receiver<(Tag, Value)>,
    waiting: HashSet<Tag>,
}

impl Backend {
    pub fn start(ctx: eframe::egui::Context) -> Backend {
        let (jtx, jrx) = channel::<(Tag, Value)>();
        let (dtx, drx) = channel();
        thread::spawn(move || {
            // whether the running aulad knows this version's commands, asked every 10 s
            let mut daemon_checked: Option<Instant> = None;
            let mut daemon_outdated = false;
            for (tag, req) in jrx {
                let v = if tag == Tag::Info {
                    let mut v = ops::info();
                    let running = client::daemon_running();
                    v["daemon"] = json!(running);
                    if !running {
                        daemon_checked = None;
                        daemon_outdated = false;
                    } else if daemon_checked.is_none_or(|t| t.elapsed() > Duration::from_secs(10)) {
                        daemon_checked = Some(Instant::now());
                        daemon_outdated = client::ask_daemon(&json!({"cmd": "info"}), Duration::from_secs(2))
                            .is_ok_and(|d| client::unknown_command(&d));
                    }
                    v["daemon_outdated"] = json!(daemon_outdated);
                    v
                } else if !tag.local() && hid::flashing() {
                    json!({"connected": false, "flashing": true, "ok": false, "error": "firmware is being flashed"})
                } else if tag.local() {
                    client::direct(&req) // host files: read here, whichever aulad is running
                } else {
                    client::request(&req)
                };
                if dtx.send((tag, v)).is_err() {
                    break;
                }
                ctx.request_repaint();
            }
        });
        Backend { jobs: jtx, done: drx, waiting: HashSet::new() }
    }

    /// queue a request; a read of a kind that is already waiting is dropped
    pub fn send(&mut self, tag: Tag, req: Value) {
        if tag.is_read() && self.waiting.contains(&tag) {
            return;
        }
        self.waiting.insert(tag);
        let _ = self.jobs.send((tag, req));
    }

    pub fn busy(&self) -> bool {
        self.waiting.iter().any(|t| !t.is_read())
    }

    pub fn results(&mut self) -> Vec<(Tag, Value)> {
        let v: Vec<_> = self.done.try_iter().collect();
        for (t, _) in &v {
            self.waiting.remove(t);
        }
        v
    }
}
