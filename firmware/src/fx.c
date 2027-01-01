/* Custom RGB effects for the stock AULA F75 Max firmware v1.10 (patched in, not QMK).
 * Written from scratch; effect ideas only (no third-party code).
 *
 * Integration (see make_image.py):
 *  - draw: each stock draw-dispatcher case used by a replaced mode calls a generated
 *    hook_XXXX(), which runs fx_draw() when the current user mode (settings+2) is ours,
 *    otherwise the original stock effect.
 *  - keys: the stock key-event call (0x38ea -> 0x362a) goes through fx_key() first.
 * Output: stock effect arrays R/G/B/M (126 LEDs, index = row*21 + col, Esc = 0);
 * the stock compositor then applies brightness, Caps/BT indicators and PWM.
 */
#include <stdint.h>
#include "sintab.h"

#define S   ((volatile uint8_t *)0x20000150)       /* lighting settings */
#define S16(o) (*(volatile uint16_t *)(0x20000150 + (o)))

/* v64: every write of the stock page writer 0x1eda (copy a 1 KB internal flash page, change len bytes at off, erase,
   program; the core stalls ~5-13 ms, the page wears) goes through here: the same bytes again are not written at all.
   Counts and the last callers are kept at FW_DIAG for 04 E8 reads. */
typedef struct { uint32_t magic, writes, skips; uint32_t who[8]; uint16_t where[8]; uint8_t pos, pad[3]; } fwd_t;
#define FW_DIAG ((fwd_t *)0x20006d00)
#define FWD_MAGIC 0x46574431u
static int lt_flashw(uint32_t page, const uint8_t *src, int off, int len, uint32_t who);   /* v104 lat, ui.c */
void fx_flashw(uint32_t page, const uint8_t *src, int off, int len)
{
    uint32_t who = (uint32_t)__builtin_return_address(0);
    if (lt_flashw(page, src, off, len, who)) return;     /* v104 lat 5: held while typing */
    fwd_t *d = FW_DIAG;
    if (d->magic != FWD_MAGIC) { uint8_t *p = (uint8_t *)d; for (unsigned i = 0; i < sizeof *d; i++) p[i] = 0; d->magic = FWD_MAGIC; }
    const volatile uint8_t *cur = (const volatile uint8_t *)(page + (uint32_t)off);
    int same = 1;
    for (int i = 0; i < len; i++) if (cur[i] != src[i]) { same = 0; break; }
    uint8_t k = (uint8_t)(d->pos++ & 7);
    d->who[k] = who | (same ? 0x80000000u : 0); d->where[k] = (uint16_t)((page >> 4) + (uint32_t)off);
    if (same) { d->skips++; return; }
    d->writes++;
    ((void (*)(uint32_t, const uint8_t *, int, int))(0x1eda | 1))(page, src, off, len);
}
#define R   ((volatile uint8_t *)0x20001b3c)
#define G   ((volatile uint8_t *)0x20001bba)
#define B   ((volatile uint8_t *)0x20001c38)
#define M   ((volatile uint8_t *)0x20001cb6)
#define EV  ((volatile uint8_t *)0x20000040)       /* stock key event: +5 key, +9 pressed */
#define T1  ((const uint8_t *)0x1406d)            /* stock key -> (col,row) */
#define T2  ((const uint8_t *)0x1415d)            /* stock (col,row) -> LED, 20 = none */
#define PAL ((const uint8_t *)0x13f1a)            /* stock colour palette: 8 RGB triples */
/* settings+0 = colour index (Fn colour key): 0..7 = PAL colour, 8 = colourful; settings+0xa = max index */

#define NLED 126
#define W 21
#define ROWS 6
#define COLS 15
#define FRAME_TICKS 20                             /* animation tick period we request */

enum { AURORA, FIRE, OCEAN, SUNSET, MATRIX, RAIN, CONSTELLATION, TWINKLE, TRAILS, COMET,
       RIPPLE_RAINBOW, SCANNER, CHECKER, KEY_RIPPLE, HEATMAP, PLASMA, LAVA,
       STORM, BLACKHOLE, LIGHTNING, METEOR, PACIFICA, POLAR, CANDLE, KEYBOLT, NFX };
#define MORE_BASE 0x40                      /* effect ids MORE_BASE + n = fx_more.c mode n */
#define CUST_BASE 0xA0                      /* effect ids CUST_BASE + n = custom slot n (fx_custom.c) */

/* All stock modes removed except 0 (LED off). User modes 1..NACTIVE map to effects via ACTIVE[].
   Effect library above stays in the source for reuse; only effects listed in ACTIVE are reachable. */
#define FIRST_MODE 1
#define STOCK 0xfe                          /* ACTIVE[m-1] == STOCK: user mode m runs stock mode m */
static const uint8_t ACTIVE[] = {
    STORM,          /* 1 rain + lightning */
    BLACKHOLE,      /* 2 */
    LIGHTNING,      /* 3 */
    STOCK,          /* 4 Glittering (stock mode 4) */
    METEOR,         /* 5 */
    PACIFICA,       /* 6 */
    POLAR,          /* 7 polar lights */
    CANDLE,         /* 8 */
    KEYBOLT,        /* 9 rain + a bolt somewhere random on every key press */
#define CU(n) (CUST_BASE + (n))    /* v41: user-made modes from the flash store (fx_custom.c) */
#ifndef MORE_MODES
    CU(0), CU(1), CU(2), CU(3), CU(4), CU(5), CU(6), CU(7), CU(8), CU(9),   /* 10..19 */
    STOCK,                          /* 20 = stock per-key custom mode */
    CU(10), CU(11), CU(12), CU(13), CU(14), CU(15),                         /* 21..26 */
#endif
#ifdef MORE_MODES                   /* "mods" set: library effects, then fx_more.c (MORE_BASE + n) */
    AURORA, FIRE, OCEAN, SUNSET, MATRIX, RAIN, CONSTELLATION, TWINKLE, TRAILS, COMET,     /* 10..19 */
    STOCK,                          /* 20 = stock per-key custom mode, keep its number */
    RIPPLE_RAINBOW, SCANNER, CHECKER, KEY_RIPPLE, HEATMAP, PLASMA, LAVA,                 /* 21..27 */
#define MB(n) (MORE_BASE + (n))
    MB(0), MB(1), MB(2), MB(3), MB(4), MB(5), MB(6), MB(7), MB(8), MB(9), MB(10), MB(11), MB(12),
    MB(13), MB(14), MB(15), MB(16), MB(17), MB(18), MB(19), MB(20), MB(21), MB(22), MB(23), MB(24), MB(25),
    MB(26), MB(27), MB(28), MB(29), MB(30), MB(31), MB(32), MB(33), MB(34), MB(35), MB(36), MB(37), MB(38),
    MB(39), MB(40), MB(41), MB(42), MB(43), MB(44), MB(45), MB(46), MB(47), MB(48), MB(49), MB(50), MB(51),
    CU(0), CU(1), CU(2), CU(3), CU(4), CU(5), CU(6), CU(7), CU(8), CU(9), CU(10), CU(11), CU(12), CU(13),
    CU(14), CU(15),                 /* 80..95 */
#endif
};
#define NACTIVE ((int)sizeof ACTIVE)
const uint8_t fx_count = NACTIVE;           /* read by make_image.py to set the Fn wrap limit */
#define STOCK_HOOK_ID 7                     /* internal effect id whose case we wrap */

#define NRIP 8
#define NBOLT 8
typedef struct {
    uint32_t magic;
    uint32_t t;            /* phase accumulator, 1/256 units */
    uint32_t frame;
    uint32_t rng;
    uint8_t  mode;
    uint8_t  a[NLED];      /* per-LED scratch: fire heat / trail intensity / sparkle level */
    uint8_t  h[NLED];      /* per-LED scratch: hue */
    uint8_t  heat[NLED];   /* typing heatmap, survives mode changes */
    uint16_t colpos[COLS]; /* matrix / rain head position, 1/16 rows */
    uint8_t  colspd[COLS];
    struct { uint8_t led, live; uint16_t age; uint8_t hue; } rip[NRIP];
    uint8_t  rip_next;
    int16_t  bx[4], by[4], bvx[4], bvy[4];   /* lava blobs, 1/16 key units */
    uint8_t  lflash, lpulses, lgap, lcol;    /* lightning engine */
    uint16_t lwait;
    int16_t  mx[4], my[4];                   /* meteors, 1/16 keys */
    uint8_t  mvx[4], mvy[4], mh[4];
    int16_t  clevel, ctarget;                /* candle */
    uint8_t  initmode;
    uint8_t usercol;                    /* colour index the user last chose (0..7 palette, 8 colourful) */
    uint8_t setcol;                     /* S[0] as fx_init left it: a different S[0] later = user chose a colour */
    struct { uint8_t col[ROWS], top, len, pulses, gap, age; } bolt[NBOLT];   /* local bolts (modes 3, 9) */
    uint8_t  presses;                        /* key presses not yet turned into bolts */                       /* last mode seen by fx_init (colour key re-inits same mode) */
    uint8_t  real[NLED];   /* 1 = LED index exists (from stock key->LED table) */
} state_t;
#define ST ((state_t *)0x20007000)
#define MAGIC 0xF75FC0DEu

/* ---------- helpers ---------- */
static uint32_t rnd(void)
{
    uint32_t x = ST->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return ST->rng = x;
}
static uint8_t blend8(uint8_t a, uint8_t b, uint8_t w) { return (uint8_t)((a * (256u - w) + b * w) >> 8); }
static uint8_t scale8(uint8_t v, uint8_t s) { return (uint8_t)((v * (s + 1u)) >> 8); }
static uint8_t sin8(uint32_t p) { return SIN8[p & 255]; }
static uint8_t qadd8(uint32_t a, uint32_t b) { a += b; return a > 255 ? 255 : (uint8_t)a; }
static uint8_t dist8(int x, int y)            /* cheap euclid approx, args in any unit */
{
    if (x < 0) x = -x;
    if (y < 0) y = -y;
    int mx = x > y ? x : y, mn = x > y ? y : x;
    int d = mx + (mn >> 1) - (mn >> 3);
    return d > 255 ? 255 : (uint8_t)d;
}
static void put(int i, uint8_t r, uint8_t g, uint8_t b);
static void put_blend(int i, const uint8_t *c0, const uint8_t *c1, uint8_t w, uint8_t lvl)
{
    put(i, scale8(blend8(c0[0], c1[0], w), lvl), scale8(blend8(c0[1], c1[1], w), lvl),
        scale8(blend8(c0[2], c1[2], w), lvl));
}
static void hue(uint8_t hh, uint8_t lvl, int i)  /* full-saturation hue wheel 0..255 */
{
    uint32_t x = hh * 6u; uint8_t s = x >> 8, f = (uint8_t)x, q = 255 - f, r, g, b;
    switch (s) {
    case 0: r = 255; g = f; b = 0; break;
    case 1: r = q; g = 255; b = 0; break;
    case 2: r = 0; g = 255; b = f; break;
    case 3: r = 0; g = q; b = 255; break;
    case 4: r = f; g = 0; b = 255; break;
    default: r = 255; g = 0; b = q; break;
    }
    put(i, scale8(r, lvl), scale8(g, lvl), scale8(b, lvl));
}
void fx_scan_now(void);              /* ui.c: hand a finished key-scan pass on now */
#define POLL(i) do { if (((i) & 7) == 7 && *(volatile uint8_t *)0x20000042) fx_scan_now(); } while (0)
/* v46: every effect writes its LEDs through put(): handing waiting key-scan passes on here covers all their loops
   (the rain / matrix colour loop had none and made passes wait up to ~0.75 ms) */
static void put(int i, uint8_t r, uint8_t g, uint8_t b) { R[i] = r; G[i] = g; B[i] = b; M[i] = 255; POLL(i); }
static void clear(void) { for (int i = 0; i < NLED; i++) put(i, 0, 0, 0); }

/* ---------- effects ---------- */
static void fx_aurora(uint32_t p)
{
    static const uint8_t g[3] = {10, 230, 110}, v[3] = {120, 30, 230}, d[3] = {0, 8, 20};
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            uint8_t band = sin8(c * 14 + (p >> 1) + sin8(r * 30 + p) / 4);
            uint8_t curtain = sin8(r * 45 - p + c * 6);
            uint8_t mix = blend8(curtain, band, 128);
            uint8_t lvl = qadd8(30, scale8(mix, 225));
            uint8_t w = sin8(c * 9 + (p >> 2));
            uint8_t rr = blend8(g[0], v[0], w), gg = blend8(g[1], v[1], w), bb = blend8(g[2], v[2], w);
            put(r * W + c, blend8(d[0], rr, lvl), blend8(d[1], gg, lvl), blend8(d[2], bb, lvl));
        }
}

static void fx_fire(void)
{
    uint8_t *h = ST->a;                     /* heat[row][col], row 0 = top */
    for (int c = 0; c < W; c++) {
        for (int r = 0; r < ROWS; r++) {    /* cool, harder towards the top */
            uint8_t cool = (uint8_t)((((rnd() & 255) * 30) >> 8) + 22 + (ROWS - 1 - r) * 6);
            h[r * W + c] = h[r * W + c] > cool ? h[r * W + c] - cool : 0;
        }
        for (int r = 0; r < ROWS - 1; r++) { /* rise: take from row below and its neighbours */
            int cl = c > 0 ? c - 1 : c, cr = c < W - 1 ? c + 1 : c;
            h[r * W + c] = (uint8_t)((h[(r + 1) * W + c] * 2u + h[(r + 1) * W + cl] + h[(r + 1) * W + cr]) >> 2);
        }
        if ((rnd() & 3) == 0) {             /* sparks in the bottom row */
            int i = (ROWS - 1) * W + c;
            h[i] = qadd8(h[i], 150 + (rnd() & 95));
        }
    }
    for (int i = 0; i < NLED; i++) {        /* heat -> black, red, orange, yellow, white */
        uint8_t t = h[i];
        if (t < 85)       put(i, t * 3, 0, 0);
        else if (t < 170) put(i, 255, (t - 85) * 3, 0);
        else              put(i, 255, 255, (t - 170) * 2);
    }
}

static void fx_ocean(uint32_t p)
{
    static const uint8_t deep[3] = {0, 18, 110}, aqua[3] = {0, 190, 210};
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            uint8_t a = sin8(c * 16 + r * 22 + p), b = sin8(c * 7 - r * 34 + p * 2 + 60);
            uint8_t w = (uint8_t)((a + b) >> 1);
            int i = r * W + c;
            put_blend(i, deep, aqua, w, 255);
            if (a > 225 && b > 200) put(i, 200, 240, 255);   /* foam */
        }
}

static void fx_sunset(uint32_t p)
{
    static const uint8_t top[3] = {90, 10, 140}, mid[3] = {230, 40, 70}, low[3] = {255, 140, 10};
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            int y = r * 51 + (sin8(c * 10 + p) - 128) / 3;    /* 0 (top) .. 255 (bottom) */
            if (y < 0) y = 0;
            if (y > 255) y = 255;
            int i = r * W + c;
            if (y < 128) put_blend(i, top, mid, (uint8_t)(y * 2), 255);
            else         put_blend(i, mid, low, (uint8_t)((y - 128) * 2), 255);
        }
}

static void streams(uint8_t base_r, uint8_t base_g, uint8_t base_b,
                    uint8_t tr, uint8_t tg, uint8_t tb, uint8_t decay, uint32_t step, int head_white, uint32_t revive)
{
    uint8_t *a = ST->a;
    for (int i = 0; i < NLED; i++) { POLL(i); a[i] = scale8(a[i], decay); }
    for (int c = 0; c < COLS; c++) {
        uint16_t old = ST->colpos[c];
        uint16_t np = (uint16_t)(old + ((ST->colspd[c] * step) >> 6));
        if (np >= (ROWS + 4) * 16 || ST->colspd[c] == 0) {  /* respawn above the top */
            np = 0; ST->colspd[c] = 4 + (rnd() & 15);
            if (rnd() & 1) ST->colspd[c] = 0;               /* idle column for a while */
        }
        ST->colpos[c] = np;
        int r = np >> 4;
        if (r < ROWS) a[r * W + c] = 255;
    }
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            int i = r * W + c; uint8_t v = a[i];
            uint8_t rr = qadd8(base_r, scale8(tr, v)), gg = qadd8(base_g, scale8(tg, v)), bb = qadd8(base_b, scale8(tb, v));
            if (head_white && v == 255) { rr = 180; gg = 255; bb = 180; }
            put(i, rr, gg, bb);
        }
    if ((rnd() & revive) == 0) { int c = rnd() % COLS; if (!ST->colspd[c]) ST->colspd[c] = 4 + (rnd() & 15); }
}

static void fx_constellation(uint32_t p)
{
    for (int i = 0; i < NLED; i++) { POLL(i);
        uint32_t seed = i * 2654435761u;
        uint8_t star = (seed >> 24) < 70;                /* ~27 % of keys are stars */
        if (!star) { put(i, 2, 3, 18); continue; }
        uint8_t ph = (uint8_t)(seed >> 8), sp = 1 + ((seed >> 16) & 3);
        uint8_t s = sin8(ph + ((p * sp) >> 1));
        uint8_t lvl = scale8(s, s);                      /* sharpen */
        put(i, qadd8(2, scale8(220, lvl)), qadd8(3, scale8(210, lvl)), qadd8(18, scale8(255, lvl)));
    }
}

static void fx_twinkle(uint32_t step)
{
    uint8_t *a = ST->a, *h = ST->h;
    int births = 1 + (step >> 6);
    for (int k = 0; k < births; k++) if ((rnd() & 3) == 0) { int i = rnd() % NLED; a[i] = 255; h[i] = (uint8_t)rnd(); }
    for (int i = 0; i < NLED; i++) { POLL(i); a[i] = scale8(a[i], 244); hue(h[i], a[i], i); }
}

static void fx_trails(uint32_t p)
{
    static const uint8_t bed[3] = {30, 8, 70}, amber[3] = {255, 150, 30};
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            int head = ((p * 3) >> 2) % 340;             /* 0..340 in 1/16 columns*... */
            int x = c * 16 + r * 6;
            int d = head - x;
            if (d < 0) d += 340;
            uint8_t w = d < 96 ? (uint8_t)(255 - d * 255 / 96) : 0;  /* tail behind the head */
            put_blend(r * W + c, bed, amber, w, 255);
        }
}

static void fx_comet(uint32_t step)
{
    uint8_t *a = ST->a, *h = ST->h;
    for (int i = 0; i < NLED; i++) { POLL(i); a[i] = scale8(a[i], 225); }
    /* head follows a serpentine path over the 6x15 grid */
    uint32_t pos = (ST->t >> 7) % (ROWS * COLS);
    int r = pos / COLS, c = pos % COLS;
    if (r & 1) c = COLS - 1 - c;
    int i = r * W + c;
    a[i] = 255; h[i] = (uint8_t)(ST->t >> 5);
    (void)step;
    for (int k = 0; k < NLED; k++) hue(h[k], a[k], k);
}

static void fx_ripple_rainbow(uint32_t p)
{
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            uint8_t d = dist8((c - 7) * 16, (r * 2 - 5) * 10);
            hue((uint8_t)(d * 2 - p), 255, r * W + c);
        }
}

static void fx_scanner(uint32_t p)
{
    uint8_t *a = ST->a;
    uint8_t tri = (p & 255) < 128 ? (p & 127) * 2 : (255 - (p & 255)) * 2;
    int x = tri * (COLS - 1) * 16 / 254;            /* 1/16 columns */
    for (int c = 0; c < W; c++) {
        int d = c * 16 - x; if (d < 0) d = -d;
        uint8_t v = d < 24 ? (uint8_t)(255 - d * 10) : 0;
        for (int r = 0; r < ROWS; r++) { int i = r * W + c; a[i] = v > scale8(a[i], 200) ? v : scale8(a[i], 200); }
    }
    for (int i = 0; i < NLED; i++) { POLL(i); put(i, a[i], scale8(a[i], 40), 0); }
}

static void fx_checker(uint32_t p)
{
    uint8_t w = sin8(p);
    uint8_t h1 = (uint8_t)(p >> 3), h2 = h1 + 128;
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            int odd = (r + c) & 1;
            uint8_t lvl = odd ? w : 255 - w;
            hue(odd ? h1 : h2, qadd8(20, scale8(lvl, 235)), r * W + c);
        }
}

static void fx_key_ripple(uint32_t step, uint32_t p)
{
    for (int r = 0; r < ROWS; r++)                   /* very dim drifting backdrop */
        for (int c = 0; c < W; c++) hue((uint8_t)(c * 6 + p / 2), 14, r * W + c);
    for (int k = 0; k < NRIP; k++) {
        if (!ST->rip[k].live) continue;
        uint16_t age = ST->rip[k].age = (uint16_t)(ST->rip[k].age + (step >> 2) + 2);
        int radius = age >> 2;                       /* in 1/16 keys */
        if (radius > 22 * 16) { ST->rip[k].live = 0; continue; }
        int lr = ST->rip[k].led / W, lc = ST->rip[k].led % W;
        uint8_t fade = radius < 255 ? 255 - radius : 0;
        for (int r = 0; r < ROWS; r++)
            for (int c = 0; c < W; c++) {
                int d = dist8((c - lc) * 16, (r - lr) * 16) * 1;
                int e = d - radius; if (e < 0) e = -e;
                if (e < 14) {
                    uint8_t v = scale8((uint8_t)(255 - e * 18), fade);
                    int i = r * W + c;
                    uint32_t x = ST->rip[k].hue * 6u; uint8_t s = x >> 8, f = (uint8_t)x;
                    uint8_t rr = s == 0 || s == 5 ? 255 : s == 1 ? 255 - f : s == 4 ? f : 0;
                    uint8_t gg = s == 1 || s == 2 ? 255 : s == 0 ? f : s == 3 ? 255 - f : 0;
                    uint8_t bb = s == 3 || s == 4 ? 255 : s == 2 ? f : s == 5 ? 255 - f : 0;
                    R[i] = qadd8(R[i], scale8(rr, v)); G[i] = qadd8(G[i], scale8(gg, v)); B[i] = qadd8(B[i], scale8(bb, v));
                }
            }
    }
}

static void fx_heatmap(void)
{
    uint8_t *h = ST->heat;
    if ((ST->frame & 31) == 0) for (int i = 0; i < NLED; i++) { POLL(i); if (h[i]) h[i]--; }  /* slow cool-down */
    for (int i = 0; i < NLED; i++) { POLL(i);
        uint8_t t = h[i];
        if (t < 64)       put(i, 0, t, 40 + t * 2);            /* blue -> cyan   */
        else if (t < 128) put(i, 0, 64 + (t - 64) * 3, 168 - (t - 64) * 2); /* -> green */
        else if (t < 192) put(i, (t - 128) * 4, 255, 40 - (t - 128) / 2);    /* -> yellow */
        else              put(i, 255, 255 - (t - 192) * 4, 0);              /* -> red */
    }
}

static void fx_plasma(uint32_t p)
{
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            uint32_t v = sin8(c * 20 + p) + sin8(r * 37 - p) + sin8(c * 11 + r * 23 + (p >> 1))
                       + sin8(dist8((c - 7) * 16, (r - 3) * 24) * 2 - p);
            hue((uint8_t)(v >> 1), 255, r * W + c);
        }
}

static void fx_lava(uint32_t step)
{
    if (ST->bvx[0] == 0 && ST->bvy[0] == 0)
        for (int k = 0; k < 4; k++) {
            ST->bx[k] = (int16_t)(rnd() % (COLS * 16)); ST->by[k] = (int16_t)(rnd() % (ROWS * 16));
            ST->bvx[k] = (int16_t)((rnd() & 1 ? 1 : -1) * (3 + (rnd() & 3)));
            ST->bvy[k] = (int16_t)((rnd() & 1 ? 1 : -1) * (2 + (rnd() & 3)));
        }
    for (int k = 0; k < 4; k++) {
        int dx = ST->bvx[k] * (int)step / 64, dy = ST->bvy[k] * (int)step / 64;
        ST->bx[k] += dx; ST->by[k] += dy;
        if (ST->bx[k] < 0) { ST->bx[k] = 0; ST->bvx[k] = -ST->bvx[k]; }
        if (ST->bx[k] > (COLS - 1) * 16) { ST->bx[k] = (COLS - 1) * 16; ST->bvx[k] = -ST->bvx[k]; }
        if (ST->by[k] < 0) { ST->by[k] = 0; ST->bvy[k] = -ST->bvy[k]; }
        if (ST->by[k] > (ROWS - 1) * 16) { ST->by[k] = (ROWS - 1) * 16; ST->bvy[k] = -ST->bvy[k]; }
    }
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            uint32_t sum = 0;
            for (int k = 0; k < 4; k++) {
                uint8_t d = dist8(c * 16 - ST->bx[k], r * 16 - ST->by[k]);
                if (d < 40) sum += ((40 - d) * (40 - d) * 43) >> 8;
            }
            uint8_t v = sum > 255 ? 255 : (uint8_t)sum;
            int i = r * W + c;
            put(i, qadd8(40, scale8(215, v)), scale8(v, v) / 2 + scale8(30, v), v > 230 ? (v - 230) * 4 : 0);
        }
}


/* ---------- v4 effects ---------- */
static void rgb_add(int i, uint8_t r, uint8_t g, uint8_t b)
{
    R[i] = qadd8(R[i], r); G[i] = qadd8(G[i], g); B[i] = qadd8(B[i], b); M[i] = 255;
}

/* strike engine: bursts of 1..3 flashes with a jagged bolt; draws on top of whatever is in R/G/B.
   ST->h holds bolt intensity (do not combine with effects that use h). Waits are in frames. */
static void lightning(int min_wait, int rnd_wait)
{
    uint8_t *h = ST->h;
    if (ST->lwait) ST->lwait--;
    else if (!ST->lpulses) { ST->lpulses = 1 + rnd() % 3; ST->lgap = 0; ST->lcol = 1 + rnd() % (COLS - 2); }
    if (ST->lpulses) {
        if (ST->lgap) ST->lgap--;
        else {
            ST->lflash = 120 + (rnd() & 127);
            int c = ST->lcol;
            for (int r = 0; r < ROWS; r++) {
                int i = r * W + c;
                h[i] = 255;
                if ((rnd() & 3) == 0 && c + 1 < COLS) h[i + 1] = 170;
                c += (int)(rnd() % 3) - 1;
                if (c < 0) c = 0;
                if (c > COLS - 1) c = COLS - 1;
            }
            ST->lpulses--; ST->lgap = 3 + (rnd() & 7);
            if (!ST->lpulses) ST->lwait = (uint16_t)(min_wait + rnd() % rnd_wait);
        }
    }
    uint8_t f = ST->lflash;
    for (int i = 0; i < NLED; i++) { POLL(i);
        uint8_t v = h[i];
        rgb_add(i, qadd8(scale8(110, f), scale8(220, v)), qadd8(scale8(120, f), scale8(225, v)),
                qadd8(scale8(170, f), scale8(255, v)));
        h[i] = scale8(v, 175);
    }
    ST->lflash = scale8(f, 170);
}

/* ---------- local bolts: a crooked rod at a random spot, flickering 1..3 times ---------- */
/* light drizzle so bolts stand out: few slow drops (~4 on the board), short dim tails */
static void rain_light(uint32_t step)
{
    uint8_t *a = ST->a;
    for (int i = 0; i < NLED; i++) { POLL(i); a[i] = scale8(a[i], 160); }
    for (int c = 0; c < COLS; c++) {
        if (!ST->colspd[c]) {                                   /* idle: start a drop now and then */
            if (rnd() % 48 == 0) { ST->colspd[c] = 4 + (rnd() & 7); ST->colpos[c] = 0; }
            continue;
        }
        ST->colpos[c] = (uint16_t)(ST->colpos[c] + ((ST->colspd[c] * step) >> 9));
        int r = ST->colpos[c] >> 4;
        if (r >= ROWS) { ST->colspd[c] = 0; continue; }
        a[r * W + c] = 255;
    }
    for (int i = 0; i < NLED; i++) { POLL(i); put(i, 0, scale8(40, a[i]), qadd8(3, scale8(130, a[i]))); }
}

static void bolt_new(void)
{
    int k = -1, old = 0, busy = 0;                             /* free slot, else steal the oldest bolt */
    for (int j = 0; j < NBOLT; j++) {
        if (!ST->bolt[j].pulses) { if (k < 0) k = j; continue; }
        busy++;
        if (ST->bolt[j].age > ST->bolt[old].age || !ST->bolt[old].pulses) old = j;
    }
    if (k < 0) k = old;
    {
        int c = (int)(rnd() % COLS), lean = (int)(rnd() % 3) - 1;
        uint8_t top = (rnd() & 3) == 0 ? 1 : 0;
        uint8_t len = (uint8_t)(3 + rnd() % (ROWS - 2 - top));      /* 3 .. rows left */
        for (int r = 0; r < ROWS; r++) {
            ST->bolt[k].col[r] = (uint8_t)c;
            uint32_t x = rnd() & 7;
            if (x < 3) c += lean;                                     /* gentle overall slant */
            else if (x == 3) c += (rnd() & 1) ? 1 : -1;               /* occasional kink */
            if (c < 0) c = 0;
            if (c > COLS - 1) c = COLS - 1;
        }
        ST->bolt[k].top = top; ST->bolt[k].len = len;
        ST->bolt[k].pulses = busy >= 3 ? 1 : 1 + rnd() % 3;     /* typing fast: single flash each */
        ST->bolt[k].gap = 0; ST->bolt[k].age = 0;
    }
}

static void bolts(void)
{
    uint8_t *h = ST->h;
    for (int k = 0; k < NBOLT; k++) {
        if (!ST->bolt[k].pulses) continue;
        if (ST->bolt[k].age < 255) ST->bolt[k].age++;
        if (ST->bolt[k].gap) { ST->bolt[k].gap--; continue; }
        for (int r = ST->bolt[k].top; r < ST->bolt[k].top + ST->bolt[k].len && r < ROWS; r++) {
            int c = ST->bolt[k].col[r], i = r * W + c;
            h[i] = 255;
            if (c > 0 && h[i - 1] < 50) h[i - 1] = 50;                /* faint glow beside the rod */
            if (c < COLS - 1 && h[i + 1] < 50) h[i + 1] = 50;
        }
        ST->bolt[k].pulses--; ST->bolt[k].gap = (uint8_t)(2 + (rnd() & 3));
    }
    for (int i = 0; i < NLED; i++) { POLL(i);
        uint8_t v = h[i];
        if (v) rgb_add(i, scale8(210, v), scale8(220, v), scale8(255, v));
        h[i] = scale8(v, 150);
    }
}

static void fx_blackhole(uint32_t p)
{
    uint8_t *a = ST->a, *h = ST->h;
    for (int i = 0; i < NLED; i++) { POLL(i); a[i] = scale8(a[i], 215); }
    const int cx = 7 * 16, cy = 40;
    for (int k = 0; k < 7; k++) {
        uint8_t ang = (uint8_t)((p * (14 - k)) / 4 + k * 40);
        int rx = (k + 1) * 15, ry = (k + 1) * 6;
        int x = cx + ((sin8(ang + 64u) - 128) * rx) / 128, y = cy + ((sin8(ang) - 128) * ry) / 128;
        int c = (x + 8) >> 4, r = (y + 8) >> 4;
        if (c < 0 || c >= COLS || r < 0 || r >= ROWS) continue;
        a[r * W + c] = 255; h[r * W + c] = (uint8_t)(k * 36 + (p >> 2));
    }
    for (int i = 0; i < NLED; i++) { POLL(i); hue(h[i], a[i], i); }
    uint8_t core = qadd8(120, scale8(sin8(p * 2), 135));
    put(2 * W + 7, core, core, core); put(3 * W + 7, core, core, core);
}

static void fx_meteor(uint32_t step)
{
    uint8_t *a = ST->a, *h = ST->h;
    for (int i = 0; i < NLED; i++) { POLL(i); if (rnd() & 3) a[i] = scale8(a[i], 200); }   /* ragged, sparkly tails */
    for (int k = 0; k < 4; k++) {
        if (!ST->mvx[k] || ST->mx[k] < -32 || ST->my[k] > ROWS * 16 + 8) {
            ST->mx[k] = (int16_t)(COLS * 16 + (rnd() % 160));
            ST->my[k] = (int16_t)(rnd() % (4 * 16)) - 8;
            ST->mvx[k] = 10 + (rnd() & 15); ST->mvy[k] = rnd() & 3; ST->mh[k] = (uint8_t)rnd();
        }
        ST->mx[k] -= (int16_t)(ST->mvx[k] * step / 170);
        ST->my[k] += (int16_t)(ST->mvy[k] * step / 170);
        int c = (ST->mx[k] + 8) >> 4, r = (ST->my[k] + 8) >> 4;
        if (c >= 0 && c < COLS && r >= 0 && r < ROWS) { a[r * W + c] = 255; h[r * W + c] = ST->mh[k]; }
    }
    for (int i = 0; i < NLED; i++) { POLL(i); hue(h[i], a[i], i); }
    for (int k = 0; k < 4; k++) {                                      /* white-hot heads */
        int c = (ST->mx[k] + 8) >> 4, r = (ST->my[k] + 8) >> 4;
        if (c >= 0 && c < COLS && r >= 0 && r < ROWS) rgb_add(r * W + c, 140, 140, 140);
    }
}

static void fx_pacifica(uint32_t p)
{
    static const uint8_t pal[4][3] = {{0, 25, 100}, {0, 70, 140}, {5, 120, 150}, {20, 160, 170}};
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < W; c++) {
            uint32_t rr = 0, gg = 3, bb = 14;
            uint8_t w[4];
            w[0] = sin8(c * 9 + r * 13 + p);
            w[1] = sin8(c * 14 - r * 20 - (p * 3) / 2 + 70);
            w[2] = sin8(c * 22 + r * 31 + p * 2 + 140);
            w[3] = sin8(c * 5 - r * 7 - (p >> 1) + 200);
            for (int k = 0; k < 4; k++) {
                uint8_t amp = qadd8(90, scale8(sin8((p >> 2) + k * 64), 165));
                uint8_t lvl = scale8(scale8(w[k], w[k]), amp);
                rr += scale8(pal[k][0], lvl); gg += scale8(pal[k][1], lvl); bb += scale8(pal[k][2], lvl);
            }
            uint32_t lum = gg + bb;
            if (lum > 330) { uint32_t x = (lum - 330) * 2; rr += x; gg += x / 2; bb += x / 2; }  /* whitecaps */
            put(r * W + c, rr > 255 ? 255 : rr, gg > 255 ? 255 : gg, bb > 255 ? 255 : bb);
        }
}

static void fx_polar(uint32_t p)
{
    static const uint8_t top[3] = {200, 30, 230}, low[3] = {20, 255, 90};
    for (int c = 0; c < W; c++) {
        uint8_t cur = (uint8_t)((sin8(c * 18 + (p >> 1)) + sin8(c * 7 - p + sin8(c * 31 + (p >> 2)) / 4)) >> 1);
        uint32_t ii = (uint32_t)scale8(cur, cur) * 3 / 2 + 25;
        uint8_t inten = ii > 255 ? 255 : (uint8_t)ii;
        int lift = (sin8(c * 25 + p) - 128) / 4;            /* curtain hem sways up and down */
        for (int r = 0; r < ROWS; r++) {
            int y = r * 51 + lift;
            if (y < 0) y = 0;
            if (y > 255) y = 255;
            uint8_t prof = y < 200 ? (uint8_t)(130 + y * 125 / 200) : (uint8_t)(255 - (y - 200) * 3);
            uint8_t shimmer = (uint8_t)(190 + (sin8(r * 40 + c * 20 - p * 3) >> 2));
            uint8_t lvl = scale8(scale8(inten, prof), shimmer);
            int i = r * W + c;
            put(i, qadd8(0, scale8(blend8(top[0], low[0], (uint8_t)y), lvl)),
                   qadd8(1, scale8(blend8(top[1], low[1], (uint8_t)y), lvl)),
                   qadd8(8, scale8(blend8(top[2], low[2], (uint8_t)y), lvl)));
        }
    }
}

static void fx_candle(void)
{
    uint8_t *a = ST->a;
    if ((ST->frame & 3) == 0) ST->ctarget = (int16_t)(150 + rnd() % 106);
    if ((rnd() & 127) == 0) ST->ctarget = (int16_t)(50 + (rnd() & 63));   /* draught */
    ST->clevel += (ST->ctarget - ST->clevel) / 3;
    for (int i = 0; i < NLED; i++) { POLL(i);
        a[i] = blend8(a[i], (uint8_t)rnd(), 50);                            /* per-flame wobble */
        uint8_t v = scale8((uint8_t)ST->clevel, (uint8_t)(190 + (a[i] >> 2)));
        put(i, v, scale8(v, (uint8_t)(40 + v / 3)), scale8(v, v / 24));
    }
}

/* single colour (Fn colour key 0..7): keep the pattern's brightness, use the chosen palette colour */
#define HOSTLED ((volatile uint8_t *)0x20001424)   /* stock: last host LED packet: +0 mode, +1..3 RGB, +7 colourful */
#define SAVED_RGB ((const volatile uint8_t *)0x9060)   /* v20: 0xC5 R G B in the stock settings page (unused there) */
static void host_rgb_fix(void)       /* after a reboot S[0] is still 0xff (saved) but the host RGB buffer is empty */
{
    if (S[0] != 0xff || HOSTLED[1] || HOSTLED[2] || HOSTLED[3]) return;
    if (SAVED_RGB[0] == 0xC5) { HOSTLED[1] = SAVED_RGB[1]; HOSTLED[2] = SAVED_RGB[2]; HOSTLED[3] = SAVED_RGB[3]; }
    else HOSTLED[1] = HOSTLED[2] = HOSTLED[3] = 0xff;
}
static void tint(void)
{
    host_rgb_fix();
    if (S[0] == 0xff) {                    /* colour set by the host (Quickshell / aula-rgb): any RGB */
        uint8_t c[3] = { HOSTLED[1], HOSTLED[2], HOSTLED[3] };
        for (int i = 0; i < NLED; i++) { POLL(i);
            uint8_t l = R[i] > G[i] ? R[i] : G[i];
            if (B[i] > l) l = B[i];
            R[i] = scale8(c[0], l); G[i] = scale8(c[1], l); B[i] = scale8(c[2], l);
        }
        return;
    }
    if (S[0] >= 8) return;
    const uint8_t *c = PAL + S[0] * 3;
    for (int i = 0; i < NLED; i++) { POLL(i);
        uint8_t l = R[i] > G[i] ? R[i] : G[i];
        if (B[i] > l) l = B[i];
        R[i] = scale8(c[0], l); G[i] = scale8(c[1], l); B[i] = scale8(c[2], l);
    }
}

/* ---------- read-only USB debug commands (wrap the stock 04-xx dispatcher call at 0x41ec) ----------
   packet = 0x20001308+0x14 (64 bytes, the host reads the same buffer back; byte 3 = stock ack status)
   04 E7 .. a0 a1 a2 ..   : read 48 bytes of the display SPI flash at 24-bit address a -> bytes 8..55
   04 E8 .. a0 a1 a2 a3   : read 48 bytes of MCU flash/RAM at 32-bit address a        -> bytes 8..55
   byte 4 of the reply: 0 = ok, 0xEE = display DMA busy (retry), 0xEA = address refused. Nothing is written. */
#define USBPKT ((volatile uint8_t *)0x2000131c)
#define BLIT_READY (*(volatile uint8_t *)0x20000274)    /* stock: 1 = display DMA idle */
#define XF_BUF ((volatile uint8_t *)0x20001f41)          /* stock ext-flash read buffer (256 B) */
static const char *mode_name(int m);   /* ui.c */
static void usb_modes(void);                    /* v41, below */
static void usb_custom(void);
static void perf_report(volatile uint8_t *o);   /* ui.c */
static void set_scan_k(int k);                  /* ui.c */
static void lat_report(volatile uint8_t *o, int reset, int e2e);    /* ui.c */
static void lat_arm(void);                       /* r4, ui.c */
static void lat_key(int press);                 /* ui.c */
static void prof_report(volatile uint8_t *o);   /* ui.c */
void set_fastscan(int fast, int settle, int verify);   /* ui.c */
static void peak_report(volatile uint8_t *o, int reset);   /* ui.c */
static void peak_thr(int us);                   /* ui.c, v42 */
static void wait_report(volatile uint8_t *o, int reset);   /* ui.c */
/* 04 E9: status for the host (Quickshell etc.), reply bytes 8..63:
   8 'F' 9 '7' 10 version 11 mode (0xff = per-key custom) 12 colour (0-7 palette, 8 rainbow) 13 OS (0 Linux/Win, 3 Android)
   14 connection (0 USB, 1 BT, 2 2.4G) 15 BT channel (1,2,4) 16 battery % 17 charging 18 lock flags (bit1 Caps)
   19 screen page 20 language (1 Türkçe, 0 English) 21 number of modes 22..55 mode name, UTF-8, NUL-terminated */
static void usb_status(void)
{
    volatile uint8_t *o = USBPKT + 8;
    for (int i = 0; i < 48; i++) o[i] = 0;
    int m = S[2] == 20 ? -1 : S[2];
    o[0] = 'F'; o[1] = '7'; o[2] = 1; o[3] = m < 0 ? 0xff : (uint8_t)m; o[4] = S[0];
    o[5] = *(volatile uint8_t *)0x2000004d; o[6] = *(volatile uint8_t *)0x200000e6; o[7] = *(volatile uint8_t *)0x200000e7;
    o[8] = *(volatile uint8_t *)0x200000f5; o[9] = *(volatile uint8_t *)0x20000059; o[10] = *(volatile uint8_t *)0x2000017c;
    o[11] = *(volatile uint8_t *)0x200001f9; o[12] = *(volatile uint8_t *)0x200001fa; o[13] = NACTIVE + FIRST_MODE;
    const char *n = mode_name(m);
    for (int i = 0; i < 33 && n[i]; i++) o[14 + i] = n[i];
    o[48] = HOSTLED[1]; o[49] = HOSTLED[2]; o[50] = HOSTLED[3];   /* host RGB (meaningful when colour == 0xff) */
}

static void queue_rgb(uint32_t c);            /* v51, below */
void fx_key_end(void);                          /* v53 diag, ui.c */
static void usb_report(volatile uint8_t *o, int sw, int reset);   /* v52, ui.c */
static void cpu_report(volatile uint8_t *o, int reset);   /* v55, ui.c */
static void music_cmd(volatile uint8_t *pk);   /* v61, mus.c */
static void hx_cmd(volatile uint8_t *pk);      /* v66, hx.c */
static void rs_cmd(volatile uint8_t *pk);      /* v78, ui.c */
int fx_usbcmd(uint8_t cmd, uint16_t arg)
{
    if (cmd == 0xE5) { music_cmd(USBPKT); return 1; }
    if (cmd == 0xD0 || cmd == 0xD1 || cmd == 0xD2) { hx_cmd(USBPKT); return 1; }   /* v66: clock, Claude usage; v67 settings */
    if (cmd == 0xE9) { usb_status(); USBPKT[4] = 0; return 1; }
    if (cmd == 0xDF) { int reset = USBPKT[4] == 0xA5; for (int i = 4; i < 64; i++) USBPKT[i] = 0; cpu_report(USBPKT + 8, reset); return 1; }
    if (cmd == 0xE1) {                                   /* v52: key event -> USB timing, fast hand-off switch */
        int sw = USBPKT[4], reset = USBPKT[5] == 0xA5, s8 = USBPKT[6];
        for (int i = 4; i < 64; i++) USBPKT[i] = 0;
        USBPKT[6] = (uint8_t)s8;                         /* read by usb_report */
        usb_report(USBPKT + 8, sw, reset);
        USBPKT[6] = 0;
        return 1;
    }
    if (cmd == 0xE2) {                                   /* v51: host colour, queued for the main loop */
        queue_rgb(0x80000000u | (uint32_t)(USBPKT[8] & 1) << 24 | (uint32_t)USBPKT[4] << 16 | (uint32_t)USBPKT[5] << 8 | USBPKT[6]);
        for (int i = 4; i < 64; i++) USBPKT[i] = 0;
        USBPKT[8] = 'C'; USBPKT[9] = 'L';
        return 1;
    }
    if (cmd == 0xDE) {                                   /* v77: can this chip run code from RAM? (only on request, never at boot) */
        /* 04 DE A7 X: writes "movs r0, #X; bx lr" at 0x20007f00 (free top of RAM, above every struct and far from
           the stack at 0x20002d60), calls it and replies 'R' 'X' X result. A chip that cannot fetch instructions
           from SRAM faults here: the keyboard stops until it is replugged and then boots normally. */
        if (USBPKT[4] != 0xA7 && USBPKT[4] != 0x00) { rs_cmd(USBPKT); return 1; }   /* v78: A8/A9/A0/AA */
        uint8_t x = USBPKT[5];
        int armed = USBPKT[4] == 0xA7;
        USBPKT[4] = USBPKT[5] = 0;                       /* a re-run of this packet does nothing */
        for (int i = 8; i < 64; i++) USBPKT[i] = 0;
        USBPKT[8] = 'R'; USBPKT[9] = 'X'; USBPKT[10] = x;
        if (armed) {
            volatile uint16_t *code = (volatile uint16_t *)0x20007f00;
            code[0] = (uint16_t)(0x2000 | x);            /* movs r0, #x */
            code[1] = 0x4770;                            /* bx lr */
            __asm volatile("dsb\n\tisb" ::: "memory");
            uint32_t r = ((uint32_t (*)(void))(0x20007f00u | 1))();
            USBPKT[11] = (uint8_t)r;
            USBPKT[12] = 1;                              /* ran */
            code[0] = code[1] = 0;
        }
        return 1;
    }
    if (cmd == 0xE4) { usb_modes(); return 1; }
    if (cmd == 0xE3) { usb_custom(); return 1; }
    if (cmd == 0xEF || cmd == 0xEC || cmd == 0xE6) {   /* v35: reads; byte 4 = A5 resets (cleared, so a re-run only reads) */
        int reset = USBPKT[4] == 0xA5;
        for (int i = 8; i < 64; i++) USBPKT[i] = 0;
        if (cmd == 0xEF && USBPKT[5]) { peak_thr(USBPKT[5] * 10); USBPKT[5] = 0; }   /* v42: threshold, 10 us units */
        if (cmd == 0xEF) peak_report(USBPKT + 8, reset);
        else if (cmd == 0xEC) { if (USBPKT[6] == 0xA7) lat_arm(); int e2e = USBPKT[7] == 0xE2; USBPKT[6] = USBPKT[7] = 0; lat_report(USBPKT + 8, reset, e2e); }   /* r4: A7 = measure 20 s; r5: E2 */
        else wait_report(USBPKT + 8, reset);
        USBPKT[4] = 0; return 1;
    }
    if (cmd == 0xEE) { set_fastscan(USBPKT[4], USBPKT[5], USBPKT[6]); USBPKT[5] = USBPKT[6] = 0; for (int i = 8; i < 64; i++) USBPKT[i] = 0; lat_report(USBPKT + 8, 0, 0); USBPKT[4] = 0; return 1; }
    if (cmd == 0xED) { for (int i = 8; i < 64; i++) USBPKT[i] = 0; prof_report(USBPKT + 8); USBPKT[4] = 0; return 1; }
    if (cmd == 0xEB) { set_scan_k(USBPKT[4]); for (int i = 8; i < 64; i++) USBPKT[i] = 0; perf_report(USBPKT + 8); USBPKT[4] = 0; return 1; }
    if (cmd == 0xEA) { for (int i = 8; i < 64; i++) USBPKT[i] = 0; perf_report(USBPKT + 8); USBPKT[4] = 0; return 1; }
    if (cmd == 0xE7 || cmd == 0xE8) {
        uint32_t a = USBPKT[4] | (USBPKT[5] << 8) | ((uint32_t)USBPKT[6] << 16) | ((uint32_t)USBPKT[7] << 24);
        if (cmd == 0xE7) {
            if (BLIT_READY != 1) { USBPKT[4] = 0xEE; return 1; }
            ((void (*)(uint32_t, uint32_t))(0x6756 | 1))(a & 0xffffff, 48);
            for (int i = 0; i < 48; i++) USBPKT[8 + i] = XF_BUF[i];
        } else {
            int ok = (a + 48 <= 0x40000) || (a >= 0x20000000 && a + 48 <= 0x20008000) ||
                     (a >= 0x40000000 && a + 48 <= 0x40080000 && !(a & 3));   /* v53: peripheral registers (words) */
            if (!ok) { USBPKT[4] = 0xEA; return 1; }
            if (a >= 0x40000000) for (int i = 0; i < 48; i += 4) { uint32_t v = *(volatile uint32_t *)(a + i); for (int b = 0; b < 4; b++) USBPKT[8 + i + b] = (uint8_t)(v >> (8 * b)); }
            else for (int i = 0; i < 48; i++) USBPKT[8 + i] = *(volatile uint8_t *)(a + i);
        }
        USBPKT[4] = 0;
        return 1;
    }
    return ((int (*)(uint8_t, uint16_t))(0x3fe0 | 1))(cmd, arg);
}

#include "fx_lib.c"
#include "fx_custom.c"
#ifdef MORE_MODES
#include "fx_more.c"
#endif
static int cust_of_mode(int m)              /* custom slot of user mode m, or -1 */
{
    if (m < FIRST_MODE || m >= FIRST_MODE + NACTIVE) return -1;
    int a = ACTIVE[m - FIRST_MODE];
    return a >= CUST_BASE && a < CUST_BASE + NCUST ? a - CUST_BASE : -1;
}
static void fx_service(void);
#include "ui.c"

/* ---------- v58/59: press the knob button within ~2 s of plugging in -> ROM bootloader ----------
   Called from stock main() in place of its call to 0x7df0, right after clock (0x1361e) and pin (0x7e50) set-up and
   before any timer, interrupt or code of ours runs, so a broken build can always be replaced without opening the
   case. USB comes up only after this window. Knob button = column 14 (C.9) / row bit 0 (B.14) (v59; v58 used
   col 5 / B.15, which is another key). One sample counts only if B.14 is high with C.9 alone high, low with all
   columns low, and low with C.8 alone high (so a floating
   row that picks up column edges does not count); BC_NEED samples in a row trigger. Entry is the stock path 0x14c
   (magic handler 0x18aa): store r1 at 0x40060024, jump to the ROM at 0x1fff0301; it enumerates as 0c45:7140. */
#define BC_SAMPLES 24000u                                /* ~2 s at ~85 us a sample */
#define BC_NEED    600u                                  /* ~50 ms held */
static void bc_wait(uint32_t n) { __asm volatile(".syntax unified\n1: subs %0, %0, #1\n\tbhi 1b\n\t.syntax divided" : "+l"(n) :: "cc"); }
void fx_rs_boot(void);                           /* v78, ui.c: RAM scanner off on every reset */
void fx_bootcheck(void)
{
    fx_rs_boot();
    volatile uint32_t *ga = (volatile uint32_t *)0x40044000, *gb = (volatile uint32_t *)0x40046000;
    volatile uint32_t *gc = (volatile uint32_t *)0x40048000;
    uint32_t sa = ga[0] & 0xf0u, sc = gc[0] & 0x43ffu, mc = gc[1];
    gc[1] = mc | 0x300u;                                 /* C.8, C.9 outputs (0x7e50 already makes C0..C14 outputs) */
    ga[0x28 / 4] = 0xf0u; gc[0x28 / 4] = 0x43ffu;        /* all columns low */
    uint32_t run = 0, hit = 0;
    for (uint32_t i = 0; i < BC_SAMPLES && !hit; i++) {
        gc[0x24 / 4] = 0x200u; bc_wait(300); uint32_t on = (gb[0] >> 14) & 1u;
        gc[0x28 / 4] = 0x200u; bc_wait(300); uint32_t off = (gb[0] >> 14) & 1u;
        gc[0x24 / 4] = 0x100u; bc_wait(300); uint32_t other = (gb[0] >> 14) & 1u;
        gc[0x28 / 4] = 0x100u;
        run = (on && !off && !other) ? run + 1 : 0;
        if (run >= BC_NEED) hit = 1;
    }
    ga[0x24 / 4] = sa; gc[0x24 / 4] = sc; gc[1] = mc;    /* pins back as 0x7e50 left them */
    if (hit) {
        *(volatile uint32_t *)0xE000E180 = 0xffffffffu;  /* NVIC: nothing enabled yet, make sure */
        *(volatile uint32_t *)0x40060024 = 0x4004a000u;  /* same value stock 0x18aa leaves in r1 for 0x14c */
        __asm volatile("dsb\n\tisb");
        ((void (*)(void))0x1fff0301u)();
    }
    ((void (*)(void))(0x7df0 | 1))();                    /* the call this replaced */
}

/* ---------- glue ---------- */
/* On-keyboard screen menu: 0x200001f4+9 is the selected menu entry; stock 0x106d2 turns it into the mode.
   Menu order is modes 10..18, 0, 1..9, 19. The two menu key handlers (+1 at 0x11028, -1 at 0x1106c)
   call 0x106d2 through these wrappers, which skip entries whose mode does not exist. */
#define MENU ((volatile uint8_t *)0x200001f4)
static int menu_mode(int v) { return v <= 8 ? v + 10 : v == 9 ? 0 : v <= 18 ? v - 9 : 19; }
static void menu_step(int dir)
{
    int v = MENU[9];
    if (v > 19) v = 9;
    for (int n = 0; n < 20 && menu_mode(v) >= FIRST_MODE + NACTIVE; n++) v = (v + dir + 20) % 20;
    MENU[9] = (uint8_t)v;
    ((void (*)(void))(0x106d2 | 1))();
}
void fx_menu_next(void) { menu_step(1); }
void fx_menu_prev(void) { menu_step(-1); }

static int my_effect(void)
{
    uint8_t m = S[2];
    if (m < FIRST_MODE || m >= FIRST_MODE + NACTIVE) return 0xff;
    return ACTIVE[m - FIRST_MODE] == STOCK ? 0xff : ACTIVE[m - FIRST_MODE];
}
static int mode_allowed(uint8_t m)
{
    return m == 0 || m == 20 || m == 0x80 || (m >= FIRST_MODE && m < FIRST_MODE + NACTIVE);  /* 20 = per-key custom (saved/host 0x80) */
}

static void ensure_state(void);
/* wraps every call of the stock init dispatcher 0xd9a2 */
void fx_init(void)
{
    if (!mode_allowed(S[2]))
        S[2] = 0;                           /* removed stock mode (any path: Fn, saved, host, reset) -> mode 0 */
    if (cust_of_mode(S[2]) >= 0 && !cust_used(cust_of_mode(S[2])))
        S[2] = FIRST_MODE;                  /* v41: empty custom slot (Fn went past the last used one) -> wrap */
    ensure_state();
    uint8_t col = S[0];
    if (col == 0xff && HOSTLED[7]) col = S[0] = 8;     /* host asked for rainbow */
    if (col == 0xff) ST->usercol = 0xff;               /* host colour: only the host path sets 0xff */
    host_rgb_fix();
    /* a mode change first loads that mode's factory colour (stock 0xd98e, table 0x13f32): only a re-init of the
       same mode (colour key, menu colour page) or the first init after boot (saved colour) is the user's choice */
    if (col <= 8 && (S[2] == ST->initmode || ST->initmode == 0xfe) && col != ST->setcol) ST->usercol = col;
    ST->initmode = S[2];
    ((void (*)(void))(0xd9a2 | 1))();
    if (my_effect() != 0xff) {
        S[0] = ST->usercol;
        S[0xa] = 8;                         /* let the Fn colour key cycle 0..8 in our modes */
        if (S[0] > 8 && S[0] != 0xff) S[0] = 8;
        S[1] = STOCK_HOOK_ID;               /* route the draw dispatcher to our wrapped case */
        S16(0x26) = 0xa0;                   /* same base period as the stock Static init */
        S[4] = 1;                           /* let stock 0xb100 recompute speed factor */
    } else if (ST->usercol == 0xff && S[0] != 0xff) {
        S[0] = 0xff;                        /* host colour: re-run the stock init the way the host path does */
        ((void (*)(void))(0xd9a2 | 1))();
    } else if (ST->usercol <= S[0xa]) {
        S[0] = ST->usercol;                 /* stock modes keep the colour too, when they support that index */
    }
    ST->setcol = S[0];
}

/* returns 1 when it drew the frame (current mode is one of ours) */
static void ensure_state(void)
{
    if (ST->magic != MAGIC) {
        uint8_t *z = (uint8_t *)ST;
        for (unsigned k = 0; k < sizeof(state_t); k++) z[k] = 0;
        ST->magic = MAGIC; ST->rng = 0x9e3779b9u; ST->mode = 0xff; ST->setcol = 0xff; ST->initmode = 0xfe;
        for (int k = 0; k < 18 * 8; k++) { uint8_t led = T2[k]; if (led < NLED) ST->real[led] = 1; }  /* includes LED 20 (extra LED, also used as "no key") */
    }
}

/* ---------- v41: smooth changes ----------
   A mode or colour change fades from the last shown frame to the new effect over FADE_FRAMES frames: every frame
   each LED moves 1/remaining of the way to the new effect's value (linear for a still target, follows a moving one).
   After a pause (stock mode or LEDs off in between) the fade starts from black. */
#define FADE_FRAMES 24                              /* ~0.4 s at 63 fps */
typedef struct { uint32_t magic, sig, frame; uint8_t fade, pmode, pcol, pad; uint32_t nsig, nsince; uint8_t r[NLED], g[NLED], b[NLED]; } xf_t;
#define XF ((xf_t *)0x20007b00)
#define XF_MAGIC 0x58464146u
#define HOLD_TICKS 300                              /* v43: a change must stay 150 ms (0.5 ms ticks) before the fade */
uint32_t fx_ticks(void);                            /* ui.c */
static void keep_host_colour(void)
{
    /* v43: the stock mode change loads that mode's own saved colour (often 0 = rainbow) and the host program puts
       its colour back ~0.1-0.2 s later: seen as a rainbow flash. When the host colour was in use, keep it. */
    if (XF->magic == XF_MAGIC && S[2] != XF->pmode && XF->pcol == 0xff && S[0] != 0xff && (HOSTLED[1] | HOSTLED[2] | HOSTLED[3]))
        S[0] = 0xff;
    XF->pmode = S[2]; XF->pcol = S[0];
}
static void smooth(void)
{
    uint32_t sig = S[2] | (uint32_t)S[0] << 8 | (uint32_t)(HOSTLED[1] ^ HOSTLED[2] << 2 ^ HOSTLED[3] << 4) << 16;
    int fresh = XF->magic != XF_MAGIC || XF->frame + 1 != ST->frame;
    if (fresh) { XF->magic = XF_MAGIC; for (int i = 0; i < NLED; i++) XF->r[i] = XF->g[i] = XF->b[i] = 0; XF->sig = XF->nsig = sig; XF->fade = FADE_FRAMES; }
    XF->frame = ST->frame;
    uint32_t now = fx_ticks();
    /* v43: mode / colour changes pass through 1-2 frames of other settings (stock factory colour, rainbow): keep
       showing the old picture until the new settings stayed HOLD_FRAMES frames, then fade from it */
    if (sig != XF->sig) {
        if (sig != XF->nsig) { XF->nsig = sig; XF->nsince = now; }
        if (now - XF->nsince < HOLD_TICKS && !fresh) {
            for (int i = 0; i < NLED; i++) { R[i] = XF->r[i]; G[i] = XF->g[i]; B[i] = XF->b[i]; M[i] = (R[i] | G[i] | B[i]) ? 255 : M[i]; POLL(i); }
            return;
        }
        XF->sig = sig; XF->fade = FADE_FRAMES;
    }
    uint32_t w = XF->fade ? 256u / XF->fade : 256u;
    for (int i = 0; i < NLED; i++) {
        if (XF->fade) {
            R[i] = (uint8_t)(XF->r[i] + (((int)R[i] - XF->r[i]) * (int)w >> 8));
            G[i] = (uint8_t)(XF->g[i] + (((int)G[i] - XF->g[i]) * (int)w >> 8));
            B[i] = (uint8_t)(XF->b[i] + (((int)B[i] - XF->b[i]) * (int)w >> 8));
            if (R[i] | G[i] | B[i]) M[i] = 255;
        }
        XF->r[i] = R[i]; XF->g[i] = G[i]; XF->b[i] = B[i];
        POLL(i);
    }
    if (XF->fade) XF->fade--;
}

/* ---------- v41: mode list / mode select / custom slots over USB, done in the main loop ----------
   04 E4 op=0        info: 'M', first mode, count, current, custom count, language, mods flag
   04 E4 op=1 m lang name of user mode m (lang 0 TR, 1 EN): kind, slot, name (UTF-8, 48 bytes)
   04 E4 op=2 m      select mode m (same steps as the screen menu, saved by stock)
   04 E3 slot op     custom slot: op 1 = write bytes 8..55, op 0 = read */
#define WANT_MODE (UI->want_mode)            /* v43: in the zeroed UI struct (was uninitialised RAM) */
static void set_mode_now(int m)
{
    /* v105e-p8b: keep the brightness and speed the user set. 0x7004 / 0x7005 is the factory page (4, 3): every mode
       picked from the computer went back to brightness 4, speed 3. The saved ones are in page 0x8000, but the RAM
       values are newer still (the lighting save waits while typing), so take those. */
    uint8_t br = *(volatile uint8_t *)0x20000161, sp = *(volatile uint8_t *)0x20000163;
    S[2] = (uint8_t)m;
    ((void (*)(void))(0xfe2c | 1))();
    *(volatile uint8_t *)0x20000161 = br <= 5 ? br : *(const volatile uint8_t *)0x8004;
    *(volatile uint8_t *)0x20000163 = sp <= 5 ? sp : *(const volatile uint8_t *)0x8005;
    ((void (*)(void))(0xb000 | 1))();
    S[4] = 1; *(volatile uint8_t *)0x20000165 = 0; *(volatile uint8_t *)0x2000015f = 0;
    ((void (*)(void))(0xd98e | 1))();
    fx_init();
    ((void (*)(void))(0xded4 | 1))();
}
/* v51: 04 E2 R G B flags: the host colour in one packet. The stock host path needs 04 18, 04 13, a data packet
   and 04 02 in a row; any other packet in between (a status poll from a second program) was taken as the data:
   mode 3 and colour E9 00 00. It also wrote a flash page every time. */
static void queue_rgb(uint32_t c) { ui_init(); UI->want_rgb = c; }
static void set_rgb_now(uint32_t c)
{
    int rainbow = (c >> 24) & 1;
    HOSTLED[1] = (uint8_t)(c >> 16); HOSTLED[2] = (uint8_t)(c >> 8); HOSTLED[3] = (uint8_t)c; HOSTLED[7] = 0;
    S[0] = rainbow ? 8 : 0xff;
    ST->usercol = S[0];
    fx_init();                              /* same as the colour key: stock modes re-init with it */
    ST->usercol = rainbow ? 8 : 0xff;
}
static void hx_service(void);   /* v67, hx.c */
static void fx_service(void)
{
    cust_service();
    hx_service();
    uint8_t w = WANT_MODE;
    if (w) { WANT_MODE = 0; if (w - 1 != S[2]) set_mode_now(w - 1); }
    uint32_t c = UI->want_rgb;
    if (c) { UI->want_rgb = 0; set_rgb_now(c); }
}
static int mode_kind(int m)
{
    if (m == 0) return 0;
    if (m == 20 && (m - FIRST_MODE >= NACTIVE || ACTIVE[m - FIRST_MODE] == STOCK)) return 3;
    int c = cust_of_mode(m);
    if (c >= 0) return cust_used(c) ? 1 : 2;
    return m >= FIRST_MODE && m < FIRST_MODE + NACTIVE ? 0 : 4;
}
/* v67: Fn + knob = next / previous mode (same list as Fn + \\, empty custom slots skipped) */
static void mode_step(int d)
{
    int lim = FIRST_MODE + NACTIVE, m = WANT_MODE ? WANT_MODE - 1 : S[2];
    if (m >= lim) m = 0;
    for (int i = 0; i < lim; i++) {
        m = (m + d + lim) % lim;
        if (mode_allowed((uint8_t)m) && mode_kind(m) < 2) { WANT_MODE = (uint8_t)(m + 1); return; }
    }
}
static void usb_modes(void)
{
    volatile uint8_t *o = USBPKT + 8;
    int op = USBPKT[4], m = USBPKT[5], lang = USBPKT[6];
    for (int i = 0; i < 56; i++) o[i] = 0;
    if (op == 0) {
        int cf = 0; for (int k = FIRST_MODE; k < FIRST_MODE + NACTIVE; k++) if (cust_of_mode(k) >= 0) cf++;
        o[0] = 'M'; o[1] = FIRST_MODE; o[2] = NACTIVE; o[3] = S[2]; o[4] = (uint8_t)cf; o[5] = TR ? 0 : 1;
#ifdef MORE_MODES
        o[6] = 1;
#endif
    } else if (op == 1) {
        o[0] = (uint8_t)m; o[1] = (uint8_t)mode_kind(m); o[2] = (uint8_t)cust_of_mode(m);
        const char *n = mode_name_l(m == 20 && mode_kind(20) == 3 ? -1 : m, lang == 1);
        for (int i = 0; i < 47 && n[i]; i++) o[4 + i] = n[i];
    } else if (op == 2) {
        if (mode_allowed((uint8_t)m) && (mode_kind(m) != 2)) WANT_MODE = (uint8_t)(m + 1);
        USBPKT[4] = 0;
    }
}
static void usb_custom(void)
{
    int slot = USBPKT[4], op = USBPKT[5];
    if (slot >= NCUST) { USBPKT[4] = 0xEA; return; }
    if (op == 1) cust_queue(slot, USBPKT + 8);
    USBPKT[5] = 0;                                   /* a re-run of this packet only reads */
    for (int i = 0; i < CSLOT; i++) USBPKT[8 + i] = op == 1 ? CS->buf[i] : CS_SLOT(slot)[i];
}

static int fx_draw_body(void);
void fx_prof_draw(uint32_t t0);      /* ui.c */
void fx_draw_times(uint32_t t1, uint32_t t2, uint32_t t3, uint32_t t4);   /* ui.c, v43 */
uint32_t fx_now_us(void);            /* ui.c */
void fx_draw_start(uint32_t t);      /* ui.c, v43 */
int fx_draw(void)
{
    uint32_t t0 = fx_now_us();
    fx_draw_start(t0);
    keep_host_colour();
    int r = fx_draw_body();
    fx_scan_now();
    if (r) fx_prof_draw(t0);
    return r;
}
static int fx_draw_body(void)
{
    int fx = my_effect();
    if (fx == 0xff) return 0;
    ensure_state();
    if (ST->mode != S[2]) {                  /* mode changed: reset per-effect scratch */
        ST->mode = S[2];
        for (int i = 0; i < NLED; i++) { ST->a[i] = 0; ST->h[i] = 0; }
        for (int c = 0; c < COLS; c++) { ST->colpos[c] = (uint16_t)(rnd() % 96); ST->colspd[c] = 4 + (rnd() & 15); }
        if (my_effect() == LIGHTNING || my_effect() == KEYBOLT) for (int c = 0; c < COLS; c++) ST->colspd[c] = 0;
        for (int k = 0; k < 4; k++) ST->bvx[k] = ST->bvy[k] = 0, ST->mvx[k] = 0;
        ST->lflash = ST->lpulses = 0; ST->lwait = 40; ST->presses = 0;
        for (int k = 0; k < NBOLT; k++) ST->bolt[k].pulses = 0;
        ST->clevel = ST->ctarget = 180;
    }
    S16(0x2a) = FRAME_TICKS;                 /* our own frame rate; stock reload uses +0x2a */
    uint8_t factor = S[0x14] ? S[0x14] : 0x96; /* stock speed factor: 0x28 fast .. 0xff slow */
    uint32_t step = 2560u / factor * 10u;     /* phase units per frame (FRAME_TICKS 20) */
    ST->t += step; ST->frame++;
    uint32_t p = ST->t >> 8;                  /* 0..255 per cycle */
    int tinted = 0;
    switch (fx) {
    case AURORA:         fx_aurora(p); break;
    case FIRE:           fx_fire(); break;
    case OCEAN:          fx_ocean(p); break;
    case SUNSET:         fx_sunset(p); break;
    case MATRIX:         streams(0, 2, 0, 40, 255, 60, 210, step, 1, 7); break;
    case RAIN:           streams(6, 4, 30, 30, 200, 255, 170, step, 0, 7); break;
    case CONSTELLATION:  fx_constellation(p); break;
    case TWINKLE:        fx_twinkle(step); break;
    case TRAILS:         fx_trails(ST->t >> 6); break;
    case COMET:          fx_comet(step); break;
    case RIPPLE_RAINBOW: fx_ripple_rainbow(p * 2); break;
    case SCANNER:        fx_scanner(ST->t >> 7); break;
    case CHECKER:        fx_checker(p); break;
    case KEY_RIPPLE:     fx_key_ripple(step, p); break;
    case HEATMAP:        fx_heatmap(); break;
    case PLASMA:         fx_plasma(p); break;
    case LAVA:           fx_lava(step); break;
    case STORM:          streams(0, 1, 10, 40, 110, 255, 190, step, 0, 7); tint(); tinted = 1; lightning(150, 350); break;
    case BLACKHOLE:      fx_blackhole(p); break;
    case LIGHTNING:      rain_light(step); tint(); tinted = 1;     /* bolts keep their own colour */
                         if (ST->lwait) ST->lwait--;
                         else { bolt_new(); if ((rnd() & 3) == 0) bolt_new(); ST->lwait = (uint16_t)(25 + rnd() % 130); }
                         bolts(); break;
    case METEOR:         fx_meteor(step); break;
    case PACIFICA:       fx_pacifica(p); break;
    case POLAR:          fx_polar(p); break;
    case CANDLE:         fx_candle(); break;
    case KEYBOLT:        rain_light(step); tint(); tinted = 1; while (ST->presses) { ST->presses--; bolt_new(); } bolts(); break;
    default:
        if (fx >= CUST_BASE && fx < CUST_BASE + NCUST) { cust_draw(fx - CUST_BASE, step); break; }
#ifdef MORE_MODES
        if (fx >= MORE_BASE && fx < MORE_BASE + NMORE) { more_draw(fx - MORE_BASE, p, step); break; }
#endif
        clear(); break;
    }
    fx_scan_now();
    uint32_t t1 = fx_now_us();
    if (!tinted) tint();
    uint32_t t2 = fx_now_us();
    for (int i = 0; i < NLED; i++) if (!ST->real[i]) { R[i] = G[i] = B[i] = 0; M[i] = 0; }
    uint32_t t3 = fx_now_us();
    smooth();
    mus_leds(R, G, B, M, NLED, ST->frame);       /* v61: lock breath / F1..F12 progress, not kept by smooth() */
    fx_draw_times(t1, t2, t3, fx_now_us());
    return 1;
}

/* key event hook: called instead of stock 0x362a, then chains to it */
/* p8y: fx_key timing at 0x200045b0: [0] n, [1] start->before 0x362a, [2] 0x362a, [3] after it, [4] max 0x362a,
   [5] t end (for fx_after_key), [6] end -> report built, [7] n of [6] */
#define KT ((volatile uint32_t *)0x200045b0)
static uint32_t now_us(void);
int fx_key_defer(void);                                 /* r3, ui.c */
void fx_key_rest(void)                                   /* r3: fx_key's work for a non-SOCD key, run after the report */
{
    lat_key(EV[9]);
    uint8_t k = EV[5];
    ensure_state();
    if (EV[9] && (*(volatile uint32_t *)0x20004700 == 0x4C4E3035u || *(volatile uint8_t *)(0x200001f4 + 0xa) == 0)) {
        if (ST->presses < NBOLT) ST->presses++;
    } else if (EV[9]) {
        if (ST->presses < NBOLT) ST->presses++;
        uint8_t led = T2[T1[k * 2] * 8 + T1[k * 2 + 1]];
        if (led < NLED && led != 20) {
            int j = ST->rip_next++ & (NRIP - 1);
            ST->rip[j].led = led; ST->rip[j].age = 0; ST->rip[j].live = 1; ST->rip[j].hue = (uint8_t)(ST->t >> 10);
            ST->heat[led] = qadd8(ST->heat[led], 28);
        }
    }
    ((void (*)(void))(0x362a | 1))();
    fx_key_end();
}
void fx_key(void)
{
    if (fx_key_defer()) return;                          /* r3: report first, this later (fx_after_key) */
    lat_key(EV[9]);                                       /* r2: usb_mark dropped (t_ev only fed 04 E1 diagnostics) */
    uint8_t k = EV[5];
    ensure_state();
    /* p9s: the ripple / heat only light LEDs: none at 16 kHz (lean tick: LEDs dark) or at brightness 0 */
    if (EV[9] && (*(volatile uint32_t *)0x20004700 == 0x4C4E3035u || *(volatile uint8_t *)(0x200001f4 + 0xa) == 0)) {
        if (ST->presses < NBOLT) ST->presses++;
    } else if (EV[9]) {
        if (ST->presses < NBOLT) ST->presses++;
        uint8_t led = T2[T1[k * 2] * 8 + T1[k * 2 + 1]];
        if (led < NLED && led != 20) {
            int j = ST->rip_next++ & (NRIP - 1);
            ST->rip[j].led = led; ST->rip[j].age = 0; ST->rip[j].live = 1; ST->rip[j].hue = (uint8_t)(ST->t >> 10);
            ST->heat[led] = qadd8(ST->heat[led], 28);
        }
    }
    if (socd_pre()) return;
    ((void (*)(void))(0x362a | 1))();
    {   /* p9n: an injected test key reports HID 0x01 (ErrorRollOver: the host keeps no key for it) */
        volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
        if (ij[7] == 0x41524d31u && k == ij[4] * 8 + (31 - __builtin_clz(ij[5] | 1))) {
            EV[6] = 1;
            if (!EV[9] && !ij[0] && !ij[6]) ij[7] = 0;   /* p9q: the last release went through: test mode off */
        }
    }
    socd_post();
    fx_key_end();
}
