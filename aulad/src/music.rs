//! Now playing on the keyboard (custom firmware v61+, cable): port of tools/aula_music.py.
//!
//! Quickshell sends {"cmd": "music", "active": true, "title", "artist", "pos", "len", "paused", "cover", "bar",
//! "color"} on every change ({"active": false} clears). The worker calls `tick()` often; it sends
//!   04 E5 11 meta (flags, position, length, bar colour, title)   12 artist   13 palette   14 pixels 0..42   1F off
//! and once per track the backlight colour (04 E2) = the cover's main colour, unless the keyboard's
//! Settings > Music is off (v65 reply byte 11). The firmware counts the position itself: a refresh every 3 s.
//! Covers are fetched and converted on their own thread, so the keyboard never waits for the network.

use crate::hid::pk;
use crate::link::Link;
use serde_json::Value;
use std::io;
use std::sync::mpsc::Sender;
use std::time::{Duration, Instant};

const REFRESH: Duration = Duration::from_secs(3);
const MINT: [u8; 3] = [110, 231, 183];

pub struct Cover {
    pub pix: Vec<u8>, // 2048 bytes: 64x64, 4 bits a pixel, high nibble first
    pub pal: Vec<u8>, // 32 bytes: 16 x RGB565 little endian
    pub accent: [u8; 3],
}

#[derive(Default)]
pub struct Music {
    st: Value,
    st_t: Option<Instant>,
    sent_cover: Option<String>,
    cov: Option<Cover>,
    cov_url: Option<String>,
    cov_pending: bool,
    coloured: Option<(String, String, String)>,
    sent_on: bool,
    sent_artist: Option<String>,
    last: Option<Instant>,
    need: bool,
    retry_at: Option<Instant>,
    pub enabled: bool,
}

fn s(v: &Value, k: &str) -> String {
    v.get(k).and_then(|x| x.as_str()).unwrap_or("").to_string()
}

/// UTF-8, at most n-1 bytes (never half a character) + NUL
fn text(st: &str, n: usize) -> Vec<u8> {
    let mut k = st.len().min(n - 1);
    while !st.is_char_boundary(k) {
        k -= 1;
    }
    let mut b = st.as_bytes()[..k].to_vec();
    b.push(0);
    b
}

impl Music {
    pub fn new() -> Music {
        Music { st: serde_json::json!({"active": false}), enabled: true, ..Default::default() }
    }

    pub fn update(&mut self, req: &Value) {
        self.st = req.clone();
        self.st_t = Some(Instant::now());
        self.need = true;
    }

    pub fn cover_done(&mut self, url: &str, c: Option<Cover>) {
        if self.cov_url.as_deref() == Some(url) {
            self.cov = c;
            self.cov_pending = false;
            self.need = true;
        }
    }

    fn active(&self) -> bool {
        self.st.get("active").and_then(|v| v.as_bool()).unwrap_or(false)
    }

    /// when the worker should call tick() next (None = nothing to do until a new line)
    pub fn due(&self) -> Option<Instant> {
        if !self.active() {
            return if self.sent_on && self.need { Some(Instant::now()) } else { None };
        }
        if self.need && !self.retry_at.is_some_and(|t| t > Instant::now()) {
            return Some(Instant::now());
        }
        let t = self.last.map(|l| l + REFRESH).unwrap_or_else(Instant::now);
        Some(self.retry_at.map_or(t, |r| r.max(t)))
    }

    fn meta(&self, with_cover: bool, acc: [u8; 3]) -> (u8, u8, Vec<u8>) {
        let paused = self.st.get("paused").and_then(|v| v.as_bool()).unwrap_or(false);
        let mut pos = self.st.get("pos").and_then(|v| v.as_f64()).unwrap_or(0.0);
        if !paused {
            pos += self.st_t.map(|t| t.elapsed().as_secs_f64()).unwrap_or(0.0); // time since the shell's last line
        }
        let len = self.st.get("len").and_then(|v| v.as_f64()).unwrap_or(0.0).max(0.0) as u64;
        let bar = self.st.get("bar").and_then(|v| v.as_bool()).unwrap_or(true);
        let flags = (!paused as u8) | (bar as u8) << 1 | (with_cover as u8) << 2;
        let mut m = vec![];
        m.extend_from_slice(&((pos.max(0.0) * 10.0) as u64).min(65535).to_le_bytes()[..2]);
        m.extend_from_slice(&len.min(65535).to_le_bytes()[..2]);
        m.extend_from_slice(&acc);
        m.push(0);
        m.extend(text(&s(&self.st, "title"), 48));
        (0x11, flags, m)
    }

    /// run on the worker with the keyboard open; `fetch` starts a cover download
    pub fn tick(&mut self, w: Option<Link>, fetch: &Sender<String>) {
        let now = Instant::now();
        if !self.active() {
            if self.sent_on && self.need {
                if let Some(mut w) = w {
                    if self.send(&mut w, &[(0x1F, 0, vec![])], None).unwrap_or(false) {
                        self.sent_on = false;
                        self.sent_cover = None;
                        self.coloured = None;
                        self.sent_artist = None;
                    }
                }
            }
            self.need = false;
            return;
        }
        if !self.need && self.last.is_some_and(|l| now - l < REFRESH) {
            return;
        }
        if self.retry_at.is_some_and(|t| t > now) {
            return;
        }
        let Some(mut w) = w else {
            self.last = Some(now);
            return;
        };
        let url = s(&self.st, "cover");
        let artist = s(&self.st, "artist");
        let key = (s(&self.st, "title"), artist.clone(), url.clone());
        if self.cov_url.as_deref() != Some(url.as_str()) {
            // new song: time, title and the F-key bar first (fast), the cover once it has been fetched
            let first = [(0x12, 0, text(&artist, 48)), self.meta(false, MINT)];
            if self.send(&mut w, &first, None).unwrap_or(false) {
                self.sent_on = true;
                self.sent_artist = Some(artist.clone());
            }
            self.cov_url = Some(url.clone());
            self.cov = None;
            self.sent_cover = None;
            self.cov_pending = !url.is_empty();
            if self.cov_pending {
                let _ = fetch.send(url.clone());
            }
        }
        let mut pks: Vec<(u8, u8, Vec<u8>)> = vec![];
        let acc = self.cov.as_ref().map(|c| c.accent).unwrap_or(MINT);
        if let Some(c) = &self.cov {
            if self.sent_cover.as_deref() != Some(url.as_str()) {
                pks.push((0x13, 0, c.pal.clone()));
                for n in 0..43usize {
                    let e = (n * 48 + 48).min(c.pix.len());
                    pks.push((0x14, n as u8, c.pix[n * 48..e].to_vec()));
                }
            }
        }
        if self.sent_artist.as_deref() != Some(artist.as_str()) {
            pks.push((0x12, 0, text(&artist, 48)));
        }
        pks.push(self.meta(self.cov.is_some(), acc)); // last, so its position is the freshest
        let want_colour = self.st.get("color").and_then(|v| v.as_bool()).unwrap_or(true);
        // not while the cover is still loading: the colour is set once per track, from the cover
        let colour = (want_colour && !self.cov_pending && self.coloured.as_ref() != Some(&key)).then_some(acc);
        match self.send(&mut w, &pks, colour) {
            Ok(true) => {
                self.sent_on = true;
                if self.cov.is_some() {
                    self.sent_cover = Some(url);
                }
                if colour.is_some() && (self.enabled || w.radio()) {
                    self.coloured = Some(key);
                }
                self.sent_artist = Some(artist);
                self.need = false;
            }
            Ok(false) => self.retry_at = Some(now + Duration::from_secs(60)), // firmware older than v61
            Err(_) => {}
        }
        self.last = Some(Instant::now());
    }

    /// a link change (cable <-> 2.4G): send everything again
    pub fn relink(&mut self) {
        self.sent_cover = None;
        self.sent_artist = None;
        self.cov_url = None;
        self.coloured = None;
        self.need = true;
        self.retry_at = None;
    }

    /// one 04 E5 packet: the main loop answers late while the screen redraws, so wait for the reply (up to
    /// 250 ms) instead of sending again, which would restart it
    fn xfer(&mut self, w: &mut Link, sub: u8, a5: u8, data: &[u8]) -> io::Result<bool> {
        let mut p = pk(&[0x04, 0xE5, 0, 0, sub, a5]);
        let n = data.len().min(56);
        p[8..8 + n].copy_from_slice(&data[..n]);
        let radio = w.radio();
        match w.cmd(&p, b"MU")? {
            Some(r) => {
                if !radio && r[10] >= 2 {
                    self.enabled = r[11] != 0;
                }
                Ok(true)
            }
            None => Ok(false),
        }
    }

    fn send(&mut self, w: &mut Link, pks: &[(u8, u8, Vec<u8>)], colour: Option<[u8; 3]>) -> io::Result<bool> {
        let _l = if w.radio() { None } else { Some(crate::hid::Lock::take()?) };
        let last = pks.len().saturating_sub(1);
        for (i, (sub, a5, d)) in pks.iter().enumerate() {
            // 2.4G: no 04 E2 answer and no Settings > Music byte to read; meta flag 0x80 makes v66 firmware set the
            // backlight to the meta's bar colour itself (only when its music setting is on)
            let a5 = if w.radio() && colour.is_some() && i == last && *sub == 0x11 { *a5 | 0x80 } else { *a5 };
            if !self.xfer(w, *sub, a5, d)? {
                eprintln!("aulad: keyboard does not answer 04 E5 (firmware older than v61?)");
                return Ok(false);
            }
        }
        if let (Some(c), Link::Cable(cw)) = (colour, &*w) {
            if self.enabled {
                // the cover colour goes as it is (the Python bridge did not calibrate it either)
                let p = pk(&[0x04, 0xE2, 0, 0, c[0], c[1], c[2], 0, 0]);
                cw.xfer(&p, 30, |r| &r[8..10] == b"CL")?;
            }
        }
        w.park()?;
        Ok(true)
    }
}

// ---------------------------------------------------------------- cover conversion

fn rgb565(c: [u8; 3]) -> u16 {
    ((c[0] as u16 >> 3) << 11) | ((c[1] as u16 >> 2) << 5) | (c[2] as u16 >> 3)
}

/// median cut: split the box with the largest squared error along its widest channel until `n` boxes; colour = mean
fn median_cut(px: &[[u8; 3]], n: usize) -> Vec<[u8; 3]> {
    let mut boxes: Vec<Vec<[u8; 3]>> = vec![px.to_vec()];
    while boxes.len() < n {
        // the box with the largest (range x pixel count) that can still be split
        let mut best = None;
        let mut best_score = 0u64;
        for (i, b) in boxes.iter().enumerate() {
            if b.len() < 2 {
                continue;
            }
            let (mut lo, mut hi) = ([255u8; 3], [0u8; 3]);
            for p in b {
                for c in 0..3 {
                    lo[c] = lo[c].min(p[c]);
                    hi[c] = hi[c].max(p[c]);
                }
            }
            let range = (0..3).map(|c| (hi[c] - lo[c]) as u64).max().unwrap();
            // total squared error of the box: splits where the colours really spread, not only big flat areas
            let mut sum = [0u64; 3];
            let mut sq = [0u64; 3];
            for p in b {
                for c in 0..3 {
                    sum[c] += p[c] as u64;
                    sq[c] += (p[c] as u64) * (p[c] as u64);
                }
            }
            let k = b.len() as u64;
            let score: u64 = (0..3).map(|c| sq[c] - sum[c] * sum[c] / k).sum();
            if range > 0 && score > best_score {
                best_score = score;
                best = Some(i);
            }
        }
        let Some(i) = best else { break };
        let mut b = boxes.swap_remove(i);
        let (mut lo, mut hi) = ([255u8; 3], [0u8; 3]);
        for p in &b {
            for c in 0..3 {
                lo[c] = lo[c].min(p[c]);
                hi[c] = hi[c].max(p[c]);
            }
        }
        let ch = (0..3).max_by_key(|&c| hi[c] - lo[c]).unwrap();
        b.sort_unstable_by_key(|p| p[ch]);
        let other = b.split_off(b.len() / 2);
        boxes.push(b);
        boxes.push(other);
    }
    boxes.iter().filter(|b| !b.is_empty()).map(|b| {
        let mut sum = [0u64; 3];
        for p in b {
            for c in 0..3 {
                sum[c] += p[c] as u64;
            }
        }
        let k = b.len() as u64;
        [(sum[0] / k) as u8, (sum[1] / k) as u8, (sum[2] / k) as u8]
    }).collect()
}

fn nearest(pal: &[[u8; 3]], c: [i32; 3]) -> usize {
    let mut best = 0;
    let mut bd = i64::MAX;
    for (i, p) in pal.iter().enumerate() {
        let d: i64 = (0..3).map(|k| { let x = (p[k] as i32 - c[k]) as i64; x * x }).sum();
        if d < bd {
            bd = d;
            best = i;
        }
    }
    best
}

/// palette indices with Floyd-Steinberg error diffusion
fn dither(px: &[[u8; 3]], w: usize, h: usize, pal: &[[u8; 3]]) -> Vec<u8> {
    let mut err = vec![[0i32; 3]; w * h];
    let mut out = vec![0u8; w * h];
    for y in 0..h {
        for x in 0..w {
            let i = y * w + x;
            let c = [0, 1, 2].map(|k| (px[i][k] as i32 + err[i][k] / 16).clamp(0, 255));
            let n = nearest(pal, c);
            out[i] = n as u8;
            let e = [0, 1, 2].map(|k| c[k] - pal[n][k] as i32);
            let mut add = |xx: isize, yy: usize, f: i32| {
                if xx >= 0 && (xx as usize) < w && yy < h {
                    let j = yy * w + xx as usize;
                    for k in 0..3 {
                        err[j][k] += e[k] * f;
                    }
                }
            };
            add(x as isize + 1, y, 7);
            add(x as isize - 1, y + 1, 3);
            add(x as isize, y + 1, 5);
            add(x as isize + 1, y + 1, 1);
        }
    }
    out
}

fn rgb_to_hsv(c: [f64; 3]) -> (f64, f64, f64) {
    let (r, g, b) = (c[0], c[1], c[2]);
    let mx = r.max(g).max(b);
    let mn = r.min(g).min(b);
    let v = mx;
    if mx == mn {
        return (0.0, 0.0, v);
    }
    let s = (mx - mn) / mx;
    let (rc, gc, bc) = ((mx - r) / (mx - mn), (mx - g) / (mx - mn), (mx - b) / (mx - mn));
    let h = if r == mx { bc - gc } else if g == mx { 2.0 + rc - bc } else { 4.0 + gc - rc };
    ((h / 6.0).rem_euclid(1.0), s, v)
}

fn hsv_to_rgb(h: f64, s: f64, v: f64) -> [f64; 3] {
    if s == 0.0 {
        return [v, v, v];
    }
    let i = (h * 6.0).floor();
    let f = h * 6.0 - i;
    let (p, q, t) = (v * (1.0 - s), v * (1.0 - s * f), v * (1.0 - s * (1.0 - f)));
    match i as i32 % 6 {
        0 => [v, t, p],
        1 => [q, v, p],
        2 => [p, v, t],
        3 => [p, q, v],
        4 => [t, p, v],
        _ => [v, p, q],
    }
}

/// the most visible vivid colour: big and saturated wins, then pushed to full brightness
fn accent(img: &image::RgbImage) -> [u8; 3] {
    let small = image::imageops::resize(img, 48, 48, image::imageops::FilterType::CatmullRom);
    let px: Vec<[u8; 3]> = small.pixels().map(|p| p.0).collect();
    let pal = median_cut(&px, 8);
    let mut count = vec![0u32; pal.len()];
    for p in &px {
        count[nearest(&pal, [p[0] as i32, p[1] as i32, p[2] as i32])] += 1;
    }
    let mut best = MINT;
    let mut score = -1.0;
    for (i, c) in pal.iter().enumerate() {
        let (_, s, v) = rgb_to_hsv(c.map(|x| x as f64 / 255.0));
        let sc = count[i] as f64 * s.powf(1.5) * (0.3 + v);
        if v > 0.15 && sc > score {
            score = sc;
            best = *c;
        }
    }
    let (h, s, _) = rgb_to_hsv(best.map(|x| x as f64 / 255.0));
    if s < 0.15 {
        return [255, 255, 255]; // grey cover: white
    }
    hsv_to_rgb(h, s.max(0.6), 1.0).map(|x| (x * 255.0) as u8)
}

pub fn convert(bytes: &[u8]) -> Result<Cover, String> {
    let img = image::load_from_memory(bytes).map_err(|e| e.to_string())?.to_rgb8();
    let small = image::imageops::resize(&img, 64, 64, image::imageops::FilterType::Lanczos3);
    let px: Vec<[u8; 3]> = small.pixels().map(|p| p.0).collect();
    let mut pal = median_cut(&px, 16);
    while pal.len() < 16 {
        pal.push([0, 0, 0]);
    }
    let idx = dither(&px, 64, 64, &pal);
    let pix = idx.chunks(2).map(|c| (c[0] & 15) << 4 | (c[1] & 15)).collect();
    let pal565 = pal.iter().flat_map(|c| rgb565(*c).to_le_bytes()).collect();
    Ok(Cover { pix, pal: pal565, accent: accent(&img) })
}

pub fn fetch(url: &str) -> Result<Cover, String> {
    let agent: ureq::Agent = ureq::Agent::config_builder().timeout_global(Some(Duration::from_secs(8))).build().into();
    let mut r = agent.get(url).call().map_err(|e| e.to_string())?;
    let b = r.body_mut().with_config().limit(16 << 20).read_to_vec().map_err(|e| e.to_string())?;
    convert(&b)
}
