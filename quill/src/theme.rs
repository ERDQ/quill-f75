//! Look of the window: a quiet, printed-page style built around IBM Plex Serif Medium Italic. Paper and ink colours,
//! sections set apart by hairline rules instead of boxes, one restrained accent, and IBM Plex Mono for figures and
//! small captions. Light and dark follow the desktop unless the user picks one in Settings.
//! Both fonts ship with the window (SIL Open Font License, assets/IBMPlex-OFL.txt).

use eframe::egui::{
    self, vec2, Align, Color32, CornerRadius, FontData, FontDefinitions, FontFamily, FontId, Layout, Pos2, Rect,
    Response, RichText, Sense, Stroke, Theme, Ui, Vec2, Visuals, Widget,
};
use std::sync::Arc;

/// one appearance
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
    pub danger: Color32,
    pub danger_bg: Color32,
    pub ok: Color32,
    pub warn_bg: Color32,
    pub warn_text: Color32,
}

const fn hex(c: u32) -> Color32 {
    Color32::from_rgb((c >> 16) as u8, (c >> 8) as u8, c as u8)
}

/// paper and ink, oxblood accent
pub const LIGHT: Pal = Pal {
    bg: hex(0xf4f0e8),
    surface: hex(0xfaf7f1),
    raised: hex(0xebe6dc),
    hover: hex(0xe3ddd0),
    line: hex(0xd9d2c4),
    control_line: hex(0xa79e8d),
    text: hex(0x221f1a),
    muted: hex(0x6e675b),
    accent: hex(0x8c3a28),
    danger: hex(0xa3291c),
    danger_bg: hex(0xf3e2da),
    ok: hex(0x40704a),
    warn_bg: hex(0xf0e5c9),
    warn_text: hex(0x6b4c14),
};

/// warm charcoal and paper-coloured text, terracotta accent
pub const DARK: Pal = Pal {
    bg: hex(0x1b1a17),
    surface: hex(0x21201c),
    raised: hex(0x2a2823),
    hover: hex(0x33302a),
    line: hex(0x37342d),
    control_line: hex(0x6f685b),
    text: hex(0xebe4d6),
    muted: hex(0xa19989),
    accent: hex(0xd99170),
    danger: hex(0xe8907f),
    danger_bg: hex(0x392420),
    ok: hex(0x9dbf8e),
    warn_bg: hex(0x342b1a),
    warn_text: hex(0xe6cd97),
};

pub fn pal(ui: &Ui) -> Pal {
    if ui.visuals().dark_mode { DARK } else { LIGHT }
}

/// family for headings; the same Medium Italic cut, kept as its own name so headings can change on their own later
pub fn semibold() -> FontFamily {
    FontFamily::Name("semibold".into())
}

/// IBM Plex Mono: figures, readings, small captions
pub fn mono(size: f32) -> FontId {
    FontId::monospace(size)
}

pub fn install(ctx: &egui::Context) {
    static SERIF: &[u8] = include_bytes!("../assets/IBMPlexSerif-MediumItalic.ttf");
    static MONO: &[u8] = include_bytes!("../assets/IBMPlexMono-Regular.ttf");
    let mut fonts = FontDefinitions::default();
    fonts.font_data.insert("plex-serif".into(), Arc::new(FontData::from_static(SERIF)));
    fonts.font_data.insert("plex-mono".into(), Arc::new(FontData::from_static(MONO)));
    // Plex first; egui's own fonts after it for the few symbols Plex lacks
    let prop = fonts.families[&FontFamily::Proportional].clone();
    let mono = fonts.families[&FontFamily::Monospace].clone();
    let with = |first: &str, rest: &[String]| std::iter::once(first.to_string()).chain(rest.iter().cloned()).collect::<Vec<_>>();
    fonts.families.insert(FontFamily::Proportional, with("plex-serif", &prop));
    fonts.families.insert(semibold(), with("plex-serif", &prop));
    fonts.families.insert(FontFamily::Monospace, with("plex-mono", &mono));
    ctx.set_fonts(fonts);

    for (theme, p) in [(Theme::Light, LIGHT), (Theme::Dark, DARK)] {
        ctx.set_visuals_of(theme, visuals(theme, p));
        ctx.style_mut_of(theme, |s| {
            use egui::TextStyle::*;
            s.text_styles = [
                (Small, FontId::proportional(12.5)),
                (Body, FontId::proportional(14.5)),
                (Button, FontId::proportional(14.0)),
                (Monospace, FontId::monospace(12.5)),
                (Heading, FontId::new(34.0, semibold())),
            ]
            .into();
            s.spacing.item_spacing = vec2(8.0, 6.0);
            s.spacing.button_padding = vec2(12.0, 5.0);
            s.spacing.interact_size = vec2(28.0, 28.0);
            s.spacing.slider_width = 220.0;
            s.spacing.slider_rail_height = 2.0;
            s.spacing.combo_width = 200.0;
            s.spacing.scroll.bar_width = 6.0;
            s.spacing.scroll.floating = true;
        });
    }
}

fn visuals(theme: Theme, p: Pal) -> Visuals {
    let mut v = if theme == Theme::Dark { Visuals::dark() } else { Visuals::light() };
    v.override_text_color = Some(p.text);
    v.panel_fill = p.bg;
    v.window_fill = p.surface;
    v.window_stroke = Stroke::new(1.0, p.line);
    v.window_corner_radius = CornerRadius::same(3);
    v.menu_corner_radius = CornerRadius::same(3);
    v.window_shadow.color = Color32::from_black_alpha(if theme == Theme::Dark { 80 } else { 18 });
    v.popup_shadow.color = v.window_shadow.color;
    v.extreme_bg_color = p.surface; // text fields
    v.faint_bg_color = p.raised;
    v.hyperlink_color = p.accent;
    v.selection.bg_fill = lerp(p.bg, p.accent, 0.45);
    v.selection.stroke = Stroke::new(1.0, p.text);
    v.slider_trailing_fill = true;
    v.handle_shape = egui::style::HandleShape::Rect { aspect_ratio: 0.4 };
    v.error_fg_color = p.danger;
    v.warn_fg_color = p.warn_text;
    v.text_cursor.stroke = Stroke::new(1.5, p.accent);

    let r = CornerRadius::same(3);
    let w = &mut v.widgets;
    w.noninteractive.bg_fill = p.bg;
    w.noninteractive.weak_bg_fill = p.bg;
    w.noninteractive.bg_stroke = Stroke::new(1.0, p.line); // separators
    w.noninteractive.fg_stroke = Stroke::new(1.0, p.text);
    w.noninteractive.corner_radius = r;

    w.inactive.bg_fill = p.control_line; // slider rail and handle
    w.inactive.weak_bg_fill = p.surface;
    w.inactive.bg_stroke = Stroke::new(1.0, p.line);
    w.inactive.fg_stroke = Stroke::new(1.0, p.text);
    w.inactive.corner_radius = r;
    w.inactive.expansion = 0.0;

    w.hovered.bg_fill = p.text;
    w.hovered.weak_bg_fill = p.surface;
    w.hovered.bg_stroke = Stroke::new(1.0, p.control_line);
    w.hovered.fg_stroke = Stroke::new(1.0, p.text);
    w.hovered.corner_radius = r;
    w.hovered.expansion = 0.0;

    w.active.bg_fill = p.accent;
    w.active.weak_bg_fill = p.surface;
    w.active.bg_stroke = Stroke::new(1.0, p.accent);
    w.active.fg_stroke = Stroke::new(1.0, p.text);
    w.active.corner_radius = r;
    w.active.expansion = 0.0;

    w.open = w.active;
    v
}

// ---------------------------------------------------------------------------------------------------- text

/// section heading
pub fn title(s: impl Into<String>) -> RichText {
    RichText::new(s).family(semibold()).size(21.0)
}
pub fn strong(s: impl Into<String>) -> RichText {
    RichText::new(s).family(semibold())
}
pub fn muted(ui: &Ui, s: impl Into<String>) -> RichText {
    RichText::new(s).size(13.0).color(pal(ui).muted)
}
/// small caption: Plex Mono capitals, spaced out, like a running head
pub fn small(ui: &Ui, s: impl Into<String>) -> RichText {
    let s: String = s.into();
    RichText::new(s.to_uppercase()).font(mono(10.5)).extra_letter_spacing(1.2).color(pal(ui).muted)
}
/// a reading (percent, kHz, ms, a colour code) in Plex Mono
pub fn figure(s: impl Into<String>, size: f32) -> RichText {
    RichText::new(s).font(mono(size))
}
/// a note under a control
pub fn note(ui: &Ui, s: impl Into<String>) -> RichText {
    RichText::new(s).size(12.5).color(pal(ui).muted)
}

// ---------------------------------------------------------------------------------------------------- blocks

/// a section of a page: a full-width hairline rule above, no box
pub fn card<R>(ui: &mut Ui, add: impl FnOnce(&mut Ui) -> R) -> R {
    let p = pal(ui);
    let x = ui.max_rect().x_range();
    let y = ui.cursor().top();
    ui.painter().hline(x, y, Stroke::new(1.0, p.text.linear_multiply(0.55)));
    ui.add_space(20.0);
    let r = ui.vertical(|ui| {
        ui.set_width(ui.available_width());
        add(ui)
    });
    ui.add_space(30.0);
    r.inner
}

/// section heading with an optional line under it
pub fn card_head(ui: &mut Ui, head: &str, note_text: &str) {
    ui.label(title(head));
    if !note_text.is_empty() {
        ui.add_space(1.0);
        ui.add(egui::Label::new(note(ui, note_text)).wrap());
    }
    ui.add_space(6.0);
}

/// one row of a section: label (and note) on the left, the control on the right; rows after the first get a rule
pub fn row(ui: &mut Ui, first: bool, label: &str, note_text: &str, control: impl FnOnce(&mut Ui)) {
    let p = pal(ui);
    if !first {
        let x = ui.max_rect().x_range();
        let y = ui.cursor().top();
        ui.painter().hline(x, y, Stroke::new(1.0, p.line));
    }
    ui.add_space(13.0);
    let w = ui.available_width();
    let left = (w * 0.40).clamp(160.0, 270.0);
    ui.with_layout(Layout::left_to_right(Align::Min), |ui| {
        ui.allocate_ui_with_layout(vec2(left, 0.0), Layout::top_down(Align::Min), |ui| {
            ui.set_width(left - 16.0);
            ui.add(egui::Label::new(RichText::new(label).size(15.0)).wrap());
            if !note_text.is_empty() {
                ui.add_space(1.0);
                ui.add(egui::Label::new(note(ui, note_text)).wrap());
            }
        });
        ui.allocate_ui_with_layout(vec2(ui.available_width(), 0.0), Layout::top_down(Align::Min), |ui| {
            control(ui);
        });
    });
    ui.add_space(13.0);
}

/// a note set in the margin: a coloured rule on the left, the text beside it
pub fn banner(ui: &mut Ui, kind: Kind, head: &str, body: &str) {
    let p = pal(ui);
    let (fill, bar, fg) = match kind {
        Kind::Danger => (p.danger_bg, p.danger, p.danger),
        Kind::Warn => (p.warn_bg, p.warn_text, p.warn_text),
        Kind::Info => (p.bg, p.control_line, p.text),
    };
    let r = egui::Frame::new().fill(fill).inner_margin(egui::Margin { left: 18, right: 16, top: 12, bottom: 12 }).show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.label(RichText::new(head).size(15.0).color(fg));
        if !body.is_empty() {
            ui.add_space(2.0);
            ui.add(egui::Label::new(RichText::new(body).size(13.0).color(if kind == Kind::Info { p.muted } else { fg })).wrap());
        }
    });
    let rr = r.response.rect;
    ui.painter().rect_filled(Rect::from_min_max(rr.left_top(), Pos2::new(rr.left() + 3.0, rr.bottom())), 0.0, bar);
    ui.add_space(22.0);
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Danger,
    Warn,
    Info,
}

// ---------------------------------------------------------------------------------------------------- controls

fn btn(ui: &mut Ui, enabled: bool, text: &str, fg: Color32, fill: Color32, stroke: Color32) -> Response {
    ui.add_enabled(
        enabled,
        egui::Button::new(RichText::new(text).size(14.0).color(fg))
            .fill(fill)
            .stroke(Stroke::new(1.0, stroke))
            .corner_radius(3)
            .min_size(vec2(0.0, 30.0)),
    )
    .on_hover_cursor(if enabled { egui::CursorIcon::PointingHand } else { egui::CursorIcon::Default })
}

/// the one action a section is for: ink on paper, reversed
pub fn primary(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let p = pal(ui);
    if enabled { btn(ui, true, text, p.bg, p.text, p.text) } else { btn(ui, false, text, p.muted, p.raised, p.raised) }
}

/// plain button: outlined, no fill
pub fn button(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let p = pal(ui);
    btn(ui, enabled, text, if enabled { p.text } else { p.muted }, Color32::TRANSPARENT, if enabled { p.control_line } else { p.line })
}

/// button for a step that removes something
pub fn danger_button(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let p = pal(ui);
    btn(ui, enabled, text, if enabled { p.danger } else { p.muted }, Color32::TRANSPARENT, if enabled { p.danger } else { p.line })
}

/// choices set as words in a line; the current one is in the accent colour and underlined.
/// Returns the one clicked (if it is not the current one).
pub fn segmented(ui: &mut Ui, id: &str, items: &[&str], current: Option<usize>, enabled: bool) -> Option<usize> {
    let p = pal(ui);
    let font = FontId::proportional(14.5);
    let gap = 22.0;
    let h = 30.0;
    let widths: Vec<f32> =
        items.iter().map(|s| ui.ctx().fonts_mut(|f| f.layout_no_wrap(s.to_string(), font.clone(), p.text).size().x)).collect();
    let total: f32 = widths.iter().sum::<f32>() + gap * (items.len().saturating_sub(1)) as f32;
    let (rect, _) = ui.allocate_exact_size(vec2(total, h), Sense::hover());
    let painter = ui.painter_at(rect.expand(2.0));
    let mut x = rect.left();
    let mut clicked = None;
    for (i, (s, w)) in items.iter().zip(&widths).enumerate() {
        let r = Rect::from_min_size(Pos2::new(x, rect.top()), vec2(*w, h));
        let resp = ui.interact(r.expand2(vec2(gap / 2.0, 0.0)), ui.scope_id().with((id, i)), if enabled { Sense::click() } else { Sense::hover() });
        let on = current == Some(i);
        let col = if !enabled {
            p.muted
        } else if on {
            p.accent
        } else if resp.hovered() {
            p.text
        } else {
            p.muted
        };
        painter.text(Pos2::new(r.left(), r.center().y - 1.0), egui::Align2::LEFT_CENTER, *s, font.clone(), col);
        if on {
            painter.hline(r.x_range(), r.bottom() - 3.0, Stroke::new(1.5, col));
        } else if resp.hovered() && enabled {
            painter.hline(r.x_range(), r.bottom() - 3.0, Stroke::new(1.0, p.line));
        }
        if enabled && resp.hovered() {
            ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
        }
        if resp.clicked() && !on {
            clicked = Some(i);
        }
        x += w + gap;
    }
    clicked
}

/// on / off switch
pub struct Toggle<'a>(pub &'a mut bool);

impl Widget for Toggle<'_> {
    fn ui(self, ui: &mut Ui) -> Response {
        let p = pal(ui);
        let size = vec2(36.0, 20.0);
        let (rect, mut resp) = ui.allocate_exact_size(size, Sense::click());
        if resp.clicked() {
            *self.0 = !*self.0;
            resp.mark_changed();
        }
        let t = ui.ctx().animate_bool_responsive(resp.id, *self.0);
        let off = if resp.hovered() { p.control_line } else { p.line };
        ui.painter().rect_filled(rect, 10.0, lerp(off, p.accent, t));
        let cx = egui::lerp(rect.left() + 10.0..=rect.right() - 10.0, t);
        ui.painter().circle_filled(Pos2::new(cx, rect.center().y), 7.0, p.surface);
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

/// a thin bar that fills to `f` (0..1)
pub fn meter(ui: &mut Ui, f: f32, w: f32, col: Color32) {
    let p = pal(ui);
    let (rect, _) = ui.allocate_exact_size(vec2(w, 3.0), Sense::hover());
    ui.painter().rect_filled(rect, 0.0, p.line);
    let mut r = rect;
    r.set_width(rect.width() * f.clamp(0.0, 1.0));
    ui.painter().rect_filled(r, 0.0, col);
}
