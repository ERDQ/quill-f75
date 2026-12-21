//! Turkish letters for Turkish typed on a US layout: "cok guzel " becomes "çok güzel " as you type, English stays
//! as typed. Runs inside `aulad daemon` when the preference `tr_fix` is on (off by default).
//!
//! How: the AULA's key events are read (never grabbed, so keys reach the desktop exactly as before, with no added
//! latency). When a space ends a Turkish word that needs Turkish letters, a virtual keyboard types Backspaces and
//! the rest of the text again with the Turkish letters. That needs the desktop layout Turkish (Alt-Q), tr(alt):
//! the US layout plus AltGr + c g i o s u for ç ğ ı ö ş ü.
//!
//! Not corrected: the word before Enter or Tab (Enter has already sent it), anything after arrows, shortcuts, a
//! held key or a pause, words with capitals inside or digits, commands and code. Paused while a game runs, in game
//! and password manager windows, and while the layout is not tr(alt). Both Shift keys together pause / resume it.

pub mod deasc;
pub mod dev;
pub mod engine;
pub mod gate;
pub mod keys;
pub mod lang;

use serde_json::{json, Value};
use std::os::fd::AsRawFd;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Mutex;
use std::time::{Duration, Instant};

use engine::Engine;

#[derive(Default, Clone)]
struct State {
    running: bool,
    enabled: bool,
    paused: bool,
    keyboards: Vec<String>,
    denied: Vec<String>,
    uinput: Option<String>,
    layout: String,
    game: Option<String>,
    window: Option<String>,
    corrections: u64,
    last: Option<Instant>,
    note: Option<String>,
}

static STATE: Mutex<Option<State>> = Mutex::new(None);
static RELOAD: AtomicBool = AtomicBool::new(false);

fn with_state(f: impl FnOnce(&mut State)) {
    if let Ok(mut s) = STATE.lock() {
        f(s.get_or_insert_with(State::default));
    }
}

struct Prefs {
    on: bool,
    all_keyboards: bool,
    games_pause: bool,
    skip_apps: Vec<String>,
    gap: Duration,
}

fn prefs() -> Prefs {
    let m = crate::prefs::load();
    Prefs {
        on: m.get("tr_fix").and_then(|v| v.as_bool()).unwrap_or(false),
        all_keyboards: m.get("tr_fix_keyboards").and_then(|v| v.as_str()) == Some("all"),
        games_pause: m.get("tr_fix_games").and_then(|v| v.as_bool()).unwrap_or(true),
        skip_apps: m.get("tr_fix_skip_apps").and_then(|v| v.as_array())
            .map(|a| a.iter().filter_map(|s| s.as_str().map(String::from)).collect()).unwrap_or_default(),
        gap: Duration::from_micros(m.get("tr_fix_key_delay_us").and_then(|v| v.as_u64()).unwrap_or(500).min(20_000)),
    }
}

/// the preferences changed: look again now
pub fn reload() {
    RELOAD.store(true, Ordering::Relaxed);
}

fn layout_text(l: &gate::Layout) -> String {
    match l {
        gate::Layout::Ok => "ok".into(),
        gate::Layout::Wrong(s) => format!("wrong: {s}"),
        gate::Layout::Unknown => "unknown".into(),
    }
}

/// {"cmd": "trfix"}: what the corrector is doing (only the daemon knows; elsewhere just the preference)
pub fn status() -> Value {
    let p = prefs();
    let s = STATE.lock().ok().and_then(|s| s.clone()).unwrap_or_default();
    json!({
        "ok": true,
        "on": p.on,
        "running": s.running,
        "active": s.running && s.enabled && !s.paused,
        "paused_hotkey": s.paused,
        "keyboards": s.keyboards,
        "no_permission": s.denied,
        "virtual_keyboard": s.uinput,
        "layout": s.layout,
        "paused_game": s.game,
        "paused_window": s.window,
        "corrections": s.corrections,
        "last_correction_s_ago": s.last.map(|t| t.elapsed().as_secs()),
        "note": s.note,
    })
}

fn notify(on: bool) {
    let _ = std::process::Command::new("notify-send")
        .args(["-a", "Quill", "-t", "1500", if on { "Türkçe düzeltme açık" } else { "Türkçe düzeltme kapalı" }])
        .stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null()).spawn();
}

/// only one corrector per user session (the daemon, or `aulad tr run`)
fn single_instance() -> Option<std::fs::File> {
    let f = std::fs::OpenOptions::new().create(true).truncate(false).write(true)
        .open(crate::hid::runtime_dir().join("aulad-trfix.lock")).ok()?;
    (unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0).then_some(f)
}

/// start the corrector thread (the daemon does this; it idles while the preference is off)
pub fn spawn() {
    std::thread::Builder::new().name("trfix".into()).spawn(|| run(false)).ok();
}

/// the corrector loop; `verbose` prints each correction (only `aulad tr run` in a terminal, never the daemon's log)
pub fn run(verbose: bool) {
    let Some(_lock) = single_instance() else {
        with_state(|s| s.note = Some("another aulad is already correcting".into()));
        eprintln!("aulad: Turkish fix: another instance is already running");
        return;
    };
    with_state(|s| s.running = true);
    let mut p = prefs();
    let mut next_prefs = Instant::now();
    let mut engine = Engine::default();
    let mut kbs: Vec<dev::Keyboard> = vec![];
    let mut vk: Option<dev::VirtualKeyboard> = None;
    let mut next_scan = Instant::now();
    let mut next_gate = Instant::now();
    let mut layout = gate::Layout::Unknown;
    let mut game: Option<String> = None;
    let mut events: Vec<dev::Key> = vec![];
    let mut shifts_were = false;
    let mut postponed_since: Option<u64> = None;
    let mut paused = false;
    loop {
        if RELOAD.swap(false, Ordering::Relaxed) || Instant::now() >= next_prefs {
            p = prefs();
            next_prefs = Instant::now() + Duration::from_secs(2);
        }
        with_state(|s| s.enabled = p.on);
        if !p.on {
            if !kbs.is_empty() || vk.is_some() {
                kbs.clear();
                vk = None;
                engine.reset();
                with_state(|s| {
                    s.keyboards.clear();
                    s.uinput = None;
                });
            }
            std::thread::sleep(Duration::from_millis(300));
            continue;
        }
        if vk.is_none() {
            match dev::VirtualKeyboard::create() {
                Ok(v) => {
                    vk = Some(v);
                    with_state(|s| s.uinput = Some("ok".into()));
                }
                Err(e) => {
                    with_state(|s| s.uinput = Some(format!("cannot open /dev/uinput: {e}")));
                    std::thread::sleep(Duration::from_secs(3));
                    continue;
                }
            }
        }
        if Instant::now() >= next_scan {
            let f = dev::find(p.all_keyboards);
            let names: Vec<String> = f.keyboards.iter().map(|k| format!("{} ({})", k.name, k.path.display())).collect();
            let denied: Vec<String> = f.denied.iter().map(|d| d.display().to_string()).collect();
            let changed = f.keyboards.len() != kbs.len() || kbs.iter().zip(&f.keyboards).any(|(a, b)| a.path != b.path);
            if changed {
                kbs = f.keyboards;
                engine.reset();
            }
            with_state(|s| {
                s.keyboards = names;
                s.denied = denied;
            });
            next_scan = Instant::now() + Duration::from_secs(if kbs.is_empty() { 2 } else { 5 });
        }
        if Instant::now() >= next_gate {
            layout = gate::layout();
            // AltGr + c is ç only on tr(alt); on plain US the right Alt is Alt (a shortcut)
            engine.altgr_letters = matches!(layout, gate::Layout::Ok | gate::Layout::Unknown);
            game = if p.games_pause { gate::game_running() } else { None };
            let (lt, g) = (layout_text(&layout), game.clone());
            with_state(|s| {
                s.layout = lt;
                s.game = g;
            });
            next_gate = Instant::now() + Duration::from_secs(4);
        }
        if kbs.is_empty() {
            std::thread::sleep(Duration::from_millis(500));
            continue;
        }
        // wait for keys, or until the pending correction is due
        let now = dev::now_us();
        let timeout_ms = match engine.pending() {
            Some(due) => (due.saturating_sub(now) / 1000).min(1000) as i32,
            None => 1000,
        };
        let mut pfds: Vec<libc::pollfd> = kbs.iter().map(|k| libc::pollfd { fd: k.fd.as_raw_fd(), events: libc::POLLIN, revents: 0 }).collect();
        unsafe { libc::poll(pfds.as_mut_ptr(), pfds.len() as _, timeout_ms) };
        events.clear();
        let mut gone = false;
        for k in &kbs {
            if k.read(&mut events).is_err() {
                gone = true;
            }
        }
        if gone {
            next_scan = Instant::now();
            engine.reset();
        }
        events.sort_by_key(|e| e.2);
        for &(code, value, t) in &events {
            engine.key(code, value, t);
            let both = engine.both_shifts();
            if both && !shifts_were {
                // the pause hotkey: both Shift keys together
                paused = !paused;
                notify(!paused);
                with_state(|s| s.paused = paused);
                engine.reset();
            }
            shifts_were = both;
        }
        if paused {
            engine.drop_pending();
            continue;
        }
        let Some(due) = engine.pending() else { continue };
        let now = dev::now_us();
        if now < due {
            continue;
        }
        // Shift still held after "?" or "!": wait for it (the virtual keyboard's keys must not come out shifted)
        if engine.modifier_held() || engine.key_held_except_space() {
            let since = *postponed_since.get_or_insert(now);
            if now - since < 200_000 {
                engine.postpone(now + 10_000);
            } else {
                postponed_since = None;
                engine.drop_pending();
            }
            continue;
        }
        postponed_since = None;
        let window = gate::focused();
        let skip_win = window.as_ref().is_some_and(|(c, _)| gate::skipped(c, &p.skip_apps));
        with_state(|s| s.window = if skip_win { window.as_ref().map(|w| w.0.clone()) } else { None });
        let blocked = game.is_some() || skip_win || matches!(layout, gate::Layout::Wrong(_));
        let Some(edit) = engine.due() else { continue };
        if blocked {
            continue;
        }
        let Some(v) = vk.as_ref() else { continue };
        let t0 = dev::now_us();
        let r = v.type_edit(edit.backspaces, &edit.text, p.gap);
        let t1 = dev::now_us();
        // a key pressed while we typed: its character landed somewhere inside our edit
        events.clear();
        for k in &kbs {
            let _ = k.read(&mut events);
        }
        events.sort_by_key(|e| e.2);
        let crossed = events.iter().any(|&(c, v, t)| v != 0 && !keys::is_modifier(c) && t <= t1 + 1000);
        if r.is_err() || crossed {
            engine.lost();
        } else {
            engine.applied(&edit);
            with_state(|s| {
                s.corrections += 1;
                s.last = Some(Instant::now());
            });
            if verbose {
                for (a, b) in &edit.words {
                    println!("{a} -> {b}   ({} ms)", (t1 - t0) / 1000);
                }
            }
        }
        for &(code, value, t) in &events {
            engine.key(code, value, t);
        }
        shifts_were = engine.both_shifts();
    }
}

/// `aulad tr test TEXT`: what typing TEXT and a space would give
pub fn test(text: &str) -> Value {
    json!({"typed": text, "result": engine::simulate(&format!("{text} ")).trim_end()})
}
