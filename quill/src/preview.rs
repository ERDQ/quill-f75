//! A live picture of a custom mode: firmware/src/fx_custom.c (cust_draw, pat_value) and its helpers in fx_lib.c /
//! fx.c, run on the host for the 21 x 6 LED grid. Same integer maths, so the shapes and colours match the keyboard;
//! the frame rate (50 per second) and the default stock speed factor are assumed, and key reactions are left out.

use eframe::egui::{self, vec2, Color32, Pos2, Rect, Sense, Ui};

pub const W: usize = 21;
pub const ROWS: usize = 6;
const NLED: usize = W * ROWS;

#[rustfmt::skip]
const SIN8: [u8; 256] = [128,131,134,137,140,143,146,149,152,155,158,162,165,167,170,173,176,179,182,185,188,190,193,196,198,201,203,206,208,211,213,215,218,220,222,224,226,228,230,232,234,235,237,238,240,241,243,244,245,246,248,249,250,250,251,252,253,253,254,254,254,255,255,255,255,255,255,255,254,254,254,253,253,252,251,250,250,249,248,246,245,244,243,241,240,238,237,235,234,232,230,228,226,224,222,220,218,215,213,211,208,206,203,201,198,196,193,190,188,185,182,179,176,173,170,167,165,162,158,155,152,149,146,143,140,137,134,131,128,124,121,118,115,112,109,106,103,100,97,93,90,88,85,82,79,76,73,70,67,65,62,59,57,54,52,49,47,44,42,40,37,35,33,31,29,27,25,23,21,20,18,17,15,14,12,11,10,9,7,6,5,5,4,3,2,2,1,1,1,0,0,0,0,0,0,0,1,1,1,2,2,3,4,5,5,6,7,9,10,11,12,14,15,17,18,20,21,23,25,27,29,31,33,35,37,40,42,44,47,49,52,54,57,59,62,65,67,70,73,76,79,82,85,88,90,93,97,100,103,106,109,112,115,118,121,124];

fn sin8(p: i64) -> i64 {
    SIN8[(p & 255) as usize] as i64
}
fn scale8(v: i64, s: i64) -> i64 {
    ((v & 255) * ((s & 255) + 1)) >> 8
}
fn blend8(a: i64, b: i64, w: i64) -> i64 {
    ((a & 255) * (256 - (w & 255)) + (b & 255) * (w & 255)) >> 8
}
fn qadd8(a: i64, b: i64) -> i64 {
    (a + b).min(255)
}
fn tri8(p: i64) -> i64 {
    let p = p & 255;
    if p < 128 { p * 2 } else { (255 - p) * 2 }
}
fn absd(a: i64, b: i64) -> i64 {
    (a - b).abs().min(255)
}
fn dist8(x: i64, y: i64) -> i64 {
    let (x, y) = (x.abs(), y.abs());
    let (mx, mn) = if x > y { (x, y) } else { (y, x) };
    (mx + (mn >> 1) - (mn >> 3)).min(255)
}
fn atan8(dx: i64, dy: i64) -> i64 {
    let (ax, ay) = (dx.abs(), dy.abs());
    if ax == 0 && ay == 0 {
        return 0;
    }
    let mut a = if ax >= ay { ay * 32 / ax } else { 64 - ax * 32 / ay };
    if dx < 0 {
        a = 128 - a;
    }
    if dy < 0 {
        a = 256 - a;
    }
    a & 255
}
fn cdist(x: i64, y: i64) -> i64 {
    dist8(x * 16 - 160, y * 16 - 40)
}
fn cang(x: i64, y: i64) -> i64 {
    atan8(x * 16 - 160, (y * 16 - 40) * 2)
}
fn h2(x: i64, y: i64) -> i64 {
    let mut h = (x as u32).wrapping_mul(374761393).wrapping_add((y as u32).wrapping_mul(668265263));
    h = (h ^ (h >> 13)).wrapping_mul(1274126177);
    (h >> 24) as i64
}
fn ease(f: i64) -> i64 {
    (f * f * (768 - 2 * f) >> 16).min(255)
}
fn noise8(x: i64, y: i64) -> i64 {
    let (x, y) = (x as u32 as i64, y as u32 as i64);
    let (xi, yi) = (x >> 8, y >> 8);
    let (fx, fy) = (ease(x & 255), ease(y & 255));
    let a = blend8(h2(xi, yi), h2(xi + 1, yi), fx);
    let b = blend8(h2(xi, yi + 1), h2(xi + 1, yi + 1), fx);
    blend8(a, b, fy)
}

type Rgb = [i64; 3];

fn hue(hh: i64) -> Rgb {
    let x = (hh & 255) * 6;
    let (s, f) = (x >> 8, x & 255);
    let q = 255 - f;
    match s {
        0 => [255, f, 0],
        1 => [q, 255, 0],
        2 => [0, 255, f],
        3 => [0, q, 255],
        4 => [f, 0, 255],
        _ => [255, 0, q],
    }
}
fn grad(pal: &[[u8; 3]; 4], t: i64) -> Rgb {
    let u = (t & 255) * 3;
    let (s, f) = ((u >> 8) as usize, u & 255);
    let (a, b) = (pal[s], pal[(s + 1).min(3)]);
    [0, 1, 2].map(|k| blend8(a[k] as i64, b[k] as i64, f))
}
fn dim(c: Rgb, l: i64) -> Rgb {
    c.map(|v| scale8(v, l))
}

/// what fx_custom.c reads from a slot
#[derive(Clone, PartialEq)]
pub struct Mode {
    pub pattern: usize, // P_* order, same as text::PATTERNS
    pub colour: usize,  // 0 palette, 1 rainbow, 2 palette cycle
    pub speed: u8,
    pub scale: u8,
    pub floor: u8,
    pub reverse: bool,
    pub mirror_x: bool,
    pub mirror_y: bool,
    pub invert: bool,
    pub palette: [[u8; 3]; 4],
}

const P_RADAR: usize = 14;
const P_SCANNER: usize = 15;
const P_SPARKLE: usize = 16;
const P_RAIN: usize = 17;
const P_SOLID: usize = 13;

fn pat_value(pat: usize, x: i64, y: i64, t: i64, sc: i64) -> i64 {
    let v = match pat {
        0 => sin8(x * 12 * sc / 64 + t * 2),
        1 => sin8(y * 40 * sc / 64 + t * 2),
        2 => sin8((x + y * 2) * 10 * sc / 64 + t * 2),
        3 => sin8(cdist(x, y) * 5 * sc / 64 - t * 4),
        4 => cang(x, y) + cdist(x, y) * 2 * sc / 64 - t * 2,
        5 => sin8(cang(x, y) * 2 + cdist(x, y) * 6 * sc / 64 - t * 4),
        6 => {
            (sin8(x * 20 * sc / 64 + t) + sin8(y * 40 * sc / 64 - t * 2) + sin8((x + y) * 12 * sc / 64 + t * 3)
                + sin8(cdist(x, y) * 8 - t))
                >> 2
        }
        7 => noise8(x * 60 * sc / 64 + t * 2, y * 60 * sc / 64 + t),
        8 => {
            let n = noise8(x * 80 * sc / 64, y * 80 * sc / 64 + t * 4);
            (n - (5 - y) * 30 + 60).clamp(0, 255)
        }
        9 => {
            let (ax, ay) = ((x * 16 - 160).abs() * sc / 64, (y * 16 - 40).abs() * sc / 64);
            (sin8(ax * 2 + t) + sin8(ay * 4 - t * 2) + sin8(ax + ay + t * 3)) / 3
        }
        10 => {
            if (x + y) & 1 != 0 { sin8(t * 2) } else { 255 - sin8(t * 2) }
        }
        11 => (((x * 16 * sc / 64 + y * 8 + t * 2) as u32 as i64) >> 5) * 64,
        12 => {
            let v = sin8(t * 2);
            scale8(v, v)
        }
        P_RADAR => {
            let d = (t * 3 - cang(x, y)) & 255;
            if d < 100 { 255 - d * 255 / 100 } else { 0 }
        }
        P_SCANNER => {
            let pos = tri8(t * 2) * 20 * 16 >> 8;
            let d = absd(x * 16, pos);
            let w = 48 * sc / 64 + 8;
            if d < w { 255 - d * 255 / w } else { 0 }
        }
        _ => 0,
    };
    v & 255
}

pub struct Preview {
    tacc: u32,
    a: [i64; NLED],
    h0: i64,
    rng: u32,
    last: f64,
    frames: f64,
}

impl Preview {
    pub fn new() -> Preview {
        Preview { tacc: 0, a: [0; NLED], h0: 0, rng: 0x1234_5678, last: 0.0, frames: 0.0 }
    }

    fn rnd(&mut self) -> u32 {
        let mut x = self.rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.rng = x;
        x
    }

    fn step(&mut self, m: &Mode, step: u32) {
        let speed = if m.speed == 0 { 64 } else { m.speed as u32 };
        self.tacc = self.tacc.wrapping_add(step * speed >> 6);
        if m.pattern == P_SPARKLE {
            for v in self.a.iter_mut() {
                *v = scale8(*v, 215);
            }
            let n = 1 + (m.scale >> 6);
            for _ in 0..n {
                if self.rnd() & 1 != 0 {
                    let i = self.rnd() as usize % NLED;
                    self.a[i] = 255;
                }
            }
        } else if m.pattern == P_RAIN {
            for v in self.a.iter_mut() {
                *v = scale8(*v, 200);
            }
            self.h0 = (self.h0 + ((step as i64 * m.speed as i64) >> 8) + 1) & 255;
            if self.h0 >= 40 {
                self.h0 = 0;
                for i in (W..NLED).rev() {
                    if self.a[i - W] > 200 {
                        self.a[i] = 255;
                    }
                }
                for i in 0..W {
                    self.a[i] = if self.rnd() % 12 == 0 { 255 } else { scale8(self.a[i], 120) };
                }
            }
        }
    }

    /// colours of the 126 LEDs now
    fn frame(&self, m: &Mode) -> Vec<Color32> {
        let sc = if m.scale == 0 { 64 } else { m.scale as i64 };
        let mut t = (self.tacc >> 8) as i64;
        if m.reverse {
            t = (-(t as i32) as u32) as i64;
        }
        let (pat, cm, floor) = (m.pattern, m.colour, m.floor as i64);
        let mut out = Vec::with_capacity(NLED);
        for y in 0..ROWS as i64 {
            for x in 0..W as i64 {
                let i = (y * W as i64 + x) as usize;
                let xx = if m.mirror_x && x > 10 { 20 - x } else { x };
                let yy = if m.mirror_y && y > 2 { 5 - y } else { y };
                let mut v = if pat == P_SPARKLE || pat == P_RAIN { self.a[i] } else { pat_value(pat, xx, yy, t, sc) };
                if m.invert {
                    v = 255 - v;
                }
                let c = if pat >= P_RADAR {
                    let pos = (xx * 8 + t / 2) & 255;
                    let c = if cm == 1 { hue(pos) } else { grad(&m.palette, if cm == 2 { tri8(t) } else { tri8(pos) }) };
                    dim(c, qadd8(floor, scale8(v, 255 - floor)))
                } else if pat == P_SOLID {
                    if cm == 1 { hue(t) } else { grad(&m.palette, if cm == 2 { tri8(t) } else { 0 }) }
                } else if cm == 1 {
                    hue(v)
                } else {
                    grad(&m.palette, if cm == 2 { tri8(v + t) } else { v })
                };
                out.push(Color32::from_rgb(c[0] as u8, c[1] as u8, c[2] as u8));
            }
        }
        out
    }

    /// draw the grid at the window's width, advancing the animation by the time since the last call
    pub fn show(&mut self, ui: &mut Ui, m: &Mode) {
        let now = ui.input(|i| i.time);
        if self.last == 0.0 {
            self.last = now;
        }
        self.frames += ((now - self.last) * 50.0).min(10.0);
        self.last = now;
        let step = 2560 / 0x96 * 10; // fx.c with the stock default speed factor
        while self.frames >= 1.0 {
            self.step(m, step);
            self.frames -= 1.0;
        }
        let colours = self.frame(m);

        let w = ui.available_width().min(640.0);
        let gap = 3.0;
        let key = (w - gap * (W as f32 - 1.0) - 24.0) / W as f32;
        let h = key * ROWS as f32 + gap * (ROWS as f32 - 1.0) + 24.0;
        let (rect, _) = ui.allocate_exact_size(vec2(w, h), Sense::hover());
        let p = ui.painter();
        p.rect_filled(rect, 12.0, Color32::from_rgb(0x16, 0x17, 0x1a));
        let origin = rect.min + vec2(12.0, 12.0);
        for (i, c) in colours.iter().enumerate() {
            let (x, y) = ((i % W) as f32, (i / W) as f32);
            let r = Rect::from_min_size(Pos2::new(origin.x + x * (key + gap), origin.y + y * (key + gap)), egui::Vec2::splat(key));
            p.rect_filled(r.expand(1.5), 4.0, c.gamma_multiply(0.25));
            p.rect_filled(r, 3.0, *c);
        }
        ui.ctx().request_repaint();
    }
}
