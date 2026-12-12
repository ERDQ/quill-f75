//! The window: status, lighting, custom modes, keyboard settings, performance and app settings.

use crate::backend::{Backend, Tag};
use crate::text::{self, Lang};
use eframe::egui::{self, Color32, RichText};
use serde_json::{json, Value};
use std::time::{Duration, Instant};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Page {
    Status,
    Lighting,
    Custom,
    Keyboard,
    Performance,
    App,
}

enum Confirm {
    Connection(String),
    Scan(String),
    Delete(u8),
    ScanOnPlug(String),
}

/// one custom mode slot being edited (aulad's JSON, fx_custom.c)
#[derive(Clone, PartialEq)]
struct Draft {
    pattern: usize,
    colour: usize,
    speed: u8,
    scale: u8,
    floor: u8,
    reverse: bool,
    mirror_x: bool,
    mirror_y: bool,
    invert: bool,
    keys: usize,
    palette: [[u8; 3]; 4],
    name: String,
}

fn hex_rgb(s: &str) -> Option<[u8; 3]> {
    let c = aulad::proto::parse_hex(s)?;
    Some([(c >> 16) as u8, (c >> 8) as u8, c as u8])
}
fn rgb_hex(c: [u8; 3]) -> String {
    format!("#{:02x}{:02x}{:02x}", c[0], c[1], c[2])
}
fn pos(list: &[(&str, &str, &str)], v: &Value) -> usize {
    v.as_str().and_then(|s| list.iter().position(|x| x.0 == s)).unwrap_or(0)
}

impl Draft {
    fn new() -> Draft {
        Draft {
            pattern: 0, colour: 0, speed: 64, scale: 64, floor: 0,
            reverse: false, mirror_x: false, mirror_y: false, invert: false, keys: 0,
            palette: [[0xff, 0, 0], [0xff, 0xff, 0], [0, 0xff, 0x88], [0, 0x44, 0xff]],
            name: String::new(),
        }
    }
    fn from_json(d: &Value) -> Draft {
        let mut x = Draft::new();
        if !d.is_object() {
            return x;
        }
        x.pattern = pos(&text::PATTERNS, &d["pattern"]);
        x.colour = pos(&text::COLOURS, &d["colour"]);
        x.keys = pos(&text::REACTIONS, &d["keys"]);
        let n = |k: &str, def: u8| d[k].as_u64().map(|v| v.min(255) as u8).unwrap_or(def);
        x.speed = n("speed", 64).max(1);
        x.scale = n("scale", 64).max(1);
        x.floor = n("floor", 0);
        let b = |k: &str| d[k].as_bool().unwrap_or(false);
        (x.reverse, x.mirror_x, x.mirror_y, x.invert) = (b("reverse"), b("mirror_x"), b("mirror_y"), b("invert"));
        if let Some(p) = d["palette"].as_array() {
            for (i, c) in p.iter().take(4).enumerate() {
                if let Some(c) = c.as_str().and_then(hex_rgb) {
                    x.palette[i] = c;
                }
            }
        }
        x.name = d["name"].as_str().unwrap_or("").to_string();
        x
    }
    fn to_json(&self) -> Value {
        json!({
            "pattern": text::PATTERNS[self.pattern].0, "colour": text::COLOURS[self.colour].0,
            "speed": self.speed, "scale": self.scale, "floor": self.floor,
            "reverse": self.reverse, "mirror_x": self.mirror_x, "mirror_y": self.mirror_y, "invert": self.invert,
            "keys": text::REACTIONS[self.keys].0,
            "palette": self.palette.iter().map(|c| rgb_hex(*c)).collect::<Vec<_>>(),
            "name": self.name,
        })
    }
}

pub struct App {
    be: Backend,
    page: Page,
    lang: Lang,
    lang_set: bool, // chosen in the window (prefs), else the keyboard's language

    info: Value,
    status: Value,
    settings: Value,
    modes: Value,
    cpu: Value,
    prefs: Value,

    t_info: Instant,
    t_status: Instant,
    t_settings: Instant,
    t_modes: Instant,
    t_cpu: Instant,
    quiet_until: Instant, // after a settings change: polls do not move the sliders back

    // local copies of values being dragged
    debounce: u8,
    brightness: u8,
    speed: u8,
    rgb: [u8; 3],
    rgb_loaded: bool,

    slot: u8,
    draft: Draft,
    draft_of: Option<(u8, Value)>, // which slot / saved data the draft was loaded from

    cpu_live: bool,
    confirm: Option<Confirm>,
    note: Option<(String, bool, Instant)>, // message, error, when
}

impl App {
    pub fn new(cc: &eframe::CreationContext, page: Option<&str>) -> App {
        let mut be = Backend::start(cc.egui_ctx.clone());
        be.send(Tag::Info, Value::Null);
        be.send(Tag::Prefs, json!({"cmd": "prefs"}));
        let past = Instant::now() - Duration::from_secs(60);
        App {
            be,
            page: match page {
                Some("lighting") => Page::Lighting,
                Some("custom") => Page::Custom,
                Some("keyboard") => Page::Keyboard,
                Some("performance") => Page::Performance,
                Some("app") => Page::App,
                _ => Page::Status,
            },
            lang: if std::env::var("LANG").unwrap_or_default().starts_with("tr") { Lang::Tr } else { Lang::En },
            lang_set: false,
            info: Value::Null, status: Value::Null, settings: Value::Null, modes: Value::Null, cpu: Value::Null,
            prefs: Value::Null,
            t_info: Instant::now(), t_status: past, t_settings: past, t_modes: past, t_cpu: past, quiet_until: past,
            debounce: 1, brightness: 0, speed: 0, rgb: [0xff, 0xff, 0xff], rgb_loaded: false,
            slot: 0, draft: Draft::new(), draft_of: None,
            cpu_live: true, confirm: None, note: None,
        }
    }

    fn t<'a>(&self, tr: &'a str, en: &'a str) -> &'a str {
        self.lang.t(tr, en)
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
        let fast = matches!(self.page, Page::Keyboard | Page::Performance | Page::Lighting | Page::Status);
        // over the radio every read is a round trip through the receiver: slower there
        let every = if fast && !self.radio() { Duration::from_millis(1200) } else { Duration::from_secs(5) };
        if up && now.duration_since(self.t_settings) > every && now > self.quiet_until {
            self.be.send(Tag::Settings, json!({"cmd": "settings"}));
            self.t_settings = now;
        }
        if self.cable() && (self.modes.is_null() || now.duration_since(self.t_modes) > Duration::from_secs(30)) {
            self.be.send(Tag::Modes, json!({"cmd": "modes", "lang": self.lang.code()}));
            self.t_modes = now;
        }
        if self.cable() && self.page == Page::Performance && self.cpu_live && now.duration_since(self.t_cpu) > Duration::from_secs(1) {
            self.be.send(Tag::Cpu, json!({"cmd": "cpu"}));
            self.t_cpu = now;
        }
    }

    fn take(&mut self) {
        for (tag, v) in self.be.results() {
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
                    self.info = v;
                }
                Tag::Status => {
                    if !v["connected"].as_bool().unwrap_or(false) {
                        self.modes = Value::Null; // read again on the next plug-in (a flash empties the slots)
                    }
                    if !self.rgb_loaded {
                        if let Some(c) = v["colour_hex"].as_str().and_then(hex_rgb) {
                            self.rgb = c;
                            self.rgb_loaded = true;
                        }
                    }
                    if !self.lang_set {
                        if let Some(l) = v["language"].as_str() {
                            self.lang = if l == "tr" { Lang::Tr } else { Lang::En };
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
                    } else if tag == Tag::Settings {
                        self.settings = v;
                    } else {
                        let m = format!("{}: {}", self.t("Ayar değişmedi", "Setting not changed"), error.unwrap_or_default());
                        self.say(m, true);
                    }
                }
                Tag::Modes => {
                    if v["modes"].is_array() {
                        self.modes = v;
                        if let Some(r) = self.modes["restored"].as_array().filter(|r| !r.is_empty()) {
                            let m = format!("{} {}", r.len(), self.t("özel mod yedekten geri yüklendi", "custom modes restored from the backup"));
                            self.say(m, false);
                        }
                    }
                }
                Tag::Cpu | Tag::CpuReset => self.cpu = v,
                Tag::Prefs | Tag::PrefsSet => {
                    if ok {
                        if let Some(l) = v["language"].as_str() {
                            self.lang = if l == "tr" { Lang::Tr } else { Lang::En };
                            self.lang_set = true;
                        }
                        self.prefs = v;
                    } else {
                        self.say(error.unwrap_or_default(), true);
                    }
                }
                Tag::Select | Tag::Colour | Tag::Clock => {
                    let what = match tag {
                        Tag::Select => self.t("Mod değişti", "Mode changed"),
                        Tag::Colour => self.t("Renk gönderildi", "Colour sent"),
                        _ => self.t("Saat eşitlendi", "Clock set"),
                    };
                    if ok {
                        self.say(what, false);
                    } else {
                        let m = format!("{}: {}", self.t("Olmadı", "Failed"), error.unwrap_or_else(|| self.t("klavye cevap vermedi", "no answer").into()));
                        self.say(m, true);
                    }
                    self.t_status = Instant::now() - Duration::from_secs(1);
                }
                Tag::CustomSet(_) | Tag::CustomDelete(_) | Tag::CustomRestore => {
                    if ok {
                        self.say(self.t("Özel modlar kaydedildi", "Custom modes saved").to_string(), false);
                    } else {
                        let m = format!("{}: {}", self.t("Kaydedilemedi", "Not saved"), error.unwrap_or_default());
                        self.say(m, true);
                    }
                    self.draft_of = None;
                    self.be.send(Tag::Modes, json!({"cmd": "modes", "lang": self.lang.code()}));
                    self.t_modes = Instant::now();
                }
            }
        }
    }

    // ------------------------------------------------------------------ pages

    fn header(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.heading("Quill F75");
            let (txt, col) = if self.flashing() {
                (self.t("firmware yazılıyor", "firmware being flashed"), Color32::from_rgb(0xd0, 0x40, 0x30))
            } else if self.cable() {
                (self.t("kabloda", "on the cable"), Color32::from_rgb(0x30, 0xa0, 0x50))
            } else if self.radio() {
                (self.t("2.4G alıcı üzerinden", "through the 2.4G receiver"), Color32::from_rgb(0x30, 0x80, 0xc0))
            } else if self.status["stock_firmware"].as_bool() == Some(true) {
                (self.t("stock firmware (Quill değil)", "stock firmware (not Quill)"), Color32::GRAY)
            } else {
                (self.t("klavye bulunamadı", "keyboard not found"), Color32::GRAY)
            };
            let (r, _) = ui.allocate_exact_size(egui::vec2(10.0, 10.0), egui::Sense::hover());
            ui.painter().circle_filled(r.center(), 4.5, col);
            ui.label(RichText::new(txt).color(col));
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                let other = if self.lang == Lang::Tr { "EN" } else { "TR" };
                if ui.small_button(other).clicked() {
                    self.lang = if self.lang == Lang::Tr { Lang::En } else { Lang::Tr };
                    self.lang_set = true;
                    self.be.send(Tag::PrefsSet, json!({"cmd": "prefs", "set": {"language": self.lang.code()}}));
                    self.modes = Value::Null; // mode names come in the chosen language
                }
                let via = if self.info["daemon"].as_bool() == Some(true) { "aulad" } else { self.t("doğrudan", "direct") };
                ui.label(RichText::new(via).small().weak());
            });
        });
        if self.flashing() {
            let why = if self.info["rom_mode"].as_bool() == Some(true) {
                self.t("Klavye ROM önyükleyicisinde (0c45:7140).", "The keyboard is in the ROM bootloader (0c45:7140).")
            } else {
                self.t("Flash kilidi var (aula-flash.lock).", "The flash lock is there (aula-flash.lock).")
            };
            egui::Frame::new().fill(Color32::from_rgb(0x60, 0x20, 0x18)).inner_margin(8.0).corner_radius(4.0).show(ui, |ui| {
                ui.label(RichText::new(format!("{why} {}", self.t(
                    "Flash bitene kadar Quill klavyeye hiçbir şey göndermiyor.",
                    "Quill sends nothing to the keyboard until flashing is over."))).color(Color32::WHITE));
            });
        }
    }

    fn page_status(&mut self, ui: &mut egui::Ui) {
        let s = self.status.clone();
        if self.flashing() {
            return;
        }
        if !self.cable() && !self.radio() {
            ui.add_space(20.0);
            ui.label(self.t(
                "Klavyeyi kabloyla bağlayın ya da 2.4G alıcıyı takın. Kablo yoksa yalnızca pil, ayarlar ve renk değişir.",
                "Connect the keyboard with the cable or plug in the 2.4G receiver. Without the cable only the battery, settings and colour work."));
            if self.info["cable"] == json!(false) && self.info["dongle"] == json!(false) {
                ui.add_space(6.0);
                ui.label(RichText::new(self.t(
                    "Klavye görünmüyor. udev kuralı kurulu mu? (udev/60-quill-f75.rules)",
                    "No keyboard found. Is the udev rule installed? (udev/60-quill-f75.rules)")).weak());
            }
            return;
        }
        egui::Grid::new("status").num_columns(2).spacing([24.0, 10.0]).show(ui, |ui| {
            ui.label(self.t("Bağlantı", "Connection"));
            let c = if self.radio() { "2.4g".to_string() } else { s["connection"].as_str().unwrap_or("usb").to_string() };
            ui.label(text::connection_now(&c, self.lang));
            ui.end_row();

            ui.label(self.t("Pil", "Battery"));
            ui.horizontal(|ui| {
                match s["battery"].as_u64() {
                    Some(b) => {
                        ui.add(egui::ProgressBar::new(b as f32 / 100.0).desired_width(180.0).text(format!("%{b}")));
                    }
                    None => {
                        ui.label("—");
                    }
                }
                if s["charging"].as_bool() == Some(true) {
                    ui.label(self.t("şarj oluyor", "charging"));
                }
            });
            ui.end_row();

            if self.cable() {
                ui.label(self.t("Işık modu", "Lighting mode"));
                ui.label(RichText::new(s["mode_name"].as_str().unwrap_or("—")).strong());
                ui.end_row();

                ui.label(self.t("Renk", "Colour"));
                ui.horizontal(|ui| {
                    if let Some(c) = s["colour_hex"].as_str().and_then(hex_rgb) {
                        let (r, _) = ui.allocate_exact_size(egui::vec2(18.0, 18.0), egui::Sense::hover());
                        ui.painter().rect_filled(r, 3.0, Color32::from_rgb(c[0], c[1], c[2]));
                        ui.label(rgb_hex(c));
                    } else if s["own_colour"].as_bool() == Some(true) {
                        ui.label(self.t("efektin kendi renkleri", "the effect's own colours"));
                    } else {
                        ui.label(s["colour"].as_str().unwrap_or("—"));
                    }
                });
                ui.end_row();

                ui.label("Caps Lock");
                ui.label(if s["caps_lock"].as_bool() == Some(true) { self.t("açık", "on") } else { self.t("kapalı", "off") });
                ui.end_row();

                ui.label(self.t("Ekran sayfası", "Screen page"));
                ui.label(s["screen_page"].to_string());
                ui.end_row();

                ui.label(self.t("Klavye dili", "Keyboard language"));
                ui.label(if s["language"] == "tr" { "Türkçe" } else { "English" });
                ui.end_row();
            }

            if self.settings_ok() {
                ui.label(self.t("Tarama hızı", "Scan rate"));
                let sc = self.settings["scan"].as_str().unwrap_or("4k").to_string();
                let us = self.settings["scan_us"].as_f64().unwrap_or(0.0);
                ui.label(format!("{} kHz{}", sc.trim_end_matches('k'), if us > 0.0 { format!("  ·  {us:.0} µs / {}", self.t("tur", "pass")) } else { String::new() }));
                ui.end_row();
            }
        });
        ui.add_space(14.0);
        if ui.button(self.t("Saati şimdi eşitle", "Set the clock now")).clicked() {
            self.be.send(Tag::Clock, json!({"cmd": "clock"}));
        }
        if self.info["daemon"] != json!(true) {
            ui.add_space(10.0);
            ui.label(RichText::new(self.t(
                "aulad çalışmıyor: Quill klavyeyle doğrudan konuşuyor. Saat, müzik ve Claude sayfası için aulad'ı çalıştırın (systemctl --user enable --now aulad).",
                "aulad is not running: Quill talks to the keyboard directly. Run aulad for the clock, music and Claude page (systemctl --user enable --now aulad).")).weak());
        }
    }

    fn page_lighting(&mut self, ui: &mut egui::Ui) {
        if !self.cable() && !self.radio() {
            ui.label(self.t("Klavye bağlı değil.", "Keyboard not connected."));
            return;
        }
        ui.columns(2, |cols| {
            let ui = &mut cols[0];
            ui.strong(self.t("Işık modu", "Lighting mode"));
            if self.radio() {
                ui.label(RichText::new(self.t("Mod listesi kablo gerektirir.", "The mode list needs the cable.")).weak());
            } else if let Some(list) = self.modes["modes"].as_array().cloned() {
                let cur = self.status["mode"].as_u64().or(self.modes["current"].as_u64());
                egui::ScrollArea::vertical().max_height(360.0).id_salt("modes").show(ui, |ui| {
                    for m in &list {
                        if m["kind"] == "empty" {
                            continue;
                        }
                        let id = m["id"].as_u64().unwrap_or(0);
                        let kind = text::mode_kind(m["kind"].as_str().unwrap_or(""), self.lang);
                        let name = m["name"].as_str().unwrap_or("?");
                        let label = if kind.is_empty() { name.to_string() } else { format!("{name}   ({kind})") };
                        if ui.selectable_label(cur == Some(id), label).clicked() && cur != Some(id) {
                            self.be.send(Tag::Select, json!({"cmd": "select", "mode": id}));
                        }
                    }
                });
            } else {
                ui.spinner();
            }

            let ui = &mut cols[1];
            ui.strong(self.t("Renk", "Colour"));
            ui.horizontal(|ui| {
                ui.color_edit_button_srgb(&mut self.rgb);
                ui.label(rgb_hex(self.rgb));
                if ui.button(self.t("Uygula", "Apply")).clicked() {
                    self.be.send(Tag::Colour, json!({"cmd": "color", "hex": rgb_hex(self.rgb)}));
                }
            });
            if ui.button(self.t("Efektin kendi renkleri", "The effect's own colours")).clicked() {
                self.be.send(Tag::Colour, json!({"cmd": "color", "own": true}));
            }
            ui.add_space(14.0);
            if self.settings_ok() {
                ui.strong(self.t("Arka ışık", "Backlight"));
                let r = ui.add(egui::Slider::new(&mut self.brightness, 0..=5).text(self.lang.t("parlaklık", "brightness")));
                if r.drag_stopped() || (r.changed() && !r.dragged()) {
                    self.change(json!({"brightness": self.brightness}));
                }
                let r = ui.add(egui::Slider::new(&mut self.speed, 0..=5).text(self.lang.t("hız", "speed")));
                if r.drag_stopped() || (r.changed() && !r.dragged()) {
                    self.change(json!({"speed": self.speed}));
                }
                let mut music = self.settings["music"].as_bool().unwrap_or(false);
                if ui.checkbox(&mut music, self.t("Müzik modu (ışık kapağın rengini alır)", "Music mode (backlight takes the cover's colour)")).changed() {
                    self.change(json!({"music": music}));
                }
            }
        });
    }

    fn page_custom(&mut self, ui: &mut egui::Ui) {
        if !self.cable() {
            ui.label(self.t("Özel modlar kablo gerektirir.", "Custom modes need the cable."));
            return;
        }
        if self.modes.is_null() {
            ui.spinner();
            return;
        }
        let nslots = self.modes["custom_slots"].as_u64().unwrap_or(16).clamp(1, 16) as u8;
        let saved = self.modes["custom"][self.slot.to_string()].clone();
        if self.draft_of.as_ref().is_none_or(|(s, d)| *s != self.slot || *d != saved) {
            self.draft = Draft::from_json(&saved);
            self.draft_of = Some((self.slot, saved.clone()));
        }
        ui.horizontal_wrapped(|ui| {
            ui.label(self.t("Yuva", "Slot"));
            for s in 0..nslots {
                let d = &self.modes["custom"][s.to_string()];
                let name = d["name"].as_str().filter(|n| !n.is_empty()).map(str::to_string)
                    .unwrap_or_else(|| if d.is_null() { "—".into() } else { format!("{}", s + 1) });
                if ui.selectable_label(self.slot == s, format!("{} {}", s + 1, if d.is_null() { "·".to_string() } else { name })).clicked() {
                    self.slot = s;
                }
            }
        });
        ui.separator();
        let l = self.lang;
        let d = &mut self.draft;
        egui::Grid::new("custom").num_columns(2).spacing([18.0, 8.0]).show(ui, |ui| {
            ui.label(l.t("Ad", "Name"));
            let r = ui.add(egui::TextEdit::singleline(&mut d.name).desired_width(220.0).hint_text(l.t("en fazla 23 bayt", "23 bytes at most")));
            if r.changed() {
                while d.name.len() > 23 {
                    d.name.pop();
                }
            }
            ui.end_row();

            ui.label(l.t("Desen", "Pattern"));
            egui::ComboBox::from_id_salt("pattern").selected_text(l.t(text::PATTERNS[d.pattern].1, text::PATTERNS[d.pattern].2)).show_ui(ui, |ui| {
                for (i, p) in text::PATTERNS.iter().enumerate() {
                    ui.selectable_value(&mut d.pattern, i, l.t(p.1, p.2));
                }
            });
            ui.end_row();

            ui.label(l.t("Renkler", "Colours"));
            egui::ComboBox::from_id_salt("colourmode").selected_text(l.t(text::COLOURS[d.colour].1, text::COLOURS[d.colour].2)).show_ui(ui, |ui| {
                for (i, p) in text::COLOURS.iter().enumerate() {
                    ui.selectable_value(&mut d.colour, i, l.t(p.1, p.2));
                }
            });
            ui.end_row();

            ui.label(l.t("Palet", "Palette"));
            ui.horizontal(|ui| {
                for c in d.palette.iter_mut() {
                    ui.color_edit_button_srgb(c);
                }
            });
            ui.end_row();

            ui.label(l.t("Hız", "Speed"));
            ui.add(egui::Slider::new(&mut d.speed, 1..=255));
            ui.end_row();
            ui.label(l.t("Ölçek", "Scale"));
            ui.add(egui::Slider::new(&mut d.scale, 1..=255));
            ui.end_row();
            ui.label(l.t("En düşük parlaklık", "Floor"));
            ui.add(egui::Slider::new(&mut d.floor, 0..=255));
            ui.end_row();

            ui.label(l.t("Yön", "Direction"));
            ui.horizontal(|ui| {
                ui.checkbox(&mut d.reverse, l.t("ters", "reverse"));
                ui.checkbox(&mut d.mirror_x, l.t("yatay ayna", "mirror x"));
                ui.checkbox(&mut d.mirror_y, l.t("dikey ayna", "mirror y"));
                ui.checkbox(&mut d.invert, l.t("tersine çevir", "invert"));
            });
            ui.end_row();

            ui.label(l.t("Tuşa basınca", "On key press"));
            egui::ComboBox::from_id_salt("keys").selected_text(l.t(text::REACTIONS[d.keys].1, text::REACTIONS[d.keys].2)).show_ui(ui, |ui| {
                for (i, p) in text::REACTIONS.iter().enumerate() {
                    ui.selectable_value(&mut d.keys, i, l.t(p.1, p.2));
                }
            });
            ui.end_row();
        });
        ui.add_space(10.0);
        let busy = self.be.busy();
        let changed = Draft::from_json(&saved) != self.draft || saved.is_null();
        ui.horizontal(|ui| {
            if ui.add_enabled(!busy && changed, egui::Button::new(self.t("Yuvaya kaydet", "Save to slot"))).clicked() {
                let s = self.slot;
                self.be.send(Tag::CustomSet(s), json!({"cmd": "custom_set", "slot": s, "data": self.draft.to_json()}));
            }
            if ui.add_enabled(!busy && !saved.is_null(), egui::Button::new(self.t("Sil", "Delete"))).clicked() {
                self.confirm = Some(Confirm::Delete(self.slot));
            }
            // the mode that shows this slot, if the firmware lists one
            let mode = self.modes["modes"].as_array().and_then(|l| l.iter().find(|m| m["slot"].as_u64() == Some(self.slot as u64))).and_then(|m| m["id"].as_u64());
            if let Some(id) = mode {
                if ui.add_enabled(!saved.is_null(), egui::Button::new(self.t("Bu modu aç", "Switch to this mode"))).clicked() {
                    self.be.send(Tag::Select, json!({"cmd": "select", "mode": id}));
                }
            }
            if ui.add_enabled(!busy, egui::Button::new(self.t("Yedekten geri yükle", "Restore the backup"))).on_hover_text(self.t(
                "~/.config/aula-f75max/custom-modes.json içindeki yuvaları klavyeye yazar (flash yuvaları siler).",
                "Writes the slots saved in ~/.config/aula-f75max/custom-modes.json back (a flash empties them).")).clicked() {
                self.be.send(Tag::CustomRestore, json!({"cmd": "custom_restore"}));
            }
            if busy {
                ui.spinner();
            }
        });
    }

    fn page_keyboard(&mut self, ui: &mut egui::Ui) {
        if !self.settings_ok() {
            ui.label(match self.settings["error"].as_str() {
                Some(e) => format!("{}: {e}", self.t("Ayarlar okunamadı", "Settings could not be read")),
                None => self.t("Klavye bağlı değil.", "Keyboard not connected.").to_string(),
            });
            return;
        }
        let st = self.settings.clone();
        egui::Grid::new("kb").num_columns(2).spacing([24.0, 12.0]).show(ui, |ui| {
            ui.label("Debounce");
            ui.horizontal(|ui| {
                let r = ui.add(egui::Slider::new(&mut self.debounce, 1..=30).show_value(false));
                let txt = if self.debounce == 1 {
                    self.t("anında", "instant").to_string()
                } else {
                    let scan = st["scan_us"].as_f64().unwrap_or(0.0);
                    let ms = (self.debounce as f64 - 1.0) * scan / 1000.0;
                    format!("{} {}{}", self.debounce, self.t("tur", "passes"), if scan > 0.0 { format!(" ≈ {ms:.1} ms") } else { String::new() })
                };
                ui.label(txt);
                if r.drag_stopped() || (r.changed() && !r.dragged()) {
                    self.change(json!({"debounce": self.debounce}));
                }
            });
            ui.end_row();

            ui.label("SOCD");
            let mut socd = st["socd"].as_bool().unwrap_or(false);
            if ui.checkbox(&mut socd, self.t("son basılan yön kazanır", "last pressed direction wins")).changed() {
                self.change(json!({"socd": socd}));
            }
            ui.end_row();

            ui.label("Rapid trigger");
            let mut rt = st["rt"].as_u64().unwrap_or(0).min(6) as usize;
            let l = self.lang;
            let before = rt;
            egui::ComboBox::from_id_salt("rt").selected_text(l.t(text::RT[rt].0, text::RT[rt].1)).show_ui(ui, |ui| {
                for (i, r) in text::RT.iter().enumerate() {
                    ui.selectable_value(&mut rt, i, l.t(r.0, r.1));
                }
            });
            if rt != before {
                self.change(json!({"rt": rt}));
            }
            ui.end_row();

            if !self.radio() {
                ui.label(self.t("Tarama hızı", "Scan rate"));
                ui.vertical(|ui| {
                    let cur = st["scan"].as_str().unwrap_or("4k").to_string();
                    ui.horizontal(|ui| {
                        for k in ["4k", "8k", "12k"] {
                            if ui.selectable_label(cur == k, format!("{} kHz", k.trim_end_matches('k'))).clicked() && cur != k {
                                if k == "12k" {
                                    self.confirm = Some(Confirm::Scan(k.into()));
                                } else {
                                    self.change(json!({"scan": k}));
                                }
                            }
                        }
                    });
                    ui.label(RichText::new(self.t(
                        "8 kHz: ışıklar ve ekran açık. 12 kHz: ışıklar kapanır. Klavye her takılışta 4 kHz ile başlar (firmware v98+).",
                        "8 kHz: LEDs and screen stay on. 12 kHz: LEDs go off. The keyboard starts at 4 kHz on every plug-in (firmware v98+).")).small().weak());
                    let mut on_plug = self.prefs["scan_on_plug"].as_str().map(str::to_string);
                    let mut want = on_plug.is_some();
                    let lbl = self.t("Takınca bu hızı aulad yeniden uygulasın", "Let aulad set this rate again on every plug-in");
                    if ui.checkbox(&mut want, lbl).changed() {
                        if want {
                            let k = if cur == "4k" { "8k".to_string() } else { cur.clone() };
                            self.confirm = Some(Confirm::ScanOnPlug(k));
                        } else {
                            on_plug = None;
                            self.be.send(Tag::PrefsSet, json!({"cmd": "prefs", "set": {"scan_on_plug": on_plug}}));
                        }
                    }
                    if let Some(k) = &on_plug {
                        ui.label(RichText::new(format!("{}: {} kHz", self.t("açık", "on"), k.trim_end_matches('k'))).small().weak());
                    }
                });
                ui.end_row();
            }

            ui.label(self.t("Bağlantı", "Connection"));
            ui.vertical(|ui| {
                let cur = st["connection"].as_str().unwrap_or("switch").to_string();
                ui.horizontal(|ui| {
                    for (id, tr, en) in text::CONN {
                        if ui.selectable_label(cur == id, self.lang.t(tr, en)).clicked() && cur != id {
                            self.confirm = Some(Confirm::Connection(id.into()));
                        }
                    }
                });
                let now = text::connection_now(st["connection_now"].as_str().unwrap_or("?"), self.lang);
                let sw = text::connection_now(st["switch"].as_str().unwrap_or("?"), self.lang);
                ui.label(RichText::new(format!("{}: {now}   ·   switch: {sw}", self.t("şu an", "now"))).small().weak());
            });
            ui.end_row();
        });
        if st["pending"].as_bool() == Some(true) {
            ui.label(RichText::new(self.t("Klavye değişikliği kaydediyor…", "The keyboard is saving the change…")).weak());
        }
    }

    fn page_performance(&mut self, ui: &mut egui::Ui) {
        if !self.cable() {
            ui.label(self.t("Ölçümler kablo gerektirir.", "Measurements need the cable."));
            return;
        }
        ui.strong(self.t("Tuş gecikmesi (basıştan USB raporuna)", "Key latency (key press to USB report)"));
        let lat = self.settings["latency"].clone();
        if lat["keys"].as_u64().unwrap_or(0) == 0 {
            ui.label(self.t("Ölçmek için yazmaya başlayın.", "Start typing to measure."));
        } else {
            let ms = |k: &str| lat[k].as_f64().unwrap_or(0.0) / 1000.0;
            ui.label(format!("{}: {}   ·   {} {:.2} ms   ·   {} {:.2} ms   ·   {} {:.2} ms",
                self.t("tuş", "keys"), lat["keys"], self.t("ortalama", "avg"), ms("avg_us"),
                self.t("en iyi", "best"), ms("min_us"), self.t("en kötü", "worst"), ms("max_us")));
            let hist: Vec<f32> = lat["hist"].as_array().map(|a| a.iter().map(|v| v.as_f64().unwrap_or(0.0) as f32).collect()).unwrap_or_default();
            bars(ui, &hist, &text::LAT_BUCKETS, "ms");
        }
        if ui.button(self.t("Gecikme ölçümünü sıfırla", "Reset the latency test")).clicked() {
            self.change(json!({"latency_reset": true}));
        }
        ui.add_space(16.0);
        ui.separator();
        ui.horizontal(|ui| {
            ui.strong(self.t("İşlemci (LED / tarama kesmesi)", "CPU (LED / key scan interrupt)"));
            let live = self.lang.t("canlı", "live");
            ui.checkbox(&mut self.cpu_live, live);
            if ui.small_button(self.t("Yeni pencere", "New window")).on_hover_text(self.t("Sayaçları sıfırlar", "Resets the counters")).clicked() {
                self.be.send(Tag::CpuReset, json!({"cmd": "cpu", "reset": true}));
            }
        });
        let c = self.cpu.clone();
        if c["ok"].as_bool() != Some(true) {
            ui.label(RichText::new(c["error"].as_str().unwrap_or("…")).weak());
            return;
        }
        let load = c["irq_load"].as_f64().unwrap_or(0.0);
        ui.add(egui::ProgressBar::new((load / 100.0) as f32).desired_width(320.0).text(format!("{} %{load:.1}", self.t("kesme yükü", "interrupt load"))));
        egui::Grid::new("cpu").num_columns(2).spacing([24.0, 6.0]).show(ui, |ui| {
            ui.label(self.t("Kesme / saniye", "Interrupts / s"));
            ui.label(format!("{}", c["irq_per_s"]));
            ui.end_row();
            ui.label(self.t("Kesme süresi (ort. / en çok)", "Interrupt time (avg / max)"));
            ui.label(format!("{} µs / {} µs", c["irq_avg_us"], c["irq_max_us"]));
            ui.end_row();
            ui.label(self.t("Tarama turu / saniye", "Scan passes / s"));
            ui.label(format!("{}  ({} µs)", c["scan_per_s"], c["scan_avg_us"]));
            ui.end_row();
            ui.label(self.t("Atlanan tick (v102)", "Skipped ticks (v102)"));
            ui.label(format!("{}", c["skips"]));
            ui.end_row();
            ui.label(self.t("Pencere", "Window"));
            ui.label(format!("{:.1} s", c["window_us"].as_f64().unwrap_or(0.0) / 1e6));
            ui.end_row();
        });
    }

    fn page_app(&mut self, ui: &mut egui::Ui) {
        let i = self.info.clone();
        let yes = |b: &Value| if b.as_bool() == Some(true) { self.t("evet", "yes") } else { self.t("hayır", "no") };
        egui::Grid::new("app").num_columns(2).spacing([24.0, 8.0]).show(ui, |ui| {
            ui.label(self.t("Sürüm", "Version"));
            ui.label(format!("quill {}  ·  aulad {}", env!("CARGO_PKG_VERSION"), i["version"].as_str().unwrap_or("?")));
            ui.end_row();
            ui.label(self.t("aulad servisi çalışıyor", "aulad service running"));
            ui.label(yes(&i["daemon"]));
            ui.end_row();
            ui.label(self.t("Kablo", "Cable"));
            ui.label(yes(&i["cable"]));
            ui.end_row();
            ui.label(self.t("2.4G alıcı", "2.4G receiver"));
            ui.label(yes(&i["dongle"]));
            ui.end_row();
            ui.label(self.t("Flash kilidi", "Flash lock"));
            ui.label(yes(&i["flash_lock"]));
            ui.end_row();
            ui.label(self.t("ROM önyükleyici", "ROM bootloader"));
            ui.label(yes(&i["rom_mode"]));
            ui.end_row();
        });
        ui.add_space(14.0);
        ui.label(RichText::new(self.t(
            "Quill firmware yazmaz ve klavyeyi ROM moduna sokmaz. Yalnızca Quill'in ayar komutlarını gönderir (D0 D1 D2 DF E2 E3 E4 E5 E9 EC); \
             flash kilidi ya da ROM modundaki klavye görünürken hiçbir şey göndermez. Flash için tools/flash_guard.py kullanılır.",
            "Quill never writes firmware or puts the keyboard into ROM mode. It only sends Quill's settings commands (D0 D1 D2 DF E2 E3 E4 E5 E9 EC) \
             and sends nothing while the flash lock or a keyboard in ROM mode is there. Flashing stays with tools/flash_guard.py.")).weak());
    }

    fn confirm_dialog(&mut self, ctx: &egui::Context) {
        let Some(c) = &self.confirm else { return };
        let (title, body) = match c {
            Confirm::Connection(id) => (
                self.t("Bağlantı değişsin mi?", "Change the connection?").to_string(),
                format!("{} {}. {}", self.t("Klavye şuna geçecek:", "The keyboard will switch to:"), text::label(&text::CONN, id, self.lang),
                    self.t("Kablodan ayrılırsa bu pencere ayarlara yalnızca 2.4G alıcıyla ulaşabilir. Klavyedeki Ayarlar menüsünden geri alınabilir.",
                        "If it leaves the cable, this window can reach it only through the 2.4G receiver. The keyboard's own Settings menu can undo it."))),
            Confirm::Scan(_) => (
                self.t("12 kHz'e geçilsin mi?", "Switch to 12 kHz?").to_string(),
                self.t("12 kHz'de ışıklar kapanır ve ekran yalnızca bir şey değişince çizilir. Çıkarıp takınca 4 kHz'e döner.",
                    "At 12 kHz the LEDs go off and the screen is drawn only when something changes. Unplugging brings back 4 kHz.").to_string()),
            Confirm::Delete(s) => (
                format!("{} {}?", self.t("Yuva silinsin mi:", "Delete slot"), s + 1),
                self.t("Bu yuvadaki özel mod klavyeden ve yedekten silinir.", "The custom mode in this slot is removed from the keyboard and the backup.").to_string()),
            Confirm::ScanOnPlug(k) => (
                self.t("Takınca yeniden uygulansın mı?", "Set it again on every plug-in?").to_string(),
                format!("{} {} kHz. {}", self.t("aulad, klavye kabloyla her göründüğünde 30 saniye sonra tarama hızını şuna getirecek:",
                    "Each time the keyboard appears on the cable, aulad will set the scan rate after 30 seconds to:"), k.trim_end_matches('k'),
                    self.t("Firmware bunu bilerek kaydetmiyor; bir sorun çıkarsa bu kutuyu kapatın. Flash'tan sonraki 10 dakika uygulanmaz.",
                        "The firmware does not save it on purpose; if anything goes wrong, turn this off. It is skipped for 10 minutes after a flash."))),
        };
        let mut answer = None;
        egui::Modal::new(egui::Id::unique("quill-confirm")).show(ctx, |ui| {
            ui.set_max_width(380.0);
            ui.heading(title);
            ui.add_space(6.0);
            ui.label(body);
            ui.add_space(10.0);
            ui.horizontal(|ui| {
                if ui.button(self.t("Evet", "Yes")).clicked() {
                    answer = Some(true);
                }
                if ui.button(self.t("Vazgeç", "Cancel")).clicked() {
                    answer = Some(false);
                }
            });
        });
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
}

/// a small bar chart: one bar per bucket, the count over it
fn bars(ui: &mut egui::Ui, v: &[f32], labels: &[&str], unit: &str) {
    let max = v.iter().cloned().fold(1.0, f32::max);
    let w = 44.0;
    let h = 90.0;
    let (rect, _) = ui.allocate_exact_size(egui::vec2(w * v.len() as f32, h + 34.0), egui::Sense::hover());
    let p = ui.painter();
    let col = ui.visuals().selection.bg_fill;
    let txt = ui.visuals().text_color();
    for (i, x) in v.iter().enumerate() {
        let left = rect.left() + i as f32 * w + 4.0;
        let bh = (x / max) * h;
        let r = egui::Rect::from_min_max(egui::pos2(left, rect.top() + 14.0 + h - bh), egui::pos2(left + w - 8.0, rect.top() + 14.0 + h));
        p.rect_filled(r, 2.0, col);
        p.text(egui::pos2(left + (w - 8.0) / 2.0, r.top() - 2.0), egui::Align2::CENTER_BOTTOM, format!("{x}"), egui::FontId::proportional(11.0), txt);
        if let Some(l) = labels.get(i) {
            p.text(egui::pos2(left + (w - 8.0) / 2.0, rect.top() + 18.0 + h), egui::Align2::CENTER_TOP, *l, egui::FontId::proportional(11.0), txt);
        }
    }
    p.text(egui::pos2(rect.right() + 4.0, rect.top() + 18.0 + h), egui::Align2::LEFT_TOP, unit, egui::FontId::proportional(11.0), txt);
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        self.take();
        self.poll();
        let ctx = ui.ctx().clone();
        ctx.request_repaint_after(Duration::from_millis(250));

        egui::Panel::top("top").show(ui, |ui| {
            ui.add_space(6.0);
            self.header(ui);
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                let pages = [
                    (Page::Status, self.t("Durum", "Status")),
                    (Page::Lighting, self.t("Işık", "Lighting")),
                    (Page::Custom, self.t("Özel modlar", "Custom modes")),
                    (Page::Keyboard, self.t("Klavye", "Keyboard")),
                    (Page::Performance, self.t("Performans", "Performance")),
                    (Page::App, self.t("Uygulama", "App")),
                ];
                for (p, name) in pages {
                    ui.selectable_value(&mut self.page, p, name);
                }
            });
            ui.add_space(4.0);
        });
        egui::Panel::bottom("bottom").show(ui, |ui| {
            ui.horizontal(|ui| {
                if let Some((m, err, at)) = &self.note {
                    if at.elapsed() < Duration::from_secs(6) {
                        let c = if *err { Color32::from_rgb(0xd0, 0x50, 0x40) } else { ui.visuals().weak_text_color() };
                        ui.label(RichText::new(m.as_str()).color(c));
                    }
                }
                if self.be.busy() {
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| { ui.spinner(); });
                }
            });
        });
        egui::CentralPanel::default().show(ui, |ui| {
            egui::ScrollArea::vertical().show(ui, |ui| match self.page {
                Page::Status => self.page_status(ui),
                Page::Lighting => self.page_lighting(ui),
                Page::Custom => self.page_custom(ui),
                Page::Keyboard => self.page_keyboard(ui),
                Page::Performance => self.page_performance(ui),
                Page::App => self.page_app(ui),
            });
        });
        self.confirm_dialog(&ctx);
    }
}
