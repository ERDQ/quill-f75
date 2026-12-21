//! Is a word Turkish or English? Used so that English stays exactly as typed: the deasciifier alone would turn
//! "this is" into "thiş iş". Word lists: data/en_words.txt (SCOWL, see data/NOTICE) and the short lists below.

use std::sync::OnceLock;

use super::deasc::asciify;

fn en_list() -> &'static [&'static str] {
    static L: OnceLock<Vec<&'static str>> = OnceLock::new();
    L.get_or_init(|| {
        let mut v: Vec<&'static str> = include_str!("data/en_words.txt").lines().filter(|l| !l.is_empty()).collect();
        v.sort_unstable();
        v
    })
}

/// common Turkish words as they come out of a US keyboard (no Turkish letters), lowercase
const TR_COMMON: &[&str] = &[
    "ve", "bir", "bu", "su", "da", "de", "ki", "mi", "mu", "ne", "ile", "icin", "ama", "fakat", "gibi", "kadar",
    "daha", "en", "cok", "az", "var", "yok", "olarak", "sonra", "simdi", "zaten", "bence", "sence", "tamam", "evet",
    "hayir", "nasil", "neden", "niye", "nerede", "nereye", "kim", "hangi", "her", "hic", "hep", "bazen", "bile",
    "sadece", "yani", "ise", "diye", "icinde", "artik", "hala", "henuz", "belki", "galiba", "sanki", "cunku", "ya",
    "veya", "yada", "ayrica", "mesela", "ornegin", "gerek", "lazim", "bunu", "buna", "bunun", "bunda", "bundan",
    "bunlar", "sunu", "suna", "onu", "ona", "onun", "onlar", "ondan", "ben", "sen", "biz", "siz", "bana", "sana",
    "beni", "seni", "benim", "senin", "bizim", "sizin", "bize", "size", "iki", "uc", "dort", "bes", "alti", "yedi",
    "sekiz", "dokuz", "yuz", "bin", "gun", "yil", "saat", "dakika", "iyi", "kotu", "guzel", "buyuk", "kucuk", "yeni",
    "eski", "biraz", "tum", "butun", "hepsi", "baska", "ayni", "olan", "olur", "oldu", "olsun", "olmaz", "degil",
    "misin", "musun", "yap", "yapmak", "yapar", "yapti", "et", "etmek", "gel", "git", "bak", "ver", "al", "dedi",
    "diyor", "istiyorum", "biliyorum", "sey", "seyi", "seyler", "merhaba", "selam", "tesekkurler", "sagol", "lutfen",
    "abi", "kanka", "aslinda", "gercekten", "dosya", "klavye", "tus", "tuslar", "ekran", "renk", "acik", "kapali",
    "neler", "nedir", "nasilsin", "iste", "orada", "burada", "surada", "boyle", "soyle", "oyle", "bazi", "birkac",
    "tek", "hem", "ancak", "sayesinde", "ragmen", "gore", "dolayi", "uzere", "karsi", "dogru", "yanlis", "sorun",
    "yine", "tekrar", "bugun", "yarin", "dun", "aksam", "sabah", "gece", "ilk", "son", "mesaj", "yaz", "oku",
];

/// short words that are just as common in both languages: no evidence either way
const NEUTRAL: &[&str] = &["on", "can", "ten", "an", "at", "ok", "hey", "ha", "eh", "oh", "hi", "bay", "bas", "dam", "pas", "kar", "tam", "her"];

/// words never touched: commands and names that live in terminals and chats
const NEVER: &[&str] = &[
    "src", "pacman", "sudo", "cd", "ls", "git", "cargo", "npm", "pnpm", "yarn", "pip", "grep", "sed", "awk", "cat",
    "rm", "mv", "cp", "mkdir", "ssh", "scp", "curl", "wget", "systemctl", "journalctl", "nvim", "vim", "nano", "code",
    "make", "cmake", "gcc", "clang", "rustc", "python", "uv", "yay", "paru", "hyprctl", "kitty", "alacritty",
    "wezterm", "foot", "tmux", "zsh", "bash", "fish", "echo", "export", "source", "chmod", "chown", "ln", "tar",
    "unzip", "zip", "docker", "podman", "kubectl", "go", "node", "deno", "bun", "rg", "fd", "fzf", "htop", "btop",
    "fastfetch", "neofetch", "aulad", "quill", "steam", "discord", "firefox", "chromium", "spotify", "claude", "sync",
    "exec", "usb", "hid", "config", "conf", "json", "toml", "yaml", "log", "logs", "sys", "proc", "dev", "tmp", "opt",
    "usr", "etc", "lib", "bin", "var", "home", "root",
];

/// English words whose corrected form is a real Turkish word ("is" -> "iş", "once" -> "önce"): only these are
/// corrected when they stand between Turkish words. Any other English word stays as typed, so "ama this is
/// English" keeps "this".
const TR_FROM_EN: &[&str] = &[
    "aş", "aşk", "bağ", "çay", "çöl", "dağ", "dış", "diş", "dün", "eş", "gün", "güt", "hoş", "içe", "inç", "ırk",
    "iş", "maç", "öde", "öne", "saç", "sağ", "seç", "sır", "tüm", "yön", "yük", "zıt", "önce", "süre", "göre",
    "düne", "döne", "döşe", "öğle", "sağa", "boğa", "doğma", "yoğurt", "basın", "akın", "sarı", "satın", "şans",
    "pençe", "çare", "menü", "virüs", "albüm", "püre", "süper", "tümör", "editör", "mentör", "minör", "reşit",
    "kısmet", "öven", "töre", "yöre", "çöpe", "ünite", "dış", "kuş", "tuş", "baş", "kış", "duş", "düş", "çöp", "şu",
];

/// lowercase, keeping Turkish İ/I apart: İ -> i, I -> ı
pub fn tr_lower(w: &str) -> String {
    w.chars().map(|c| match c { 'İ' => 'i', 'I' => 'ı', c => c.to_lowercase().next().unwrap_or(c) }).collect()
}

/// is this corrected English word a Turkish word worth writing?
pub fn tr_twin(corrected: &str) -> bool {
    TR_FROM_EN.contains(&tr_lower(corrected).as_str())
}

/// lowercase ascii form of a word: ç -> c, İ -> i, I -> i
pub fn fold(w: &str) -> String {
    w.chars().map(|c| asciify(c).unwrap_or(c).to_ascii_lowercase()).collect()
}

pub fn is_english(folded: &str) -> bool {
    en_list().binary_search(&folded).is_ok() && !TR_COMMON.contains(&folded) && !NEUTRAL.contains(&folded)
}

pub fn is_tr_common(folded: &str) -> bool {
    TR_COMMON.contains(&folded)
}

pub fn is_never(folded: &str) -> bool {
    NEVER.contains(&folded)
}

const TR_ENDINGS: &[&str] = &[
    "lar", "ler", "lari", "leri", "larin", "lerin", "larda", "lerde", "lardan", "lerden", "iyor", "uyor", "yorum",
    "yorsun", "yoruz", "yorlar", "misin", "musun", "miyim", "muyum", "mis", "mus", "nin", "nun", "nda", "nde",
    "ndan", "nden", "dan", "den", "tan", "ten", "dir", "dur", "tir", "tur", "acak", "ecek", "acagim", "ecegim",
    "mak", "mek", "masi", "mesi", "siniz", "sunuz", "lik", "luk", "likle", "sin", "sun", "yim", "yum", "dim", "dum",
    "tim", "tum", "dik", "duk", "tik", "tuk", "abilir", "ebilir", "mali", "meli", "sa", "se", "ken",
];

fn tr_ending(folded: &str) -> bool {
    folded.len() >= 5 && TR_ENDINGS.iter().any(|e| folded.ends_with(e))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Lang {
    Tr,
    En,
    Unknown,
}

/// what one word says about the language of the sentence it sits in
pub fn evidence(word: &str) -> Lang {
    if word.chars().any(super::deasc::is_turkish_letter) {
        return Lang::Tr;
    }
    let f = fold(word);
    if f.chars().count() < 2 || NEUTRAL.contains(&f.as_str()) {
        Lang::Unknown
    } else if TR_COMMON.contains(&f.as_str()) {
        Lang::Tr
    } else if is_english(&f) {
        Lang::En
    } else if tr_ending(&f) {
        Lang::Tr
    } else {
        Lang::Unknown
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lists() {
        assert!(is_english("this") && is_english("once") && is_english("issues") && is_english("compiles"));
        assert!(!is_english("bu") && !is_english("cok") && !is_english("on"));
        assert_eq!(evidence("kullaniyorum"), Lang::Tr);
        assert_eq!(evidence("düşünüyorum"), Lang::Tr);
        assert_eq!(evidence("think"), Lang::En);
        assert_eq!(evidence("Claude"), Lang::Unknown);
    }
}
