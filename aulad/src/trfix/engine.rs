//! The text model: what the keyboard has typed on screen since the last reset, as far as we can know it from key
//! events alone, and the correction to make when a word ends with a space.
//!
//! The keys are only watched, never held: every key reaches the desktop at once and untouched. When a space ends a
//! Turkish word that needs Turkish letters, the correction comes a moment later as Backspaces plus the retyped end
//! of the text. Anything we cannot follow (arrows, Enter, shortcuts, a held key, a pause) stops edits before it.

use super::deasc::{self, is_turkish_letter};
use super::keys::*;
use super::lang::{self, evidence, Lang};

/// a key held this long may have repeated on screen: the model is lost (µs)
const HOLD_LOST: u64 = 220_000;
/// a pause this long may hide a mouse click elsewhere: nothing typed before it is edited (µs)
const PAUSE_FENCE: u64 = 1_500_000;
/// after this long the earlier text is no longer context either (µs)
const PAUSE_RESET: u64 = 20_000_000;
/// how long after the space the correction is typed (the space must reach the app first) (µs)
pub const SETTLE: u64 = 12_000;
const KEEP: usize = 240;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Edit {
    pub backspaces: usize,
    pub text: String,
    pub words: Vec<(String, String)>, // (typed, corrected), for the log
}

#[derive(Default)]
pub struct Engine {
    text: Vec<char>,
    editable_from: usize,
    last_press: u64,
    shift_l: bool,
    shift_r: bool,
    ctrl: u8,
    alt: bool,
    altgr: bool,
    meta: u8,
    pub caps: bool,
    down: Vec<(u16, u64)>,
    pending: Option<u64>,
    /// tr(alt) is the desktop layout: AltGr + c g i o s u type Turkish letters (else right Alt is Alt)
    pub altgr_letters: bool,
}

fn opening(c: char) -> bool {
    matches!(c, '(' | '"' | '\'' | '[')
}

fn closing(c: char) -> bool {
    matches!(c, '.' | ',' | '!' | '?' | ';' | ':' | ')' | '"' | '\'' | ']')
}

/// the word inside a token (punctuation around it stripped) as a range, if it is a plain word we may correct
fn core(s: &[char], start: usize, end: usize) -> Option<(usize, usize)> {
    let (mut a, mut b) = (start, end);
    while a < b && opening(s[a]) {
        a += 1;
    }
    while b > a && closing(s[b - 1]) {
        b -= 1;
    }
    (b > a).then_some((a, b))
}

fn plain_word(w: &[char]) -> bool {
    w.len() >= 2
        && w.iter().all(|&c| c.is_ascii_alphabetic() || is_turkish_letter(c) || c == '\'')
        && w[0] != '\''
        && w[1..].iter().all(|c| !c.is_ascii_uppercase())     // GitHub, iPhone, USB: names and code, leave them
        && w[0].is_alphabetic()
}

/// token ranges (non-space runs) of s
fn tokens(s: &[char]) -> Vec<(usize, usize)> {
    let mut v = vec![];
    let mut i = 0;
    while i < s.len() {
        if s[i] == ' ' {
            i += 1;
            continue;
        }
        let st = i;
        while i < s.len() && s[i] != ' ' {
            i += 1;
        }
        v.push((st, i));
    }
    v
}

/// sum of language evidence of up to 4 words before `before`: > 0 Turkish, < 0 English
fn score(s: &[char], before: usize) -> i32 {
    tokens(&s[..before]).iter().rev().take(4).map(|&(a, b)| {
        let w: String = match core(s, a, b) {
            Some((x, y)) => s[x..y].iter().collect(),
            None => return 0,
        };
        match evidence(&w) {
            Lang::Tr => 1,
            Lang::En => -1,
            Lang::Unknown => 0,
        }
    }).sum()
}

/// language of the word right before `before`
fn prev_lang(s: &[char], before: usize) -> Lang {
    match tokens(&s[..before]).last().and_then(|&(a, b)| core(s, a, b)) {
        Some((x, y)) => evidence(&s[x..y].iter().collect::<String>()),
        None => Lang::Unknown,
    }
}

/// the word corrected in place inside s (the rest of s is context); true when it changed
fn correct_word(s: &mut [char], a: usize, b: usize) -> bool {
    if s[a..b].iter().any(|&c| is_turkish_letter(c)) {
        return false;                                       // typed with Turkish letters already: leave it
    }
    let before: Vec<char> = s[a..b].to_vec();
    deasc::correct_range(s, a, b);
    s[a..b] != before[..]
}

/// is the word at a..b one we may correct, and is it Turkish enough in this context
fn wanted(orig: &[char], fixed: &[char], a: usize, b: usize) -> bool {
    let word: String = orig[a..b].iter().collect();
    if let Some((stem, end)) = word.split_once('\'') {
        if matches!(end, "s" | "t" | "m" | "re" | "ll" | "ve" | "d") || lang::is_english(&lang::fold(stem)) {
            return false;                                   // it's, don't, I'm, we'll: English
        }
    }
    let f = lang::fold(&word);
    if lang::is_never(&f) || lang::is_tr_common(&f) && fixed[a..b] == orig[a..b] {
        return false;
    }
    let sc = score(fixed, a);
    if lang::is_english(&f) {
        sc >= 1 && prev_lang(fixed, a) != Lang::En && lang::tr_twin(&fixed[a..b].iter().collect::<String>())
    } else {
        sc > -3
    }
}

/// the edit that makes the text end Turkish, if any: the word just ended by a space and, when that word shows the
/// sentence is Turkish, the English-looking word before it ("once bunu" -> "önce bunu")
pub fn plan(text: &[char], editable_from: usize) -> Option<Edit> {
    if text.last() != Some(&' ') {
        return None;
    }
    let toks = tokens(text);
    let &(s1, e1) = toks.last()?;
    if s1 < editable_from {
        return None;
    }
    let mut fixed = text.to_vec();
    let mut words = vec![];
    let w1 = core(text, s1, e1).filter(|&(a, b)| plain_word(&text[a..b]));
    // the word before: corrected only now, because only now does the sentence look Turkish
    if let (Some(&(s0, e0)), Some((a1, b1))) = (toks.len().checked_sub(2).and_then(|i| toks.get(i)), w1) {
        if s0 >= editable_from {
            if let Some((a0, b0)) = core(text, s0, e0).filter(|&(a, b)| plain_word(&text[a..b]) && b == e0) {
                let f0 = lang::fold(&text[a0..b0].iter().collect::<String>());
                let mut probe = text.to_vec();
                let changes1 = correct_word(&mut probe.clone(), a1, b1);
                let w1s: String = text[a1..b1].iter().collect();
                let w1_turkish = (changes1 && !lang::is_english(&lang::fold(&w1s))) || evidence(&w1s) == Lang::Tr;
                if lang::is_english(&f0) && !lang::is_never(&f0) && w1_turkish && score(text, s0) >= 0 && prev_lang(text, s0) != Lang::En
                    && correct_word(&mut probe, a0, b0)
                    && lang::tr_twin(&probe[a0..b0].iter().collect::<String>())
                {
                    fixed[a0..b0].copy_from_slice(&probe[a0..b0]);
                    words.push((text[a0..b0].iter().collect(), probe[a0..b0].iter().collect()));
                }
            }
        }
    }
    if let Some((a, b)) = w1 {
        let mut probe = fixed.clone();
        if correct_word(&mut probe, a, b) && wanted(text, &probe, a, b) {
            fixed[a..b].copy_from_slice(&probe[a..b]);
            words.push((text[a..b].iter().collect(), probe[a..b].iter().collect()));
        }
    }
    let first = (0..text.len()).find(|&i| fixed[i] != text[i])?;
    Some(Edit { backspaces: text.len() - first, text: fixed[first..].iter().collect(), words })
}

impl Engine {
    fn shift(&self) -> bool {
        self.shift_l || self.shift_r
    }

    /// forget everything typed so far
    pub fn reset(&mut self) {
        self.text.clear();
        self.editable_from = 0;
        self.pending = None;
    }

    /// keep the text as context, but never edit it
    fn fence(&mut self) {
        self.editable_from = self.text.len();
    }

    pub fn text(&self) -> String {
        self.text.iter().collect()
    }

    /// when the correction for the last space is due (µs, same clock as the events)
    pub fn pending(&self) -> Option<u64> {
        self.pending
    }

    /// both Shift keys down together: the on/off hotkey
    pub fn both_shifts(&self) -> bool {
        self.shift_l && self.shift_r
    }

    fn push(&mut self, c: char) {
        self.text.push(c);
        if self.text.len() > KEEP {
            let cut = self.text.len() - KEEP;
            self.text.drain(..cut);
            self.editable_from = self.editable_from.saturating_sub(cut);
        }
    }

    /// one key event from the keyboard: value 0 up, 1 down, 2 kernel autorepeat; t in µs
    pub fn key(&mut self, code: u16, value: i32, t: u64) {
        if value != 0 && !is_modifier(code) {
            self.pending = None;                            // something else reached the screen first
        }
        match code {
            KEY_LEFTSHIFT => self.shift_l = value != 0,
            KEY_RIGHTSHIFT => self.shift_r = value != 0,
            KEY_LEFTCTRL | KEY_RIGHTCTRL => self.ctrl = if value != 0 { self.ctrl | (1 << (code & 1)) } else { self.ctrl & !(1 << (code & 1)) },
            KEY_LEFTALT => self.alt = value != 0,
            KEY_RIGHTALT => {
                if self.altgr_letters {
                    self.altgr = value != 0;
                } else {
                    self.alt = value != 0;
                }
            }
            KEY_LEFTMETA | KEY_RIGHTMETA => self.meta = if value != 0 { self.meta | 1 << (code & 1) } else { self.meta & !(1 << (code & 1)) },
            _ => {}
        }
        if value == 2 {
            if !is_modifier(code) {
                self.reset();                               // a repeating key: we cannot count what reached the screen
            }
            return;
        }
        if value == 0 {
            if let Some(i) = self.down.iter().position(|d| d.0 == code) {
                let (_, t0) = self.down.swap_remove(i);
                if !is_modifier(code) && t.saturating_sub(t0) >= HOLD_LOST {
                    self.reset();
                }
            }
            return;
        }
        // a press
        self.down.retain(|d| d.0 != code);
        self.down.push((code, t));
        if is_modifier(code) {
            return;
        }
        let gap = t.saturating_sub(self.last_press);
        self.last_press = t;
        if gap > PAUSE_RESET {
            self.reset();
        } else if gap > PAUSE_FENCE {
            self.fence();
        }
        if code == KEY_CAPSLOCK {
            self.caps = !self.caps;
            return;
        }
        if self.ctrl != 0 || self.alt || self.meta != 0 {
            self.reset();                                   // a shortcut: the cursor or the text may have moved
            return;
        }
        if code == KEY_BACKSPACE {
            if self.text.pop().is_none() {
                self.reset();
            }
            self.editable_from = self.editable_from.min(self.text.len());
            return;
        }
        let c = if self.altgr {
            altgr_char(code, self.shift(), self.caps)
        } else {
            char_of(code, self.shift(), self.caps)
        };
        match c {
            Some(c) => {
                self.push(c);
                if c == ' ' {
                    self.pending = Some(t + SETTLE);
                }
            }
            None => self.reset(),                           // Enter, Tab, arrows, Escape, F keys...
        }
    }

    /// any key (other than modifiers) still held down
    pub fn key_held(&self) -> bool {
        self.down.iter().any(|d| !is_modifier(d.0))
    }

    pub fn key_held_except_space(&self) -> bool {
        self.down.iter().any(|d| !is_modifier(d.0) && d.0 != KEY_SPACE)
    }

    /// try the pending correction again at `t`
    pub fn postpone(&mut self, t: u64) {
        self.pending = Some(t);
    }

    pub fn drop_pending(&mut self) {
        self.pending = None;
    }

    pub fn modifier_held(&self) -> bool {
        self.shift() || self.ctrl != 0 || self.alt || self.altgr || self.meta != 0
    }

    /// the correction due now, if any (does not change the model; call `applied` once it is typed)
    pub fn due(&mut self) -> Option<Edit> {
        self.pending = None;
        if self.caps {
            return None;
        }
        plan(&self.text, self.editable_from)
    }

    /// the correction reached the screen
    pub fn applied(&mut self, e: &Edit) {
        let keep = self.text.len().saturating_sub(e.backspaces);
        self.text.truncate(keep);
        self.text.extend(e.text.chars());
    }

    /// something we cannot follow happened while we typed (a key pressed in between): stop editing what is there
    pub fn lost(&mut self) {
        self.reset();
    }
}

/// type `s` key by key on a US keyboard as a person would, apply every correction; the text on screen after
/// (tests and `aulad tr test`)
pub fn simulate(s: &str) -> String {
    let mut e = Engine { altgr_letters: true, ..Default::default() };
    let mut screen: Vec<char> = vec![];
    let mut t = 1_000_000u64;
    for c in s.chars() {
        let Some((k, shift, altgr)) = keys_for(c) else {
            screen.push(c);                                 // typed some other way: the model starts again after it
            e.reset();
            continue;
        };
        if shift {
            e.key(KEY_LEFTSHIFT, 1, t);
        }
        if altgr {
            e.key(KEY_RIGHTALT, 1, t);
        }
        e.key(k, 1, t);
        screen.push(c);
        t += 30_000;
        e.key(k, 0, t);
        if altgr {
            e.key(KEY_RIGHTALT, 0, t);
        }
        if shift {
            e.key(KEY_LEFTSHIFT, 0, t);
        }
        if e.pending().is_some() {
            if let Some(ed) = e.due() {
                let keep = screen.len().saturating_sub(ed.backspaces);
                screen.truncate(keep);
                screen.extend(ed.text.chars());
                e.applied(&ed);
            }
        }
        debug_assert_eq!(e.text(), screen[screen.len() - e.text.len()..].iter().collect::<String>());
        t += 60_000;
    }
    screen.into_iter().collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn type_text(s: &str) -> String {
        simulate(s)
    }

    #[test]
    fn users_message() {
        let typed = "Auto correct iyiymis, mantikli oldugunu dusunuyorum. Keycaplerimden dolayi ingilizce klavye kullaniyorum ancak turkce yazi yazdigim icin burdaki mesaj gibi turkce karakterlerden mahrum bir cumle cikiyor ortaya. ";
        assert_eq!(
            type_text(typed),
            "Auto correct iyiymiş, mantıklı olduğunu düşünüyorum. Keycaplerimden dolayı ingilizce klavye kullanıyorum ancak türkçe yazı yazdığım için burdaki mesaj gibi türkçe karakterlerden mahrum bir cümle çıkıyor ortaya. "
        );
        assert_eq!(
            type_text("Yazdigim turkce oldugunda ancak c yerine ç olmasi gerekdiginde bunu duzeltsin. (ornek di bu) "),
            "Yazdığım türkçe olduğunda ancak c yerine ç olması gerekdiğinde bunu düzeltsin. (örnek di bu) "
        );
        assert_eq!(
            type_text("Sagdaki 4 tuslar batarya omrumu gostersin. Yuzde 15 in altinda ise yumusak bir sekilde kirmiziya donsun renk. "),
            "Sağdaki 4 tuşlar batarya ömrümü göstersin. Yüzde 15 in altında ise yumuşak bir şekilde kırmızıya dönsün renk. "
        );
    }

    #[test]
    fn english_stays() {
        for s in [
            "I think this is a good idea, but we should check the music since it was once broken. Sure, the code is on GitHub and it compiles. ",
            "The quick brown fox jumps over the lazy dog. Please send me the logs once you get home, so I can fix the issues. ",
            "Lucas and Diego said the concert was cancelled because of the rain. Of course, I can go to the gym or the cinema instead. ",
            "git commit -m fix; cd src; ls -la; sudo pacman -Syu; cargo build --release; ",
        ] {
            assert_eq!(type_text(s), s);
        }
    }

    #[test]
    fn ambiguous_word_fixed_by_the_next() {
        assert_eq!(type_text("once bunu yap "), "önce bunu yap ");
        assert_eq!(type_text("bu is cok zor "), "bu iş çok zor ");
        assert_eq!(type_text("this is fine "), "this is fine ");
        assert_eq!(type_text("It's fine, don't worry, I'm sure we'll go "), "It's fine, don't worry, I'm sure we'll go ");
        assert_eq!(type_text("Ankara'da gorusuruz "), "Ankara'da görüşürüz ");
        // English inside a Turkish sentence stays English
        assert_eq!(
            type_text("Yazdigim turkce oldugunda bunu duzeltsin ama this is English "),
            "Yazdığım türkçe olduğunda bunu düzeltsin ama this is English "
        );
        assert_eq!(type_text("bunu commit edip push ettim "), "bunu commit edip push ettim ");
    }

    #[test]
    fn last_word_needs_a_space() {
        assert_eq!(type_text("cok guzel"), "çok guzel");
    }

    #[test]
    fn things_we_cannot_follow() {
        let mut e = Engine { altgr_letters: true, ..Default::default() };
        let mut t = 0;
        for k in [46, 24, 37] {                             // c o k
            t += 50_000;
            e.key(k, 1, t);
            e.key(k, 0, t + 20_000);
        }
        t += 3_000_000;                                     // a pause: maybe a click elsewhere
        e.key(KEY_SPACE, 1, t);
        assert_eq!(e.due(), None);
        // a held key (autorepeat on screen) loses the model
        let mut e = Engine { altgr_letters: true, ..Default::default() };
        e.key(46, 1, 0);
        e.key(46, 0, 400_000);
        assert_eq!(e.text(), "");
        // a shortcut loses it too
        let mut e = Engine { altgr_letters: true, ..Default::default() };
        e.key(46, 1, 0);
        e.key(46, 0, 10_000);
        e.key(KEY_LEFTCTRL, 1, 20_000);
        e.key(47, 1, 30_000);
        assert_eq!(e.text(), "");
    }
}
