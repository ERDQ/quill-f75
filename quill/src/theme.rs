//! Look of the window: the type scale and grouped-settings layout of F75 Studio (elibosley/aula-f75-max,
//! ui/hardware.css "settings-window refinement"), redrawn with egui. The default colours are Catppuccin Macchiato
//! (MIT) with Peach as the accent; Studio's own light and dark palettes can be picked in Settings.
//! Text is Maple Mono NF CN ExtraBold, read from the fonts installed on the system (it is not bundled: the CN
//! build is large). Without it the window falls back to Inter (SIL Open Font License, assets/Inter-OFL.txt).

use eframe::egui::{
    self, epaint::text::VariationCoords, vec2, Align, Color32, CornerRadius, FontData, FontDefinitions, FontFamily,
    FontId, FontTweak, Frame, Layout, Margin, Pos2, Rect, Response, RichText, Sense, Shape, Stroke, StrokeKind, Theme,
    Ui, Vec2, Visuals, Widget,
};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, OnceLock};

/// one appearance: the Studio CSS variables
#[derive(Clone, Copy)]
pub struct Pal {
    pub bg: Color32,
    pub surface: Color32,
    pub raised: Color32,
    pub hover: Color32,
    pub line: Color32,
    pub control_line: Color32,
    pub text: Color32,
    pub muted: Color32,
    pub accent: Color32,
    pub on_accent: Color32,
    pub danger: Color32,
    pub danger_bg: Color32,
    pub ok: Color32,
    pub warn_bg: Color32,
    pub warn_text: Color32,
}

const fn hex(c: u32) -> Color32 {
    Color32::from_rgb((c >> 16) as u8, (c >> 8) as u8, c as u8)
}

pub const LIGHT: Pal = Pal {
    bg: hex(0xf5f5f7),
    surface: hex(0xffffff),
    raised: hex(0xf2f2f4),
    hover: hex(0xe7e7eb),
    line: hex(0xd6d6dc),
    control_line: hex(0x8b8b96),
    text: hex(0x202024),
    muted: hex(0x606069),
    accent: hex(0x0867d2),
    on_accent: hex(0xffffff),
    danger: hex(0xa82e35),
    danger_bg: hex(0xfbe5e3),
    ok: hex(0x24834b),
    warn_bg: hex(0xf1e8d3),
    warn_text: hex(0x644715),
};

pub const DARK: Pal = Pal {
    bg: hex(0x202023),
    surface: hex(0x2b2b2f),
    raised: hex(0x35353b),
    hover: hex(0x414148),
    line: hex(0x494950),
    control_line: hex(0x85858f),
    text: hex(0xf5f5f7),
    muted: hex(0xb5b5bf),
    accent: hex(0x64acff),
    on_accent: hex(0x10243c),
    danger: hex(0xffb5ad),
    danger_bg: hex(0x4b302d),
    ok: hex(0x4cc38a),
    warn_bg: hex(0x3a4030),
    warn_text: hex(0xf0ddb0),
};

/// Catppuccin Macchiato, accent Peach (https://catppuccin.com/palette)
pub const MACCHIATO: Pal = Pal {
    bg: hex(0x1e2030),           // mantle
    surface: hex(0x24273a),      // base
    raised: hex(0x363a4f),       // surface0
    hover: hex(0x494d64),        // surface1
    line: hex(0x363a4f),         // surface0
    control_line: hex(0x6e738d), // overlay0
    text: hex(0xcad3f5),         // text
    muted: hex(0xa5adcb),        // subtext0
    accent: hex(0xf5a97f),       // peach
    on_accent: hex(0x181926),    // crust
    danger: hex(0xed8796),       // red
    danger_bg: hex(0x3d3145),    // base with a little red
    ok: hex(0xa6da95),           // green
    warn_bg: hex(0x3c3c45),      // base with a little yellow
    warn_text: hex(0xeed49f),    // yellow
};

/// the dark half of the window is Macchiato (true) or Studio dark (false)
static MACCHIATO_ON: AtomicBool = AtomicBool::new(true);

fn pal_of(dark: bool) -> Pal {
    match (dark, MACCHIATO_ON.load(Ordering::Relaxed)) {
        (false, _) => LIGHT,
        (true, true) => MACCHIATO,
        (true, false) => DARK,
    }
}

pub fn pal(ui: &Ui) -> Pal {
    pal_of(ui.visuals().dark_mode)
}

/// the palette in use, outside a Ui
pub fn current(ctx: &egui::Context) -> Pal {
    pal_of(ctx.global_style().visuals.dark_mode)
}

/// "macchiato" (also the default), "light" or "dark"
pub fn set_look(ctx: &egui::Context, look: &str) {
    let mac = !matches!(look, "light" | "dark");
    MACCHIATO_ON.store(mac, Ordering::Relaxed);
    ctx.set_visuals_of(Theme::Dark, visuals(Theme::Dark, pal_of(true)));
    ctx.set_theme(if look == "light" { egui::ThemePreference::Light } else { egui::ThemePreference::Dark });
}

const MAPLE: &str = "Maple Mono NF CN";

/// the font file in use and its name, for Settings
static FONT: OnceLock<(String, Option<PathBuf>)> = OnceLock::new();

pub fn font_in_use() -> &'static (String, Option<PathBuf>) {
    FONT.get_or_init(|| match find_maple() {
        Some(p) => (format!("{MAPLE} ExtraBold"), Some(p)),
        None => ("Inter (Maple Mono NF CN ExtraBold is not installed)".into(), None),
    })
}

/// QUILL_FONT=/path/to/font.ttf wins; then fontconfig; then a look through the usual font folders
fn find_maple() -> Option<PathBuf> {
    if let Some(p) = std::env::var_os("QUILL_FONT").map(PathBuf::from) {
        if p.is_file() {
            return Some(p);
        }
    }
    let out = std::process::Command::new("fc-match")
        .args(["-f", "%{family}\t%{style}\t%{file}", &format!("{MAPLE}:style=ExtraBold")])
        .output();
    if let Ok(o) = out {
        let s = String::from_utf8_lossy(&o.stdout).to_string();
        let mut it = s.splitn(3, '\t');
        if let (Some(fam), Some(style), Some(file)) = (it.next(), it.next(), it.next()) {
            // fc-match always answers with some font: take it only if it is really the one asked for
            let fam_ok = fam.split(',').any(|f| f.trim() == MAPLE);
            let style_ok = style.split(',').any(|s| s.trim().eq_ignore_ascii_case("ExtraBold"));
            if fam_ok && style_ok && Path::new(file).is_file() {
                return Some(PathBuf::from(file));
            }
        }
    }
    let mut dirs = vec![PathBuf::from("/usr/share/fonts"), PathBuf::from("/usr/local/share/fonts")];
    if let Some(h) = std::env::var_os("HOME").map(PathBuf::from) {
        dirs.insert(0, h.join(".fonts"));
        dirs.insert(0, h.join(".local/share/fonts"));
    }
    if let Some(d) = std::env::var_os("XDG_DATA_HOME").map(PathBuf::from) {
        dirs.insert(0, d.join("fonts"));
    }
    dirs.iter().find_map(|d| scan(d, 0))
}

fn scan(dir: &Path, depth: u32) -> Option<PathBuf> {
    if depth > 4 {
        return None;
    }
    let mut subdirs = Vec::new();
    for e in std::fs::read_dir(dir).ok()?.flatten() {
        let p = e.path();
        if p.is_dir() {
            subdirs.push(p);
            continue;
        }
        let name: String = p.file_name()?.to_string_lossy().to_lowercase().chars().filter(|c| c.is_ascii_alphanumeric() || *c == '.').collect();
        // MapleMono-NF-CN-ExtraBold.ttf (not the italic, not the plain or NF-only builds)
        if name.starts_with("maplemononfcnextrabold.") && (name.ends_with(".ttf") || name.ends_with(".otf")) {
            return Some(p);
        }
    }
    subdirs.iter().find_map(|d| scan(d, depth + 1))
}

pub fn semibold() -> FontFamily {
    FontFamily::Name("semibold".into())
}

pub fn install(ctx: &egui::Context) {
    static INTER: &[u8] = include_bytes!("../assets/InterVariable.ttf");
    let mut fonts = FontDefinitions::default();
    let weight = |w: f32| FontTweak { coords: VariationCoords::new([(b"wght", w)]), ..Default::default() };
    fonts.font_data.insert("inter".into(), Arc::new(FontData::from_static(INTER).tweak(weight(450.0))));
    fonts.font_data.insert("inter-semibold".into(), Arc::new(FontData::from_static(INTER).tweak(weight(620.0))));
    let maple = font_in_use().1.as_ref().and_then(|p| std::fs::read(p).ok());
    if maple.is_none() && font_in_use().1.is_some() {
        eprintln!("quill: could not read {}, using Inter", font_in_use().1.as_ref().unwrap().display());
    }
    // the first font of a family that has a glyph draws it: Maple Mono (one weight for everything) when it is
    // installed, then Inter, then egui's own fonts for the few symbols neither has
    let mut base = fonts.families[&FontFamily::Proportional].clone();
    let (body, heads): (Vec<String>, Vec<String>) = if let Some(bytes) = maple {
        fonts.font_data.insert("maple".into(), Arc::new(FontData::from_owned(bytes)));
        (vec!["maple".into(), "inter".into()], vec!["maple".into(), "inter-semibold".into()])
    } else {
        (vec!["inter".into()], vec!["inter-semibold".into()])
    };
    let with = |first: &[String], rest: &[String]| first.iter().chain(rest).cloned().collect::<Vec<_>>();
    fonts.families.insert(semibold(), with(&heads, &base));
    let mono = fonts.families[&FontFamily::Monospace].clone();
    fonts.families.insert(FontFamily::Monospace, with(&body, &mono));
    base = with(&body, &base);
    fonts.families.insert(FontFamily::Proportional, base);
    ctx.set_fonts(fonts);

    for (theme, p) in [(Theme::Light, LIGHT), (Theme::Dark, pal_of(true))] {
        ctx.set_visuals_of(theme, visuals(theme, p));
        ctx.style_mut_of(theme, |s| {
            use egui::TextStyle::*;
            s.text_styles = [
                (Small, FontId::proportional(11.0)),
                (Body, FontId::proportional(13.0)),
                (Button, FontId::proportional(12.5)),
                (Monospace, FontId::monospace(12.0)),
                (Heading, FontId::new(25.0, semibold())),
            ]
            .into();
            s.spacing.item_spacing = vec2(8.0, 6.0);
            s.spacing.button_padding = vec2(11.0, 5.0);
            s.spacing.interact_size = vec2(28.0, 26.0);
            s.spacing.slider_width = 220.0;
            s.spacing.slider_rail_height = 4.0;
            s.spacing.combo_width = 200.0;
            s.spacing.scroll.bar_width = 8.0;
            s.spacing.scroll.floating = true;
        });
    }
    ctx.set_theme(egui::ThemePreference::Dark); // Macchiato until the saved choice is read
}

fn visuals(theme: Theme, p: Pal) -> Visuals {
    let mut v = if theme == Theme::Dark { Visuals::dark() } else { Visuals::light() };
    v.override_text_color = Some(p.text);
    v.panel_fill = p.bg;
    v.window_fill = p.surface;
    v.window_stroke = Stroke::new(1.0, p.line);
    v.window_corner_radius = CornerRadius::same(12);
    v.menu_corner_radius = CornerRadius::same(8);
    v.window_shadow.color = Color32::from_black_alpha(if theme == Theme::Dark { 90 } else { 28 });
    v.popup_shadow.color = v.window_shadow.color;
    v.extreme_bg_color = p.surface; // text fields
    v.faint_bg_color = p.raised;
    v.hyperlink_color = p.accent;
    v.selection.bg_fill = p.accent;
    v.selection.stroke = Stroke::new(1.0, p.on_accent);
    v.slider_trailing_fill = true;
    v.handle_shape = egui::style::HandleShape::Circle;
    v.error_fg_color = p.danger;
    v.warn_fg_color = p.warn_text;

    let r = CornerRadius::same(6);
    let w = &mut v.widgets;
    w.noninteractive.bg_fill = p.surface;
    w.noninteractive.weak_bg_fill = p.surface;
    w.noninteractive.bg_stroke = Stroke::new(1.0, p.line); // separators
    w.noninteractive.fg_stroke = Stroke::new(1.0, p.text);
    w.noninteractive.corner_radius = r;

    w.inactive.bg_fill = p.raised;
    w.inactive.weak_bg_fill = p.surface;
    w.inactive.bg_stroke = Stroke::new(1.0, p.line);
    w.inactive.fg_stroke = Stroke::new(1.0, p.text);
    w.inactive.corner_radius = r;
    w.inactive.expansion = 0.0;

    w.hovered.bg_fill = p.hover;
    w.hovered.weak_bg_fill = p.hover;
    w.hovered.bg_stroke = Stroke::new(1.0, p.control_line);
    w.hovered.fg_stroke = Stroke::new(1.0, p.text);
    w.hovered.corner_radius = r;
    w.hovered.expansion = 0.0;

    w.active.bg_fill = p.hover;
    w.active.weak_bg_fill = p.hover;
    w.active.bg_stroke = Stroke::new(1.0, p.accent);
    w.active.fg_stroke = Stroke::new(1.0, p.text);
    w.active.corner_radius = r;
    w.active.expansion = 0.0;

    w.open = w.active;
    v
}

// ---------------------------------------------------------------------------------------------------- text

pub fn title(s: impl Into<String>) -> RichText {
    RichText::new(s).family(semibold()).size(15.0)
}
pub fn strong(s: impl Into<String>) -> RichText {
    RichText::new(s).family(semibold())
}
pub fn muted(ui: &Ui, s: impl Into<String>) -> RichText {
    RichText::new(s).size(12.0).color(pal(ui).muted)
}
pub fn small(ui: &Ui, s: impl Into<String>) -> RichText {
    RichText::new(s).size(11.0).color(pal(ui).muted)
}

// ---------------------------------------------------------------------------------------------------- blocks

/// a grouped settings card: surface fill, hairline border, 10 px corners
pub fn card<R>(ui: &mut Ui, add: impl FnOnce(&mut Ui) -> R) -> R {
    let p = pal(ui);
    let r = Frame::new()
        .fill(p.surface)
        .stroke(Stroke::new(1.0, p.line))
        .corner_radius(10)
        .inner_margin(Margin { left: 22, right: 22, top: 18, bottom: 18 })
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            add(ui)
        })
        .inner;
    ui.add_space(16.0);
    r
}

/// card heading with an optional line under it
pub fn card_head(ui: &mut Ui, head: &str, note: &str) {
    ui.label(title(head));
    if !note.is_empty() {
        ui.add_space(2.0);
        ui.label(muted(ui, note));
    }
    ui.add_space(4.0);
}

/// one row of a card: label (and note) on the left, the control on the right; rows after the first get a hairline
pub fn row(ui: &mut Ui, first: bool, label: &str, note: &str, control: impl FnOnce(&mut Ui)) {
    let p = pal(ui);
    if !first {
        let x = ui.max_rect().x_range();
        let y = ui.cursor().top();
        ui.painter().hline(x, y, Stroke::new(1.0, p.line));
    }
    ui.add_space(11.0);
    let w = ui.available_width();
    let left = (w * 0.42).clamp(150.0, 260.0);
    ui.horizontal(|ui| {
        ui.allocate_ui_with_layout(vec2(left, 0.0), Layout::top_down(Align::Min), |ui| {
            ui.set_width(left - 12.0);
            ui.add(egui::Label::new(RichText::new(label).size(13.0)).wrap());
            if !note.is_empty() {
                ui.add_space(1.0);
                ui.add(egui::Label::new(small(ui, note)).wrap());
            }
        });
        ui.allocate_ui_with_layout(vec2(ui.available_width(), 0.0), Layout::top_down(Align::Min), |ui| {
            control(ui);
        });
    });
    ui.add_space(11.0);
}

/// coloured note strip (warning / error / info)
pub fn banner(ui: &mut Ui, kind: Kind, head: &str, body: &str) {
    let p = pal(ui);
    let (fill, stroke, fg) = match kind {
        Kind::Danger => (p.danger_bg, p.danger, p.danger),
        Kind::Warn => (p.warn_bg, p.warn_bg, p.warn_text),
        Kind::Info => (p.surface, p.line, p.text),
    };
    Frame::new().fill(fill).stroke(Stroke::new(1.0, stroke)).corner_radius(10).inner_margin(Margin::symmetric(16, 12)).show(
        ui,
        |ui| {
            ui.set_width(ui.available_width());
            ui.label(strong(head).size(13.0).color(fg));
            if !body.is_empty() {
                ui.add_space(2.0);
                ui.add(egui::Label::new(RichText::new(body).size(12.0).color(if kind == Kind::Info { p.muted } else { fg })).wrap());
            }
        },
    );
    ui.add_space(16.0);
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Danger,
    Warn,
    Info,
}

// ---------------------------------------------------------------------------------------------------- controls

/// filled accent button (the one action a card is for)
pub fn primary(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let p = pal(ui);
    let (fill, fg) = if enabled { (p.accent, p.on_accent) } else { (p.raised, p.muted) };
    ui.add_enabled(
        enabled,
        egui::Button::new(strong(text).size(12.5).color(fg)).fill(fill).stroke(Stroke::NONE).corner_radius(6).min_size(vec2(0.0, 30.0)),
    )
}

/// plain button
pub fn button(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let p = pal(ui);
    ui.add_enabled(
        enabled,
        egui::Button::new(RichText::new(text).size(12.5).color(if enabled { p.text } else { p.muted }))
            .fill(p.surface)
            .stroke(Stroke::new(1.0, p.line))
            .corner_radius(6)
            .min_size(vec2(0.0, 30.0)),
    )
}

/// button for a step that removes something
pub fn danger_button(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let p = pal(ui);
    ui.add_enabled(
        enabled,
        egui::Button::new(RichText::new(text).size(12.5).color(if enabled { p.danger } else { p.muted }))
            .fill(p.surface)
            .stroke(Stroke::new(1.0, if enabled { p.danger } else { p.line }))
            .corner_radius(6)
            .min_size(vec2(0.0, 30.0)),
    )
}

/// a row of joined choices; returns the one clicked (if it is not the current one)
pub fn segmented(ui: &mut Ui, id: &str, items: &[&str], current: Option<usize>, enabled: bool) -> Option<usize> {
    let p = pal(ui);
    let font = FontId::proportional(12.5);
    let h = 30.0;
    let texts: Vec<f32> =
        items.iter().map(|s| ui.ctx().fonts_mut(|f| f.layout_no_wrap(s.to_string(), font.clone(), p.text).size().x)).collect();
    // 14 px either side of each label, less when the row is narrow (a wide font such as Maple Mono needs it)
    let room = ui.available_width() - 4.0 - texts.iter().sum::<f32>();
    let pad = (room / (2.0 * items.len() as f32)).clamp(6.0, 14.0);
    let widths: Vec<f32> = texts.iter().map(|w| w + pad * 2.0).collect();
    let total: f32 = widths.iter().sum::<f32>() + 4.0;
    let (rect, _) = ui.allocate_exact_size(vec2(total, h), Sense::hover());
    let painter = ui.painter_at(rect.expand(1.0));
    painter.rect(rect, 7.0, p.raised, Stroke::new(1.0, p.line), StrokeKind::Inside);
    let mut x = rect.left() + 2.0;
    let mut clicked = None;
    for (i, (s, w)) in items.iter().zip(&widths).enumerate() {
        let r = Rect::from_min_size(Pos2::new(x, rect.top() + 2.0), vec2(*w, h - 4.0));
        let resp = ui.interact(r, ui.scope_id().with((id, i)), if enabled { Sense::click() } else { Sense::hover() });
        let on = current == Some(i);
        if on {
            painter.rect_filled(r, 5.0, p.accent);
        } else if resp.hovered() && enabled {
            painter.rect_filled(r, 5.0, p.hover);
        }
        let col = if on { p.on_accent } else if enabled { p.text } else { p.muted };
        let f = if on { FontId::new(12.5, semibold()) } else { font.clone() };
        painter.text(r.center(), egui::Align2::CENTER_CENTER, *s, f, col);
        if resp.clicked() && !on {
            clicked = Some(i);
        }
        x += w;
    }
    clicked
}

/// on / off switch
pub struct Toggle<'a>(pub &'a mut bool);

impl Widget for Toggle<'_> {
    fn ui(self, ui: &mut Ui) -> Response {
        let p = pal(ui);
        let size = vec2(38.0, 22.0);
        let (rect, mut resp) = ui.allocate_exact_size(size, Sense::click());
        if resp.clicked() {
            *self.0 = !*self.0;
            resp.mark_changed();
        }
        let t = ui.ctx().animate_bool_responsive(resp.id, *self.0);
        let off = if resp.hovered() { p.control_line } else { p.line };
        let fill = lerp(off, p.accent, t);
        ui.painter().rect_filled(rect, 11.0, fill);
        let cx = egui::lerp(rect.left() + 11.0..=rect.right() - 11.0, t);
        ui.painter().circle(Pos2::new(cx, rect.center().y), 8.5, Color32::WHITE, Stroke::new(0.5, Color32::from_black_alpha(40)));
        resp.widget_info(|| egui::WidgetInfo::selected(egui::Role::Switch, ui.is_enabled(), *self.0, ""));
        resp
    }
}

pub fn lerp(a: Color32, b: Color32, t: f32) -> Color32 {
    let f = |x: u8, y: u8| (x as f32 + (y as f32 - x as f32) * t).round() as u8;
    Color32::from_rgb(f(a.r(), b.r()), f(a.g(), b.g()), f(a.b(), b.b()))
}

/// small filled dot (status lights)
pub fn dot(ui: &mut Ui, col: Color32, r: f32) {
    let (rect, _) = ui.allocate_exact_size(Vec2::splat(r * 2.0 + 4.0), Sense::hover());
    ui.painter().circle_filled(rect.center(), r, col);
}

/// a bar that fills to `f` (0..1)
pub fn meter(ui: &mut Ui, f: f32, w: f32, col: Color32) {
    let p = pal(ui);
    let (rect, _) = ui.allocate_exact_size(vec2(w, 6.0), Sense::hover());
    ui.painter().rect_filled(rect, 3.0, p.line);
    let mut r = rect;
    r.set_width(rect.width() * f.clamp(0.0, 1.0));
    ui.painter().rect_filled(r, 3.0, col);
}

// ---------------------------------------------------------------------------------------------------- icons

#[derive(Clone, Copy)]
pub enum Icon {
    Overview,
    Lighting,
    Effects,
    Keyboard,
    Performance,
    Settings,
}

/// 18 px line icons, drawn with the painter in the current text colour
pub fn icon(ui: &Ui, rect: Rect, which: Icon, col: Color32) {
    let s = Stroke::new(1.6, col);
    let p = ui.painter();
    let c = rect.center();
    let at = |x: f32, y: f32| Pos2::new(c.x + x, c.y + y);
    match which {
        Icon::Overview => {
            for (x, y) in [(-4.5, -4.5), (4.5, -4.5), (-4.5, 4.5), (4.5, 4.5)] {
                p.rect_stroke(Rect::from_center_size(at(x, y), Vec2::splat(6.0)), 1.5, s, StrokeKind::Middle);
            }
        }
        Icon::Lighting => {
            p.circle_stroke(c, 3.6, s);
            for k in 0..8 {
                let a = k as f32 * std::f32::consts::TAU / 8.0;
                let (sn, cs) = a.sin_cos();
                p.line_segment([at(cs * 6.2, sn * 6.2), at(cs * 8.2, sn * 8.2)], s);
            }
        }
        Icon::Effects => {
            for (dy, ph) in [(-4.0, 0.0), (0.5, 1.2), (5.0, 2.4)] {
                let pts: Vec<Pos2> = (0..=16).map(|i| {
                    let x = -8.0 + i as f32;
                    at(x, dy + (x * 0.55 + ph).sin() * 1.6)
                }).collect();
                p.add(Shape::line(pts, s));
            }
        }
        Icon::Keyboard => {
            p.rect_stroke(Rect::from_center_size(c, vec2(17.0, 11.0)), 2.5, s, StrokeKind::Middle);
            for y in [-2.2, 0.8] {
                for x in [-5.0, -1.7, 1.7, 5.0] {
                    p.circle_filled(at(x, y), 0.9, col);
                }
            }
            p.line_segment([at(-3.5, 3.6), at(3.5, 3.6)], s);
        }
        Icon::Performance => {
            for (x, h) in [(-5.5, 5.0), (-1.8, 9.0), (1.8, 6.5), (5.5, 12.0)] {
                p.line_segment([at(x, 7.0), at(x, 7.0 - h)], Stroke::new(2.2, col));
            }
        }
        Icon::Settings => {
            p.circle_stroke(c, 2.8, s);
            p.circle_stroke(c, 6.4, s);
            for k in 0..6 {
                let a = k as f32 * std::f32::consts::TAU / 6.0;
                let (sn, cs) = a.sin_cos();
                p.line_segment([at(cs * 6.4, sn * 6.4), at(cs * 8.4, sn * 8.4)], Stroke::new(2.4, col));
            }
        }
    }
}
