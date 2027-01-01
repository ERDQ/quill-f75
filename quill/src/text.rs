//! Names shown in the window. Firmware values (pattern ids, connection names) stay as aulad sends them; only their
//! labels live here.

/// custom mode patterns, in aulad's order (fx_custom.c)
pub const PATTERNS: [(&str, &str); 18] = [
    ("wave_x", "Wave across"),
    ("wave_y", "Wave down"),
    ("diagonal", "Diagonal"),
    ("rings", "Rings"),
    ("spiral", "Spiral"),
    ("vortex", "Vortex"),
    ("plasma", "Plasma"),
    ("clouds", "Clouds"),
    ("flames", "Flames"),
    ("kaleidoscope", "Kaleidoscope"),
    ("checker", "Checker"),
    ("stripes", "Stripes"),
    ("breathe", "Breathe"),
    ("solid", "Solid"),
    ("radar", "Radar"),
    ("scanner", "Scanner"),
    ("sparkle", "Sparkle"),
    ("rain", "Rain"),
];

pub const COLOURS: [(&str, &str); 3] = [("palette", "Palette"), ("rainbow", "Rainbow"), ("palette_cycle", "Palette cycle")];

pub const REACTIONS: [(&str, &str); 4] = [("none", "None"), ("glow", "Glow"), ("ripple", "Ripple"), ("burst", "Rainbow burst")];

/// rapid trigger 0..6 as the firmware counts it
pub const RT: [&str; 7] = ["Off", "0 ms", "0.1 ms", "0.25 ms", "0.5 ms", "1 ms", "2 ms"];

pub const CONN: [(&str, &str); 5] = [("switch", "Follow switch"), ("cable", "Cable"), ("bt", "Bluetooth"), ("2.4g", "2.4G"),
    ("auto", "Auto")];   // auto (firmware p8f): cable while it is plugged in, else 2.4G

pub const LAT_BUCKETS: [&str; 8] = ["<1", "1–2", "2–3", "3–5", "5–8", "8–12", "12–20", "20+"];

/// quick colours for the backlight
pub const SWATCHES: [u32; 12] = [
    0xffffff, 0xff2d2d, 0xff7a00, 0xffc400, 0x8cff00, 0x00e05a, 0x00e0c0, 0x00a8ff, 0x2a5cff, 0x7a3cff, 0xd62dff, 0xff3c9a,
];

pub fn connection_now(id: &str) -> String {
    match id {
        "usb" | "cable" => "Cable (USB)".into(),
        "bluetooth" | "bt" => "Bluetooth".into(),
        "2.4g" => "2.4G receiver".into(),
        "switch" => "Follow switch".into(),
        other => other.into(),
    }
}

/// The N of a firmware called "105e-sN"; None for the older names.
fn s_number(firmware: Option<&str>) -> Option<u32> {
    let (_, n) = firmware?.rsplit_once("-s")?;
    n.split(|c: char| !c.is_ascii_digit()).next()?.parse().ok()
}

/// Firmware s14 and newer ("105e-s14") keeps the lights on at 16 kHz; the older ones switch them off there.
pub fn lit_at_16k(firmware: Option<&str>) -> bool {
    s_number(firmware).is_some_and(|n| n >= 14)
}

/// Firmware s15 and newer keeps the screen live at 16 kHz; the older ones draw it there only when something changes.
pub fn live_screen_at_16k(firmware: Option<&str>) -> bool {
    s_number(firmware).is_some_and(|n| n >= 15)
}
