//! The window: a sidebar of sections (Overview, Lighting, Custom effects, Keys, Performance, Connection, Settings) and grouped
//! setting sections, set as a quiet printed page (see theme.rs).

use crate::backend::{Backend, Tag};
use crate::preview::{self, Preview};
use crate::text;
use crate::theme::{self, Kind, Toggle};
use eframe::egui::{self, vec2, Align, Color32, Frame, Layout, Margin, RichText, Sense, Stroke, ThemePreference, Ui};
use serde_json::{json, Value};
use std::time::{Duration, Instant};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Page {
    Overview,
    Lighting,
    Effects,
    Keys,
    Performance,
    Connection,
    Settings,
}

const PAGES: [(Page, &str); 7] = [
    (Page::Overview, "Overview"),
    (Page::Lighting, "Lighting"),
    (Page::Effects, "Custom effects"),
    (Page::Keys, "Keys"),
    (Page::Performance, "Performance"),
    (Page::Connection, "Connection"),
    (Page::Settings, "Settings"),
];

enum Confirm {
    Connection(String),
    Scan(String),
    Delete(u8),
    ScanOnPlug(String),
}

/// one custom effect slot being edited (aulad's JSON, fx_custom.c)
#[derive(Clone, PartialEq)]
struct Draft {
    mode: preview::Mode,
    keys: usize,
    name: String,
}

fn hex_rgb(s: &str) -> Option<[u8; 3]> {
    let c = aulad::proto::parse_hex(s)?;
    Some([(c >> 16) as u8, (c >> 8) as u8, c as u8])
}
fn rgb_hex(c: [u8; 3]) -> String {
    format!("#{:02x}{:02x}{:02x}", c[0], c[1], c[2])
}
fn rgb(c: [u8; 3]) -> Color32 {
    Color32::from_rgb(c[0], c[1], c[2])
}
fn pos(list: &[(&str, &str)], v: &Value) -> usize {
    v.as_str().and_then(|s| list.iter().position(|x| x.0 == s)).unwrap_or(0)
}

impl Draft {
    fn new() -> Draft {
        Draft {
            mode: preview::Mode {
                pattern: 6, colour: 0, speed: 64, scale: 64, floor: 0,
                reverse: false, mirror_x: false, mirror_y: false, invert: false,
                palette: [[0xff, 0x2d, 0x55], [0xff, 0x9f, 0x0a], [0x30, 0xd1, 0x58], [0x0a, 0x84, 0xff]],
            },
            keys: 0,
            name: String::new(),
        }
    }
    fn from_json(d: &Value) -> Draft {
        let mut x = Draft::new();
        if !d.is_object() {
            return x;
        }
        let m = &mut x.mode;
        m.pattern = pos(&text::PATTERNS, &d["pattern"]);
        m.colour = pos(&text::COLOURS, &d["colour"]);
        let n = |k: &str, def: u8| d[k].as_u64().map(|v| v.min(255) as u8).unwrap_or(def);
        m.speed = n("speed", 64).max(1);
        m.scale = n("scale", 64).max(1);
        m.floor = n("floor", 0);
        let b = |k: &str| d[k].as_bool().unwrap_or(false);
        (m.reverse, m.mirror_x, m.mirror_y, m.invert) = (b("reverse"), b("mirror_x"), b("mirror_y"), b("invert"));
        if let Some(p) = d["palette"].as_array() {
            for (i, c) in p.iter().take(4).enumerate() {
                if let Some(c) = c.as_str().and_then(hex_rgb) {
                    m.palette[i] = c;
                }
            }
        }
        x.keys = pos(&text::REACTIONS, &d["keys"]);
        x.name = d["name"].as_str().unwrap_or("").to_string();
        x
    }
    fn to_json(&self) -> Value {
        let m = &self.mode;
        json!({
            "pattern": text::PATTERNS[m.pattern].0, "colour": text::COLOURS[m.colour].0,
            "speed": m.speed, "scale": m.scale, "floor": m.floor,
            "reverse": m.reverse, "mirror_x": m.mirror_x, "mirror_y": m.mirror_y, "invert": m.invert,
            "keys": text::REACTIONS[self.keys].0,
            "palette": m.palette.iter().map(|c| rgb_hex(*c)).collect::<Vec<_>>(),
            "name": self.name,
        })
    }
}

pub struct App {
    be: Backend,
    page: Page,

    info: Value,
    status: Value,
    settings: Value,
    modes: Value,
    cpu: Value,
    prefs: Value,
    theme_set: Option<String>,

    t_info: Instant,
    t_status: Instant,
    t_settings: Instant,
    t_modes: Instant,
    t_cpu: Instant,
    quiet_until: Instant, // after a settings change: polls do not move the sliders back

    // local copies of values being dragged or typed
    debounce: u8,
    brightness: u8,
    speed: u8,
    colour: [u8; 3],
    colour_loaded: bool,
    hex: String,

    slot: u8,
    draft: Draft,
    draft_of: Option<(u8, Value)>, // which slot / saved data the draft was loaded from
    preview: Preview,

    cpu_live: bool,
    daemon_outdated: bool,
    confirm: Option<Confirm>,
    note: Option<(String, bool, Instant)>, // message, error, when
}

impl App {
    pub fn new(cc: &eframe::CreationContext, page: Option<&str>) -> App {
        theme::install(&cc.egui_ctx);
        let mut be = Backend::start(cc.egui_ctx.clone());
        be.send(Tag::Info, Value::Null);
        be.send(Tag::Prefs, json!({"cmd": "prefs"}));
        let past = Instant::now() - Duration::from_secs(60);
        App {
            be,
            page: match page {
                Some("lighting") => Page::Lighting,
                Some("custom" | "effects") => Page::Effects,
                Some("keys" | "keyboard" | "typing") => Page::Keys,
                Some("performance" | "scan") => Page::Performance,
                Some("connection") => Page::Connection,
                Some("app" | "settings") => Page::Settings,
                _ => Page::Overview,
            },
            info: Value::Null, status: Value::Null, settings: Value::Null, modes: Value::Null, cpu: Value::Null,
            prefs: Value::Null, theme_set: None,
            t_info: Instant::now(), t_status: past, t_settings: past, t_modes: past, t_cpu: past, quiet_until: past,
            debounce: 1, brightness: 0, speed: 0, colour: [0xff, 0xff, 0xff], colour_loaded: false, hex: "#ffffff".into(),
            slot: 0, draft: Draft::new(), draft_of: None, preview: Preview::new(),
            cpu_live: true, daemon_outdated: false, confirm: None, note: None,
        }
    }

    fn flashing(&self) -> bool {
        self.info["flashing"].as_bool().unwrap_or(false)
    }
    fn cable(&self) -> bool {
        self.status["connected"].as_bool().unwrap_or(false)
    }
    fn radio(&self) -> bool {
        !self.cable() && self.status["dongle"].as_bool().unwrap_or(false)
    }
    fn settings_ok(&self) -> bool {
        self.settings["ok"].as_bool().unwrap_or(false)
    }

    fn say(&mut self, msg: impl Into<String>, err: bool) {
        self.note = Some((msg.into(), err, Instant::now()));
    }

    fn change(&mut self, set: Value) {
        self.quiet_until = Instant::now() + Duration::from_millis(1500);
        self.be.send(Tag::SettingsSet, json!({"cmd": "settings", "set": set}));
    }

    fn set_colour(&mut self, c: [u8; 3]) {
        self.colour = c;
        self.hex = rgb_hex(c);
        self.be.send(Tag::Colour, json!({"cmd": "color", "hex": rgb_hex(c)}));
    }

    // ------------------------------------------------------------------ timers and replies

    fn poll(&mut self) {
        let now = Instant::now();
        if now.duration_since(self.t_info) > Duration::from_secs(1) {
            self.be.send(Tag::Info, Value::Null);
            self.t_info = now;
        }
        if self.flashing() || self.info.is_null() {
            return; // nothing goes to the keyboard while it is being flashed
        }
        if now.duration_since(self.t_status) > Duration::from_millis(500) {
            self.be.send(Tag::Status, json!({"cmd": "status"}));
            self.t_status = now;
        }
        let up = self.cable() || self.radio();
        let fast = matches!(self.page, Page::Keys | Page::Performance | Page::Connection | Page::Lighting | Page::Overview);
        // over the radio every read is a round trip through the receiver: slower there
        let every = if fast && !self.radio() { Duration::from_millis(1200) } else { Duration::from_secs(5) };
        if up && now.duration_since(self.t_settings) > every && now > self.quiet_until {
            self.be.send(Tag::Settings, json!({"cmd": "settings"}));
            self.t_settings = now;
        }
        if self.cable() && (self.modes.is_null() || now.duration_since(self.t_modes) > Duration::from_secs(30)) {
            self.be.send(Tag::Modes, json!({"cmd": "modes", "lang": "en"}));
            self.t_modes = now;
        }
        if self.cable() && self.page == Page::Performance && self.cpu_live && now.duration_since(self.t_cpu) > Duration::from_secs(1) {
            self.be.send(Tag::Cpu, json!({"cmd": "cpu"}));
            self.t_cpu = now;
        }
    }

    fn take(&mut self) {
        for (tag, v) in self.be.results() {
            if v["daemon_outdated"].as_bool() == Some(true) {
                self.daemon_outdated = true;
            }
            let ok = v["ok"].as_bool().unwrap_or(true) && v["connected"] != json!(false);
            let error = v["error"].as_str().map(str::to_string);
            match tag {
                Tag::Info => {
                    if v["flashing"].as_bool() == Some(true) {
                        // whatever was read before the flash is no longer true
                        self.status = Value::Null;
                        self.settings = Value::Null;
                        self.modes = Value::Null;
                        self.cpu = Value::Null;
                    }
                    self.daemon_outdated = v["daemon_outdated"].as_bool().unwrap_or(false);
                    self.info = v;
                }
                Tag::Status => {
                    if !v["connected"].as_bool().unwrap_or(false) {
                        self.modes = Value::Null; // read again on the next plug-in (a flash empties the slots)
                    }
                    if !self.colour_loaded {
                        if let Some(c) = v["colour_hex"].as_str().and_then(hex_rgb) {
                            self.colour = c;
                            self.hex = rgb_hex(c);
                            self.colour_loaded = true;
                        }
                    }
                    self.status = v;
                }
                Tag::Settings | Tag::SettingsSet => {
                    if v["ok"].as_bool() == Some(true) {
                        if tag == Tag::SettingsSet || Instant::now() > self.quiet_until {
                            self.debounce = v["debounce"].as_u64().unwrap_or(1) as u8;
                            self.brightness = v["brightness"].as_u64().unwrap_or(0) as u8;
                            self.speed = v["speed"].as_u64().unwrap_or(0) as u8;
                            self.settings = v;
                        }
                        if tag == Tag::SettingsSet {
                            self.say("Saved to the keyboard", false);
                        }
                    } else if tag == Tag::Settings {
                        self.settings = v;
                    } else {
                        self.say(format!("Setting not changed: {}", error.unwrap_or_default()), true);
                    }
                }
                Tag::Modes => {
                    if v["modes"].is_array() {
                        self.modes = v;
                        if let Some(r) = self.modes["restored"].as_array().filter(|r| !r.is_empty()) {
                            self.say(format!("{} custom effects restored from the backup", r.len()), false);
                        }
                    }
                }
                Tag::Cpu | Tag::CpuReset => self.cpu = v,
                Tag::Prefs | Tag::PrefsSet => {
                    if ok {
                        self.prefs = v;
                    } else {
                        self.say(error.unwrap_or_default(), true);
                    }
                }
                Tag::Select | Tag::Colour | Tag::Clock => {
                    let what = match tag {
                        // the firmware applies a new effect a moment later, after saving it; aulad
                        // says confirmed:false when it sent the change but had not seen it yet
                        Tag::Select if v["confirmed"] == json!(false) => "Lighting effect sent to the keyboard",
                        Tag::Select => "Lighting effect changed",
                        Tag::Colour => "Colour sent to the keyboard",
                        _ => "Keyboard clock set to this computer's time",
                    };
                    if ok {
                        self.say(what, false);
                    } else {
                        self.say(format!("That didn't work: {}", error.unwrap_or_else(|| "the keyboard did not answer".into())), true);
                    }
                    self.t_status = Instant::now() - Duration::from_secs(1);
                }
                Tag::CustomSet(_) | Tag::CustomDelete(_) | Tag::CustomRestore => {
                    if ok {
                        self.say(if matches!(tag, Tag::CustomDelete(_)) { "Slot cleared" } else { "Custom effects saved" }, false);
                    } else {
                        self.say(format!("Not saved: {}", error.unwrap_or_default()), true);
                    }
                    self.draft_of = None;
                    self.be.send(Tag::Modes, json!({"cmd": "modes", "lang": "en"}));
                    self.t_modes = Instant::now();
                }
            }
        }
    }

    // ------------------------------------------------------------------ frame

    fn connection_state(&self) -> (String, Color32, bool) {
        let p = theme::LIGHT;
        if self.flashing() {
            ("Firmware is being flashed".into(), p.danger, false)
        } else if self.cable() {
            ("Connected by cable".into(), theme::DARK.ok, true)
        } else if self.radio() {
            ("Connected through the 2.4G receiver".into(), theme::DARK.ok, true)
        } else if self.status["stock_firmware"].as_bool() == Some(true) {
            ("Stock firmware (not Quill)".into(), Color32::from_rgb(0xc9, 0x8a, 0x1b), false)
        } else if self.info.is_null() {
            ("Looking for the keyboard…".into(), Color32::GRAY, false)
        } else {
            ("Keyboard not found".into(), Color32::GRAY, false)
        }
    }

    fn top_bar(&mut self, ui: &mut Ui) {
        let p = theme::pal(ui);
        ui.horizontal_centered(|ui| {
            ui.add_space(2.0);
            ui.label(theme::strong("Quill").size(24.0));
            ui.add_space(2.0);
            ui.label(theme::small(ui, "for the AULA F75 Max"));
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if theme::button(ui, !self.flashing(), "Reload").on_hover_text("Read every setting from the keyboard again").clicked() {
                    let past = Instant::now() - Duration::from_secs(60);
                    (self.t_status, self.t_settings, self.t_cpu) = (past, past, past);
                    self.modes = Value::Null;
                    self.colour_loaded = false;
                }
                ui.add_space(10.0);
                if self.be.busy() {
                    ui.label(theme::muted(ui, "Saving…"));
                    ui.add(egui::Spinner::new().size(12.0).color(p.accent));
                } else {
                    let (txt, col, _) = self.connection_state();
                    let txt = match self.status["battery"].as_u64() {
                        Some(b) if self.cable() || self.radio() => format!("{txt}  ·  {b}%"),
                        _ => txt,
                    };
                    ui.label(theme::muted(ui, txt));
                    theme::dot(ui, col, 3.0);
                }
            });
        });
    }

    fn sidebar(&mut self, ui: &mut Ui) {
        let p = theme::pal(ui);
        ui.add_space(26.0);
        ui.horizontal(|ui| {
            ui.add_space(14.0);
            ui.label(theme::small(ui, "Contents"));
        });
        ui.add_space(10.0);
        for (n, (page, name)) in PAGES.into_iter().enumerate() {
            let (rect, resp) = ui.allocate_exact_size(vec2(ui.available_width(), 34.0), Sense::click());
            let on = self.page == page;
            let fg = if on { p.accent } else if resp.hovered() { p.text } else { theme::lerp(p.text, p.muted, 0.35) };
            if on {
                ui.painter().vline(rect.left() + 1.0, rect.y_range().shrink(8.0), Stroke::new(2.0, p.accent));
            }
            ui.painter().text(egui::pos2(rect.left() + 14.0, rect.center().y), egui::Align2::LEFT_CENTER, format!("{:02}", n + 1),
                theme::mono(11.0), if on { p.accent } else { p.muted });
            ui.painter().text(egui::pos2(rect.left() + 42.0, rect.center().y - 1.0), egui::Align2::LEFT_CENTER, name,
                egui::FontId::proportional(16.5), fg);
            if resp.on_hover_cursor(egui::CursorIcon::PointingHand).clicked() {
                self.page = page;
            }
        }

        ui.with_layout(Layout::bottom_up(Align::Min), |ui| {
            ui.add_space(14.0);
            let via = if self.info["daemon"].as_bool() == Some(true) {
                if self.daemon_outdated { "Through aulad (older version)" } else { "Through the aulad service" }
            } else {
                "Directly (aulad is not running)"
            };
            ui.horizontal(|ui| {
                ui.add_space(14.0);
                ui.add(egui::Label::new(theme::note(ui, via)).wrap());
            });
            let (txt, col, _) = self.connection_state();
            ui.horizontal(|ui| {
                ui.add_space(12.0);
                theme::dot(ui, col, 3.0);
                ui.add(egui::Label::new(RichText::new(txt).size(13.5)).wrap());
            });
            ui.add_space(2.0);
            ui.horizontal(|ui| {
                ui.add_space(14.0);
                ui.label(theme::small(ui, "Connection"));
            });
        });
    }

    fn page_head(&self, ui: &mut Ui, title: &str, sub: &str) {
        ui.heading(title);
        if !sub.is_empty() {
            ui.add_space(2.0);
            ui.label(RichText::new(sub).size(15.0).color(theme::pal(ui).muted));
        }
        ui.add_space(26.0);
    }

    /// banners every page shows above its cards; false = the page has nothing to show
    fn notices(&mut self, ui: &mut Ui, needs: Needs) -> bool {
        if self.flashing() {
            let why = if self.info["rom_mode"].as_bool() == Some(true) {
                "The keyboard is in its ROM bootloader (0c45:7140)."
            } else {
                "The flash lock is present ($XDG_RUNTIME_DIR/aula-flash.lock)."
            };
            theme::banner(ui, Kind::Danger, "Firmware is being flashed", &format!("{why} Quill sends nothing to the keyboard until flashing is over."));
            return false;
        }
        if self.daemon_outdated {
            theme::banner(ui, Kind::Warn, "The running aulad service is older than this window",
                "Commands it does not know yet (clock, CPU report) go straight to the keyboard instead. Install the new aulad and restart it: \
                 cd aulad && cargo build --release && install -Dm755 target/release/aulad ~/.local/bin/aulad && systemctl --user restart aulad");
        }
        let ok = match needs {
            Needs::Nothing => true,
            Needs::Any => self.cable() || self.radio(),
            Needs::Cable => self.cable(),
        };
        if !ok {
            let (head, body) = if (self.cable() || self.radio()) && needs == Needs::Cable {
                ("This section needs the cable", "Over the 2.4G receiver the keyboard answers only a few settings. Connect it with the USB cable to use this section.")
            } else if self.status["stock_firmware"].as_bool() == Some(true) {
                ("This keyboard runs stock firmware", "Quill's settings work with the Quill firmware only.")
            } else if self.info["cable"] == json!(false) && self.info["dongle"] == json!(false) {
                ("No keyboard found", "Connect the keyboard with the USB cable or plug in its 2.4G receiver. If it is connected, check that the udev rule is installed (udev/60-quill-f75.rules).")
            } else {
                ("Waiting for the keyboard", "The keyboard is there but has not answered yet.")
            };
            theme::banner(ui, Kind::Info, head, body);
        }
        ok
    }

    // ------------------------------------------------------------------ pages

    fn page_overview(&mut self, ui: &mut Ui) {
        let sub = match self.settings["firmware"].as_str() {
            Some(v) => format!("Your AULA F75 Max with Quill firmware {v}"),
            None => "Your AULA F75 Max with Quill firmware".to_string(),
        };
        self.page_head(ui, "Overview", &sub);
        if !self.notices(ui, Needs::Any) {
            return;
        }
        let s = self.status.clone();
        let st = self.settings.clone();
        let p = theme::pal(ui);

        // four tiles
        let conn = if self.radio() { "2.4g".to_string() } else { s["connection"].as_str().unwrap_or("usb").to_string() };
        let battery = s["battery"].as_u64();
        let tiles: [(&str, String, String); 4] = [
            ("Connection", text::connection_now(&conn), if self.radio() { "Fewer settings over the receiver".into() } else { "All settings available".into() }),
            ("Battery", battery.map(|b| format!("{b}%")).unwrap_or("—".into()),
                if s["charging"].as_bool() == Some(true) { "Charging".into() } else { "On battery".into() }),
            ("Scan rate", st["scan"].as_str().map(|k| format!("{} kHz", k.trim_end_matches('k'))).unwrap_or("—".into()),
                st["scan_us"].as_f64().filter(|u| *u > 0.0).map(|u| format!("{u:.0} µs per pass")).unwrap_or_default()),
            ("Lighting", s["mode_name"].as_str().unwrap_or("—").to_string(),
                if s["own_colour"].as_bool() == Some(true) { "Effect's own colours".into() } else { s["colour_hex"].as_str().unwrap_or("").to_uppercase() }),
        ];
        // a 2 x 2 table of readings, ruled like a printed page
        let gap = 28.0;
        let w = ((ui.available_width() - gap) / 2.0).floor();
        let rule = Stroke::new(1.0, p.text.linear_multiply(0.55));
        for (k, pair) in tiles.chunks(2).enumerate() {
            let top = ui.cursor().top();
            ui.painter().hline(ui.max_rect().x_range(), top, if k == 0 { rule } else { Stroke::new(1.0, p.line) });
            ui.add_space(14.0);
            let inner = ui.with_layout(Layout::left_to_right(Align::Min), |ui| {
                ui.spacing_mut().item_spacing.x = gap;
                for (label, value, sub) in pair.iter() {
                    ui.allocate_ui_with_layout(vec2(w, 0.0), Layout::top_down(Align::Min), |ui| {
                        ui.set_width(w);
                        ui.set_min_height(84.0);
                        ui.label(theme::small(ui, *label));
                        ui.add_space(4.0);
                        ui.horizontal(|ui| {
                            ui.spacing_mut().item_spacing.x = 8.0;
                            if *label == "Lighting" {
                                if let Some(c) = s["colour_hex"].as_str().and_then(hex_rgb).filter(|_| s["own_colour"] != json!(true)) {
                                    let (r, _) = ui.allocate_exact_size(vec2(12.0, 30.0), Sense::hover());
                                    ui.painter().circle(r.center(), 6.0, rgb(c), Stroke::new(1.0, p.line));
                                }
                            }
                            let numeric = matches!(*label, "Battery" | "Scan rate");
                            ui.label(if numeric { theme::figure(value.as_str(), 24.0) } else { theme::strong(value.as_str()).size(25.0) });
                        });
                        if *label == "Battery" {
                            if let Some(b) = battery {
                                ui.add_space(5.0);
                                let col = if b <= 15 { p.danger } else { p.text };
                                theme::meter(ui, b as f32 / 100.0, (w - 40.0).min(220.0), col);
                            }
                        }
                        ui.add_space(3.0);
                        ui.label(theme::note(ui, if sub.is_empty() { " " } else { sub.as_str() }));
                    });
                }
            });
            let r = inner.response.rect;
            ui.painter().vline(r.left() + w + gap / 2.0, r.y_range(), Stroke::new(1.0, p.line));
            ui.add_space(14.0);
        }
        ui.add_space(16.0);

        if self.cable() {
            theme::card(ui, |ui| {
                theme::card_head(ui, "Keyboard", "");
                theme::row(ui, true, "Caps Lock", "", |ui| {
                    ui.label(if s["caps_lock"].as_bool() == Some(true) { "On" } else { "Off" });
                });
                theme::row(ui, false, "Screen page", "The page the keyboard's display shows now", |ui| {
                    ui.label(s["screen_page"].to_string());
                });
                theme::row(ui, false, "Keyboard menu language", "Set on the keyboard itself", |ui| {
                    ui.label(if s["language"] == "tr" { "Turkish" } else { "English" });
                });
            });
        }
    }

    fn page_lighting(&mut self, ui: &mut Ui) {
        self.page_head(ui, "Lighting", "Effect, colour and backlight");
        if !self.notices(ui, Needs::Any) {
            return;
        }
        let p = theme::pal(ui);

        theme::card(ui, |ui| {
            theme::card_head(ui, "Effect", "Changes take effect on the keyboard at once.");
            if self.radio() {
                ui.label(theme::muted(ui, "The effect list needs the cable."));
            } else if let Some(list) = self.modes["modes"].as_array().cloned() {
                let cur = self.status["mode"].as_u64().or(self.modes["current"].as_u64());
                for (head, custom) in [("Built-in", false), ("Custom", true)] {
                    let items: Vec<&Value> = list.iter().filter(|m| m["kind"] != "empty" && (m["kind"] == "custom") == custom).collect();
                    if items.is_empty() {
                        continue;
                    }
                    ui.add_space(10.0);
                    ui.label(theme::small(ui, head));
                    ui.add_space(2.0);
                    let cols = ((ui.available_width() + 6.0) / 150.0).floor().max(1.0) as usize;
                    let w = (ui.available_width() - 6.0 * (cols as f32 - 1.0)) / cols as f32;
                    for chunk in items.chunks(cols) {
                        ui.horizontal(|ui| {
                            ui.spacing_mut().item_spacing.x = 6.0;
                            for m in chunk {
                                let id = m["id"].as_u64().unwrap_or(0);
                                let on = cur == Some(id);
                                let name = m["name"].as_str().filter(|n| !n.is_empty()).unwrap_or("Unnamed");
                                let (rect, resp) = ui.allocate_exact_size(vec2(w, 30.0), Sense::click());
                                let fg = if on { p.accent } else if resp.hovered() { p.text } else { theme::lerp(p.text, p.muted, 0.35) };
                                let galley = ui.painter().layout_no_wrap(name.to_string(), egui::FontId::proportional(16.0), fg);
                                let gw = galley.size().x.min(w - 8.0);
                                let pos = egui::pos2(rect.left(), rect.center().y - galley.size().y / 2.0 - 1.0);
                                ui.painter().galley(pos, galley, fg);
                                if on {
                                    ui.painter().hline(rect.left()..=rect.left() + gw, rect.bottom() - 3.0, Stroke::new(1.5, p.accent));
                                } else if resp.hovered() {
                                    ui.painter().hline(rect.left()..=rect.left() + gw, rect.bottom() - 3.0, Stroke::new(1.0, p.line));
                                }
                                if resp.on_hover_cursor(egui::CursorIcon::PointingHand).clicked() && !on {
                                    self.be.send(Tag::Select, json!({"cmd": "select", "mode": id}));
                                }
                            }
                        });
                    }
                }
            } else {
                ui.horizontal(|ui| {
                    ui.add(egui::Spinner::new().color(p.accent));
                    ui.label(theme::muted(ui, "Reading the effect list…"));
                });
            }
        });

        theme::card(ui, |ui| {
            theme::card_head(ui, "Colour", "Used by effects that take a single colour.");
            ui.add_space(4.0);
            let mut pick = None;
            ui.horizontal_wrapped(|ui| {
                ui.spacing_mut().item_spacing.x = 6.0;
                for c in text::SWATCHES {
                    let c = [(c >> 16) as u8, (c >> 8) as u8, c as u8];
                    let (rect, resp) = ui.allocate_exact_size(vec2(34.0, 34.0), Sense::click());
                    let on = self.colour == c && self.status["own_colour"] != json!(true);
                    if on {
                        ui.painter().rect(rect, 8.0, p.raised, Stroke::new(2.0, p.accent), egui::StrokeKind::Inside);
                    } else if resp.hovered() {
                        ui.painter().rect_filled(rect, 8.0, p.hover);
                    }
                    ui.painter().circle(rect.center(), 11.0, rgb(c), Stroke::new(1.0, Color32::from_black_alpha(45)));
                    if resp.on_hover_text(rgb_hex(c).to_uppercase()).clicked() {
                        pick = Some(c);
                    }
                }
            });
            if let Some(c) = pick {
                self.set_colour(c);
            }
            ui.add_space(8.0);
            theme::row(ui, false, "Custom colour", "", |ui| {
                ui.horizontal(|ui| {
                    let before = self.colour;
                    ui.color_edit_button_srgb(&mut self.colour);
                    if self.colour != before {
                        self.hex = rgb_hex(self.colour);
                    }
                    let r = ui.add(egui::TextEdit::singleline(&mut self.hex).desired_width(84.0).char_limit(7).font(egui::FontId::monospace(12.5)));
                    let parsed = hex_rgb(self.hex.trim());
                    if r.changed() {
                        if let Some(c) = parsed {
                            self.colour = c;
                        }
                    }
                    if theme::primary(ui, parsed.is_some(), "Apply").clicked() || (r.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter)) && parsed.is_some()) {
                        self.set_colour(self.colour);
                    }
                });
            });
            theme::row(ui, false, "Effect colours", "Let the effect use its own colours instead.", |ui| {
                let on = self.status["own_colour"].as_bool() == Some(true);
                if theme::button(ui, !on, if on { "In use" } else { "Use effect colours" }).clicked() {
                    self.be.send(Tag::Colour, json!({"cmd": "color", "own": true}));
                }
            });
        });

        if self.settings_ok() {
            theme::card(ui, |ui| {
                theme::card_head(ui, "Backlight", "");
                theme::row(ui, true, "Brightness", "", |ui| {
                    ui.horizontal(|ui| {
                        let r = ui.add(egui::Slider::new(&mut self.brightness, 0..=5).show_value(false));
                        ui.label(theme::muted(ui, if self.brightness == 0 { "Off".to_string() } else { format!("{} of 5", self.brightness) }));
                        if r.drag_stopped() || (r.changed() && !r.dragged()) {
                            self.change(json!({"brightness": self.brightness}));
                        }
                    });
                });
                theme::row(ui, false, "Speed", "", |ui| {
                    ui.horizontal(|ui| {
                        let r = ui.add(egui::Slider::new(&mut self.speed, 0..=5).show_value(false));
                        ui.label(theme::muted(ui, format!("{} of 5", self.speed)));
                        if r.drag_stopped() || (r.changed() && !r.dragged()) {
                            self.change(json!({"speed": self.speed}));
                        }
                    });
                });
                // music mode (backlight from the album cover) is off for good; only the F-key progress stays, as an option
                // firmware v105e and later keep this switch on the keyboard too (settings field 3, which older
                // firmware used for music mode), so the window and the keyboard's own Settings row stay one switch
                theme::row(ui, false, "Song on the F keys", "Esc and F1 to F12 fill up as the playing song goes on. Needs aulad.", |ui| {
                    let host = self.prefs["fkey_song"].as_bool() != Some(false);
                    let kb = self.settings["music"].as_bool();
                    let mut on = host && kb != Some(false);
                    if ui.add(Toggle(&mut on)).changed() {
                        let v = if on { Value::Null } else { json!(false) };
                        self.prefs["fkey_song"] = v.clone();
                        self.be.send(Tag::PrefsSet, json!({"cmd": "prefs", "set": {"fkey_song": v}}));
                        if kb.is_some() && kb != Some(on) {
                            self.change(json!({"music": on}));
                        }
                    }
                });
            });
        }
    }

    fn page_effects(&mut self, ui: &mut Ui) {
        self.page_head(ui, "Custom effects", "Design your own lighting effects and keep up to 16 on the keyboard");
        if !self.notices(ui, Needs::Cable) {
            return;
        }
        let p = theme::pal(ui);
        if self.modes.is_null() {
            ui.horizontal(|ui| {
                ui.add(egui::Spinner::new().color(p.accent));
                ui.label(theme::muted(ui, "Reading the custom effects…"));
            });
            return;
        }
        let nslots = self.modes["custom_slots"].as_u64().unwrap_or(16).clamp(1, 16) as u8;
        self.slot = self.slot.min(nslots - 1);
        let saved = self.modes["custom"][self.slot.to_string()].clone();
        if self.draft_of.as_ref().is_none_or(|(s, d)| *s != self.slot || *d != saved) {
            self.draft = Draft::from_json(&saved);
            self.draft_of = Some((self.slot, saved.clone()));
        }
        let busy = self.be.busy();

        ui.horizontal_top(|ui| {
            // slot list
            ui.allocate_ui_with_layout(vec2(200.0, 0.0), Layout::top_down(Align::Min), |ui| {
                {
                    ui.set_width(184.0);
                    let x = ui.max_rect().x_range();
                    ui.painter().hline(x, ui.cursor().top(), Stroke::new(1.0, p.text.linear_multiply(0.55)));
                    ui.add_space(20.0);
                    ui.label(theme::small(ui, "Slots"));
                    ui.add_space(6.0);
                    for s in 0..nslots {
                        let d = &self.modes["custom"][s.to_string()];
                        let used = !d.is_null();
                        let name = d["name"].as_str().filter(|n| !n.is_empty()).map(str::to_string)
                            .unwrap_or_else(|| if used { text::PATTERNS[pos(&text::PATTERNS, &d["pattern"])].1.to_string() } else { "Empty".into() });
                        let (rect, resp) = ui.allocate_exact_size(vec2(184.0, 30.0), Sense::click());
                        let on = self.slot == s;
                        if on {
                            ui.painter().vline(rect.left() + 1.0, rect.y_range().shrink(7.0), Stroke::new(2.0, p.accent));
                        }
                        let fg = if on { p.accent } else if used && resp.hovered() { p.text } else if used { theme::lerp(p.text, p.muted, 0.25) } else { p.muted };
                        ui.painter().text(egui::pos2(rect.left() + 10.0, rect.center().y), egui::Align2::LEFT_CENTER, format!("{:02}", s + 1),
                            theme::mono(11.0), if on { p.accent } else { p.muted });
                        if used {
                            let pal = Draft::from_json(d).mode.palette;
                            for (k, c) in pal.iter().enumerate() {
                                ui.painter().circle_filled(egui::pos2(rect.left() + 34.0 + k as f32 * 6.0, rect.center().y), 2.6, rgb(*c));
                            }
                        }
                        let galley = ui.painter().layout(name, egui::FontId::proportional(15.0), fg, 120.0);
                        ui.painter().galley(egui::pos2(rect.left() + 62.0, rect.center().y - galley.size().y / 2.0 - 1.0), galley, fg);
                        if resp.on_hover_cursor(egui::CursorIcon::PointingHand).clicked() {
                            self.slot = s;
                        }
                    }
                    ui.add_space(12.0);
                    ui.horizontal(|ui| {
                        if theme::button(ui, !busy, "Restore backup")
                            .on_hover_text("Writes the slots saved in ~/.config/aula-f75max/custom-modes.json back to the keyboard (flashing firmware empties them).")
                            .clicked()
                        {
                            self.be.send(Tag::CustomRestore, json!({"cmd": "custom_restore"}));
                        }
                    });
                }
            });
            ui.add_space(28.0);

            // editor
            ui.allocate_ui_with_layout(vec2(ui.available_width(), 0.0), Layout::top_down(Align::Min), |ui| {
                let changed = Draft::from_json(&saved) != self.draft || saved.is_null();
                theme::card(ui, |ui| {
                    ui.horizontal(|ui| {
                        ui.label(theme::title(format!("Slot {}", self.slot + 1)));
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            let (t, c) = if saved.is_null() { ("Empty", p.muted) } else if changed { ("Unsaved changes", p.warn_text) } else { ("Saved", p.ok) };
                            ui.label(theme::small(ui, t).color(c));
                        });
                    });
                    ui.add_space(10.0);
                    self.preview.show(ui, &self.draft.mode);
                    ui.add_space(4.0);
                    ui.add(egui::Label::new(theme::note(ui, "Preview, computed from the firmware's own effect code. Key reactions show on the keyboard only.")).wrap());
                });

                let d = &mut self.draft;
                theme::card(ui, |ui| {
                    theme::card_head(ui, "Effect", "");
                    theme::row(ui, true, "Name", "Shown on the keyboard's screen", |ui| {
                        let r = ui.add(egui::TextEdit::singleline(&mut d.name).desired_width(220.0).hint_text("Up to 23 bytes"));
                        if r.changed() {
                            while d.name.len() > 23 {
                                d.name.pop();
                            }
                        }
                    });
                    theme::row(ui, false, "Pattern", "", |ui| {
                        egui::ComboBox::from_id_salt("pattern").width(220.0).selected_text(text::PATTERNS[d.mode.pattern].1).show_ui(ui, |ui| {
                            for (i, p) in text::PATTERNS.iter().enumerate() {
                                ui.selectable_value(&mut d.mode.pattern, i, p.1);
                            }
                        });
                    });
                    theme::row(ui, false, "Colours", "", |ui| {
                        let names: Vec<&str> = text::COLOURS.iter().map(|c| c.1).collect();
                        if let Some(i) = theme::segmented(ui, "colours", &names, Some(d.mode.colour), true) {
                            d.mode.colour = i;
                        }
                    });
                    theme::row(ui, false, "Palette", "Four stops, left to right", |ui| {
                        ui.horizontal(|ui| {
                            for c in d.mode.palette.iter_mut() {
                                ui.color_edit_button_srgb(c);
                            }
                        });
                    });
                    theme::row(ui, false, "Speed", "", |ui| {
                        ui.add(egui::Slider::new(&mut d.mode.speed, 1..=255).show_value(false));
                    });
                    theme::row(ui, false, "Scale", "", |ui| {
                        ui.add(egui::Slider::new(&mut d.mode.scale, 1..=255).show_value(false));
                    });
                    theme::row(ui, false, "Background level", "For Radar, Scanner, Sparkle and Rain", |ui| {
                        ui.add(egui::Slider::new(&mut d.mode.floor, 0..=255).show_value(false));
                    });
                    theme::row(ui, false, "Reverse direction", "", |ui| {
                        ui.add(Toggle(&mut d.mode.reverse));
                    });
                    theme::row(ui, false, "Mirror left and right", "", |ui| {
                        ui.add(Toggle(&mut d.mode.mirror_x));
                    });
                    theme::row(ui, false, "Mirror top and bottom", "", |ui| {
                        ui.add(Toggle(&mut d.mode.mirror_y));
                    });
                    theme::row(ui, false, "Invert brightness", "", |ui| {
                        ui.add(Toggle(&mut d.mode.invert));
                    });
                    theme::row(ui, false, "When a key is pressed", "", |ui| {
                        egui::ComboBox::from_id_salt("keys").width(220.0).selected_text(text::REACTIONS[d.keys].1).show_ui(ui, |ui| {
                            for (i, p) in text::REACTIONS.iter().enumerate() {
                                ui.selectable_value(&mut d.keys, i, p.1);
                            }
                        });
                    });
                });

                ui.horizontal(|ui| {
                    if theme::primary(ui, !busy && changed, "Save to slot").clicked() {
                        let s = self.slot;
                        self.be.send(Tag::CustomSet(s), json!({"cmd": "custom_set", "slot": s, "data": self.draft.to_json()}));
                    }
                    // the lighting mode that shows this slot, if the firmware lists one
                    let mode = self.modes["modes"].as_array()
                        .and_then(|l| l.iter().find(|m| m["slot"].as_u64() == Some(self.slot as u64)))
                        .and_then(|m| m["id"].as_u64());
                    if let Some(id) = mode {
                        if theme::button(ui, !saved.is_null() && !busy, "Show on keyboard").clicked() {
                            self.be.send(Tag::Select, json!({"cmd": "select", "mode": id}));
                        }
                    }
                    if theme::button(ui, changed && !saved.is_null(), "Revert").clicked() {
                        self.draft_of = None;
                    }
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if theme::danger_button(ui, !busy && !saved.is_null(), "Delete").clicked() {
                            self.confirm = Some(Confirm::Delete(self.slot));
                        }
                    });
                });
                ui.add_space(20.0);
            });
        });
    }

    fn page_keys(&mut self, ui: &mut Ui) {
        self.page_head(ui, "Keys", "How the keyboard reads your keys");
        if !self.notices(ui, Needs::Any) {
            return;
        }
        if !self.settings_ok() {
            let e = self.settings["error"].as_str().unwrap_or("The keyboard has not answered yet.").to_string();
            theme::banner(ui, Kind::Info, "Settings could not be read", &e);
            return;
        }
        let st = self.settings.clone();

        theme::card(ui, |ui| {
            theme::card_head(ui, "Key response", "");
            let scan = st["scan_us"].as_f64().unwrap_or(0.0);
            theme::row(ui, true, "Debounce", "How many scan passes a key must hold still before it counts", |ui| {
                ui.horizontal(|ui| {
                    let r = ui.add(egui::Slider::new(&mut self.debounce, 1..=30).show_value(false));
                    let txt = if self.debounce == 1 {
                        "Instant".to_string()
                    } else if scan > 0.0 {
                        format!("{} passes · {:.1} ms", self.debounce, (self.debounce as f64 - 1.0) * scan / 1000.0)
                    } else {
                        format!("{} passes", self.debounce)
                    };
                    ui.label(theme::muted(ui, txt));
                    if r.drag_stopped() || (r.changed() && !r.dragged()) {
                        self.change(json!({"debounce": self.debounce}));
                    }
                });
            });
            theme::row(ui, false, "SOCD", "When opposite directions are held, the last one pressed wins", |ui| {
                let mut socd = st["socd"].as_bool().unwrap_or(false);
                if ui.add(Toggle(&mut socd)).changed() {
                    self.change(json!({"socd": socd}));
                }
            });
            theme::row(ui, false, "Rapid trigger", "", |ui| {
                let mut rt = st["rt"].as_u64().unwrap_or(0).min(6) as usize;
                let before = rt;
                egui::ComboBox::from_id_salt("rt").width(160.0).selected_text(text::RT[rt]).show_ui(ui, |ui| {
                    for (i, r) in text::RT.iter().enumerate() {
                        ui.selectable_value(&mut rt, i, *r);
                    }
                });
                if rt != before {
                    self.change(json!({"rt": rt}));
                }
            });
        });
    }

    /// scan rate card (Performance page): needs the settings read and the cable
    fn scan_rate_card(&mut self, ui: &mut Ui) {
        if !self.settings_ok() {
            return;
        }
        let st = self.settings.clone();
        if !self.radio() {
            theme::card(ui, |ui| {
                theme::card_head(ui, "Scan rate", "The keyboard starts at 4 kHz every time it powers up (firmware v98 and later).");
                let cur = st["scan"].as_str().unwrap_or("4k").to_string();
                let rate_note = if text::live_screen_at_16k(st["firmware"].as_str()) {
                    "The lights and the screen stay on at every rate."
                } else if text::lit_at_16k(st["firmware"].as_str()) {
                    "The lights stay on at every rate. At 16 kHz the screen is drawn only when something changes."
                } else {
                    "8 kHz keeps the lights and screen on. At 16 kHz the lights turn off (firmware v106 and later)."
                };
                theme::row(ui, true, "Rate", rate_note, |ui| {
                    let keys = ["4k", "8k", "16k"];
                    let i = keys.iter().position(|k| *k == cur);
                    if let Some(n) = theme::segmented(ui, "scan", &["4 kHz", "8 kHz", "16 kHz"], i, !self.be.busy()) {
                        if keys[n] == "16k" {
                            self.confirm = Some(Confirm::Scan(keys[n].into()));
                        } else {
                            self.change(json!({"scan": keys[n]}));
                        }
                    }
                });
                let on_plug = self.prefs["scan_on_plug"].as_str().map(str::to_string);
                let note = match &on_plug {
                    Some(k) => format!("aulad sets {} kHz each time the keyboard appears on the cable.", k.trim_end_matches('k')),
                    None => "Off: the keyboard stays at 4 kHz after it is plugged in.".to_string(),
                };
                theme::row(ui, false, "Set again on plug-in", &note, |ui| {
                    let mut want = on_plug.is_some();
                    if ui.add(Toggle(&mut want)).changed() {
                        if want {
                            let k = if cur == "4k" { "8k".to_string() } else { cur.clone() };
                            self.confirm = Some(Confirm::ScanOnPlug(k));
                        } else {
                            self.be.send(Tag::PrefsSet, json!({"cmd": "prefs", "set": {"scan_on_plug": null}}));
                        }
                    }
                });
            });
        }
    }

    fn page_performance(&mut self, ui: &mut Ui) {
        self.page_head(ui, "Performance", "Scan rate, and what the keyboard measures about itself");
        if !self.notices(ui, Needs::Cable) {
            return;
        }
        self.scan_rate_card(ui);
        let p = theme::pal(ui);
        let lat = self.settings["latency"].clone();
        theme::card(ui, |ui| {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.label(theme::title("Key latency"));
                    ui.label(theme::muted(ui, "From the key scan seeing a press to the USB report leaving the keyboard"));
                });
                // firmware r4: the counter runs only when asked, for 20 s (off it costs the keys nothing)
                let left = lat["measuring_s"].as_u64().unwrap_or(0);
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    if left > 0 {
                        ui.label(theme::muted(ui, &format!("Measuring… {left} s")));
                    } else if theme::button(ui, true, "Measure 20 s").clicked() {
                        self.change(json!({"latency_arm": true}));
                    }
                });
            });
            ui.add_space(12.0);
            if lat["keys"].as_u64().unwrap_or(0) == 0 {
                ui.label(theme::muted(ui, if lat["measuring_s"].as_u64().unwrap_or(0) > 0 { "Type now." } else { "Press Measure, then type for 20 seconds." }));
                ui.add_space(4.0);
                return;
            }
            let ms = |k: &str| lat[k].as_f64().unwrap_or(0.0) / 1000.0;
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 28.0;
                for (label, v) in [("Average", format!("{:.2} ms", ms("avg_us"))), ("Best", format!("{:.2} ms", ms("min_us"))),
                    ("Worst", format!("{:.2} ms", ms("max_us"))), ("Keys measured", lat["keys"].to_string())] {
                    ui.vertical(|ui| {
                        ui.label(theme::small(ui, label));
                        ui.label(theme::figure(v, 21.0));
                    });
                }
            });
            // firmware r5: scan -> PC over bulk, s16: over the normal way too (until the host read the report), and an estimate from the contact
            let pc = &lat["pc"];
            if pc["keys"].as_u64().unwrap_or(0) > 0 {
                let pms = |k: &str| pc[k].as_f64().unwrap_or(0.0) / 1000.0;
                let wait = lat["scan_us"].as_f64().unwrap_or(0.0) / 2000.0; // a contact waits half a scan pass on average
                ui.add_space(14.0);
                ui.label(theme::small(ui, "Scan → PC (measured: until the PC has read the key)"));
                ui.horizontal(|ui| {
                    ui.spacing_mut().item_spacing.x = 28.0;
                    for (label, v) in [("Average", format!("{:.3} ms", pms("avg_us"))), ("Best", format!("{:.3} ms", pms("min_us"))),
                        ("Worst", format!("{:.3} ms", pms("max_us"))), ("Contact → PC (estimate)", format!("{:.3} ms", pms("avg_us") + wait))] {
                        ui.vertical(|ui| {
                            ui.label(theme::small(ui, label));
                            ui.label(theme::figure(v, 21.0));
                        });
                    }
                });
                ui.label(theme::muted(ui, format!("Estimate = measured average + half a scan pass ({:.3} ms). Switch travel before the contact closes cannot be measured.", wait)));
            }
            ui.add_space(14.0);
            let hist: Vec<f32> = lat["hist"].as_array().map(|a| a.iter().map(|v| v.as_f64().unwrap_or(0.0) as f32).collect()).unwrap_or_default();
            bars(ui, &hist, &text::LAT_BUCKETS, p);
        });

        let c = self.cpu.clone();
        theme::card(ui, |ui| {
            ui.horizontal(|ui| {
                ui.vertical(|ui| {
                    ui.label(theme::title("Processor"));
                    ui.label(theme::muted(ui, "Time spent in the LED and key scan interrupt"));
                });
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    if theme::button(ui, true, "Reset counters").clicked() {
                        self.be.send(Tag::CpuReset, json!({"cmd": "cpu", "reset": true}));
                    }
                    ui.add(Toggle(&mut self.cpu_live));
                    ui.label(theme::muted(ui, "Live"));
                });
            });
            ui.add_space(8.0);
            if c["ok"].as_bool() != Some(true) {
                ui.label(theme::muted(ui, c["error"].as_str().unwrap_or("Reading…")));
                return;
            }
            let load = c["irq_load"].as_f64().unwrap_or(0.0);
            theme::row(ui, true, "Interrupt load", "", |ui| {
                ui.horizontal(|ui| {
                    let col = if load > 85.0 { p.danger } else { p.accent };
                    theme::meter(ui, (load / 100.0) as f32, 200.0, col);
                    ui.label(theme::strong(format!("{load:.1}%")));
                });
            });
            theme::row(ui, false, "Interrupts per second", "", |ui| {
                ui.label(c["irq_per_s"].to_string());
            });
            theme::row(ui, false, "Interrupt time", "Average / longest", |ui| {
                ui.label(format!("{} µs / {} µs", c["irq_avg_us"], c["irq_max_us"]));
            });
            theme::row(ui, false, "Scan passes per second", "", |ui| {
                ui.label(format!("{}  ·  {} µs each", c["scan_per_s"], c["scan_avg_us"]));
            });
            theme::row(ui, false, "Skipped ticks", "Counted by firmware v102", |ui| {
                ui.label(c["skips"].to_string());
            });
            theme::row(ui, false, "Measured over", "", |ui| {
                ui.label(format!("{:.1} s", c["window_us"].as_f64().unwrap_or(0.0) / 1e6));
            });
        });
    }

    fn page_connection(&mut self, ui: &mut Ui) {
        self.page_head(ui, "Connection", "How the keyboard is linked to this computer");
        self.notices(ui, Needs::Nothing);
        let i = self.info.clone();
        let yes = |b: &Value| if b.as_bool() == Some(true) { "Yes" } else { "No" };
        if self.settings_ok() {
            let st = self.settings.clone();
            theme::card(ui, |ui| {
                theme::card_head(ui, "Link", "");
                let cur = st["connection"].as_str().unwrap_or("switch").to_string();
                let now = text::connection_now(st["connection_now"].as_str().unwrap_or("?"));
                let sw = text::connection_now(st["switch"].as_str().unwrap_or("?"));
                theme::row(ui, true, "Use", &format!("Now: {now}. The switch on the keyboard is at {sw}."), |ui| {
                    let names: Vec<&str> = text::CONN.iter().map(|c| c.1).collect();
                    let i = text::CONN.iter().position(|c| c.0 == cur);
                    if let Some(n) = theme::segmented(ui, "conn", &names, i, !self.be.busy()) {
                        self.confirm = Some(Confirm::Connection(text::CONN[n].0.into()));
                    }
                });
                if st["pending"].as_bool() == Some(true) {
                    ui.label(theme::small(ui, "The keyboard is saving the change…"));
                }
            });
        }

        theme::card(ui, |ui| {
            theme::card_head(ui, "Found on this computer", "");
            theme::row(ui, true, "Cable", "", |ui| { ui.label(yes(&i["cable"])); });
            theme::row(ui, false, "2.4G receiver", "", |ui| { ui.label(yes(&i["dongle"])); });
            theme::row(ui, false, "Flash lock", "", |ui| { ui.label(yes(&i["flash_lock"])); });
            theme::row(ui, false, "ROM bootloader", "", |ui| { ui.label(yes(&i["rom_mode"])); });
            let fw = self.settings["firmware"].as_str().map(str::to_string)
                .unwrap_or_else(|| if self.settings_ok() { "older than p8f".into() } else { "—".into() });
            theme::row(ui, false, "Firmware", "", |ui| { ui.label(fw); });
        });
    }

    fn page_settings(&mut self, ui: &mut Ui) {
        self.page_head(ui, "Settings", "This window, the keyboard clock and the aulad service");
        self.notices(ui, Needs::Nothing);
        let i = self.info.clone();
        let yes = |b: &Value| if b.as_bool() == Some(true) { "Yes" } else { "No" };

        theme::card(ui, |ui| {
            theme::card_head(ui, "Appearance", "");
            theme::row(ui, true, "Theme", "", |ui| {
                let cur = match self.prefs["theme"].as_str() {
                    Some("light") => 1,
                    Some("dark") => 2,
                    _ => 0,
                };
                if let Some(n) = theme::segmented(ui, "theme", &["System", "Light", "Dark"], Some(cur), true) {
                    let v = [Value::Null, json!("light"), json!("dark")][n].clone();
                    self.prefs["theme"] = v.clone();
                    self.be.send(Tag::PrefsSet, json!({"cmd": "prefs", "set": {"theme": v}}));
                }
            });
        });

        theme::card(ui, |ui| {
            theme::card_head(ui, "Clock", "");
            theme::row(ui, true, "Keyboard clock", "aulad sets it when the keyboard connects and every 6 hours (30 minutes over 2.4G).", |ui| {
                if theme::button(ui, !self.be.busy(), "Sync now").clicked() {
                    self.be.send(Tag::Clock, json!({"cmd": "clock"}));
                }
            });
        });

        theme::card(ui, |ui| {
            theme::card_head(ui, "Service", "");
            theme::row(ui, true, "aulad running", "Keeps the clock, the song on the F keys and the Claude page up to date", |ui| {
                ui.label(yes(&i["daemon"]));
            });
            theme::row(ui, false, "Version", "", |ui| {
                ui.label(format!("quill {}  ·  aulad {}", env!("CARGO_PKG_VERSION"), i["version"].as_str().unwrap_or("?")));
            });
            if self.daemon_outdated {
                theme::row(ui, false, "Service version", "", |ui| {
                    ui.label(RichText::new("Older than this window: reinstall and restart it").color(theme::pal(ui).warn_text));
                });
            }
        });

        if self.info["daemon"] != json!(true) {
            theme::banner(ui, Kind::Info, "The aulad service is not running",
                "Quill talks to the keyboard directly. The clock, the song on the F keys and the Claude usage page need aulad: systemctl --user enable --now aulad");
        }

        theme::banner(ui, Kind::Info, "What Quill sends",
            "Quill never writes firmware and never puts the keyboard into ROM mode. It only sends Quill's settings commands \
             (D0 D1 D2 DF E2 E3 E4 E5 E9 EC), and nothing at all while the flash lock or a keyboard in ROM mode is present. \
             Flashing stays with tools/flash_guard.py.");
    }

    fn confirm_dialog(&mut self, ctx: &egui::Context) {
        let Some(c) = &self.confirm else { return };
        let (title, body, go) = match c {
            Confirm::Connection(id) => (
                "Change the connection?".to_string(),
                format!("The keyboard will switch to {}. If it leaves the cable, this window can reach it only through the 2.4G receiver. \
                    The keyboard's own Settings menu can switch it back.", text::connection_now(id)),
                "Switch",
            ),
            Confirm::Scan(k) => {
                let khz = k.trim_end_matches('k');
                (
                    format!("Switch to {khz} kHz?"),
                    if text::live_screen_at_16k(self.settings["firmware"].as_str()) {
                        "The lights and the screen stay on. Unplugging the keyboard brings back 4 kHz.".to_owned()
                    } else {
                        format!("At {khz} kHz {}the screen is drawn only when something changes. Unplugging the keyboard brings back 4 kHz.",
                            if text::lit_at_16k(self.settings["firmware"].as_str()) { "" } else { "the lights turn off and " })
                    },
                    "Switch to 16 kHz",
                )
            }
            Confirm::Delete(s) => (
                format!("Delete slot {}?", s + 1),
                "The custom effect in this slot is removed from the keyboard and from the backup.".to_string(),
                "Delete",
            ),
            Confirm::ScanOnPlug(k) => (
                "Set the scan rate on every plug-in?".to_string(),
                format!("Each time the keyboard appears on the cable, aulad will set it to {} kHz after 30 seconds. The firmware leaves this \
                    out on purpose; if anything goes wrong, turn it off. It is skipped for 10 minutes after a flash.", k.trim_end_matches('k')),
                "Turn on",
            ),
        };
        let danger = matches!(c, Confirm::Delete(_));
        let mut answer = None;
        let p = if ctx.global_style().visuals.dark_mode { theme::DARK } else { theme::LIGHT };
        egui::Modal::new(egui::Id::unique("quill-confirm"))
            .frame(Frame::new().fill(p.bg).stroke(Stroke::new(1.0, p.control_line)).corner_radius(3).inner_margin(Margin::same(26)))
            .show(ctx, |ui| {
                ui.set_width(380.0);
                ui.label(theme::title(title).size(22.0));
                ui.add_space(8.0);
                ui.add(egui::Label::new(RichText::new(body).size(13.0).color(p.muted)).wrap());
                ui.add_space(18.0);
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    let r = if danger { theme::danger_button(ui, true, go) } else { theme::primary(ui, true, go) };
                    if r.clicked() {
                        answer = Some(true);
                    }
                    if theme::button(ui, true, "Cancel").clicked() {
                        answer = Some(false);
                    }
                });
            });
        if ctx.input(|i| i.key_pressed(egui::Key::Escape)) {
            answer = Some(false);
        }
        if let Some(yes) = answer {
            let c = self.confirm.take().unwrap();
            if yes {
                match c {
                    Confirm::Connection(id) => self.change(json!({"connection": id})),
                    Confirm::Scan(k) => self.change(json!({"scan": k})),
                    Confirm::Delete(s) => self.be.send(Tag::CustomDelete(s), json!({"cmd": "custom_delete", "slot": s})),
                    Confirm::ScanOnPlug(k) => self.be.send(Tag::PrefsSet, json!({"cmd": "prefs", "set": {"scan_on_plug": k}})),
                }
            }
        }
    }

    /// short message in the bottom right corner for a few seconds
    fn toast(&mut self, ctx: &egui::Context) {
        let Some((m, err, at)) = &self.note else { return };
        let age = at.elapsed().as_secs_f32();
        if age > 4.5 {
            self.note = None;
            return;
        }
        let p = if ctx.global_style().visuals.dark_mode { theme::DARK } else { theme::LIGHT };
        let alpha = ((4.5 - age) / 0.4).clamp(0.0, 1.0);
        egui::Area::new(egui::Id::unique("quill-toast")).anchor(egui::Align2::RIGHT_BOTTOM, vec2(-20.0, -18.0)).interactable(false).show(ctx, |ui| {
            ui.set_opacity(alpha);
            Frame::new().fill(p.bg).stroke(Stroke::new(1.0, if *err { p.danger } else { p.control_line })).corner_radius(3)
                .shadow(egui::epaint::Shadow { offset: [0, 4], blur: 18, spread: 0, color: Color32::from_black_alpha(30) })
                .inner_margin(Margin::symmetric(14, 10))
                .show(ui, |ui| {
                    ui.set_max_width(320.0);
                    ui.horizontal(|ui| {
                        theme::dot(ui, if *err { p.danger } else { p.ok }, 3.5);
                        ui.add(egui::Label::new(RichText::new(m.as_str()).size(12.5).color(if *err { p.danger } else { p.text })).wrap());
                    });
                });
        });
        ctx.request_repaint_after(Duration::from_millis(100));
    }

    fn apply_theme(&mut self, ctx: &egui::Context) {
        if self.prefs.is_null() {
            return;
        }
        let want = self.prefs["theme"].as_str().unwrap_or("system").to_string();
        if self.theme_set.as_deref() != Some(&want) {
            ctx.set_theme(match want.as_str() {
                "light" => ThemePreference::Light,
                "dark" => ThemePreference::Dark,
                _ => ThemePreference::System,
            });
            self.theme_set = Some(want);
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Needs {
    Nothing,
    Any,
    Cable,
}

/// histogram of key latency: one bar per bucket, the count over it
fn bars(ui: &mut Ui, v: &[f32], labels: &[&str], p: theme::Pal) {
    let max = v.iter().cloned().fold(1.0, f32::max);
    let n = v.len().max(1) as f32;
    let full = ui.available_width().min(680.0);
    let w = full / n;
    let h = 96.0;
    let (rect, _) = ui.allocate_exact_size(vec2(full, h + 40.0), Sense::hover());
    let painter = ui.painter();
    let base = rect.top() + 16.0 + h;
    painter.hline(rect.x_range(), base, Stroke::new(1.0, p.line));
    for (i, x) in v.iter().enumerate() {
        let left = rect.left() + i as f32 * w + 5.0;
        let bh = ((x / max) * h).max(if *x > 0.0 { 2.0 } else { 0.0 });
        let r = egui::Rect::from_min_max(egui::pos2(left, base - bh), egui::pos2(left + w - 10.0, base));
        painter.rect_filled(r, 0.0, p.accent);
        let cx = left + (w - 10.0) / 2.0;
        painter.text(egui::pos2(cx, r.top() - 3.0), egui::Align2::CENTER_BOTTOM, format!("{x}"), theme::mono(10.5), p.muted);
        if let Some(l) = labels.get(i) {
            painter.text(egui::pos2(cx, base + 6.0), egui::Align2::CENTER_TOP, *l, theme::mono(10.5), p.muted);
        }
    }
    painter.text(egui::pos2(rect.left(), base + 22.0), egui::Align2::LEFT_TOP, "milliseconds", egui::FontId::proportional(11.0), p.muted);
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut Ui, _frame: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        self.take();
        self.apply_theme(&ctx);
        self.poll();
        ctx.request_repaint_after(Duration::from_millis(250));
        let p = theme::pal(ui);

        let bar = egui::Panel::top("bar")
            .exact_size(60.0)
            .frame(Frame::new().fill(p.bg).inner_margin(Margin::symmetric(26, 0)))
            .show(ui, |ui| self.top_bar(ui));
        let br = bar.response.rect;
        ui.painter().hline(br.x_range(), br.bottom() - 0.5, Stroke::new(1.0, p.line));
        let nav = egui::Panel::left("nav")
            .exact_size(214.0)
            .resizable(false)
            .frame(Frame::new().fill(p.bg).inner_margin(Margin::symmetric(12, 0)))
            .show(ui, |ui| self.sidebar(ui));
        let nr = nav.response.rect;
        ui.painter().vline(nr.right() - 0.5, nr.y_range(), Stroke::new(1.0, p.line));
        egui::CentralPanel::default().frame(Frame::new().fill(p.bg)).show(ui, |ui| {
            egui::ScrollArea::vertical().auto_shrink(false).show(ui, |ui| {
                Frame::new().inner_margin(Margin { left: 44, right: 44, top: 34, bottom: 30 }).show(ui, |ui| {
                    let w = ui.available_width().min(760.0);
                    ui.set_max_width(w);
                    match self.page {
                        Page::Overview => self.page_overview(ui),
                        Page::Lighting => self.page_lighting(ui),
                        Page::Effects => self.page_effects(ui),
                        Page::Keys => self.page_keys(ui),
                        Page::Performance => self.page_performance(ui),
                        Page::Connection => self.page_connection(ui),
                        Page::Settings => self.page_settings(ui),
                    }
                });
            });
        });
        self.toast(&ctx);
        self.confirm_dialog(&ctx);
    }
}
