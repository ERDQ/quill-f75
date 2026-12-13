//! quill: settings window for the AULA F75 Max with Quill firmware.
//!
//!   quill                 open the window
//!   quill --page NAME     open it on a section: overview, lighting, effects, keys, performance, connection, settings
//!
//! It talks to aulad over $XDG_RUNTIME_DIR/aulad.sock when the service runs (then the clock, music and Claude page
//! keep working), otherwise to the keyboard directly through the same code. It never writes firmware and never sends
//! anything while the flash lock ($XDG_RUNTIME_DIR/aula-flash.lock) or a keyboard in ROM mode (0c45:7140) is there.

mod app;
mod backend;
mod preview;
mod text;
mod theme;

fn main() -> eframe::Result {
    if std::env::args().nth(1).as_deref() == Some("--version") {
        println!("quill {}", env!("CARGO_PKG_VERSION"));
        return Ok(());
    }
    let args: Vec<String> = std::env::args().collect();
    let page = args.iter().position(|a| a == "--page").and_then(|i| args.get(i + 1)).cloned();
    let options = eframe::NativeOptions {
        viewport: eframe::egui::ViewportBuilder::default()
            .with_title("Quill F75")
            .with_app_id("quill-f75")
            .with_inner_size([1000.0, 700.0])
            .with_min_inner_size([760.0, 520.0]),
        ..Default::default()
    };
    // opened from the app menu there is no terminal: a window that cannot start leaves its reason in a log
    std::panic::set_hook(Box::new(|info| {
        let msg = format!("quill crashed: {info}");
        eprintln!("{msg}");
        log(&msg);
    }));
    let r = eframe::run_native("Quill F75", options, Box::new(|cc| Ok(Box::new(app::App::new(cc, page.as_deref())))));
    if let Err(e) = &r {
        let msg = format!("quill could not open its window: {e}");
        eprintln!("{msg}");
        log(&msg);
    }
    r
}

/// appends a line to $XDG_STATE_HOME/quill.log (~/.local/state/quill.log)
fn log(msg: &str) {
    use std::io::Write;
    let dir = std::env::var_os("XDG_STATE_HOME").map(std::path::PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| std::path::PathBuf::from(h).join(".local/state")));
    if let Some(dir) = dir {
        let _ = std::fs::create_dir_all(&dir);
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(dir.join("quill.log")) {
            let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
            let _ = writeln!(f, "[{t}] {msg}");
        }
    }
}
