//! Turkish deasciifier: decides for each c, g, i, o, s, u whether it should be ç, ğ, ı, ö, ş, ü from the letters
//! around it. A faithful port of Deniz Yüret's Emacs turkish-mode (turkish.el, MIT licence); the decision lists are
//! in data/patterns.tsv (see data/NOTICE).

use std::collections::HashMap;
use std::sync::OnceLock;

const CONTEXT: usize = 10;

struct Table {
    lists: HashMap<char, (HashMap<&'static str, i32>, i32)>, // letter -> (pattern -> signed rank, starting rank)
}

fn table() -> &'static Table {
    static T: OnceLock<Table> = OnceLock::new();
    T.get_or_init(|| {
        let mut lists: HashMap<char, (HashMap<&'static str, i32>, i32)> = HashMap::new();
        for line in include_str!("data/patterns.tsv").lines() {
            let mut f = line.splitn(3, '\t');
            let (Some(c), Some(p), Some(r)) = (f.next(), f.next(), f.next()) else { continue };
            let (Some(c), Ok(r)) = (c.chars().next(), r.parse::<i32>()) else { continue };
            let e = lists.entry(c).or_default();
            e.0.entry(p).or_insert(r);
            e.1 = e.1.max(2 * r.abs());
        }
        Table { lists }
    })
}

/// ç -> c, Ç -> C, ... (the twelve Turkish letters only)
pub fn asciify(c: char) -> Option<char> {
    Some(match c {
        'ç' => 'c', 'Ç' => 'C', 'ğ' => 'g', 'Ğ' => 'G', 'ı' => 'i', 'İ' => 'I',
        'ö' => 'o', 'Ö' => 'O', 'ş' => 's', 'Ş' => 'S', 'ü' => 'u', 'Ü' => 'U',
        _ => return None,
    })
}

/// c <-> ç and so on, in both directions
pub fn toggle(c: char) -> char {
    match c {
        'c' => 'ç', 'C' => 'Ç', 'g' => 'ğ', 'G' => 'Ğ', 'i' => 'ı', 'I' => 'İ',
        'o' => 'ö', 'O' => 'Ö', 's' => 'ş', 'S' => 'Ş', 'u' => 'ü', 'U' => 'Ü',
        x => asciify(x).unwrap_or(x),
    }
}

pub fn is_turkish_letter(c: char) -> bool {
    asciify(c).is_some()
}

fn downcase_asciify(c: char) -> Option<char> {
    match c {
        'a'..='z' => Some(c),
        'A'..='Z' => Some(c.to_ascii_lowercase()),
        _ => asciify(c).map(|a| a.to_ascii_lowercase()),
    }
}

/// lowercase, except accented letters become their uppercase ascii (ç -> C); i -> i, İ -> i, ı -> I, I -> I
fn upcase_accents(c: char) -> Option<char> {
    match c {
        'I' => Some('I'),
        'İ' => Some('i'),
        'ı' => Some('I'),
        'a'..='z' => Some(c),
        'A'..='Z' => Some(c.to_ascii_lowercase()),
        _ => asciify(c).map(|a| a.to_ascii_uppercase()),
    }
}

fn context(s: &[char], point: usize) -> Vec<char> {
    let mut ctx = vec![' '; 1 + 2 * CONTEXT];
    ctx[CONTEXT] = 'X';
    let mut i = CONTEXT + 1;
    let mut space = false;
    let mut idx = point + 1;
    while i < ctx.len() && !space {
        match s.get(idx).copied().and_then(downcase_asciify) {
            Some(x) => {
                ctx[i] = x;
                i += 1;
                space = false;
            }
            None => {
                i += 1;
                space = true;
            }
        }
        if idx >= s.len() {
            break;
        }
        idx += 1;
    }
    ctx.truncate(i);
    let mut i = CONTEXT as isize - 1;
    let mut space = false;
    let mut idx = point;
    while i >= 0 && idx > 0 {
        idx -= 1;
        match upcase_accents(s[idx]) {
            Some(x) => {
                ctx[i as usize] = x;
                i -= 1;
                space = false;
            }
            None => {
                if !space {
                    i -= 1;
                    space = true;
                }
            }
        }
    }
    ctx
}

fn matches(list: &HashMap<&'static str, i32>, start_rank: i32, ctx: &[char]) -> bool {
    let mut rank = start_rank;
    let mut buf = String::with_capacity(32);
    for start in 0..=CONTEXT {
        for end in (CONTEXT + 1)..=ctx.len() {
            buf.clear();
            buf.extend(&ctx[start..end]);
            if let Some(&r) = list.get(buf.as_str()) {
                if r.abs() < rank.abs() {
                    rank = r;
                }
            }
        }
    }
    rank > 0
}

/// whether the letter at `point` should be toggled (ascii <-> Turkish)
pub fn needs_correction(s: &[char], point: usize) -> bool {
    let ch = s[point];
    let tr = asciify(ch).unwrap_or(ch);
    let m = match table().lists.get(&tr.to_ascii_lowercase()) {
        Some((list, start)) => matches(list, *start, &context(s, point)),
        None => false,
    };
    if tr == 'I' {
        if ch == tr { !m } else { m }
    } else if ch == tr {
        m
    } else {
        !m
    }
}

/// correct s[from..to] in place, left to right (later letters see the earlier corrections, as in Emacs)
pub fn correct_range(s: &mut [char], from: usize, to: usize) {
    for i in from..to.min(s.len()) {
        if table().lists.contains_key(&asciify(s[i]).unwrap_or(s[i]).to_ascii_lowercase()) && needs_correction(s, i) {
            s[i] = toggle(s[i]);
        }
    }
}

/// the whole text, deasciified
pub fn deasciify(text: &str) -> String {
    let mut s: Vec<char> = text.chars().collect();
    let n = s.len();
    correct_range(&mut s, 0, n);
    s.into_iter().collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classic_examples() {
        assert_eq!(deasciify("Opusmegi cagristiran catirtilar."), "Öpüşmeği çağrıştıran çatırtılar.");
        assert_eq!(deasciify("cok guzel bir gun"), "çok güzel bir gün");
        assert_eq!(deasciify("Turkce karakterler"), "Türkçe karakterler");
    }
}
