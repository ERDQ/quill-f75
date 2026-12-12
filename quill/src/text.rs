//! Words shown in the window, Turkish and English. Firmware values (pattern ids, connection names) stay as aulad
//! sends them; only their labels are translated here.

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Lang {
    Tr,
    En,
}

impl Lang {
    pub fn t<'a>(self, tr: &'a str, en: &'a str) -> &'a str {
        if self == Lang::Tr { tr } else { en }
    }
    pub fn code(self) -> &'static str {
        if self == Lang::Tr { "tr" } else { "en" }
    }
}

/// custom mode patterns, in aulad's order (fx_custom.c)
pub const PATTERNS: [(&str, &str, &str); 18] = [
    ("wave_x", "Dalga (yatay)", "Wave (across)"),
    ("wave_y", "Dalga (dikey)", "Wave (down)"),
    ("diagonal", "Çapraz", "Diagonal"),
    ("rings", "Halkalar", "Rings"),
    ("spiral", "Spiral", "Spiral"),
    ("vortex", "Girdap", "Vortex"),
    ("plasma", "Plazma", "Plasma"),
    ("clouds", "Bulutlar", "Clouds"),
    ("flames", "Alevler", "Flames"),
    ("kaleidoscope", "Kaleydoskop", "Kaleidoscope"),
    ("checker", "Dama", "Checker"),
    ("stripes", "Şeritler", "Stripes"),
    ("breathe", "Nefes", "Breathe"),
    ("solid", "Düz renk", "Solid"),
    ("radar", "Radar", "Radar"),
    ("scanner", "Tarayıcı", "Scanner"),
    ("sparkle", "Pırıltı", "Sparkle"),
    ("rain", "Yağmur", "Rain"),
];

pub const COLOURS: [(&str, &str, &str); 3] = [
    ("palette", "Palet", "Palette"),
    ("rainbow", "Gökkuşağı", "Rainbow"),
    ("palette_cycle", "Palet döngüsü", "Palette cycle"),
];

pub const REACTIONS: [(&str, &str, &str); 4] = [
    ("none", "Yok", "None"),
    ("glow", "Parlama", "Glow"),
    ("ripple", "Dalgalanma", "Ripple"),
    ("burst", "Patlama", "Burst"),
];

/// rapid trigger 0..6 as the firmware counts it
pub const RT: [(&str, &str); 7] = [
    ("Kapalı", "Off"),
    ("0 ms", "0 ms"),
    ("0,1 ms", "0.1 ms"),
    ("0,25 ms", "0.25 ms"),
    ("0,5 ms", "0.5 ms"),
    ("1 ms", "1 ms"),
    ("2 ms", "2 ms"),
];

pub const CONN: [(&str, &str, &str); 4] = [
    ("switch", "Switch'e göre", "By the switch"),
    ("cable", "Kablo", "Cable"),
    ("bt", "Bluetooth", "Bluetooth"),
    ("2.4g", "2.4G", "2.4G"),
];

pub const LAT_BUCKETS: [&str; 8] = ["<1", "1-2", "2-3", "3-5", "5-8", "8-12", "12-20", "≥20"];

pub fn label(list: &[(&str, &str, &str)], id: &str, l: Lang) -> String {
    list.iter().find(|x| x.0 == id).map(|x| l.t(x.1, x.2).to_string()).unwrap_or_else(|| id.to_string())
}

pub fn connection_now(id: &str, l: Lang) -> String {
    match id {
        "usb" | "cable" => l.t("Kablo (USB)", "Cable (USB)").into(),
        "bluetooth" | "bt" => "Bluetooth".into(),
        "2.4g" => "2.4G".into(),
        other => other.into(),
    }
}

pub fn mode_kind(kind: &str, l: Lang) -> &'static str {
    match kind {
        "custom" => l.t("özel", "custom"),
        "stock" => l.t("stock", "stock"),
        "off" => l.t("kapalı", "off"),
        "builtin" => "",
        _ => "",
    }
}
