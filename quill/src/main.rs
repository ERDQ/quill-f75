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
    eframe::run_native("Quill F75", options, Box::new(|cc| Ok(Box::new(app::App::new(cc, page.as_deref())))))
}
