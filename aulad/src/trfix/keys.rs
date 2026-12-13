//! Linux key codes <-> characters on the US layout, and the Turkish (Alt-Q) layout's AltGr letters.
//! tr(alt) is the US layout plus AltGr (right Alt) + c g i o s u = ç ğ ı ö ş ü (with Shift: Ç Ğ İ Ö Ş Ü).

pub const KEY_BACKSPACE: u16 = 14;
pub const KEY_TAB: u16 = 15;
pub const KEY_ENTER: u16 = 28;
pub const KEY_LEFTCTRL: u16 = 29;
pub const KEY_LEFTSHIFT: u16 = 42;
pub const KEY_RIGHTSHIFT: u16 = 54;
pub const KEY_LEFTALT: u16 = 56;
pub const KEY_SPACE: u16 = 57;
pub const KEY_CAPSLOCK: u16 = 58;
pub const KEY_RIGHTCTRL: u16 = 97;
pub const KEY_RIGHTALT: u16 = 100;
pub const KEY_LEFTMETA: u16 = 125;
pub const KEY_RIGHTMETA: u16 = 126;
pub const KEY_A: u16 = 30;

const LETTERS: &[(u16, char)] = &[
    (16, 'q'), (17, 'w'), (18, 'e'), (19, 'r'), (20, 't'), (21, 'y'), (22, 'u'), (23, 'i'), (24, 'o'), (25, 'p'),
    (30, 'a'), (31, 's'), (32, 'd'), (33, 'f'), (34, 'g'), (35, 'h'), (36, 'j'), (37, 'k'), (38, 'l'),
    (44, 'z'), (45, 'x'), (46, 'c'), (47, 'v'), (48, 'b'), (49, 'n'), (50, 'm'),
];

const SYMBOLS: &[(u16, char, char)] = &[
    (2, '1', '!'), (3, '2', '@'), (4, '3', '#'), (5, '4', '$'), (6, '5', '%'), (7, '6', '^'), (8, '7', '&'),
    (9, '8', '*'), (10, '9', '('), (11, '0', ')'), (12, '-', '_'), (13, '=', '+'), (26, '[', '{'), (27, ']', '}'),
    (39, ';', ':'), (40, '\'', '"'), (41, '`', '~'), (43, '\\', '|'), (51, ',', '<'), (52, '.', '>'), (53, '/', '?'),
    (57, ' ', ' '),
];

pub fn is_modifier(code: u16) -> bool {
    matches!(code, KEY_LEFTCTRL | KEY_RIGHTCTRL | KEY_LEFTSHIFT | KEY_RIGHTSHIFT | KEY_LEFTALT | KEY_RIGHTALT | KEY_LEFTMETA | KEY_RIGHTMETA)
}

/// the letter on a key (lowercase), if it is a letter key
pub fn letter(code: u16) -> Option<char> {
    LETTERS.iter().find(|l| l.0 == code).map(|l| l.1)
}

/// what a key types on the US layout: shift and caps lock as given; None for keys that do not type a character
pub fn char_of(code: u16, shift: bool, caps: bool) -> Option<char> {
    if let Some(c) = letter(code) {
        return Some(if shift ^ caps { c.to_ascii_uppercase() } else { c });
    }
    SYMBOLS.iter().find(|s| s.0 == code).map(|s| if shift { s.2 } else { s.1 })
}

/// what AltGr + key types on tr(alt)
pub fn altgr_char(code: u16, shift: bool, caps: bool) -> Option<char> {
    let up = shift ^ caps;
    Some(match (letter(code)?, up) {
        ('c', false) => 'ç', ('c', true) => 'Ç',
        ('g', false) => 'ğ', ('g', true) => 'Ğ',
        ('i', false) => 'ı', ('i', true) => 'İ',
        ('o', false) => 'ö', ('o', true) => 'Ö',
        ('s', false) => 'ş', ('s', true) => 'Ş',
        ('u', false) => 'ü', ('u', true) => 'Ü',
        _ => return None,
    })
}

/// how to type a character on tr(alt): (key, shift, altgr)
pub fn keys_for(c: char) -> Option<(u16, bool, bool)> {
    let tr = |l: char, shift| LETTERS.iter().find(|x| x.1 == l).map(|x| (x.0, shift, true));
    match c {
        'ç' => tr('c', false), 'Ç' => tr('c', true),
        'ğ' => tr('g', false), 'Ğ' => tr('g', true),
        'ı' => tr('i', false), 'İ' => tr('i', true),
        'ö' => tr('o', false), 'Ö' => tr('o', true),
        'ş' => tr('s', false), 'Ş' => tr('s', true),
        'ü' => tr('u', false), 'Ü' => tr('u', true),
        'a'..='z' => LETTERS.iter().find(|x| x.1 == c).map(|x| (x.0, false, false)),
        'A'..='Z' => LETTERS.iter().find(|x| x.1 == c.to_ascii_lowercase()).map(|x| (x.0, true, false)),
        _ => SYMBOLS.iter().find_map(|s| {
            if s.1 == c {
                Some((s.0, false, false))
            } else if s.2 == c {
                Some((s.0, true, false))
            } else {
                None
            }
        }),
    }
}

/// every key the virtual keyboard may press
pub fn all_output_keys() -> Vec<u16> {
    let mut v: Vec<u16> = LETTERS.iter().map(|l| l.0).chain(SYMBOLS.iter().map(|s| s.0)).collect();
    v.extend([KEY_BACKSPACE, KEY_LEFTSHIFT, KEY_RIGHTALT]);
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip() {
        for c in "abcxyzABCXYZ0123456789 .,;:!?'\"()-_çğıöşüÇĞİÖŞÜ".chars() {
            let (k, s, a) = keys_for(c).unwrap();
            let back = if a { altgr_char(k, s, false) } else { char_of(k, s, false) };
            assert_eq!(back, Some(c), "{c}");
        }
    }
}
