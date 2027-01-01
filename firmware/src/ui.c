/* ---------- new screen UI (included from fx.c) ----------
   Takes over the stock home pages (GIF page 0x0c and clock page 0x01) and draws our own design straight to the
   LCD through the stock SPI0 helpers, in 16-row strips (no room for a full frame buffer).
   Everything else (menus, pairing, volume ...) still goes to the stock display consumer 0xeef6. */
#include "ui_font.h"

#define PAGE        (*(volatile uint8_t *)0x200001f9)   /* stock menu page: 0x01 clock, 0x0c GIF home, 0x0d off */
#define Q_HEAD      (*(volatile uint8_t *)0x200001de)
#define Q_TAIL      (*(volatile uint8_t *)0x200001df)
#define DISP_BLOCK  (*(volatile uint8_t *)0x200000b9)   /* stock skips the display when this is 5 */
#define CONN        (*(volatile uint8_t *)0x200000e6)   /* 0 USB, 1 Bluetooth, 2 2.4G */
#define BT_CH       (*(volatile uint8_t *)0x200000e7)
#define OS          (*(volatile uint8_t *)0x2000004d)   /* 0 Windows (shown as Linux), 1 Mac, 2 iOS, 3 Android */
#define LOCKS       (*(volatile uint8_t *)0x2000017c)   /* bit1 Caps Lock */
#define CHARGING    (*(volatile uint8_t *)0x20000059)
#define BAT_PCT     (*(volatile uint8_t *)0x200000f5)
#define RTC_BUF     ((volatile uint8_t *)0x200025fc)    /* PCF8563 registers 2..8 (BCD), filled by 0x134d6 */
#define CS_PORT     ((volatile uint32_t *)0x40046000)   /* LCD chip select: +0x28 clear, +0x24 set (bit 8) */
#define SPI0_DR     (*(volatile uint32_t *)0x4001c01c)
#define SPI0_SR     (*(volatile uint32_t *)0x4001c00c)

#define MENU8(o)    (*(volatile uint8_t *)(0x200001f4 + (o)))
#define TR          (MENU8(6) != 0)                     /* stock lang 1 (English) slot = Türkçe, 0 (Chinese) slot = English */
#define T(tr, en)   (TR ? (tr) : (en))

#define STRIP 8
#define SBUF  ((uint16_t *)0x20005000)                  /* 128 x 16 RGB565 strip (4 KB, free RAM) */
#define UI    ((ui_t *)0x20006000)
#define KEYP (*(volatile uint32_t *)0x200045d0u)
#define KOWN (*(volatile uint8_t *)0x200046e0u)          /* p9p diag: who holds KEYP (innermost) */
#define KP_IN(id) uint8_t ko_ = KOWN; KOWN = (id); KEYP++
#define KP_OUT() KEYP--; KOWN = ko_        /* p9a: key / report state in use by the main loop */
#define UI_MAGIC 0x5549494Cu                            /* bump when ui_t changes */

typedef struct {
    uint32_t magic;
    volatile uint32_t ms;            /* incremented by fx_systick (1 ms SysTick) */
    uint32_t next_rtc, popup_until;
    uint8_t active, dirty, popup, mode_prev, caps_prev, os_prev, conn_prev, bat_prev, chg_prev, min_prev, day_prev;
    uint8_t sec, min, hour, day, mon, year, wday, rtc_ok;
    int strip_y;
    uint8_t page_prev, os_sel_prev, gif;
    uint32_t menu_sig;
    /* v19: strip-at-a-time drawing, latency counters, debounce menu */
    uint8_t pad1;
    uint8_t dbm;                     /* 0, 1 = Debounce row selected in Settings, 2 = editing it */
    uint8_t dbv;                     /* threshold being edited (scan passes) */
    uint8_t pad0;
    uint32_t t_loop, t_scan, scan_sum, strips_sent;
    uint32_t loop_max, disp_max, scan_max;
    uint16_t scan_n, scan_avg;       /* average key-scan pass period, us */
    uint32_t rtc_max, rtc_reads;     /* v20: RTC read cost */
    uint32_t rgb_t; uint8_t rgb_pend[4];   /* v20: host colour waiting to be saved */
    uint16_t strips;                 /* bit i = STRIP-row strip i still to be sent */
    uint8_t evlog[8], evpos, scan_k, pad2[2];   /* last menu events (debug, 04 EA); columns per LED tick */
    uint32_t loop_sum; uint16_t loop_n, loop_avg;   /* v22: average main-loop period, us */
    /* v22: key latency = first raw matrix change (LED IRQ) -> stock key event (main loop) */
    uint8_t rawprev[16];
    volatile uint32_t t_raw;
    uint32_t lat_sum, lat_n, lat_min, lat_max;
    uint16_t lat_hist[8];            /* <1, 1-2, 2-3, 3-5, 5-8, 8-12, 12-20, >=20 ms (presses) */
    uint32_t prof_sum[7], prof_max[7], prof_n[7];
    uint8_t sh[16], sh_col, sh_full, pad3[2];   /* v24: second scan buffer, filled while the last pass waits */
    uint32_t sh_waits;
    uint32_t knob_ms;                /* v26: last ms the knob was sampled by us */
    uint8_t fast, settle, verify, vcol;   /* v27: own column reader, settle loop count, self-check */
    uint32_t v_checks, v_miss;
    uint8_t lock[15 * 6];            /* v28: eager debounce, per-key lockout in scan passes */
    uint8_t socd, socd_phys, socd_log, rt;  /* v40: rt = fake rapid trigger */   /* v28: SOCD on, physical / sent state of A D W S (bits 0..3) */
    uint32_t t_col[16];              /* v29: first raw change per column, cleared when the column is stable again */
    uint32_t t_pub, pk_ms, pk_n;     /* v30: when the waiting pass was published; peak sampler */
    uint32_t pk_pc[16], pk_lr[16];   /* v30: main-loop PC/LR while a finished pass waited > 1 ms */
    uint32_t div_cnt;                /* v33: calls of the LED output loop's division */
    uint32_t wt_n, wt_sum, wt_max, wt_hist[10];   /* v35: finished pass -> consumed wait, every pass */
    uint32_t t_ready;                /* v35: when the first not yet published pass finished */
    uint32_t in_scan;                /* v35: fx_scan re-entered once for a waiting pass */
    uint8_t kraw, kcnt, kstab, kvirt;   /* v41: knob read in the scan interrupt: raw, stable count, stable, replayed */
    int8_t kq; uint8_t kinit, kdn, kpad;   /* s10: kdn: a volume press went to the PC, its release not yet */
    uint32_t pk_thr;                    /* v42: peak sampler threshold in us (0 = 1000) */
    uint32_t want_mode;                 /* v43: USB mode select for the main loop (0 = none, else mode + 1) */
    uint32_t dt_sum[6], dt_n;           /* v43: draw sections: effect, tint, mask, smooth, hand-offs inside, total */
    uint32_t dt_tstart;                 /* v43: start of the current draw */
    uint32_t want_rgb;                  /* v51: 04 E2 host colour for the main loop: bit31 set, bit24 rainbow, RGB */
    uint32_t t_ev, t_arm1, t_arm2;      /* v52: first key event not yet handed to USB; when EP1 / EP2 were armed */
    uint32_t us_n[2], us_sum[2], us_max[2];   /* v52: [0] key event -> report armed, [1] armed -> host took it */
    uint16_t us_h[2][6];
    uint8_t fastusb, scan8, uspad[2];
    uint32_t rawk[16];                  /* v56: last raw port bits per column (RAM scanner) */
    uint8_t ramok, rampad[3];
    uint32_t cp_isr_sum, cp_isr_n, cp_isr_max, cp_scan_sum, cp_scan_n, cp_t0;   /* v55: CPU use, LED IRQ and fx_scan */  /* v54: scan8 = LED/scan timers at double speed (8 kHz scan) */
    uint32_t pr_sum[3], pr_n;           /* v53 diag: t_ev -> fx_key end, -> 0x390c return, -> sent */
    uint8_t usr[4];                     /* v53 diag: flush a70 result 0 / 1 / other, sends by stock 0x2e2 */          /* v52: hand the report to USB right after the key events (1) or in 0x2e2 (0) */
    uint8_t lkm[16];                    /* v43: per column, some key still locked (eager debounce) */  /* v41: knob steps waiting for the stock decoder (+ / -) */   /* v23: main-loop parts: 44c, db8e, 45e4, 194, 2e2, menu+display */
    uint32_t kt;                        /* v102: when the knob pins last changed (us) */
    uint32_t t_sh, sh_skips;            /* v102: when the last full pass finished; ticks skipped while the main loop was busy */
} ui_t;
_Static_assert(sizeof(ui_t) <= 0x400, "ui_t runs into the next struct");
/* v104 lat: latency switches (04 DE D5), RAM only at 0x20006f00 (free: HX ends 0x20006eff, ST starts 0x20007000).
   fx_rs_boot clears it on every reset, so every boot starts with all of them off. */
typedef struct {
    uint32_t magic; uint8_t on, busy, qn, ver;
    uint32_t t_key, t_q;                 /* last key event, when the waiting save was queued (UI->ms) */
    uint32_t ack1, ack2, ack_skip, defer, flush, merge, patch;
    uint8_t q[20];                       /* the waiting lighting save (0x8000, 20 bytes) */
} lt_t;
_Static_assert(sizeof(lt_t) <= 0x80, "lt_t runs into E2E");
#define LT ((volatile lt_t *)0x20006f00)
#define LT_MAGIC 0x4C543034u
enum { LT_ACK = 1, LT_PRIO = 2, LT_SAVE = 4, LT_PRIO2 = 8, LT_LEAN = 16 };
/* v105 lean: the lean fast tick (switch 7). Code copied to LEAN_AT (free RAM between the stock stack top 0x20002d60
   and SBUF 0x20005000), its state just below it. LN->go must hold LN_GO: random RAM after a power-on cannot turn it on,
   and lt_boot clears it on every reset. */
/* s13: state of the new 16 kHz tick (t16.S, t16.c). t16.S finds the fields by t16_off.h, checked in t16.c */
typedef struct {
    uint32_t go, n, entry, t1, col, copied, fb, step;       /* n: ticks (n + step - due: the one we are in); entry: RAM tick; col: the slow part's next column; step: what due was loaded with */
    uint32_t pa, pb, pc, pd, ga, gc, ic;                    /* 0x20 ports A B C D, columns without a held key on A and C, timer flag register */
    uint32_t lp, due, nh, kn;                               /* 0x3c &LPCTRL, ticks until the next slow part, number of held columns, knob pins (port A & 0xc) */
    uint32_t fm, pm;                                        /* 0x4c free columns by number; columns with a change not sent yet */
    uint8_t no, full, susp, inj;                            /* 0x54 one word, 0 = all plain. no: 1: the tick does not send keys itself (t16_cfg), 2: cway; full: the quick test does not work, four free columns a tick are read alone instead; susp: ticks running the quick test missed a key; inj: test key, column + 1 */
    uint32_t act, fa; uint16_t miss; uint8_t put, half;     /* put: the slow part was put off for something that did not even go to the PC: it is next, whatever the keys do; half: which half of more than six held columns is next (top bit), the waiting column looked at last (+ 1) */
    uint32_t evt, lpw, sync, lost;                          /* act at 0x58 4: bulk keys, 8: rare things in use (t16_cfg); quick test: false alarms, misses; changes that went the C way; times the flash control register / the timer had to be put right; lost: ticks n does not count, a key came in the very tick the slow part was due in (n is its clock; the locks go by n + lost) */
    uint32_t pub, tick, cway;                               /* 0x74 pass with the main loop: column + 1 (may be taken back), 0x100 (its job); the RAM tick itself; test: 2 = every key goes through t16_ev */
    uint32_t q[4]; uint8_t base[16];                        /* 0x80 notes about a change that goes the C way; per column: the tick (low byte) up to which its locks are counted down; [15]: fa at the last look */
    uint32_t held[16];                                      /* 0xa0 the columns with a held key: raw rows | number, 0 at the end */
    uint32_t rst, wdt, mn, ms, mmax, hb, feeds, tfull;      /* 0xe0; tfull: when full was set; mn ms mmax: measured ticks, sum and longest in clock cycles */
} ln_t;
_Static_assert(sizeof(ln_t) <= 0x100 && __builtin_offsetof(ln_t, pa) == 0x20 && __builtin_offsetof(ln_t, lp) == 0x3c && __builtin_offsetof(ln_t, rst) == 0xe0, "ln_t layout");
#define LN ((volatile ln_t *)0x20004700)
/* s13: what the 16 kHz tick must know about key k: low byte its code, above it why it is not an ordinary key (t16_tab16) */
#define T16K ((volatile uint16_t *)0x20002d60u)          /* 120 entries, free RAM above the stack top (0x20002d60 .. 0x20002e50) */
enum { K_MAIN = 0x8000, K_NAV = 0x4000, K_ALT = 0x2000, K_INJ = 0x1000, K_SOCD = 0x800 };   /* always the main loop's; Fn + key; special with Alt; the test key; A D W S (number in bits 8, 9) */
#define P9O_LEAN 0   /* p9q: the p9o narrow locks hung the keyboard at 16 kHz (2026-12-17 01:17): off until understood */
#define LN_GO 0x20004700u                                /* s13: its own address (one constant less in the interrupt) */
/* s14: lights at 16 kHz: a second RAM tick (t16l.S, its own block at LED_AT, its state first) that shows one light row around
   the scan. LMP, behind it: its entry (0: the block is not there), the plain tick, which of the two runs. Valid while LN->go */
#define LED_AT 0x20004800u
#define LED_MAX 0x700u
typedef struct { uint32_t port, bit, next, tmr[3], key, wait; } ls_t;   /* row that is on, table entry of the next one; wait: lifts the dim tones, 4 cycles each */
#define LS ((volatile ls_t *)LED_AT)
typedef struct { uint32_t entry, plain, on, n, gif; } lamp_t;   /* s15: gif: UI->ms at the last picture step, see gif_pace */
#define LMP ((volatile lamp_t *)0x20004f00u)
#define LED16_PRE 5u                                     /* PWM clock 8 MHz: value 255 = 32 us of the 62.5 */
#define BK ((volatile uint8_t *)0x20004580)               /* p8p: 'K', seq, EP1 report (8), EP2 report (16), 0 x6 */
static int lt_on(int b) { return LT->magic == LT_MAGIC && (LT->on & b); }
static void lt_service(void);
static void lt_service_now(void);
static void lt_boot(void);
static void usb_flush_eps(void);

enum { D_STATUS = 1, D_CLOCK = 2, D_CARD = 4, D_ALL = 0x80 };
enum { POP_NONE, POP_MODE, POP_CAPS };

/* theme "gece": RGB565 */
#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))
#define C_BG   RGB(8, 9, 12)
#define C_CARD RGB(22, 24, 30)
#define C_TEXT RGB(242, 242, 245)
#define C_DIM  RGB(130, 134, 145)
#define C_ACC  RGB(110, 231, 183)
#define C_RED  RGB(255, 90, 90)

#define sy0 (UI->strip_y)                /* first row of the strip being rendered */

/* ---- pixel primitives on the strip ---- */
static uint16_t blend(uint16_t d, uint16_t s, int a)      /* a = 0..16 */
{
    if (a >= 16) return s;
    if (a <= 0) return d;
    uint32_t dr = d >> 11, dg = (d >> 5) & 63, db = d & 31, sr = s >> 11, sg = (s >> 5) & 63, sb = s & 31;
    dr += ((sr - dr) * a) >> 4; dg += ((sg - dg) * a) >> 4; db += ((sb - db) * a) >> 4;
    return (uint16_t)((dr << 11) | (dg << 5) | db);
}
static void scan_only(void);
static void px(int x, int y, uint16_t c, int a)
{
    y -= sy0;
    if ((unsigned)x >= 128 || (unsigned)y >= STRIP) return;
    SBUF[y * 128 + x] = blend(SBUF[y * 128 + x], c, a);
}
static void rect(int x0, int y0, int x1, int y1, uint16_t c)    /* inclusive */
{
    if (y0 < sy0) y0 = sy0;
    if (y1 > sy0 + STRIP - 1) y1 = sy0 + STRIP - 1;
    if (x0 < 0) x0 = 0;
    if (x1 > 127) x1 = 127;
    for (int y = y0; y <= y1; y++) {
        scan_only();                                     /* v63: one hand-off a row */
        for (int x = x0; x <= x1; x++) SBUF[(y - sy0) * 128 + x] = c;
    }
}
/* anti-aliased rounded rectangle, corners of radius r, 4x4 supersampled */
static void scan_only(void);
static void rrect(int x0, int y0, int x1, int y1, int r, uint16_t c)
{
    if (y1 < sy0 || y0 > sy0 + STRIP - 1) return;
    int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int y = y0; y <= y1; y++) {
        if (y < sy0 || y >= sy0 + STRIP) continue;
        scan_only();                                     /* v48: each row (corner rows do 16 sub-samples a pixel) */
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x > 127) continue;              /* v104: clip (mode dots ran off the left edge) */
            int cx = x < x0 + r ? x0 + r : x > x1 - r ? x1 - r + 1 : -1;
            int cy = y < y0 + r ? y0 + r : y > y1 - r ? y1 - r + 1 : -1;
            if (cx < 0 || cy < 0) { SBUF[(y - sy0) * 128 + x] = c; continue; }
            int cov = 0;                                   /* corner pixel: count sub-samples inside */
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    int dx = (x * 4 + sx) * 2 + 1 - cx * 8, dy = (y * 4 + sy) * 2 + 1 - cy * 8;
                    if (dx * dx + dy * dy <= r * r * 64) cov++;
                }
            px(x, y, c, cov);
        }
    }
}

/* ---- text ---- */
static const glyph_t *glyph(const font_t *f, uint16_t cp)
{
    int lo = 0, hi = f->n - 1;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        if (f->g[m].cp == cp) return &f->g[m];
        if (f->g[m].cp < cp) lo = m + 1; else hi = m - 1;
    }
    return 0;
}
static uint16_t utf8(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    uint16_t c = s[0];
    if (c >= 0xc0 && s[1]) { c = ((c & 0x1f) << 6) | (s[1] & 0x3f); *p += 2; }
    else *p += 1;
    return c;
}
static int text_w(const font_t *f, const char *s)
{
    int w = 0, n = 0;
    while (*s) { const glyph_t *g = glyph(f, utf8(&s)); if (g) w += g->adv; if ((++n & 7) == 0) scan_only(); }   /* v63 */
    return w;
}
/* align: 0 left, 1 centre, 2 right of x; y = baseline */
static void scan_only(void);
static void text(const font_t *f, int x, int y, const char *s, uint16_t c, int align)
{
    if (y - f->asc > sy0 + STRIP || y + f->desc < sy0) return;   /* v63: off this strip: no width (was measured for every strip) */
    if (align) x -= text_w(f, s) >> (align == 1 ? 1 : 0);
    while (*s) {
        const glyph_t *g = glyph(f, utf8(&s));
        if (!g) continue;
        scan_only();                                  /* v39: big digits take ~0.3 ms each to compose */
        const uint8_t *b = f->bits + g->off;
        for (int j = 0; j < g->h; j++) {
            int yy = y + g->yo + j;
            if (yy < sy0 || yy >= sy0 + STRIP) continue;
            if ((j & 3) == 3) scan_only();               /* v48: every 4 rows of a big glyph */
            for (int i = 0; i < g->w; i++) {
                int k = j * g->w + i, a = (b[k >> 1] >> ((k & 1) ? 0 : 4)) & 15;
                if (a) px(x + g->xo + i, yy, c, a + (a >> 3));
            }
        }
        x += g->adv;
    }
}
/* vertical centre of a font's digits/caps -> baseline */
static int vc(const font_t *f, int cy)
{
    const glyph_t *g = glyph(f, '0');
    return g ? cy - (g->yo + g->h / 2) : cy;
}

/* ---- LCD output ---- */
static void spi_tx(uint8_t v)
{
    SPI0_DR = v;
    while (SPI0_SR & 0x10) {}
    (void)SPI0_DR;
}
static void scan_only(void);
/* v64: page timing for 04 E8 reads (DT): last page total / compose / SPI, slowest page, pages */
typedef struct { uint32_t magic, page, compose, flush, max_page, pages, c_acc, f_acc, fifo_fail; } dt_t;
#define DT ((dt_t *)0x20006d80)
#define DT_MAGIC 0x44543031u
static void dt_init(void) { if (DT->magic != DT_MAGIC) { uint8_t *p = (uint8_t *)DT; for (unsigned i = 0; i < sizeof(dt_t); i++) p[i] = 0; DT->magic = DT_MAGIC; } }
/* v64: one LCD row through the SPI FIFO (8 deep): keep up to 6 bytes in flight and read the echo bytes as they come,
   instead of write / wait idle / read for every byte (the core then waited ~2x the wire time). STAT: bit1 TX full,
   bit2 RX empty, bit4 busy. Bounded: if the FIFO does not behave, the rest goes the old way. */
#define SPI_TXF 0x02
#define SPI_RXE 0x04
static void spi_row(const uint16_t *p, int n)
{
    for (int i = 0; i < 16 && !(SPI0_SR & SPI_RXE); i++) (void)SPI0_DR;    /* stale echo bytes (stock DMA blits) */
    int total = n * 2, sent = 0, fly = 0;
    uint32_t guard = (uint32_t)total * 64u;
    while (sent < total || fly > 0) {
        if (sent < total && fly < 6 && !(SPI0_SR & SPI_TXF)) {
            uint16_t v = p[sent >> 1];
            SPI0_DR = (sent & 1) ? (v & 0xff) : (v >> 8);
            sent++; fly++;
        }
        if (!(SPI0_SR & SPI_RXE)) { (void)SPI0_DR; fly--; }
        if (!--guard) {                                   /* FIFO not as expected: finish byte by byte */
            dt_init(); DT->fifo_fail++;
            while (SPI0_SR & 0x10) {}
            for (int i = 0; i < 16 && !(SPI0_SR & SPI_RXE); i++) (void)SPI0_DR;
            for (; sent < total; sent++) { uint16_t v = p[sent >> 1]; spi_tx((sent & 1) ? (uint8_t)v : (uint8_t)(v >> 8)); }
            return;
        }
    }
    while (SPI0_SR & 0x10) {}
}
static void flush_strip(int rows)
{
    for (int y = 0; y < rows; y++) {                     /* v31: one LCD window per row, so whatever runs in */
        ((void (*)(int, int, int, int))(0x6906 | 1))(0, sy0 + y, 127, sy0 + y);   /* scan_now (knob code may touch */
        CS_PORT[0x28 / 4] = 0x100;                       /* the display) cannot break the transfer */
        for (int x = 0; x < 128; x += 32) {              /* v64: FIFO bursts of 32 px, keys handed on between */
            spi_row(SBUF + y * 128 + x, 32);
            scan_only();
        }
        CS_PORT[0x24 / 4] = 0x100;
        scan_only();                                     /* keys only: the stock knob code touches the display */
    }
}

/* ---- content ---- */
static const char *const MODE_NAME_EN[] = {
    "Static", "Rain + Storm", "Black Hole", "Lightning", "Falling Light", "Meteor", "Pacifica",
    "Polar Lights", "Candle", "Key Lightning"
#ifdef MORE_MODES
    , "Aurora", "Fire", "Ocean", "Sunset", "Matrix", "Rain", "Constellation", "Twinkle", "Trails", "Comet", "Per-key", "Rainbow Ripple", "Scanner", "Checker", "Key Ripple", "Heatmap", "Plasma", "Lava", "Rainbow Wave", "Rainbow Rise", "Diagonal", "Spiral", "Vortex", "Colour Cycle", "Breathing", "Radar", "Rings", "Tunnel", "Plasma Bloom", "Neon Waves", "Synthwave", "Sunrise", "Forest", "Deep Sea", "Galaxy", "Ice", "Toxic", "Cotton Candy", "Lava Flow", "Embers", "Police", "Disco", "Mosaic", "Static", "Barber Pole", "Stripes", "Heartbeat", "Sonar", "Interference", "Kaleidoscope", "Equalizer", "Day Cycle", "Neon Edge", "Dual Scanner", "Snow", "Fireflies", "Bubbles", "Warp Speed", "Drops", "Confetti", "Glitter", "Bouncing Balls", "Pong", "Snake", "Game of Life", "Rainbow Rain", "Key Glow", "Key Cross", "Typing Speed", "Key Fireworks"
#endif
};
static const char *const MODE_DESC_EN[] = {
    "Single colour", "Rain and lightning", "Light drawn to the centre", "Random flashes", "Light falling down",
    "Shooting stars", "Ocean waves", "Northern lights", "Flickering flame", "A bolt on every key" };
static const char *const DAYS_EN[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const MONTHS_EN[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                         "September", "October", "November", "December" };
static const char *const MODE_NAME[] = {
    "Sabit", "Yağmur + Şimşek", "Kara Delik", "Şimşek", "Düşen Işıklar", "Meteor", "Pacifica",
    "Kutup Işıkları", "Mum", "Tuşla Şimşek"
#ifdef MORE_MODES
    , "Aurora", "Ateş", "Okyanus", "Gün Batımı", "Matrix", "Yağmur", "Takımyıldız", "Pırıltı", "İzler", "Kuyruklu Yıldız", "Özel tuşlar", "Renk Halkası", "Tarayıcı", "Dama", "Tuş Dalgası", "Isı Haritası", "Plazma", "Lav", "Gökkuşağı", "Yükselen Renk", "Çapraz Renk", "Spiral", "Girdap", "Renk Döngüsü", "Nefes", "Radar", "Halkalar", "Tünel", "Plazma Çiçeği", "Neon Dalga", "Synthwave", "Gün Doğumu", "Orman", "Derin Deniz", "Galaksi", "Buz", "Zehir", "Pamuk Şeker", "Lav Akıntısı", "Kor", "Polis", "Disko", "Mozaik", "Parazit", "Berber", "Şeritler", "Kalp Atışı", "Sonar", "Girişim", "Kaleydoskop", "Ekolayzır", "Gün Döngüsü", "Neon Kenar", "Çift Tarayıcı", "Kar", "Ateşböcekleri", "Kabarcıklar", "Işık Hızı", "Damlalar", "Konfeti", "Simli", "Toplar", "Pong", "Yılan", "Hayat Oyunu", "Renkli Yağmur", "Tuş Işıltısı", "Tuş Artısı", "Yazma Hızı", "Havai Fişek"
#endif
};
static const char *const MODE_DESC[] = {
    "Tek renk", "Yağmur ve şimşek", "Merkeze akan ışık", "Rastgele çakımlar", "Yukarıdan düşen ışık",
    "Kuyruklu yıldızlar", "Okyanus dalgaları", "Kuzey ışıkları", "Titreyen alev", "Her tuşta bir şimşek" };
static const char *const DAYS[] = { "Pazar", "Pazartesi", "Salı", "Çarşamba", "Perşembe", "Cuma", "Cumartesi" };
static const char *const MONTHS[] = { "Ocak", "Şubat", "Mart", "Nisan", "Mayıs", "Haziran", "Temmuz", "Ağustos",
                                      "Eylül", "Ekim", "Kasım", "Aralık" };

static char *sput(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *num(char *p, int v, int digits)
{
    char t[6]; int n = 0;
    do { t[n++] = '0' + v % 10; v /= 10; } while (v || n < digits);
    while (n) *p++ = t[--n];
    *p = 0;
    return p;
}
static int mode_now(void) { int m = S[2]; return m == 20 ? -1 : m; }
static const char *mode_name_l(int m, int en)
{
    if (m < 0) return en ? "Custom" : "Özel";
    int c = cust_of_mode(m);
    if (c >= 0) {                                       /* v41: user-made mode: its name lives in the flash store */
        if (cust_used(c) && CS_SLOT(c)[24]) return (const char *)(CSTORE + c * CSLOT + 24);
        return en ? "Empty slot" : "Boş yuva";
    }
    if (m < (int)(sizeof MODE_NAME / sizeof *MODE_NAME)) return en ? MODE_NAME_EN[m] : MODE_NAME[m];
    return en ? "Off" : "Kapalı";
}
static const char *mode_name(int m) { return mode_name_l(m, !TR); }

static void battery(int x, int y)
{
    int pct = BAT_PCT > 100 ? 100 : BAT_PCT;
    rrect(x, y, x + 17, y + 8, 2, C_DIM);
    rrect(x + 1, y + 1, x + 16, y + 7, 2, C_BG);
    rect(x + 18, y + 3, x + 19, y + 5, C_DIM);
    int w = (14 * pct + 50) / 100; if (w < 1) w = 1;
    rrect(x + 2, y + 2, x + 1 + w, y + 6, 1, pct > 20 || CHARGING ? C_ACC : C_RED);
    if (CHARGING) {                                        /* small bolt */
        static const int8_t bolt[][2] = {{9,1},{8,2},{7,3},{6,4},{7,4},{8,4},{9,4},{10,4},{9,5},{8,6},{7,7}};
        for (unsigned i = 0; i < sizeof bolt / 2; i++) px(x + bolt[i][0], y + bolt[i][1], C_TEXT, 16);
    }
}

static void status_bar(void)
{
    if (sy0 > 20) return;
    const char *os = OS == 3 ? "AND" : "LNX";
    int w = text_w(&f_small, os);
    rrect(6, 5, 6 + w + 8, 16, 5, C_ACC);
    text(&f_small, 10, vc(&f_small, 10), os, C_BG, 0);
    char b[8], *p = b;
    if (CONN == 0) sput(p, "USB");
    else if (CONN == 2) sput(p, "2.4G");
    else { p = sput(p, "BT"); int c = BT_CH == 4 ? 3 : BT_CH; if (c >= 1 && c <= 3) { *p++ = ' '; num(p, c, 1); } }
    text(&f_small, 97, vc(&f_small, 10), b, C_DIM, 2);
    battery(102, 6);
}

static void home(void)
{
    status_bar();
    char b[32], *p;
    if (UI->rtc_ok) {
        p = num(b, UI->hour, 2); *p++ = ':'; num(p, UI->min, 2);
    } else sput(b, "--:--");
    text(&f_clock, 64, vc(&f_clock, 50), b, C_TEXT, 1);
    if (UI->rtc_ok) {
        if (TR) { p = sput(b, DAYS[UI->wday]); p = sput(p, ", "); p = num(p, UI->day, 1); *p++ = ' '; sput(p, MONTHS[(UI->mon + 11) % 12]); }
        else { p = sput(b, DAYS_EN[UI->wday]); p = sput(p, ", "); p = sput(p, MONTHS_EN[(UI->mon + 11) % 12]); *p++ = ' '; num(p, UI->day, 1); }
        text(&f_date, 64, vc(&f_date, 75), b, C_DIM, 1);
    }
    rrect(6, 94, 121, 121, 8, C_CARD);
    rrect(13, 103, 21, 111, 4, C_ACC);
    int m = mode_now();
    text(&f_body, 27, vc(&f_body, 107), mode_name(m), C_TEXT, 0);
    if (m >= 0) {
        num(b, m, 1);
        if (27 + text_w(&f_body, mode_name(m)) + 4 + text_w(&f_date, b) <= 115)   /* long names: no number */
            text(&f_date, 115, vc(&f_date, 107), b, C_DIM, 2);
    }
}

static void mode_screen(void)
{
    status_bar();
    int m = mode_now();
    text(&f_small, 64, vc(&f_small, 36), T("IŞIK MODU", "LIGHT MODE"), C_DIM, 1);
    const char *nm = mode_name(m);
    if (text_w(&f_title, nm) <= 120) text(&f_title, 64, vc(&f_title, 60), nm, C_TEXT, 1);
    else text(&f_sub, 64, vc(&f_sub, 60), nm, C_TEXT, 1);
    if (m >= 0 && m < (int)(sizeof MODE_DESC / sizeof *MODE_DESC))
        text(&f_date, 64, vc(&f_date, 82), T(MODE_DESC[m], MODE_DESC_EN[m]), C_DIM, 1);
    int n = NACTIVE + FIRST_MODE, x0 = 64 - (n * 8) / 2 + 2;
    for (int i = 0; i < n; i++) {
        int x = x0 + i * 8;
        if (i == m) rrect(x - 2, 104, x + 6, 108, 2, C_ACC);
        else rrect(x, 104, x + 4, 108, 2, C_CARD);
    }
}

static void caps_screen(void)
{
    if (PAGE == 0x01) home();
    rect(0, 24, 127, 88, C_BG);
    int on = (LOCKS >> 1) & 1;
    rrect(14, 40, 113, 84, 10, on ? C_ACC : C_DIM);
    rrect(15, 41, 112, 83, 9, C_CARD);
    text(&f_body, 64, vc(&f_body, 56), "Aa", on ? C_ACC : C_DIM, 1);
    text(&f_small, 64, vc(&f_small, 72), on ? T("BÜYÜK HARF AÇIK", "CAPS LOCK ON") : T("BÜYÜK HARF KAPALI", "CAPS LOCK OFF"), C_TEXT, 1);
}

/* ---- menu pages (stock page id in MENU8(5); selections in the stock menu struct) ---- */
enum { PG_CLOCK = 1, PG_CONFIG = 2, PG_EFFECT = 3, PG_COLOUR = 4, PG_BRIGHT = 5, PG_SPEED = 6, PG_CONNECT = 8,
       PG_SYSTEM = 9, PG_VOLUME = 0x0a, PG_LANG = 0x0b, PG_HOME = 0x0c };
static int is_menu(int p) { return (p >= PG_CONFIG && p <= PG_SPEED) || (p >= PG_CONNECT && p <= PG_LANG); }

static const uint8_t COL_RGB[9][3] = { {0,0,0}, {255,45,45}, {255,140,20}, {255,215,0}, {40,220,90}, {0,210,230},
                                       {50,100,255}, {190,80,255}, {245,245,245} };
static const char *const COL_TR[9] = { "Renkli", "Kırmızı", "Turuncu", "Sarı", "Yeşil", "Turkuaz", "Mavi", "Mor", "Beyaz" };
static const char *const COL_EN[9] = { "Rainbow", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "White" };
/* v65: colour index 8 is the effect's own colours in our modes (tint() leaves them alone); stock modes draw rainbow */
static int my_effect(void);   /* fx.c */
static const char *conn_name(int c); static int conn_shown(void); static void conn_press(void); static int conn_pending(void);   /* v67, hx.c */
static int own_col(void) { return my_effect() != 0xff; }
static const char *col_name(int i) { return i == 0 && own_col() ? T("Kendi rengi", "Own colour") : T(COL_TR[i], COL_EN[i]); }
static uint16_t col565(int i) { return RGB(COL_RGB[i][0], COL_RGB[i][1], COL_RGB[i][2]); }

static void title(const char *t)
{
    text(&f_sub, 8, vc(&f_sub, 13), t, C_TEXT, 0);
}
/* one list row; sel = highlighted */
static void row(int y, const char *k, const char *v, int sel)
{
    if (sel) {
        rrect(4, y, 123, y + 14, 5, C_CARD);
        rrect(4, y + 3, 6, y + 11, 1, C_ACC);
    }
    text(&f_date, 11, vc(&f_date, y + 7), k, sel ? C_TEXT : C_DIM, 0);
    if (v) text(&f_small, 118, vc(&f_small, y + 7), v, sel ? C_ACC : C_DIM, 2);
}
static int menu_mode_of(int v) { return v <= 8 ? v + 10 : v == 9 ? 0 : v <= 18 ? v - 9 : 19; }
static int os_sel(void) { return MENU8(0xd) == 3 ? 1 : 0; }

static void bar6(int y, int level)                  /* 6 segment level bar, level 0..5 */
{
    for (int i = 0; i < 6; i++) {
        int x = 12 + i * 18;
        rrect(x, y, x + 14, y + 7, 3, i <= level ? C_ACC : C_CARD);
    }
}

static const char *const PCT[6] = { "%0", "%20", "%40", "%60", "%80", "%100" };
static const char *const PCT_EN[6] = { "0%", "20%", "40%", "60%", "80%", "100%" };
static const char *const SPD_TR[6] = { "Çok yavaş", "Yavaş", "Orta", "Hızlı", "Çok hızlı", "En hızlı" };
static const char *const SPD_EN[6] = { "Very slow", "Slow", "Medium", "Fast", "Very fast", "Fastest" };

#define DB_RAW (*(volatile uint8_t *)0x20000052)
#define DB_MIN 2
#define DB_MAX 30
#define DB_EAGER 1                                          /* v28: value 1 = eager ("Anında") */
#define DB_LO DB_EAGER                                      /* lowest value in the menu */
#define SAVED_SOCD (*(const volatile uint8_t *)0x9067)      /* v28: 0xB1 on / else off */
static int scan_mode(void);
static void scan_mode_set(int m);
static const char *const SCAN_LBL[4] = { "4 kHz", "8 kHz", "12 kHz", "16 kHz" };   /* v106 16k */
#define LOCK_US 2500                                        /* eager: a key is locked this long after it changes */
#define SAVED_RT (*(const volatile uint8_t *)0x9068)        /* v40: 0xC1 fake rapid trigger on / else off */
/* v61: rapid trigger level 1..6 = lock after a release (0 = none); 0 = rapid trigger off. Saved 0xC0 + level */
static const uint16_t RT_US[7] = { 0, 0, 100, 250, 500, 1000, 2000 };
static const char *const RT_LBL[7] = { 0, "0 ms", "0.1 ms", "0.25 ms", "0.5 ms", "1 ms", "2 ms" };
#define SAVED_SCANK (*(const volatile uint8_t *)0x9064)   /* v22: columns scanned per LED tick, saved by 04 EB */
#define SCAN_K_DEFAULT 15                                  /* v30: whole pass per LED tick by default */
#define SAVED_FAST   (*(const volatile uint8_t *)0x9065)   /* v27: 0xA0 off / 0xA1 own column reader (else never set) */
#define SAVED_SETTLE (*(const volatile uint8_t *)0x9066)   /* v27: settle loop count */
#define SETTLE_STOCK 92                                     /* ~ the stock 0x7dca(10) delay (4 cycles per loop) */
#define SETTLE_DEFAULT 10                                   /* v30: measured safe (self-check) on this keyboard */
void set_socd(int on);
void set_rt(int on);
static void lat_reset(void);
static void page_game(void); static void gm_init(void); static void gm_start(void); static void gm_tick(void);
static int gm_playing(void); static int gm_leds(void);   /* r7, game.c */
uint32_t fx_dbthr_c(void);
static int db_thr(void) { return DB_RAW == (0x80 | DB_EAGER) ? DB_EAGER : (int)fx_dbthr_c(); }
static void db_label(char *p, int thr)                /* "4.1 ms" from the measured scan pass time, else "5 tur" */
{
    if (thr == DB_EAGER) { sput(p, T("Anında", "Instant")); return; }
    uint32_t us = (uint32_t)(thr - 1) * UI->scan_avg;
    if (!UI->scan_avg) { p = num(p, thr, 1); sput(p, T(" tur", " passes")); return; }
    p = num(p, (int)(us / 1000), 1); *p++ = '.'; p = num(p, (int)(us % 1000 / 100), 1); sput(p, " ms");
}

static int mus_enabled(void); static void set_mus(int on); static int fbar_enabled(void);   /* v65, v105e: mus.c */
static void page_config(void)
{
    title(T("Ayarlar", "Settings"));
    char nb[12];
    int sel = MENU8(7);
    const char *v_os = OS == 3 ? "Android" : "Linux";
    const char *v_col = S[0] == 0xff ? T("Özel", "Custom") : S[0] >= 8 ? col_name(0) : col_name(S[0] + 1);
    num(nb, S[2], 1);
    int bl = MENU8(0xa) > 5 ? 5 : MENU8(0xa), sl = MENU8(0xb) > 5 ? 5 : MENU8(0xb);
    char db[12];
    db_label(db, db_thr());
    char cn[16];
    { char *p = sput(cn, conn_name(conn_shown())); if (conn_pending()) sput(p, "..."); }
    const char *k[15] = { T("Sistem", "System"), T("Işık modu", "Light mode"), T("Renk", "Colour"),
                         T("Parlaklık", "Brightness"), T("Hız", "Speed"), T("Ses", "Volume"), T("Dil", "Language"),
                         "Debounce", "SOCD", T("Hızlı tetik", "Rapid trigger"), T("F tuşu şarkı", "F-key song"), T("Bağlantı", "Connection"),
                         T("Tarama", "Scan"), T("Gecikme testi", "Latency test"), T("Refleks oyunu", "Reflex game") };
    const char *v[15] = { v_os, nb, v_col, 0, 0, 0, T("Türkçe", "English"), db, UI->socd ? T("Açık", "On") : T("Kapalı", "Off"),
                          UI->rt && UI->rt < 7 ? RT_LBL[UI->rt] : T("Kapalı", "Off"),
                          fbar_enabled() ? T("Açık", "On") : T("Kapalı", "Off"), cn, SCAN_LBL[scan_mode()], ">", ">" };
    (void)bl; (void)sl;
    if (UI->dbm == 1 || UI->dbm == 2) sel = 8;
    if (UI->dbm == 3) sel = 9;
    if (UI->dbm == 6) sel = 10;
    if (UI->dbm == 7) sel = 11;                         /* v65: Music row */
    if (UI->dbm == 8) sel = 12;                         /* v67: Connection row */
    if (UI->dbm == 9) sel = 13;                         /* v98: Scan row */
    if (UI->dbm == 4) sel = 14;
    if (UI->dbm == 10) sel = 15;                        /* r7: Reflex game row */
    int first = sel > 7 ? sel - 6 : 1;                  /* 7 rows fit: scroll for the last rows */
    for (int i = 0; i < 7; i++) row(25 + i * 14, k[first - 1 + i], v[first - 1 + i], sel == first + i);
}

static void page_debounce(void)
{
    title("Debounce");
    char b[12];
    db_label(b, UI->dbv);
    text(&f_title, 64, vc(&f_title, 52), b, C_TEXT, 1);
    char t[40], *p = t;
    if (UI->dbv == DB_EAGER) p = sput(p, T("Hemen gönder, 5 ms kilit", "Send now, 5 ms lock"));
    else { p = num(p, UI->dbv - 1, 1); p = sput(p, T(" tarama turu", " scan passes")); }
    text(&f_small, 64, vc(&f_small, 74), t, C_DIM, 1);
    p = sput(t, T("Varsayılan ", "Default ")); db_label(p, 5);
    text(&f_small, 64, vc(&f_small, 88), t, C_DIM, 1);
    int w = 6 + (UI->dbv - DB_LO) * (114 - 14 - 6) / (DB_MAX - DB_LO);   /* every step moves the bar */
    rrect(14, 100, 114, 104, 2, C_CARD);
    rrect(14, 100, 14 + w, 104, 2, C_ACC);
    text(&f_small, 64, vc(&f_small, 117), T("Bas: kaydet", "Press: save"), C_DIM, 1);
}

static char *ms2(char *p, uint32_t us)              /* "1.23 ms" */
{
    p = num(p, (int)(us / 1000), 1); *p++ = '.'; p = num(p, (int)(us % 1000 / 10), 2); return sput(p, " ms");
}
static void page_latency(void)                      /* v29: live key latency, works without a computer (wireless) */
{
    title(T("Gecikme testi", "Latency test"));
    char b[24], *p;
    uint32_t n = UI->lat_n;
    if (!n) {
        text(&f_body, 64, vc(&f_body, 56), T("Yazmaya başla", "Start typing"), C_TEXT, 1);
    } else {
        ms2(b, UI->lat_sum / n);
        text(&f_title, 64, vc(&f_title, 50), b, C_TEXT, 1);
        p = sput(b, T("en iyi ", "best ")); ms2(p, UI->lat_min);
        text(&f_small, 64, vc(&f_small, 70), b, C_DIM, 1);
        p = sput(b, T("en kötü ", "worst ")); ms2(p, UI->lat_max);
        text(&f_small, 64, vc(&f_small, 83), b, C_DIM, 1);
        uint32_t mx = 1;
        for (int i = 0; i < 8; i++) if (UI->lat_hist[i] > mx) mx = UI->lat_hist[i];
        for (int i = 0; i < 8; i++) {                /* <1 1-2 2-3 3-5 5-8 8-12 12-20 >=20 ms */
            int h = (int)(UI->lat_hist[i] * 14 / mx); if (UI->lat_hist[i] && h < 1) h = 1;
            int x = 18 + i * 12;
            rrect(x, 91, x + 8, 105, 1, C_CARD);
            if (h) rrect(x, 105 - h, x + 8, 105, 1, i < 2 ? C_ACC : i < 4 ? C_TEXT : C_RED);
        }
    }
    p = num(b, (int)n, 1); p = sput(p, T(" basış · ", " keys · "));
    p = num(p, UI->scan_avg ? (int)(1000000 / UI->scan_avg) : 0, 1); sput(p, " Hz");
    text(&f_small, 64, vc(&f_small, 117), b, C_DIM, 1);
}

static void page_effect(void)
{
    title(T("Işık modu", "Light mode"));
    int n = NACTIVE + FIRST_MODE, cur = menu_mode_of(MENU8(9));
    if (cur >= n) cur = S[2] < n ? S[2] : 0;
    int first = cur - 2; if (first > n - 6) first = n - 6; if (first < 0) first = 0;
    char nb[4];
    for (int i = 0; i < 6 && first + i < n; i++) {
        int m = first + i; num(nb, m, 1);
        row(25 + i * 16, mode_name(m), nb, m == cur);
    }
}

static void page_colour(void)
{
    title(T("Renk", "Colour"));
    int sel = MENU8(8); if (sel > 8) sel = 0;
    for (int i = 0; i < 9; i++) {
        int cx = 28 + (i % 3) * 36, cy = 38 + (i / 3) * 26;
        if (i == sel) rrect(cx - 11, cy - 11, cx + 11, cy + 11, 11, C_ACC);
        rrect(cx - 9, cy - 9, cx + 9, cy + 9, 9, C_BG);
        if (i == 0 && own_col()) {                      /* v65 own colour: white ring with a dot (effect's own palette) */
            rrect(cx - 8, cy - 8, cx + 8, cy + 8, 8, C_TEXT);
            rrect(cx - 5, cy - 5, cx + 5, cy + 5, 5, C_BG);
            rrect(cx - 2, cy - 2, cx + 2, cy + 2, 2, C_ACC);
        } else if (i == 0) {                            /* rainbow: three stacked bands */
            rrect(cx - 8, cy - 8, cx + 8, cy + 8, 8, RGB(255, 60, 60));
            rect(cx - 8, cy - 2, cx + 8, cy + 2, RGB(60, 220, 90));
            rrect(cx - 8, cy + 3, cx + 8, cy + 8, 4, RGB(60, 110, 255));
            rect(cx - 8, cy + 3, cx + 8, cy + 4, RGB(60, 110, 255));
        } else rrect(cx - 8, cy - 8, cx + 8, cy + 8, 8, col565(i));
    }
    text(&f_body, 64, vc(&f_body, 117), col_name(sel), C_TEXT, 1);
}

static void page_level(const char *t, int level, const char *const *names)
{
    title(t);
    if (level > 5) level = 5;
    text(&f_title, 64, vc(&f_title, 58), names[level], C_TEXT, 1);
    bar6(88, level);
    text(&f_small, 14, vc(&f_small, 108), "-", C_DIM, 0);
    text(&f_small, 114, vc(&f_small, 108), "+", C_DIM, 2);
}
static void page_connect(void)
{
    title(T("Bağlantı", "Connection"));
    static const char *const k[6] = { "USB", "2.4G", "Bluetooth 1", "Bluetooth 2", "Bluetooth 3", 0 };
    int sel = MENU8(0xc);
    for (int i = 0; i < 6; i++) row(25 + i * 16, i == 5 ? T("Geri", "Back") : k[i], 0, sel == i);
}

static void page_system(void)
{
    title(T("Sistem", "System"));
    int sel = os_sel();
    const char *k[2] = { "Linux", "Android" };
    for (int i = 0; i < 2; i++) {
        int y = 32 + i * 34;
        rrect(8, y, 119, y + 28, 8, sel == i ? C_CARD : C_BG);
        if (sel == i) rrect(8, y, 119, y + 28, 8, C_ACC), rrect(9, y + 1, 118, y + 27, 7, C_CARD);
        text(&f_body, 20, vc(&f_body, y + 14), k[i], sel == i ? C_TEXT : C_DIM, 0);
        text(&f_small, 110, vc(&f_small, y + 14), i ? "AND" : "LNX", sel == i ? C_ACC : C_DIM, 2);
    }
    text(&f_small, 64, vc(&f_small, 112), T("Bas: seç", "Press to select"), C_DIM, 1);
}

static void page_volume(void)
{
    title(T("Ses", "Volume"));
    rrect(40, 40, 87, 87, 24, C_CARD);
    /* speaker glyph */
    rect(52, 57, 57, 70, C_TEXT);
    for (int i = 0; i < 8; i++) rect(58 + i, 57 - i, 58 + i, 70 + i, C_TEXT);
    text(&f_body, 76, vc(&f_body, 64), "", C_TEXT, 0);
    text(&f_title, 24, vc(&f_title, 64), "-", C_DIM, 1);
    text(&f_title, 104, vc(&f_title, 64), "+", C_DIM, 1);
    text(&f_small, 64, vc(&f_small, 106), T("Çevir: ses", "Turn: volume"), C_DIM, 1);
    text(&f_small, 64, vc(&f_small, 118), T("Bas: geri", "Press: back"), C_DIM, 1);
}

static void page_lang(void)
{
    title(T("Dil", "Language"));
    int tr = TR;
    for (int i = 0; i < 2; i++) {
        int y = 32 + i * 34, sel = (i == 0) == tr;
        if (sel) rrect(8, y, 119, y + 28, 8, C_ACC), rrect(9, y + 1, 118, y + 27, 7, C_CARD);
        text(&f_body, 20, vc(&f_body, y + 14), i ? "English" : "Türkçe", sel ? C_TEXT : C_DIM, 0);
        text(&f_small, 110, vc(&f_small, y + 14), i ? "EN" : "TR", sel ? C_ACC : C_DIM, 2);
    }
}

static void music_page(void);   /* v62, mus.c */
static void menu_page(int p)
{
    if (p == PG_CONFIG && UI->dbm == 2) { page_debounce(); return; }
    if (p == PG_CONFIG && UI->dbm == 5) { page_latency(); return; }
    if (p == PG_CONFIG && UI->dbm == 11) { page_game(); return; }
    switch (p) {
    case PG_CONFIG: page_config(); break;
    case PG_EFFECT: page_effect(); break;
    case PG_COLOUR: page_colour(); break;
    case PG_BRIGHT: page_level(T("Parlaklık", "Brightness"), MENU8(0xa), TR ? PCT : PCT_EN); break;
    case PG_SPEED:  page_level(T("Hız", "Speed"), MENU8(0xb), TR ? SPD_TR : SPD_EN); break;
    case PG_CONNECT: page_connect(); break;
    case PG_SYSTEM: page_system(); break;
    case PG_VOLUME: page_volume(); break;
    case PG_LANG:   page_lang(); break;
    }
}

/* Drawing is spread over the main loop: render() only marks 16-row strips, and every fx_display call sends
   at most one of them (~2-3 ms), so the key scan (same loop) never waits for a whole 128x128 redraw. */
static int music_on(void); static int klocked(void); static int mpage_on(void); static void music_page(void); static void lock_screen(void);
static void usage_page(void); static int ug_avail(void); static int mus_enabled(void); static int mpage_num(void);
static uint32_t now_us(void);
static void render(int y0, int y1)
{
    for (int i = y0 / STRIP; i <= y1 / STRIP && i < 128 / STRIP; i++) UI->strips |= (uint16_t)(1 << i);
}
static void draw_strip(void)
{
    int i = 0;
    while (!(UI->strips & (1 << i))) i++;
    UI->strips &= (uint16_t)~(1 << i);
    sy0 = i * STRIP;
    uint32_t tc = now_us();
    for (int k = 0; k < 128 * STRIP; k++) SBUF[k] = C_BG;
    if (is_menu(PAGE)) menu_page(PAGE);
    else if (klocked()) lock_screen();                  /* v61 */
    else if (UI->popup == POP_MODE) mode_screen();
    else if (PAGE == PG_HOME && mpage_on()) { if (mpage_num() == 2) usage_page(); else music_page(); }   /* v62, v66 */
    else if (UI->popup == POP_CAPS) caps_screen();
    else home();
    scan_only();
    uint32_t tf = now_us();
    flush_strip(STRIP);
    dt_init(); DT->c_acc += tf - tc; DT->f_acc += now_us() - tf;
    UI->strips_sent++;
}

/* ---- state ---- */
static int bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static int weekday(int y, int m, int d)                  /* Sakamoto, 0 = Sunday */
{
    static const uint8_t t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}
static void read_rtc(void)
{
    ((void (*)(int, int, int))(0x134d6 | 1))(0xa2, 2, 7);
    int s = bcd(RTC_BUF[0] & 0x7f), mi = bcd(RTC_BUF[1] & 0x7f), h = bcd(RTC_BUF[2] & 0x3f);
    int d = bcd(RTC_BUF[3] & 0x3f), mo = bcd(RTC_BUF[5] & 0x1f), y = bcd(RTC_BUF[6]);
    if (s > 59 || mi > 59 || h > 23 || d < 1 || d > 31 || mo < 1 || mo > 12) { UI->rtc_ok = 0; return; }
    UI->sec = s; UI->min = mi; UI->hour = h; UI->day = d; UI->mon = mo; UI->year = y;
    UI->wday = weekday(2000 + y, mo, d); UI->rtc_ok = 1;
}

static void ramscan_init(void);
static void ui_init(void)
{
    if (UI->magic == UI_MAGIC) return;
    uint8_t *p = (uint8_t *)UI;
    for (unsigned i = 0; i < sizeof(ui_t); i++) p[i] = 0;
    UI->magic = UI_MAGIC;
    UI->mode_prev = S[2]; UI->caps_prev = LOCKS & 2;
    uint8_t k = SAVED_SCANK;
    UI->scan_k = (k >= 1 && k <= 15) ? k : SCAN_K_DEFAULT;
    UI->fast = SAVED_FAST != 0xA0;                       /* v30: own reader unless it was switched off */
    UI->settle = (SAVED_FAST & 0xfe) == 0xA0 ? SAVED_SETTLE : SETTLE_DEFAULT;   /* only when we saved it */
    UI->verify = 0;                                      /* v34: self-check off by default */
    UI->socd = SAVED_SOCD == 0xB1;
    UI->rt = SAVED_RT >= 0xC1 && SAVED_RT <= 0xC6 ? (uint8_t)(SAVED_RT - 0xC0) : 0;
    UI->fastusb = 1;
    ramscan_init();
}

void fx_systick(void)
{
    if (UI->magic == UI_MAGIC) UI->ms++;
    ((void (*)(void))(0x7e00 | 1))();
}

static int after(uint32_t t) { return (int32_t)(UI->ms - t) >= 0; }
#include "game.c"                                 /* r7: reflex game */
#include "mus.c"
#include "hx.c"                                   /* v66: clock, Claude usage page, 2.4G tunnel */

static uint32_t menu_sig(void)
{
    uint32_t h = PAGE;
    for (int i = 6; i <= 0xd; i++) h = h * 31 + MENU8(i);
    if (UI->dbm == 5) h = h * 31 + UI->lat_n * 131 + UI->ms / 500;
    if (UI->dbm == 11) h = h * 31 + GM->rev;
    h = h * 31 + UI->dbm * 64 + UI->socd * 7777 + UI->rt * 3333 + fbar_enabled() * 99991 + conn_shown() * 55331 + conn_pending() * 7919 + UI->dbv + (UI->dbm == 2 ? UI->scan_avg / 100 * 4096 : 0);
    return h * 31 + S[2] * 7 + S[0] * 3 + OS;
}

/* ---------- v19: latency counters ---------- */
#define SYST_RVR (*(volatile uint32_t *)0xe000e014)
#define SYST_CVR (*(volatile uint32_t *)0xe000e018)
static uint32_t now_us(void)
{
    uint32_t m, c, p;
    do { m = UI->ms; c = SYST_CVR; p = *(volatile uint32_t *)0xe000ed04 & (1u << 26); } while (m != UI->ms);
    uint32_t r = SYST_RVR + 1;
    /* v38: inside an interrupt the SysTick handler may not have run yet after the counter wrapped: then ms is one
       behind. PENDSTSET with a just-reloaded (high) counter means the wrap came before we read it. */
    if (p && c > r / 2) m++;
    /* v43: SysTick runs at 48 MHz / 24000 = 2 kHz (stock setting): one UI->ms tick is 0.5 ms. Up to v42 this
       returned 1000 per tick, so every "us" was really 0.5 us; now real microseconds (48 core clocks each). */
    /* v47: x / 48 as (x * 43691) >> 21 (exact for x < 98304; r <= 24000): the M0 has no divide instruction and
       this runs several times per key-scan pass */
    return m * ((r * 43691u) >> 21) + (((r - 1 - c) * 43691u) >> 21);
}

/* s15: the stock picture timer 0x11fca counts 2 ms flags, one per main-loop turn at most. With lights at 16 kHz a turn takes ~4 ms, so the
   user's picture ran at about half its speed: the steps that were missed are added here (16 kHz only, 4 / 8 kHz stay as they were). */
static void gif_pace(void)
{
    if (LN->go != LN_GO) return;
    uint32_t e = (UI->ms - LMP->gif) >> 2;
    LMP->gif += e << 2;
    if (e < 2) return;
    uint32_t v = *(volatile uint16_t *)0x2000020e + e - 1, m = *(volatile uint16_t *)0x2000020c;   /* counter, steps of this picture */
    *(volatile uint16_t *)0x2000020e = (uint16_t)(v < m ? v : m);
}
static void display_body(void)
{
    int page = PAGE;
    if (page == PG_SYSTEM) {                             /* Mac (1) and iOS (2) are skipped in the System menu */
        int v = MENU8(0xd);
        if (v == 1 || v == 2) MENU8(0xd) = UI->os_sel_prev == 0 ? (v == 1 ? 3 : 0) : (v == 2 ? 0 : 3);
        UI->os_sel_prev = MENU8(0xd);
    }
    if (OS == 1 || OS == 2) OS = 0;                     /* Mac and iOS removed: Windows layout, shown as Linux */
    if (page == PG_HOME && DISP_BLOCK != 5) {           /* the user's GIF page stays stock; only our popups cover it */
        if (!UI->gif) { UI->gif = 1; UI->popup = POP_NONE; UI->mode_prev = S[2]; UI->caps_prev = LOCKS & 2; mu_init(); MU->ovr_gif = 0; }   /* v62: coming in from a menu: draw the whole cover page again */
        if (S[2] != UI->mode_prev) {
            UI->mode_prev = S[2];                            /* v63: no mode popup (user request) */
        }
        UI->caps_prev = LOCKS & 2;                       /* v27: no Caps Lock popup (user request) */
        music_tick();
        hx_tick();
        int ovr = klocked() || mpage_on();               /* v62: key lock / music page (right of the GIF) */
        if (!UI->popup && !ovr) {
            if (MU->ovr_gif) {                           /* hand the screen back once */
                if (BLIT_READY != 1) return;
                MU->ovr_gif = 0; UI->active = 0; UI->strips = 0; ((void (*)(int))(0xfc86 | 1))(0x48); return;
            }
            gif_pace();
            UI->active = 0; UI->strips = 0; ((void (*)(void))(0xeef6 | 1))(); return;
        }
        Q_TAIL = Q_HEAD;
        if (BLIT_READY != 1) return;
        if (UI->popup && after(UI->popup_until)) {      /* hand the screen back: stock redraws the current GIF frame */
            UI->popup = POP_NONE;
            if (!ovr) { UI->active = 0; UI->strips = 0; ((void (*)(int))(0xfc86 | 1))(0x48); return; }
            UI->dirty = D_ALL;
        }
        if (ovr && !MU->ovr_gif) { MU->ovr_gif = 1; UI->dirty = D_ALL; }
        UI->active = 1; UI->page_prev = page;
        uint8_t dg = UI->dirty;
        if (dg) { UI->dirty = 0; if ((dg & D_ALL) || UI->popup) render(0, 127); else if (dg & D_MUSIC) render(104, 127); }
        return;
    }
    UI->gif = 0;
    int home = page == PG_CLOCK, menu = is_menu(page);
    if (!(home || menu) || DISP_BLOCK == 5) {
        UI->active = 0; UI->strips = 0;
        ((void (*)(void))(0xeef6 | 1))();
        return;
    }
    Q_TAIL = Q_HEAD;                                     /* these pages are ours: drop stock draw messages */
    if (BLIT_READY != 1) return;                         /* a stock DMA blit is still running */
    if (!UI->active || page != UI->page_prev) {
        UI->active = 1; UI->dirty = D_ALL; UI->popup = POP_NONE; UI->page_prev = page;
        UI->mode_prev = S[2]; UI->caps_prev = LOCKS & 2; UI->next_rtc = UI->ms; UI->menu_sig = menu_sig();
    }
    if (menu) {
        uint32_t sg = menu_sig();
        if (sg != UI->menu_sig) { UI->menu_sig = sg; UI->dirty = D_ALL; }
        UI->mode_prev = S[2]; UI->caps_prev = LOCKS & 2;
        if (UI->dirty) { UI->dirty = 0; render(0, 127); }
        return;
    }
    if (after(UI->next_rtc)) {
        uint32_t t0 = now_us();
        read_rtc();
        uint32_t d = now_us() - t0; if (d > UI->rtc_max) UI->rtc_max = d; UI->rtc_reads++;
        /* the I2C read stalls the main loop: read again just after the next minute starts, not every 500 ms */
        UI->next_rtc = UI->ms + (UI->rtc_ok && UI->sec < 60 ? (uint32_t)(60 - UI->sec) * 1000u + 150u : 1000u);
        if (UI->min != UI->min_prev) { UI->min_prev = UI->min; UI->dirty |= D_CLOCK; }
    }
    if (S[2] != UI->mode_prev) {
        UI->mode_prev = S[2];
        UI->dirty |= D_ALL;                              /* v63: no mode popup; the clock page shows the mode name */
    }
    UI->caps_prev = LOCKS & 2;                           /* v27: no Caps Lock popup (user request) */
    if (mu_ok() && MU->klock != MU->klock_drawn) { MU->klock_drawn = MU->klock; UI->dirty |= D_ALL; }   /* v62 */
    if (UI->popup && after(UI->popup_until)) { UI->popup = POP_NONE; UI->dirty = D_ALL; }
    uint8_t st = (uint8_t)(OS * 16 + CONN * 4 + BT_CH), bat = BAT_PCT;
    if (st != UI->os_prev || bat != UI->bat_prev || CHARGING != UI->chg_prev || MENU8(6) != UI->day_prev) {
        if (MENU8(6) != UI->day_prev) UI->dirty |= D_ALL;
        UI->os_prev = st; UI->bat_prev = bat; UI->chg_prev = CHARGING; UI->day_prev = MENU8(6); UI->dirty |= D_STATUS;
    }
    uint8_t d = UI->dirty;
    if (!d) return;
    UI->dirty = 0;
    if ((d & D_ALL) || UI->popup) { render(0, 127); return; }
    if (d & D_STATUS) render(0, 19);
    if (d & D_CLOCK) render(24, 87);
    if (d & D_MUSIC) render(104, 127);
}

void fx_scan(void);
static void scan_now(void);
static int hs_active(void);
void fx_display(void)
{
    ui_init();
    /* v98: with a fast tick and no LEDs the screen was only drawn on a change: the scan took nearly all of the CPU. s15: not at 16 kHz any
       more: the s13 / s14 tick leaves the main loop two thirds of the time, as much as at 8 kHz: clock, battery, song card, GIF as there */
    if (hs_active() == 1 && LN->go != LN_GO && !UI->dirty) { scan_now(); return; }
    uint32_t t0 = now_us();
    if (UI->t_loop) {
        uint32_t g = t0 - UI->t_loop;
        if (g > UI->loop_max) UI->loop_max = g;
        if (g < 100000) { UI->loop_sum += g; if (++UI->loop_n >= 512) { UI->loop_avg = (uint16_t)(UI->loop_sum / UI->loop_n); UI->loop_sum = 0; UI->loop_n = 0; } }
    }
    UI->t_loop = t0;
    display_body();
    if (UI->active && UI->strips && BLIT_READY == 1 && DISP_BLOCK != 5) {
        uint32_t tb = now_us();                          /* v27: strips with keys handed on between (every row too) */
        /* v43: the whole page in one go (~20-30 ms) instead of 8 ms per main loop: with the main loop at 5-25 ms a
           page took several loops and was seen sliding down the screen */
        dt_init(); DT->c_acc = DT->f_acc = 0;
        do { draw_strip(); scan_now(); } while (UI->strips && now_us() - tb < 60000);
        uint32_t pg = now_us() - tb;                     /* v64 timing */
        DT->page = pg; DT->compose = DT->c_acc; DT->flush = DT->f_acc; DT->pages++;
        if (pg > DT->max_page) DT->max_page = pg;
    }
    scan_now();                                          /* a scan finished meanwhile: hand it on now, not next loop */
    uint32_t d = now_us() - t0;
    if (d > UI->disp_max) UI->disp_max = d;
    if (d < 1000000) { UI->prof_sum[5] += d; UI->prof_n[5]++; if (d > UI->prof_max[5]) UI->prof_max[5] = d; }
}

/* main loop: key matrix consumer (stock 0x390c: debounce + key events), called while a full scan is ready */
static int publish_waiting(void);
static void usb_flush(void);
static void fx_scan_body(void);
static void fx_consume(void);
static void tick_fast(void);
/* ---------- s0: the key path from RAM ----------
   hot.c is a separate, self-contained block linked at HOT_AT: it does one scan pass's key work (locks, debounce, plain
   keys incl. simple SOCD, key report, EP1/EP2) with interrupts off, without one call or data read into flash, then reads
   flash until it answers right again and returns. Anything unusual (knob, key lock, game, Fn+arrows, special key codes,
   bulk mode, wireless) makes it return 0 before it changed anything, and the flash code does that pass as before.
   (q1..q4 crashed because publish_waiting's "cpsie i" let interrupts into the RAM block: their first flash fetch, the
   vector, came while flash was still asleep.) What stock / LED code wants to do per key (fx_key_rest) waits in a small
   queue for the main loop. HS->magic is cleared on every reset: never on at boot. */
#define HOT_AT 0x20003000u
#define HOT_MAX 0x1200u
#define HOT_OK 0x484f5432u
typedef struct { uint8_t k, code, press, rcode; uint32_t t, t0, td; } hev_t;   /* code: keymap, rcode: reported */
typedef struct {
    uint32_t magic, entry, irq;                          /* irq: also straight from the scan interrupt */
    uint32_t n, bail, evs, nirq, bad, badn, badmax;      /* passes done in RAM, handed back, key events, in the IRQ, settle reads */
    uint32_t why[8];                                     /* why handed back */
    volatile uint32_t qh, qt, pend26; uint32_t ch;       /* ch: columns changed in the last hot_tick scan */
    uint32_t tick, fast;                                 /* hot_tick entry; events it finished itself */
    hev_t q[8];
    uint32_t gapt, gapmax;                               /* s3: last main-loop turn, the longest gap between two */
    uint32_t lpw;                                        /* s8: times the flash control register had to be put right */
    uint32_t t0, due, t_on;                              /* s9: ram_auto: first main-loop turn, 30 s are over, RAM on since */
} hs_t;
#define HS ((volatile hs_t *)0x20004200u)
_Static_assert(sizeof(hs_t) <= 0x200, "hs_t runs into P3");
/* s9: the RAM path starts by itself 30 s after a reset (never at boot: the knob rescue needs a keyboard that comes up).
   This record survives a reset (not a power loss): a reset while RAM was on is a strike; 3 = it stays off until power-off
   or until the user picks 8 / 16 kHz. 10 min without a reset clears them. */
typedef struct { uint32_t magic, on, strikes; } rg_t;
#define RG ((volatile rg_t *)0x200043e0u)
#define RG_MAGIC 0x52473039u
_Static_assert(0x20004200u + sizeof(hs_t) <= 0x20004300u, "hs_t runs into the trace rings");
static uint32_t lt_cs(void); static void lt_ce(uint32_t p);
/* s8: interrupts off, right before code runs from RAM. The stock clock code (0x13602) sets the flash control register back
   to 0x29 / 0x39 now and then: accelerator on, and a return from RAM to flash can fault. The old RAM scan wrote 0x31 on
   every pass; the RAM key path does not run it, so it is checked here. Only in the modes with the accelerator off. */
static const uint16_t COLBIT[];
static inline __attribute__((always_inline)) void lp_fix(void)
{
    volatile uint32_t *lp = (volatile uint32_t *)0x40062000u;
    if ((*lp & 0xffu) == 0x31u) return;
    *lp = 0x5AFA0031u; HS->lpw++;
    for (uint32_t k = 0, good = 0; k < 400u && good < 8u; k++) good = *(volatile const uint16_t *)&COLBIT[12] == 0x4000u ? good + 1 : 0;
}
#define S_TRACE 0                                        /* 1: the rings below are written (debug builds) */
/* s6 trace: two rings that survive a reset (0x20004300 main loop 16, 0x20004340 interrupts 40), code << 24 | us; frozen by
   the reset (word 0x200043fc cleared in fx_rs_boot, set by a scan mode change) */
#define TRON (*(volatile uint32_t *)0x200043fcu)
static uint32_t now_us(void);
static inline __attribute__((always_inline)) void trm(uint32_t c)
{ if (!S_TRACE || TRON != 0x54524f4eu) return; volatile uint32_t *i = (volatile uint32_t *)0x200043f8u; ((volatile uint32_t *)0x20004300u)[*i & 15] = c << 24 | (now_us() & 0xffffffu); ++*i; }
static inline __attribute__((always_inline)) void tri(uint32_t c)
{ if (!S_TRACE || TRON != 0x54524f4eu) return; volatile uint32_t *i = (volatile uint32_t *)0x200043f4u; uint32_t k = (*i)++ % 40u; ((volatile uint32_t *)0x20004340u)[k] = c << 24 | (now_us() & 0xffffffu); }
static int hot_try(void)                                 /* 1: this pass's key work is done */
{
    if (HS->magic != HOT_OK || (*(volatile uint32_t *)0x20007f98u & 0xffu) != 0x31u) return 0;   /* only with the flash accelerator off */
    uint32_t pm = lt_cs(); lp_fix();
    uint32_t r = ((uint32_t (*)(void))HS->entry)();
    lt_ce(pm);
    return (int)r;
}
/* The block sits in flash at HOT_SRC (put there by tools/s/embedhot.py). hot_arm copies it to RAM and checks the copy;
   called only when the scan speed goes above 4 kHz (never at boot, never at 4 kHz: accelerator on). */
#define HOT_SRC 0x3b000u                                 /* s13: 0x3c000 before; two blocks now, up to 0x3e000 */
typedef struct { uint32_t magic, len, entry, tick, sum, pad[3]; } hot_hdr_t;
static __attribute__((noinline)) int ram_copy(const volatile hot_hdr_t *h, uint32_t at, uint32_t max)   /* a block to its place + check */
{
    uint32_t n = h->len, sum = 0;
    if (h->magic != HOT_OK || !n || n > max || (n & 3) || (h->entry & ~1u) - at >= n || (h->tick & ~1u) - at >= n) return 0;
    const volatile uint32_t *f = (const volatile uint32_t *)(h + 1); volatile uint32_t *d = (volatile uint32_t *)at;
    for (uint32_t i = 0; i < n / 4; i++) d[i] = f[i];
    for (uint32_t i = 0; i < n / 4; i++) sum += d[i];
    if (sum != h->sum) return 0;
    __asm volatile("dsb\n\tisb" ::: "memory");
    return 1;
}
static int ram_load(const volatile hot_hdr_t *h)         /* copy + check, still off. 1: ready */
{
    HS->magic = 0;                                       /* off first; what is queued is still drained by hot_rest */
    if (!ram_copy(h, HOT_AT, HOT_MAX)) return 0;
    HS->entry = h->entry | 1u; HS->tick = h->tick | 1u; HS->irq = 1;
    return 1;
}
static int hot_load(void) { return ram_load((const volatile hot_hdr_t *)HOT_SRC); }
static void hot_arm(int on) { HS->magic = 0; if (on && (LN->go == LN_GO || hot_load())) HS->magic = HOT_OK; }   /* s13: at 16 kHz it is loaded */
/* scan interrupt: the pass just published, if the main loop is not in the key / report code */
static int hot_irq(void)
{
    if (HS->magic != HOT_OK || !(HS->irq & 1)) return 0;
    if (KEYP || LT->busy || UI->in_scan || !*(volatile uint8_t *)0x20000042 || !*(volatile uint8_t *)0x20000151) return 0;
    if (!hot_try()) return 0;
    HS->nirq++; HS->pend26++;
    *(volatile uint8_t *)0x20000042 = 0;
    return 1;
}
void fx_scan(void)
{
    ui_init();
    uint8_t ko0 = KOWN; KOWN = 1;
    KEYP++;
    fx_scan_body();                                      /* p9c: no timing here (2 now_us per call) */
    KEYP--;
    KOWN = ko0;
    tick_fast();
}
static void pass_stat(void)                              /* time between scan passes (scan_avg: Hz shown, lock lengths) */
{
    uint32_t t = now_us();
    if (UI->t_scan) {
        uint32_t g = t - UI->t_scan;
        if (g > UI->scan_max) UI->scan_max = g;
        if (g < 100000) {
            UI->scan_sum += g;
            if (++UI->scan_n >= 512) { UI->scan_avg = (uint16_t)(UI->scan_sum / UI->scan_n); UI->scan_sum = 0; UI->scan_n = 0; }
        }
    }
    UI->t_scan = t;
}
static int rs_on(int mode);
static void fx_scan_body(void)
{
    /* v99: with the RAM scan an idle pass is not handed on (v91), so passes are timed where they are made (ram_pass);
       timed here they read 350-400 Hz at rest and the eager lock / rapid trigger lengths came out too short */
    if (*(volatile uint8_t *)0x20000042 && !rs_on(2)) pass_stat();
    UI->t_pub = 0;                                       /* p9h: the v35 wait histogram (a now_us + bin search a pass) dropped */
    LT->busy++;                                          /* v104 lat: the USB interrupt leaves the reports alone */
    fx_consume();                                        /* p9f: stock 0x390c, rewritten */
    if (UI->t_ev) UI->pr_sum[1] += now_us() - UI->t_ev;
    usb_flush();                                         /* v52: the new report goes to USB now */
    LT->busy--;
    if (publish_waiting() && UI->magic == UI_MAGIC && !UI->in_scan) {   /* v35: a newer pass was waiting: */
        UI->in_scan = 1; fx_scan(); UI->in_scan = 0;                    /*   consume it now, not next call */
    }
}

/* 04 EA: latency report; the maxima restart after each read */
static void perf_report(volatile uint8_t *o)
{
    ui_init();
    uint32_t v[9] = { UI->scan_avg, UI->scan_max, UI->loop_max, UI->disp_max, UI->strips_sent, UI->ms, SYST_RVR,
                      UI->rtc_max, UI->rtc_reads };
    o[0] = 'P'; o[1] = 'F'; o[2] = 2; o[3] = (uint8_t)db_thr(); o[4] = DB_RAW;
    o[5] = (uint8_t)UI->loop_avg; o[6] = (uint8_t)(UI->loop_avg >> 8); o[7] = UI->scan_k;
    for (int i = 0; i < 9; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
    for (int i = 0; i < 8; i++) o[44 + i] = UI->evlog[(UI->evpos + i) & 7];   /* oldest first */
    o[52] = UI->dbm;
    o[53] = (uint8_t)(UI->sh_waits > 255 ? 255 : UI->sh_waits); UI->sh_waits = 0;
    UI->scan_max = UI->loop_max = UI->disp_max = UI->rtc_max = 0;
}

/* ---------- v19: debounce ----------
   Stock 0x390c counts, per matrix column, the scan passes since the column last changed and accepts the new
   state when the count reaches a threshold: 0x20000052 (saved at flash 0x9008) 1/2/3/4/5 -> 3/5/7/9/11, default 5.
   0x398c now calls fx_dbthr; 0x80|t in that byte is our own threshold t (DB_MIN..DB_MAX), set from the Settings menu. */
uint32_t fx_dbthr_c(void)
{
    uint8_t v = DB_RAW;
    if (v & 0x80) { v &= 0x7f; return v < DB_MIN ? DB_MIN : v > DB_MAX ? DB_MAX : v; }
    switch (v) { case 1: return 3; case 3: return 7; case 4: return 9; case 5: return 11; default: return 5; }
}
__attribute__((naked)) void fx_dbthr(void)          /* r1..r3 are live in the stock loop */
{
    __asm volatile("push {r1, r2, r3, lr}\n\tbl fx_dbthr_c\n\tpop {r1, r2, r3, pc}\n");
}

/* screen menu task wrapper (main loop 0x7d8): an 8th Settings row "Debounce" after Language */
#define EV_RING ((volatile uint8_t *)0x200020a5)
#define EV_RIGHT 8
#define EV_LEFT 9
#define EV_PRESS 12
static void scan_now(void);
static void scan8_apply(void);
static int s8_known(uint32_t v);                        /* v105e-p8 */
static const uint32_t LEDTMR[5];
#define S8PRE (UI->uspad[0])
static void ev_pop(void)
{
    uint8_t t = MENU8(2) + 1;
    MENU8(2) = t >= 50 ? 0 : t;
    *(volatile uint16_t *)(0x200001f4 + 0x1a) = 0;      /* menu idle timer: the user is still here */
}
static void save_host_rgb(void)      /* keep the host colour over reboots; written once it is stable for 3 s */
{
    uint8_t r = HOSTLED[1], g = HOSTLED[2], b = HOSTLED[3];
    if (S[0] != 0xff || !(r | g | b) ||
        (SAVED_RGB[0] == 0xC5 && SAVED_RGB[1] == r && SAVED_RGB[2] == g && SAVED_RGB[3] == b)) { UI->rgb_t = 0; return; }
    if (!UI->rgb_t || UI->rgb_pend[1] != r || UI->rgb_pend[2] != g || UI->rgb_pend[3] != b) {
        UI->rgb_pend[0] = 0xC5; UI->rgb_pend[1] = r; UI->rgb_pend[2] = g; UI->rgb_pend[3] = b;
        UI->rgb_t = UI->ms | 1; return;
    }
    if (!after(UI->rgb_t + 3000)) return;
    uint8_t buf[4] = { 0xC5, r, g, b };
    fx_flashw(0x9000, buf, 0x60, 4);
    UI->rgb_t = 0;
}
static void fx_menutask_body(void);
void fx_menutask(void)
{
    ui_init();
    if (P9O_LEAN) { fx_menutask_body(); return; }   /* p9o: the menu only pops the event ring (one reader) */
    KP_IN(8); fx_menutask_body(); KP_OUT();
}
static void lock_refresh(void);
static void fx_menutask_body(void)
{
    lock_refresh();                                      /* p9s */
    fx_service();                                        /* v41: queued mode select / custom slot write */
    scan8_apply();                                       /* v54: keep the timer speed (wake-up re-inits them) */
    save_host_rgb();
    int pending = MENU8(1) != MENU8(2);
    int ev = pending ? EV_RING[MENU8(2)] : -1;
    if (pending) { UI->evlog[UI->evpos & 7] = (uint8_t)ev; UI->evpos++; }
    if (PAGE != PG_CONFIG) UI->dbm = 0;
    mu_init();
    gm_tick();                                           /* r7 */
    /* v62/v66: home ring GIF <-> music (1) <-> Claude usage (2) <-> clock; a page is left out while it is off */
    hx_init();
    if (PAGE != PG_HOME || (MU->mpage == 1 && !mus_enabled()) || (MU->mpage == 2 && !ug_avail())) MU->mpage = 0;
    if (pending && PAGE == PG_HOME) {
        int m = MU->mpage, nx = -1;
        if (ev == EV_RIGHT) nx = m == 0 ? (mus_enabled() ? 1 : ug_avail() ? 2 : -1) : m == 1 ? (ug_avail() ? 2 : -1) : -1;
        if (ev == EV_LEFT && m) nx = m == 2 && mus_enabled() ? 1 : 0;
        if (nx >= 0) { MU->mpage = (uint8_t)nx; ev_pop(); return; }
        if (m && ev == EV_PRESS) { ev_pop(); return; }
        if (m && ev == EV_RIGHT) MU->mpage = 0;                                 /* last extra page -> clock (stock: GIF -> clock) */
    }
    int clock_left = pending && PAGE == PG_CLOCK && ev == EV_LEFT;
    if (pending && PAGE == PG_CONFIG) {
        if (UI->dbm == 2) {                              /* editing: the knob changes the threshold, press saves */
            if (ev == EV_RIGHT || ev == EV_LEFT) {
                int v = UI->dbv + (ev == EV_RIGHT ? 1 : -1);
                if (v >= DB_LO && v <= DB_MAX) { UI->dbv = (uint8_t)v; DB_RAW = (uint8_t)(0x80 | v); }   /* live */
                ev_pop(); return;
            }
            if (ev == EV_PRESS) {
                uint8_t b = (uint8_t)(0x80 | UI->dbv);
                if (*(volatile uint8_t *)0x9008 != b)
                    fx_flashw(0x9000, &b, 8, 1);   /* stock page write */
                DB_RAW = b; UI->dbm = 1; ev_pop(); return;
            }
        } else if (UI->dbm == 1) {                       /* Debounce row selected */
            if (ev == EV_LEFT) { UI->dbm = 0; ev_pop(); return; }
            if (ev == EV_PRESS) { UI->dbm = 2; UI->dbv = (uint8_t)db_thr(); ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 3; ev_pop(); return; }
        } else if (UI->dbm == 3) {                       /* SOCD row selected */
            if (ev == EV_LEFT) { UI->dbm = 1; ev_pop(); return; }
            if (ev == EV_PRESS) { set_socd(!UI->socd); ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 6; ev_pop(); return; }
        } else if (UI->dbm == 6) {                       /* v40: Rapid trigger row selected */
            if (ev == EV_LEFT) { UI->dbm = 3; ev_pop(); return; }
            if (ev == EV_PRESS) { set_rt(UI->rt >= 6 ? 0 : UI->rt + 1); ev_pop(); return; }   /* v61: press steps the level */
            if (ev == EV_RIGHT) { UI->dbm = 7; ev_pop(); return; }
        } else if (UI->dbm == 7) {                       /* v65: Music row: press switches the music card on / off */
            if (ev == EV_LEFT) { UI->dbm = 6; ev_pop(); return; }
            if (ev == EV_PRESS) { set_mus(!fbar_enabled()); ev_pop(); return; }   /* v105e: F-key song */
            if (ev == EV_RIGHT) { UI->dbm = 8; ev_pop(); return; }
        } else if (UI->dbm == 8) {                       /* v67: Connection row: press = next choice (saved 1.5 s later) */
            if (ev == EV_LEFT) { UI->dbm = 7; ev_pop(); return; }
            if (ev == EV_PRESS) { conn_press(); ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 9; ev_pop(); return; }
        } else if (UI->dbm == 9) {                       /* v98: Scan row: press = next speed (not saved) */
            if (ev == EV_LEFT) { UI->dbm = 8; ev_pop(); return; }
            if (ev == EV_PRESS) { int m_ = scan_mode(); scan_mode_set(m_ == 0 ? 1 : m_ == 1 ? 3 : 0); UI->dirty = D_ALL; ev_pop(); return; }   /* s9: 4 -> 8 -> 16, 12 kHz is gone */
            if (ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }
        } else if (UI->dbm == 4) {                       /* Latency test row selected */
            if (ev == EV_LEFT) { UI->dbm = 9; ev_pop(); return; }
            if (ev == EV_PRESS) { UI->dbm = 5; ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 10; ev_pop(); return; }
        } else if (UI->dbm == 10) {                      /* r7: Reflex game row selected */
            if (ev == EV_LEFT) { UI->dbm = 4; ev_pop(); return; }
            if (ev == EV_PRESS) { gm_init(); UI->dbm = 11; ev_pop(); return; }
            if (ev == EV_RIGHT) UI->dbm = 0;             /* right: stock goes on from Language to the home page */
        } else if (UI->dbm == 11) {                      /* r7: game page: press starts (again), turning leaves */
            if (ev == EV_PRESS) { if (!gm_playing()) gm_start(); ev_pop(); return; }
            if (ev == EV_LEFT || ev == EV_RIGHT) { UI->dbm = 10; ev_pop(); return; }
        } else if (UI->dbm == 5) {                       /* Latency test page: press resets, turning leaves */
            if (ev == EV_PRESS) { lat_reset(); ev_pop(); return; }
            if (ev == EV_LEFT || ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }
        } else if (MENU8(7) == 7 && ev == EV_RIGHT) {
            UI->dbm = 1; ev_pop(); return;
        }
    }
    int from_home_left = pending && PAGE == 0x0c && ev == EV_LEFT;
    ((void (*)(void))(0x107d6 | 1))();
    /* other events (timers, status) go to stock; the Debounce row stays selected while stock stays on Language */
    if (UI->dbm && (PAGE != PG_CONFIG || MENU8(7) != 7)) UI->dbm = 0;
    scan_now();
    if (from_home_left && PAGE == PG_CONFIG && MENU8(7) == 7) UI->dbm = 10;
    if (clock_left && PAGE == PG_HOME && (ug_avail() || mus_enabled())) MU->mpage = ug_avail() ? 2 : 1;                           /* v62: clock -> music, not the GIF */
    if (UI->dbm == 5) *(volatile uint16_t *)(0x200001f4 + 0x1a) = 0;   /* keep the test page open while typing */   /* coming back lands on the last row */
}

/* ---------- v22: faster key scan ----------
   The LED timer IRQ (0x60f4, ~2.8 kHz) blanks the LEDs, reads one matrix column (0x3afc: column 0x20000185,
   result stored by the caller at 0x2000136f[col]) and lights the next LED row. A full 15-column pass took 5.4 ms.
   0x614e now calls this: it reads scan_k columns per tick (stores all but the last itself), so a pass takes
   15/scan_k ticks. Each extra column adds a few us of LED blanking. */
static void raw_seen(int c, uint8_t v)
{
    if (UI->magic != UI_MAGIC || c > 15) return;
    if (v != UI->rawprev[c]) { UI->rawprev[c] = v; if (!UI->t_col[c]) UI->t_col[c] = now_us() | 1; }
}
uint32_t fx_scancols(void)
{
    volatile uint8_t *col = (volatile uint8_t *)0x20000185, *buf = (volatile uint8_t *)0x2000136f;
    int k = UI->magic == UI_MAGIC ? UI->scan_k : 1;
    if (k < 1 || k > 15) k = 1;
    while (--k > 0 && *col < 14) {
        uint8_t v = (uint8_t)((uint32_t (*)(void))(0x3afc | 1))();
        buf[*col] = v; raw_seen(*col, v);
        (*col)++;
    }
    uint32_t v = ((uint32_t (*)(void))(0x3afc | 1))();
    raw_seen(*col, (uint8_t)v);
    return v;
}

/* called from fx_key for every stock key event (press / release) */
/* r4: the key latency counter runs only on request (04 EC with byte 6 = A7, Quill "Measure"), for 20 s. Off, a key
   costs nothing here; on, it is read before the report (fx_key_defer), so it shows scan -> report, its own few us included. */
#define LAT_UNTIL (*(volatile uint32_t *)0x200045f0u)    /* UI->ms (2 kHz) when it stops; 0 = off */
static inline __attribute__((always_inline)) int lat_on(void) { uint32_t u = LAT_UNTIL; return u && (int32_t)(u - UI->ms) > 0; }
/* r5: scan -> PC over bulk: the scan time of a measured press waits in stage until bk_sram has put its report in the
   EP5 buffer, then in t0 until the host reads EP5 (q5_irq, the ACK); that gap goes into sum / n / mn / mx. RAM at
   0x20006f80 (free: LT ends 0x20006f38, ST starts 0x20007000). */
typedef struct { uint32_t stage, t0, sum, n, mn, mx;
                 uint32_t ta, armed, sumI, nI, sumB, nB;
                 uint32_t hq, hw; } e2e_t;            /* s16: hid_ack */
_Static_assert(sizeof(e2e_t) <= 0x80, "e2e_t runs into ST");
   /* r5b diag: buffer written -> host read, EP5 armed by this write (I) or already armed (B) */
#define E2E ((volatile e2e_t *)0x20006f80u)
static void lat_arm(void)
{
    ui_init();
    E2E->stage = E2E->t0 = E2E->sum = E2E->n = E2E->mn = E2E->mx = 0;
    E2E->ta = E2E->armed = E2E->sumI = E2E->nI = E2E->sumB = E2E->nB = 0;
    E2E->hq = HS->qh; E2E->hw = 0;
    LAT_UNTIL = (UI->ms + 40000u) | 1u;
}
static void lat_add(uint32_t t0, uint32_t d)              /* s0: split from lat_key, for the RAM path's queue */
{
    E2E->stage = t0;                                     /* r5: on to the bulk ACK */
    UI->lat_sum += d; UI->lat_n++;
    if (!UI->lat_min || d < UI->lat_min) UI->lat_min = d;
    if (d > UI->lat_max) UI->lat_max = d;
    static const uint16_t edge[7] = { 1000, 2000, 3000, 5000, 8000, 12000, 20000 };
    int b = 0; while (b < 7 && d >= edge[b]) b++;
    UI->lat_hist[b]++;
}
static void lat_key(int press)
{
    int c = EV[3] & 15;
    if (UI->magic != UI_MAGIC) return;
    if (!lat_on()) { UI->t_col[c] = 0; return; }
    if (!UI->t_col[c]) return;
    uint32_t t0 = UI->t_col[c], d = now_us() - t0;
    UI->t_col[c] = 0;
    if (!press || d > 200000) return;
    lat_add(t0, d);
}

/* 04 EC: key latency report; restarts after each read */
static void lat_report(volatile uint8_t *o, int reset, int e2e)   /* v35: reading no longer resets (packets may run twice) */
{
    ui_init();
    uint32_t v[5] = { UI->lat_n, UI->lat_n ? UI->lat_sum / UI->lat_n : 0, UI->lat_min, UI->lat_max, UI->scan_avg };
    o[0] = 'L'; o[1] = 'T'; o[2] = 1; o[3] = UI->scan_k; o[4] = (uint8_t)db_thr();
    o[5] = lat_on() ? (uint8_t)((LAT_UNTIL - UI->ms) / 2000u + 1u) : 0;   /* r4: seconds left of the measurement, 0 = off */
    for (int i = 0; i < 5; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
    for (int i = 0; i < 8; i++) { o[28 + i * 2] = (uint8_t)UI->lat_hist[i]; o[29 + i * 2] = (uint8_t)(UI->lat_hist[i] >> 8); }
    o[44] = UI->fast; o[45] = UI->settle; o[46] = UI->verify;
    for (int b = 0; b < 4; b++) { o[48 + b] = (uint8_t)(UI->v_checks >> (8 * b)); o[52 + b] = (uint8_t)(UI->v_miss >> (8 * b)); }
    if (e2e) {   /* r5 (request byte 7 = E2): o[44..53] = scan -> PC over bulk: avg u32, n, min, max u16; o[54] = 0xE2 */
        uint32_t n = E2E->n, a = n ? E2E->sum / n : 0;
        for (int b = 0; b < 4; b++) o[44 + b] = (uint8_t)(a >> (8 * b));
        uint32_t w[3] = { n, E2E->mn, E2E->mx };
        for (int i = 0; i < 3; i++) { uint32_t x = w[i] > 0xffff ? 0xffff : w[i]; o[48 + i * 2] = (uint8_t)x; o[49 + i * 2] = (uint8_t)(x >> 8); }
        o[54] = 0xE2; o[55] = 0;
    }
    if (reset) { UI->v_checks = UI->v_miss = 0; lat_reset(); }
}
/* 04 E6 [A5 = reset]: wait of every finished scan pass until the main loop consumed it */
static void wait_report(volatile uint8_t *o, int reset)
{
    ui_init();
    o[0] = 'W'; o[1] = 'T';
    uint32_t v[3] = { UI->wt_n, UI->wt_n ? UI->wt_sum / UI->wt_n : 0, UI->wt_max };
    for (int i = 0; i < 3; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
    for (int i = 0; i < 10; i++) for (int b = 0; b < 4; b++) o[16 + i * 4 + b] = (uint8_t)(UI->wt_hist[i] >> (8 * b));
    if (reset) { UI->wt_n = UI->wt_sum = UI->wt_max = 0; for (int i = 0; i < 10; i++) UI->wt_hist[i] = 0; }
}

/* 04 EB k: columns per LED tick (1 = stock), live; saved to flash 0x9064 when it changes */
static void set_scan_k(int k)
{
    if (k < 1 || k > 15) return;
    ui_init();
    UI->scan_k = (uint8_t)k;
    UI->scan_sum = 0; UI->scan_n = 0;
    if (SAVED_SCANK != k) { uint8_t b = (uint8_t)k; fx_flashw(0x9000, &b, 0x64, 1); }
}

/* ---------- v23: key events between every main-loop part ----------
   The matrix consumer (0x390c) ran once per main loop (~2 ms), so a finished scan waited for the whole loop.
   Each main-loop call now goes through a wrapper that times it and then hands on a finished scan at once. */
/* v41: the knob pins are read in the scan interrupt (~2 kHz) with the stock decoder's rules, so no step is lost while
   the main loop draws the screen for 10-25 ms. The stock decoder 0x21f0 now reads its pins from fx_knob_pins()
   (patched at 0x21f2): knob_now replays one queued step as a clean rest -> middle -> rest sequence, calling the
   decoder enough times for its stability count (0x2212 = 3), so the stock knob action runs once per step. */
#define KNOB_PORT (*(volatile uint32_t *)0x40044000)
#define KNOB_STAB_US 2000                                   /* v102: pins unchanged this long (was 4 scan ticks: 2 ms at
                                                               4 kHz but 0.5 ms at 8 kHz and 0.33 ms at 12 kHz, so knob
                                                               bounce came through as extra steps) */
static uint8_t knob_raw(void) { uint32_t v = KNOB_PORT; return (uint8_t)(((v >> 2) & 1) | ((v >> 3) & 1) << 1); }
uint32_t fx_knob_pins(void)
{
    if (UI->magic != UI_MAGIC || !UI->kinit) return knob_raw();
    return UI->kvirt;
}
static void knob_tick(void)                                 /* scan interrupt */
{
    uint8_t v = knob_raw();
    if (!UI->kinit) { UI->kraw = UI->kstab = v; UI->kvirt = (v == 1 || v == 2) ? 3 : v; UI->kinit = 1; return; }
    if (v != UI->kraw) { UI->kraw = v; UI->kcnt = 1; UI->kt = now_us(); return; }
    if (!UI->kcnt || now_us() - UI->kt < KNOB_STAB_US) return;
    UI->kcnt = 0;
    uint8_t o = UI->kstab; UI->kstab = v;
    int d = (o == 3 && v == 2) || (o == 0 && v == 1) ? 1 : (o == 3 && v == 1) || (o == 0 && v == 2) ? -1 : 0;
    if (d) { int q = UI->kq + d; if (q > 24) q = 24; if (q < -24) q = -24; UI->kq = (int8_t)q; }
}
static void mode_step(int d);   /* v67, fx.c */
/* s10: volume steps to the PC. Stock sends "volume up" and lets go after 10 turns of the main loop. With 16 kHz and the
   RAM key path a turn takes ~23 ms on the keyboard (the scan interrupt has ~80 % of the CPU): ~235 ms a step, so the next
   steps fell into the same press (lost) and the PC saw a held key (auto-repeat). On the cable every step is now its own
   press and release, each as soon as the host has read the report before it (EP2 idle), from every scan_now point. */
static int ep_arm(int ep, const uint8_t *buf, int len);
static uint32_t lt_cs(void); static void lt_ce(uint32_t p);
#define KN_FLAG (*(volatile uint8_t *)0x20000061)           /* stock: consumer report waits for 0x2e2 (mute) */
#define KN_REP  ((volatile uint8_t *)0x2000007a)            /* report 3: id, code, 0 */
static int kn_send(int code)                                /* code < 0: the report as it is. 1: with the USB hardware */
{
    if (*(volatile uint8_t *)0x20000063 == 1) return 0;     /* a key report (NKRO) goes first */
    uint32_t pm = lt_cs(), c = *(volatile uint32_t *)0x4005c020u; int r = 1;
    LT->busy++;
    if ((int32_t)c < 0 && (c >> 29) == 4) {
        if (code >= 0) { KN_REP[1] = (uint8_t)code; KN_REP[2] = 0; }
        r = ep_arm(2, (const uint8_t *)KN_REP, 3);
    }
    LT->busy--; lt_ce(pm);
    return !r;
}
static void rk_call(int fast);
#define KN_RFT (*(volatile uint32_t *)0x200043f0u)          /* s11: UI->ms when the last volume frame was still / went out */
/* s11: 2.4G / Bluetooth. Stock put the step into the report and let go 10 main-loop turns later, as on the cable. Here each
   step is a press frame and a release frame (A3 code) for the radio module, through stock's own queue (KN_FLAG, 0x45e4: it
   sends one message a call, only when the module is ready). The next one starts only when the last has left the queue, the
   module has confirmed it (61 0D 0A, at most 20 ms) and 5 ms (Bluetooth 12 ms) have passed. Stock keeps the last frame to
   send it again but nothing calls that code (0x4c48): a frame without an answer is sent once more here (same state, so
   never an extra step): a lost press would lose the step, a lost release would leave the volume key held.
   kdn: 1 press sent, 3 press sent twice, 2 release sent. */
#define KN_WAIT (*(volatile uint8_t *)0x200000fa)           /* stock: not 0: the last frame has no answer yet */
static void kn_push(void) { if (HX->magic == HX_MAGIC && !UI->kpad) rk_call(1); }   /* kpad: 0x45e4 is running */
static int knob_rf(int q)
{
    if (KN_FLAG == 1) {                                     /* a volume or mute frame still waits */
        KN_RFT = UI->ms;
        if (q && (int32_t)(now_us() - UI->kt) > 300000) UI->kq = 0;   /* no link: no burst later */
        kn_push();
        return 1;
    }
    int own = !*(volatile uint8_t *)0x2000004e && !(*(volatile uint8_t *)(0x2000138d + 11) & 0x20);
    if (!UI->kdn && !(q && own)) return 0;                  /* nothing, or menu mode / Fn held: the old way */
    uint32_t w = UI->ms - KN_RFT;
    if (KN_WAIT && w < 40u) { kn_push(); return 1; }        /* the push reads the answer */
    if (w < (CONN == 2 ? 10u : 24u)) return 1;
    if (UI->kdn == 2 && !KN_WAIT) { UI->kdn = 0; if (!q || !own) return 1; }
    if (UI->kdn == 1 && KN_WAIT && KN_REP[1]) UI->kdn = 3;
    else if (UI->kdn) { KN_REP[1] = 0; UI->kdn = UI->kdn == 2 ? 0 : 2; }
    else {
        KN_REP[1] = q > 0 ? 0xe9 : 0xea; UI->kdn = 1;
        uint32_t pm = lt_cs(); UI->kq = (int8_t)(UI->kq - (q > 0 ? 1 : -1)); lt_ce(pm);
        ((void (*)(void))(0x4564 | 1))();                   /* as stock on a step: not idle */
    }
    KN_REP[2] = 0; KN_FLAG = 1; KN_RFT = UI->ms;
    kn_push();
    return 1;
}
/* q: UI->kq, read once by the caller. s10 read it again after this returned 0: a step that came in between went the stock
   way (slow release) and melted into the next one. */
static int knob_vol(int q)                                  /* 1: done here, not for the stock decoder */
{
    if (CONN != 0) return knob_rf(q);
    if (!UI->fastusb) { UI->kdn = 0; return 0; }
    if (!q && !UI->kdn && KN_FLAG != 1) return 0;
    if (q && (int32_t)(now_us() - UI->kt) > 300000 && *(volatile uint32_t *)0x4005c020u >> 29 != 4) { UI->kq = 0; q = 0; }
                                                            /* not read by the host (asleep, not set up yet): no burst later */
    if (KN_FLAG == 1) { if (kn_send(-1)) KN_FLAG = 0; return 1; }
    if (UI->kdn) { if (kn_send(0)) UI->kdn = 0; return 1; }
    if (!q) return 1;
    if (!q || *(volatile uint8_t *)0x2000004e || (*(volatile uint8_t *)(0x2000138d + 11) & 0x20)) return 0;   /* menu mode, Fn held */
    if (kn_send(q > 0 ? 0xe9 : 0xea)) {
        uint32_t pm = lt_cs(); UI->kq = (int8_t)(UI->kq - (q > 0 ? 1 : -1)); lt_ce(pm);
        UI->kdn = 1;
        ((void (*)(void))(0x4564 | 1))();                   /* as stock on a step: not idle */
        *(volatile uint16_t *)0x20000110 = 200;
    }
    return 1;
}
/* the same from the scan interrupt: a long LED or screen drawing in the main loop held the steps back at 8 kHz. Only under
   the conditions the RAM key path sends its reports from there (main loop not in key / report code; USB interrupt not
   below this one: irq_prio while HS->magic is set). At most one report per UI->ms (0.5 ms). */
static void knob_irq(void)
{
    if (!(UI->kq | UI->kdn) && KN_FLAG != 1) return;
    if (CONN != 0) return;                                  /* s12: cable just pulled, RAM path still on for a turn: the radio is the main loop's */
    if (HS->magic != HOT_OK || !UI->kinit || KEYP || LT->busy || UI->in_scan || UI->knob_ms == UI->ms) return;
    if (((*(volatile uint32_t *)0xe000e400u >> 8) & 0xffu) > 0x40u) return;
    if (knob_vol(UI->kq)) UI->knob_ms = UI->ms;
}
static void knob_decode(int n) { while (n--) ((void (*)(void))(0x21f0 | 1))(); }
static void knob_now(void)
{
    if (UI->knob_ms == UI->ms) return;
    UI->knob_ms = UI->ms;
    int q = UI->kq;
    if (UI->kinit && knob_vol(q)) return;                   /* s10 */
    if (!q || !UI->kinit) { knob_decode(1); return; }
    int d = q > 0 ? 1 : -1;
    __asm volatile("cpsid i" ::: "memory"); UI->kq = (int8_t)(UI->kq - d); __asm volatile("cpsie i" ::: "memory");
    if (*(volatile uint8_t *)(0x2000138d + 11) & 0x20) { mode_step(d); knob_decode(1); return; }   /* v67: Fn held: mode +/- */
    uint8_t r = UI->kvirt == 0 ? 0 : 3;
    UI->kvirt = r == 3 ? (d > 0 ? 2 : 1) : (d > 0 ? 1 : 2);   /* the decoder acts on leaving a rest state */
    knob_decode(5);
    UI->kvirt = r == 3 ? 0 : 3;
    knob_decode(5);
}
static void scan_only(void) { if (*(volatile uint8_t *)0x20000042 && *(volatile uint8_t *)0x20000151) fx_scan(); }
static void scan_now(void)
{
    { KP_IN(2); knob_now(); KP_OUT(); }
    if (*(volatile uint8_t *)0x20000042 && *(volatile uint8_t *)0x20000151) fx_scan();   /* same gate as 0x7c4 */
}
static void prof(int i, uint32_t f)
{
    if (UI->magic != UI_MAGIC) { ((void (*)(void))(f | 1))(); return; }
    uint32_t t = now_us();
    ((void (*)(void))(f | 1))();
    uint32_t d = now_us() - t;
    if (d < 1000000) { UI->prof_sum[i] += d; UI->prof_n[i]++; if (d > UI->prof_max[i]) UI->prof_max[i] = d; }
    scan_now();
}
/* p9o: at 16 kHz (lean tick, wired only) the tick's fast path does the key work in the IRQ; KEYP is held only where the
   main loop itself touches key / report state: the knob (0x21f0, called from 0x44c), the key consumer, knob_now and
   sleep. LT->busy (main loop in the USB SRAM / EP flags) only over the stock 0x2e2 itself, not its scan_now. */
void fx_knob44c(void) { KP_IN(3); ((void (*)(void))(0x21f0 | 1))(); KP_OUT(); }
void fx_loop_44c(void)  { if (P9O_LEAN) { prof(0, 0x44c); return; } KP_IN(6); prof(0, 0x44c); KP_OUT(); }
static void t16_cfg(void);
static void t16_lamp(int on); static int t16_lit(void);  /* s14 */
/* s13: with the LEDs dark a main-loop turn is short and most of it is key / report / menu code (KEYP): at 16 kHz a key change
   fell into that 8 times out of 10 and had to wait. The loop rests here, outside all of it, up to 1 ms (4 with keys coming in) a turn as long as
   nothing is to be done; keys pressed meanwhile go out from the tick itself. s14, lit: .. or until the next light frame is due (0x20000153) */
static void t16_rest(int lit)
{
    t16_cfg();
    for (int c = 0; c < 15; c++)                         /* nothing forgotten? A column that differs from what the PC knows waits in LN->pm, always */
        if (UI->sh[c] != *(volatile uint8_t *)(0x2000138du + c) && !(LN->pm >> c & 1)) {
            uint32_t pm = lt_cs();
            if (UI->sh[c] != *(volatile uint8_t *)(0x2000138du + c)) { LN->pm |= 1u << c; if (LN->due > 1) { LN->step -= LN->due - 1; LN->due = 1; } }
            lt_ce(pm);
        }
    /* what the tick notes about its keys (hot_rest) can wait as well: right after a key the next one is likely */
    uint32_t t0 = now_us(), t = t0, q = HS->qh;
    while (!(LN->no & 1u) && LN->go == LN_GO && !*(volatile uint8_t *)0x20000042 && HS->qh - HS->qt < 4u && !(UI->dirty | UI->strips) && !(lit && S[3])) {
        uint32_t now = now_us();
        if (HS->qh != q) { q = HS->qh; t = now; }
        if (now - t >= 1000u || now - t0 >= 4000u) break;
    }
}
/* p8v: at 16 kHz (lean tick armed) the LEDs are dark, yet the stock effect still ran ~24.5 ms per main-loop turn
   (draw ~14 ms), and a key change waited for the next scan_now inside it (avg 660 us scan -> report). Skip it then. */
void fx_loop_db8e(void)
{
    int t16 = UI->magic == UI_MAGIC && LN->go == LN_GO, lit = t16 && t16_lit();
    if (t16) t16_lamp(lit);                              /* s14: brightness 0: dark, the plain tick, no effects, as s13 */
    if (gm_leds()) { scan_now(); return; }               /* r7: the reflex game has the LEDs */
    if (t16) { scan_now(); t16_rest(lit); if (!lit) { UI->prof_n[1]++; return; } }
    prof(1, 0xdb8e);
}
/* v74: 2.4G. Stock hands a key report (flags 0x2000005f boot / 0x20000063 NKRO) to the radio module only when the
   main loop reaches 0x45e4 again, after the LED / screen work. Call it right after the report is built instead,
   and time key report -> radio for 04 E8 reads (HX rk_*). 0x45e4 sends one message per call, only when the
   module is ready (0x200000e4[0], set by SysTick a few ticks after the last frame left the UART). */
#define RK_F1 (*(volatile uint8_t *)0x2000005f)
#define RK_F2 (*(volatile uint8_t *)0x20000063)
static void rk_call(int fast)
{
    int pend = RK_F1 == 1 || RK_F2 == 1;
    rf_leds();                                       /* r6: Caps state glued to other radio messages */
    uint8_t in = UI->kpad; UI->kpad = 1;                 /* s11: kn_push must not start it again from inside */
    if (fast) ((void (*)(void))(0x45e4 | 1))(); else prof(2, 0x45e4);
    UI->kpad = in;
    if (!pend || !HX->rk_t || RK_F1 == 1 || RK_F2 == 1) return;
    uint32_t d = now_us() - HX->rk_t;
    HX->rk_t = 0;
    if (d > 1000000) return;
    HX->rk_n++; HX->rk_sum += d; if (d > HX->rk_max) HX->rk_max = d;
    if (fast) HX->rk_fast++;
    int b = d < 250 ? 0 : d < 500 ? 1 : d < 1000 ? 2 : d < 2000 ? 3 : d < 5000 ? 4 : 5;
    if (HX->rk_hist[b] < 0xffff) HX->rk_hist[b]++;
}
/* p9c: KEYP is held over every main-loop part that reads or writes the key / report state, so the tick's fast path
   (fx_scan in the IRQ) never cuts into them: 2.4G send, stock report send (0x2e2 clears EP1/EP2 flags after
   0xa70), the stock timer tasks (0x44c: knob 0x21f0, sleep), menus. */
void fx_loop_45e4(void) { if (P9O_LEAN && HX->magic == HX_MAGIC) { rk_call(0); return; } KP_IN(5); if (UI->magic == UI_MAGIC && HX->magic == HX_MAGIC) rk_call(0); else prof(2, 0x45e4); KP_OUT(); }
void fx_loop_194(void)  { KP_IN(4); prof(3, 0x194); KP_OUT(); }
void fx_loop_2e2(void)
{
    trm(0x30); { uint32_t t = now_us(), g = t - HS->gapt; if (HS->gapt && g < 5000000u && g > HS->gapmax) HS->gapmax = g; HS->gapt = t | 1u; }
    if (P9O_LEAN) {
        uint32_t t = now_us();
        LT->busy++; ((void (*)(void))(0x2e2 | 1))(); LT->busy--;
        uint32_t d = now_us() - t;
        if (d < 1000000) { UI->prof_sum[4] += d; UI->prof_n[4]++; if (d > UI->prof_max[4]) UI->prof_max[4] = d; }
        scan_now();
        return;
    }
    KP_IN(7); LT->busy++; prof(4, 0x2e2); LT->busy--; KP_OUT(); trm(0x31);
}   /* busy: lt_ack (USB IRQ) keeps off its 0xa70 */

/* 04 ED: main-loop profile, avg and max us per part; restarts after each read */
static void prof_report(volatile uint8_t *o)
{
    ui_init();
    o[0] = 'P'; o[1] = 'R'; o[2] = 1;
    for (int i = 0; i < 7; i++) {
        uint32_t avg = UI->prof_n[i] ? UI->prof_sum[i] / UI->prof_n[i] : 0, mx = UI->prof_max[i];
        if (avg > 0xffff) avg = 0xffff;
        if (mx > 0xffff) mx = 0xffff;
        o[8 + i * 4] = (uint8_t)avg; o[9 + i * 4] = (uint8_t)(avg >> 8);
        o[10 + i * 4] = (uint8_t)mx; o[11 + i * 4] = (uint8_t)(mx >> 8);
        o[40 + i] = (uint8_t)(UI->prof_n[i] > 255 ? 255 : UI->prof_n[i]);
        UI->prof_sum[i] = UI->prof_max[i] = UI->prof_n[i] = 0;
    }
}

/* ---------- v24: double-buffered key scan ----------
   Stock: the LED timer IRQ scans only while 0x20000042 == 0 into 0x2000136f[15], sets the flag after column 14,
   and then stops until the main loop (0x390c) has consumed the pass and cleared the flag. So a pass took
   "wait for the main loop" + "scan". Now the whole block 0x6146..0x6169 calls fx_scantick: it always scans into
   UI->sh and publishes a finished pass into 0x2000136f as soon as the flag is clear (here or right after 0x390c). */
#define SCAN_FLAG (*(volatile uint8_t *)0x20000042)
#define SCAN_COL  (*(volatile uint8_t *)0x20000185)
#define SCAN_BUF  ((volatile uint8_t *)0x2000136f)
static uint8_t read_col(int c)
{
    SCAN_COL = (uint8_t)c;                                /* 0x3afc drives the column in 0x20000185 */
    uint8_t v = (uint8_t)((uint32_t (*)(void))(0x3afc | 1))();
    raw_seen(c, v);
    return v;
}
static void publish(void)                                 /* caller: flag clear, shadow full */
{
    for (int i = 0; i < 15; i++) SCAN_BUF[i] = UI->sh[i];
    UI->sh_full = 0;
    SCAN_FLAG = 1;
    UI->t_pub = UI->t_ready ? UI->t_ready : now_us(); /* v35: wait counts from the first finished pass */
    UI->t_ready = 0;
}
/* v30: called in the LED IRQ while a published pass is still not consumed: note where the main loop is */
static void peak_thr(int us) { UI->pk_thr = (uint32_t)us; }
static void __attribute__((noinline)) peak_sample(void)
{
    if (UI->pk_ms == UI->ms || !UI->t_pub) return;     /* v35: t_pub 0 = being consumed now */
    if (now_us() - UI->t_pub < (UI->pk_thr ? UI->pk_thr : 1000u)) return;
    UI->pk_ms = UI->ms;
    uint32_t *sp; __asm volatile("mov %0, sp" : "=l"(sp));
    for (int i = 0; i < 64; i++) {
        uint32_t w = sp[i];
        if ((w & 0xfffffff0u) == 0xfffffff0u && (w & 0xf) != 0) {   /* EXC_RETURN pushed by the IRQ prologue */
            uint32_t *f = sp + i + 1;                                 /* hardware frame r0 r1 r2 r3 r12 lr pc psr */
            int j = UI->pk_n & 15;
            UI->pk_pc[j] = f[6]; UI->pk_lr[j] = f[5]; UI->pk_n++;
            return;
        }
    }
}
/* v27: own matrix column reader. Stock 0x3afc re-writes the pin modes of all four ports, selects the column
   through a long switch and waits ~370 cycles for every column. Columns: A.4 A.5 C.0 C.1 C.2 C.3 A.6 A.7 C.4 C.5
   C.6 C.7 C.14 C.8 C.9 (driven high, one at a time); rows: B.14 B.15 B.19 D.19 A.19 A.18 -> bits 0..5. */
#define GPA ((volatile uint32_t *)0x40044000)
#define GPB ((volatile uint32_t *)0x40046000)
#define GPC ((volatile uint32_t *)0x40048000)
#define GPD ((volatile uint32_t *)0x4004a000)
static const uint16_t COLBIT[15] = { 0x10, 0x20, 0x1, 0x2, 0x4, 0x8, 0x40, 0x80, 0x10, 0x20, 0x40, 0x80, 0x4000, 0x100, 0x200 };
#define COL_ON_A 0x00c3                                   /* columns 0, 1, 6, 7 are on port A */
static void fast_setup(void)
{
    GPA[1] |= 0xf0; GPC[1] |= 0x43ff;                     /* column pins as outputs (stock 0x3ada) */
}
static uint8_t fast_read(int c)
{
    GPA[0x28 / 4] = 0xf0; GPC[0x28 / 4] = 0x43ff;         /* all columns low (stock 0x3ac2) */
    if ((COL_ON_A >> c) & 1) GPA[0x24 / 4] = COLBIT[c]; else GPC[0x24 / 4] = COLBIT[c];
    int n = UI->settle;
    __asm volatile(".syntax unified\n1: subs %0, %0, #1\n\tbhi 1b\n\t.syntax divided" : "+l"(n) :: "cc");
    uint32_t b = GPB[0], d = GPD[0], a = GPA[0];
    uint8_t v = (uint8_t)(((b >> 14) & 1) | (((b >> 15) & 1) << 1) | (((b >> 19) & 1) << 2) |
                          (((d >> 19) & 1) << 3) | (((a >> 19) & 1) << 4) | (((a >> 18) & 1) << 5));
    raw_seen(c, v);
    return v;
}
/* 04 EE fast settle verify (0xff = unchanged): switch the reader live; fast/settle are saved at 0x9065/0x9066 */
void set_fastscan(int fast, int settle, int verify)
{
    ui_init();
    /* v34: only explicit codes act, so a packet that is run again after the reply overwrote it changes nothing */
    if (fast == 0xA1 || fast == 0xA0) UI->fast = fast == 0xA1;
    if (settle >= 1 && settle <= 200) UI->settle = (uint8_t)settle;
    if (verify == 0xB1 || verify == 0xB0) UI->verify = verify == 0xB1;
    UI->v_checks = UI->v_miss = 0;
    uint8_t b[2] = { (uint8_t)(UI->fast ? 0xA1 : 0xA0), UI->settle };
    if (SAVED_FAST != b[0] || SAVED_SETTLE != b[1])
        fx_flashw(0x9000, b, 0x65, 2);
}
/* ---------- v56: key scan from RAM ----------
   The scan IRQ (LED row + full 15-column scan) took ~122 us of every 250 us, 3/4 of it our column reader running
   from flash (~2.7 cycles an instruction). ramscan_src is copied to RAM (0x20006800) at start and does a whole pass:
   one column high, settle, read the three row ports, column low; the 6 row bits are only decoded when the raw port
   bits changed. It must stay self-contained: no calls, constants only in its own literal pool. */
/* v78: moved out of the music struct (MU 0x20006400..0x20006cc0) into the free top of RAM, above every struct */
#define RAMSCAN_AT 0x20007d00u
#define RAMSCAN_MAX 0x100u
#ifndef RAMSCAN_ENABLE
#define RAMSCAN_ENABLE 0
#endif
static inline __attribute__((always_inline))
uint32_t scan_body(volatile uint8_t *sh, uint32_t *rawk, uint32_t settle, const uint16_t *colbit);
__attribute__((noinline, used, section(".text.zramscan")))
uint32_t ramscan_src(volatile uint8_t *sh, uint32_t *rawk, uint32_t settle, const uint16_t *colbit)
{
    /* v85: stock sets flash LPCTRL (0x40062000) to 0x5AFA0039 at 48 MHz (0x1361e). Bit 3 is a fetch accelerator: with it
       on, the first instruction fetch from flash after more than ~2 us running from RAM HardFaults (that was the v56
       brick; the RAM lab, 04 DE A5/A6, pinned it down). So it is switched off while we run here and back on just before
       we return, still from RAM. An interrupt taken meanwhile runs from flash without the accelerator: slower, safe
       (0x5AFA0031 is the stock boot value). */
    volatile uint32_t *lp = (volatile uint32_t *)0x40062000;
    if ((*lp & 0xffu) != 0x31u) *lp = 0x5AFA0031u;                     /* s5: only when it changes: no control write next to the return */
    uint32_t changed = scan_body(sh, rawk, settle, colbit);
    return changed;                                      /* v95: LP_ON is 0x31 whenever this runs (v92): no switch, no wait */
}
__attribute__((section(".text.zramscan_end"))) void ramscan_end(void) {}
/* v95: the same scan run in place from flash, the accelerator on: no RAM to flash return at all */
static uint32_t __attribute__((noinline)) flscan(volatile uint8_t *sh, uint32_t *rawk, uint32_t settle, const uint16_t *colbit)
{
    return scan_body(sh, rawk, settle, colbit);
}
static inline __attribute__((always_inline))
uint32_t scan_body(volatile uint8_t *sh, uint32_t *rawk, uint32_t settle, const uint16_t *colbit)
{
    volatile uint32_t *ga = (volatile uint32_t *)0x40044000, *gb = (volatile uint32_t *)0x40046000;
    volatile uint32_t *gc = (volatile uint32_t *)0x40048000, *gd = (volatile uint32_t *)0x4004a000;
    uint32_t changed = 0;
    ga[0x28 / 4] = 0xf0; gc[0x28 / 4] = 0x43ff;                /* all columns low */
    for (uint32_t c = 0; c < 15; c++) {
        volatile uint32_t *p = ((0x00c3u >> c) & 1) ? ga : gc;
        uint32_t bit = colbit[c];
        p[0x24 / 4] = bit;
        uint32_t n = settle, t;
        /* v86: with the accelerator off the flash still must not idle while we read GPIO (the RAM lab: a GPIO-reading
           loop without flash reads still faulted now and then, the same loop with them never did) */
        __asm volatile(".syntax unified\n1: ldrh %1, [%2]\n\tsubs %0, %0, #1\n\tbhi 1b\n\t.syntax divided"
                       : "+l"(n), "=&l"(t) : "l"(colbit) : "cc", "memory");
        uint32_t b = gb[0], d = gd[0], a = ga[0];
        p[0x28 / 4] = bit;
        (void)*(volatile const uint16_t *)colbit;
        uint32_t k = (b & 0x8C000u) | ((a & 0xC0000u) << 2) | ((d & 0x80000u) << 4);
        if (k != rawk[c]) {
            rawk[c] = k;
            sh[c] = (uint8_t)(((b >> 14) & 1) | (((b >> 15) & 1) << 1) | (((b >> 19) & 1) << 2) |
                              (((d >> 19) & 1) << 3) | (((a >> 19) & 1) << 4) | (((a >> 18) & 1) << 5));
            changed |= 1u << c;
        }
        (void)*(volatile const uint16_t *)colbit;
    }
    return changed;
}
/* ---------- v78: RAM scanner, runtime only ----------
   Never on at boot: fx_bootcheck (every reset, before anything else) clears RS. 04 DE turns it on until the next reset:
     A8 shadow: the keys still come from the flash reader; the RAM reader runs right after it on its own buffers and
        is only compared (mismatching columns counted), with both pass times measured
     A9 live:   keys come from the RAM reader
     A0 off     AA report       byte 5 = RAM settle loop count (0 = 3 x the flash one: RAM runs ~2.7x faster) */
typedef struct {
    uint32_t magic; uint8_t mode, settle, copied, pad;
    uint8_t sh[16]; uint32_t rawk[16];
    uint32_t passes, mism, mism_cols, ram_sum, ram_max, fl_sum, fl_max, n;
    uint32_t mism2, edges, prevmask; uint8_t prev[16];
    uint8_t variant, hs, hs_was, spare; uint32_t once_r0;   /* v81 experiments; v87: hs = fast tick on */
    uint8_t bpad[4];
    uint16_t hs_mr0; uint8_t hs_led, hs_odd;            /* v88: fast tick MR0; v96: LEDs on (stock tick every other tick) */
    uint16_t hs_d, hs_dpad;                              /* v97: last stock tick, timer counts */   /* v80: 2-pass mismatches, flash-side column changes */
} rs_t;
#define RS ((rs_t *)0x20007e00)                       /* 0x20007e00..0x20007e78, free top of RAM */
#define RS_MAGIC 0x52533738u
#define LP_ON (*(volatile uint32_t *)0x20007f98)      /* v88: what the RAM pass writes to LPCTRL before it returns */
#define LPCTRL (*(volatile uint32_t *)0x40062000)
void fx_rs_boot(void)                                 /* every boot, from fx_bootcheck */
{
    GM->magic = 0;                                       /* r7: no game survives a reset */
    TRON = 0; RS->magic = 0; RS->mode = 0; RS->hs = 0; RS->hs_was = 0;   /* every reset starts at the stock 4 kHz scan */
    LT->busy = 0; lt_boot();                             /* v104 lat: every switch off */
    LP_ON = 0x5AFA0039u; RS->hs_mr0 = 249;
    *(volatile uint32_t *)0x20004500 = 0;                /* p8n: Q5->on, the bulk probe never survives a reset */
    *(volatile uint32_t *)0x200045d0 = 0; *(volatile uint32_t *)0x200045a0 = 0; *(volatile uint32_t *)0x200045a4 = 0;   /* p9a: KEYP, td, tfx */
    *(volatile uint32_t *)0x200045dc = 0; *(volatile uint32_t *)0x200045e0 = 0;   /* p9c: eager lock cache */
    *(volatile uint32_t *)0x200045e8 = 0;   /* p9i: FL16 */
    *(volatile uint32_t *)0x200045ec = 0;   /* r3: KD (deferred key work) */
    *(volatile uint32_t *)0x200045f0 = 0;   /* r4: LAT_UNTIL, counter off */
    for (unsigned i = 0; i < sizeof(hs_t) / 4; i++) ((volatile uint32_t *)HS)[i] = 0;   /* s0: RAM key path off */
    if (RG->magic != RG_MAGIC || RG->on > 1 || RG->strikes > 3) { RG->magic = RG_MAGIC; RG->strikes = 0; }   /* s9 */
    else if (RG->on && RG->strikes < 3) RG->strikes++;
    RG->on = 0;
    for (int i = 0; i < 8; i++) ((volatile uint32_t *)0x200045b0u)[i] = 0;   /* p9k: latency stats */
    for (int i = 0; i < 41; i++) ((volatile uint32_t *)0x20004640u)[i] = 0;   /* p9l diag, p9m, p9n injector, p9p KEYP holders + KOWN */
    UI->kdn = UI->kpad = 0;                             /* s11: kept RAM: a reset in the middle of a step */
    *(volatile uint32_t *)(0x20006000u + 660u) = 0;    /* p9b: UI->in_scan, was found stuck at 1 after a reset (kept RAM) */
    UI->scan8 = 0;                                       /* v89: UI survives a reset that is not a power loss: never boot at double speed */
    UI->uspad[0] = 11;                                   /* v105e-p8d: back to 11: prescaler 5 doubled the key latency (0.156 -> 0.287 ms avg) */
}
static int rs_copy(void)
{
    const uint8_t *s = (const uint8_t *)((uint32_t)ramscan_src & ~1u), *e = (const uint8_t *)((uint32_t)ramscan_end & ~1u);
    uint32_t n = (uint32_t)(e - s);
    if (e <= s || n > RAMSCAN_MAX || ((uint32_t)s & 3)) return 0;   /* the literal pool needs the same alignment */
    volatile uint8_t *d = (volatile uint8_t *)RAMSCAN_AT;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
    for (uint32_t i = 0; i < n; i++) if (d[i] != s[i]) return 0;
    __asm volatile("dsb\n\tisb" ::: "memory");
    return 1;
}
typedef struct { uint32_t magic, count, exc_lr, sp, r0, r1, r2, r3, r12, lr, pc, psr, stage, sp_call; } flt_t;
#define FLT ((volatile flt_t *)0x20007f40)
static void flt_report(volatile uint8_t *o, int clear);   /* v79, below */
static int rs_on(int mode);
static void rs_arm(int live, int st)                  /* interrupts off around it */
{
    __asm volatile("cpsid i" ::: "memory");
    RS->mode = 0; RS->hs = 0;
    RS->copied = (uint8_t)rs_copy();
    RS->settle = (uint8_t)(st ? st : (UI->settle * 3 > 255 ? 255 : UI->settle * 3));
    RS->variant = 0; RS->hs_mr0 = 249;
    LP_ON = 0x5AFA0031u; LPCTRL = 0x5AFA0031u;           /* v92: accelerator off while the RAM scan is on */
    for (int c = 0; c < 16; c++) { RS->rawk[c] = 0xffffffffu; RS->sh[c] = 0; }
    RS->passes = RS->mism = RS->mism_cols = RS->ram_sum = RS->ram_max = RS->fl_sum = RS->fl_max = RS->n = 0;
    RS->mism2 = RS->edges = RS->prevmask = 0; for (int c = 0; c < 16; c++) RS->prev[c] = UI->sh[c];
    RS->magic = RS_MAGIC;
    if (RS->copied && UI->fast && UI->scan_k == 15) RS->mode = live ? 2 : 1;
    if (RS->mode == 2) for (int c = 0; c < 16; c++) UI->rawk[c] = 0xffffffffu;
    __asm volatile("cpsie i" ::: "memory");
}
/* v100: poll probe state, see fx_usbirq */
typedef struct { uint32_t on, n1, n2, t1, t0, t_end; uint32_t gap[4], r2[3], bits; } pp_t;   /* gap: 32 us bins; r2: EP2 arm 0 / 1 busy / other */
#define PP ((volatile pp_t *)0x20007fa0)
#define EP_ARM ((int (*)(int, const uint8_t *, int))(0xa70 | 1))
static void pp_arm(int ep)
{
    if (ep == 1) { EP_ARM(1, (const uint8_t *)0x200000a1, 8); return; }
    int r = EP_ARM(2, (const uint8_t *)0x2000139c, 16);
    PP->r2[r == 0 ? 0 : r == 1 ? 1 : 2]++;
}
/* v105f: three-endpoint poll probe (04 DE C3 start, 04 DE CB p report page p), see add_p3.py */
typedef struct {
    uint32_t on, n1, n4, n6, t0, t_end, bits, busy, t1, t4;
    uint16_t g[3][16];                                    /* EP1->EP4, EP1->EP6, EP4->EP6 ACK gaps, 8 us bins */
} p3_t;
#define P3 ((volatile p3_t *)0x20004400)
#define P3_ON 0x50503033u
static const uint8_t p3_zero[64] = { 0 };
static void p3_arm(int ep)                               /* first arm: copies the data into the USB SRAM */
{
    int r = ep == 1 ? EP_ARM(1, (const uint8_t *)0x200000a1, 8) : EP_ARM(ep, p3_zero, ep == 4 ? 64 : 8);
    if (r) P3->busy++;
}
static void p3_rearm(int ep)                             /* v105g: after an ACK the data is still in the USB SRAM: */
{                                                        /* hand it back to the host (EPnCTL = ACK | count) without copying */
    volatile uint32_t *ctl = (volatile uint32_t *)(0x4005c018u + 4u * (uint32_t)ep);
    uint32_t c = *ctl;
    if ((int32_t)c < 0 && (c >> 29) == 4) *ctl = 0xa0000000u | (ep == 4 ? 64u : 8u);
    else P3->busy++;
}
static void p3_gap(int k, uint32_t from, uint32_t t)
{
    uint32_t d = t - from;
    if (from && d < 128) { volatile uint16_t *b = &P3->g[k][d >> 3]; if (*b != 0xffff) (*b)++; }
}
static void p3_irq(uint32_t s)
{
    if (P3->on != P3_ON) return;
    P3->bits |= s;
    if (!(s & 0x2900)) return;
    uint32_t t = now_us() | 1;
    if (s & 0x100) { P3->n1++; P3->t1 = t; p3_rearm(1); }
    if (s & 0x800) { P3->n4++; p3_gap(0, P3->t1, t); P3->t4 = t; p3_rearm(4); }
    if (s & 0x2000) { P3->n6++; p3_gap(1, P3->t1, t); p3_gap(2, P3->t4, t); p3_rearm(6); }
    if (P3->n1 + P3->n4 + P3->n6 >= 24000) { P3->on = 0; P3->t_end = t; }
}
static void p3_cmd(volatile uint8_t *pk, int op)
{
    if (op == 0xC3) {
        for (unsigned i = 0; i < sizeof(p3_t) / 4; i++) ((volatile uint32_t *)P3)[i] = 0;
        P3->t0 = now_us() | 1; P3->on = P3_ON;
        p3_arm(1); p3_arm(4); p3_arm(6);
        pk[5] = 0;
    }
    int page = pk[5] & 3;
    volatile uint8_t *o = pk + 8;
    o[0] = 'P'; o[1] = '3'; o[2] = P3->on == P3_ON; o[3] = (uint8_t)page;
    if (page == 0) {
        uint32_t v[8] = { P3->n1, P3->n4, P3->n6, P3->t0, P3->t_end, P3->bits, P3->busy, sizeof(p3_t) };
        for (int i = 0; i < 8; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> 8 * b);
    } else {
        for (int i = 0; i < 16; i++) { uint16_t v = P3->g[page - 1][i]; o[4 + i * 2] = (uint8_t)v; o[5 + i * 2] = (uint8_t)(v >> 8); }
    }
    pk[4] = 0xCB;                                         /* a re-run only reports */
}
/* ---------- v104 lat ---------- */
static int ep_send(int ep, const uint8_t *buf, int len);
/* s1: LT->busy is kept: scan_mode_set0 / lt_cmd call this from the main loop's 0x2e2 part, which holds busy; cleared
   there it went to 255 at the end and stayed: the first change to 16 kHz after a reset switched the fast path off */
static void lt_boot(void) { volatile uint32_t *p = (volatile uint32_t *)LT; uint8_t busy = LT->magic == LT_MAGIC || LT->busy < 8 ? LT->busy : 0;
                            for (unsigned i = 0; i < sizeof(lt_t) / 4; i++) p[i] = 0; LT->busy = busy;
                            LN->go = 0;     /* v105 lean */
                            /* v105d: why this reset happened (SYS0_RSTST, sticky: stock never clears it), kept in
                               LN->rst, then cleared (write 1 to clear) so the next reset shows only its own reason; lt_cmd calls this
                               again, after the clear, so a 0 there keeps the value from boot */
                            { uint32_t r = *(volatile uint32_t *)0x40060014; if (r) { LN->rst = r; *(volatile uint32_t *)0x40060014 = r; } } }
static uint32_t lt_cs(void) { uint32_t p; __asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(p) :: "memory"); return p; }
static void lt_ce(uint32_t p) { __asm volatile("msr primask, %0" :: "r"(p) : "memory"); }
/* 3: USB interrupt, after the stock handler: the host just took EPn's report, so a newer one waiting for the busy
   endpoint (flag still 1) goes now. Not while the main loop is building or sending a report (LT->busy). */
static void lt_ack(uint32_t s)
{
    if (!(s & 0x300) || !lt_on(LT_ACK)) return;
    if (UI->magic != UI_MAGIC || !UI->fastusb || *(volatile uint8_t *)0x200000e6 != 0) return;
    volatile uint8_t *f1 = (volatile uint8_t *)0x2000005f, *f2 = (volatile uint8_t *)0x20000063;
    if (LT->busy) { if (((s & 0x100) && *f1 == 1) || ((s & 0x200) && *f2 == 1)) LT->ack_skip++; return; }
    if ((s & 0x100) && *f1 == 1 && !ep_send(1, (const uint8_t *)0x200000a1, 8)) { *f1 = 0; LT->ack1++; }
    if ((s & 0x200) && *f2 == 1 && !ep_send(2, (const uint8_t *)0x2000139c, 16)) { *f2 = 0; LT->ack2++; }
}
/* 5: from fx_flashw. 1 = handled here (queued or merged), 0 = write it now. Only the stock lighting save
   (led_save_settings 0xded4, bl at 0xdfbe: 0x8000 + 0, 20 bytes, every byte from RAM) is held back; any other
   write to page 0x8000 first writes the waiting one. led_save_page_8000 (bl 0xb716) builds its buffer from flash:
   the bytes it read get the waiting values. */
static int lt_flashw(uint32_t page, const uint8_t *src, int off, int len, uint32_t who)
{
    who &= ~1u;
    if (page != 0x8000 || LT->magic != LT_MAGIC) return 0;   /* r6: LT not set up: no save can be waiting */
    if (LT->qn) {
        if (who == 0xdfc2 && off == 0 && len == 20) {
            uint32_t p = lt_cs();
            if (LT->qn) { for (int i = 0; i < 20; i++) LT->q[i] = src[i]; LT->merge++; lt_ce(p); return 1; }
            lt_ce(p);
        } else {
            uint8_t w[20]; int had = 0;
            uint32_t p = lt_cs();
            if (LT->qn) { for (int i = 0; i < 20; i++) w[i] = LT->q[i]; had = 1; }
            lt_ce(p);
            lt_service_now();
            if (had && who == 0xb71a && off == 0 && len == 20 && (uint32_t)src == 0x200017b6u) {
                static const uint8_t fromflash[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 16, 17 };
                for (unsigned i = 0; i < sizeof fromflash; i++) ((volatile uint8_t *)src)[fromflash[i]] = w[fromflash[i]];
                LT->patch++;
            }
            return 0;
        }
    }
    if (!lt_on(LT_SAVE) || who != 0xdfc2 || off != 0 || len != 20) return 0;
    if (UI->magic != UI_MAGIC || UI->ms - LT->t_key >= 300u) return 0;       /* not typing: write now */
    if (src[10] != *(const volatile uint8_t *)0x800a) return 0;             /* connection changes: write now */
    uint32_t p = lt_cs();
    for (int i = 0; i < 20; i++) LT->q[i] = src[i];
    LT->t_q = UI->ms; LT->qn = 1; LT->defer++;
    lt_ce(p);
    return 1;
}
static void lt_service_now(void)
{
    uint8_t w[20];
    uint32_t p = lt_cs();
    if (!LT->qn) { lt_ce(p); return; }
    for (int i = 0; i < 20; i++) w[i] = LT->q[i];
    LT->qn = 0;
    lt_ce(p);
    fx_flashw(0x8000, w, 0, 20);                         /* skips it when flash already holds it */
    LT->flush++;
}
/* main loop (hx_service): write the waiting save after 300 ms without a key event, 2 s at the latest */
static void lt_service(void)
{
    if (!LT->qn) return;
    if (LT->magic != LT_MAGIC) { LT->qn = 0; return; }   /* r6: LT not set up: nothing of ours can be waiting */
    if (!lt_on(LT_SAVE) || UI->magic != UI_MAGIC || UI->ms - LT->t_key >= 300u || UI->ms - LT->t_q >= 2000u) lt_service_now();
}
/* 04 DE D5 [ctl]: ctl bit 7 = set the switches to ctl & 0x0f, bit 6 = zero the counters. Reply 'L' 'T' on busy
   queued fastusb ver, then u32: ACK resends EP1, EP2, ACKs skipped (main loop busy), saves held, written, merged,
   patched, NVIC_IPR0, IPR2, IPR4, SHPR3 */
static void lt_cmd(volatile uint8_t *pk)
{
    int v = pk[5];
    if (v & 0x80) {
        if (LT->magic != LT_MAGIC) { lt_boot(); LT->magic = LT_MAGIC; }
        if (scan_mode() == 3) v |= LT_LEAN;             /* v106 16k: 16 kHz needs it: stays on until the speed changes */
        LT->on = (uint8_t)(v & 0x1f); LT->ver = 3;
        if (scan_mode() != 3) LN->go = 0;                /* s13: the RAM tick belongs to the 16 kHz mode only */
    }
    if (v & 0x40) { LT->ack1 = LT->ack2 = LT->ack_skip = LT->defer = LT->flush = LT->merge = LT->patch = 0; }
    pk[4] = 0xD5; pk[5] = pk[6] = pk[7] = 0;            /* a re-run of this packet only reports */
    volatile uint8_t *o = pk + 8;
    for (int i = 0; i < 56; i++) o[i] = 0;
    o[0] = 'L'; o[1] = 'T'; o[2] = LT->magic == LT_MAGIC ? LT->on : 0; o[3] = LT->busy; o[4] = LT->qn;
    o[5] = UI->magic == UI_MAGIC ? UI->fastusb : 0xff; o[6] = 1;
    uint32_t r[11] = { LT->ack1, LT->ack2, LT->ack_skip, LT->defer, LT->flush, LT->merge, LT->patch,
                       *(volatile uint32_t *)0xe000e400, *(volatile uint32_t *)0xe000e408, *(volatile uint32_t *)0xe000e410,
                       *(volatile uint32_t *)0xe000ed20 };
    for (int i = 0; i < 11; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(r[i] >> (8 * b));
    o[6] = 3;                                            /* v105 lean: armed, copy result, lean ticks ran, ticks handed back */
    o[52] = LN->go == LN_GO; o[53] = (uint8_t)LN->copied; o[54] = LN->n != 0; o[55] = LN->fb != 0;
    o[7] = (uint8_t)(LN->lpw > 255 ? 255 : LN->lpw);   /* v105c: LPCTRL writes the lean tick had to make */
}
/* v107b: bulk endpoint probe (04 DE C5 window, C6 end, C7 d start with re-arm delay d us, CD p report), see add_bulk.py */
extern const uint8_t q5_cfg[132];                           /* written by make_image.py from the stock descriptor */
typedef struct {
    uint32_t on, win, t_win, n5, t0, t_end, tl, over, busy, served, dly, nmax;
    uint16_t g[32];
    uint32_t tick, tarm;                                  /* p8n: 1 = the 16 kHz scan tick re-arms EP5, not the ACK */
    uint32_t keys;                                        /* p8p: 1 = every EP5 packet carries the key reports (BK) */                                       /* time between two EP5 ACKs, 4 us bins 0..127 us */
} q5_t;
#define Q5 ((volatile q5_t *)0x20004500)
#define Q5_ON 0x51353035u
#define Q5_WIN 0x57494e35u
static const uint8_t q5_zero[8] = { 0 };
/* r1: bulk event mode (04 DE C7 0 0 4). Stream mode (3) re-armed EP5 after every host ACK: ~13k packets/s, each one a
   USB interrupt above the scan tick (scan 14.3k -> 11.8k ticks/s, scan -> report +90 us). Event mode arms EP5 only
   when the mirror changed (bk_sram) and as a heartbeat every Q5_HB_US from the tick (the host module calls bulk
   stale after 30 ms); the host's other polls get a NAK from the hardware. In key modes Q5->tick = event mode,
   Q5->t_end = last arm time, Q5->dly = USB interrupts seen (diagnostic, page 0). */
#define Q5_HB_US 4000u
#define Q5_EP5CTL ((volatile uint32_t *)0x4005c02cu)
static inline int q5_ev(void) { return Q5->on == Q5_ON && Q5->keys && Q5->tick; }
static inline void q5_arm_idle(void)
{
    uint32_t c = *Q5_EP5CTL;
    if ((int32_t)c < 0 && (c >> 29) == 4) { *Q5_EP5CTL = 0xa0000000u | 32u; Q5->t_end = now_us() | 1u; Q5->tarm++; }
}
static void bk_init(void)
{
    BK[0] = 'K';
    for (int i = 0; i < 8; i++) BK[2 + i] = ((volatile uint8_t *)0x200000a1)[i];
    for (int i = 0; i < 16; i++) BK[10 + i] = ((volatile uint8_t *)0x2000139c)[i];
    for (int i = 26; i < 32; i++) BK[i] = 0;
    *(volatile uint32_t *)0x200045a0u = 0; *(volatile uint32_t *)0x200045a4u = 0;
}
static int q5_window(void)
{
    return Q5->win == Q5_WIN && now_us() - Q5->t_win < 30000000u;
}
/* bl at 0x17f6 (usb_standard_request, case 6 GET_DESCRIPTOR); runs in the USB interrupt */
void fx_getdesc(void)
{
    if (*(volatile uint8_t *)0x200012f7 == 2 && *(volatile uint8_t *)0x200012f6 == 0 &&
        *(volatile uint8_t *)0x200012f8 == 0 && q5_window()) {
        *(volatile uint32_t *)0x2000001c = sizeof(q5_cfg);           /* length, cut to wLength by send_data */
        *(volatile uint32_t *)0x20000018 = (uint32_t)q5_cfg;          /* data pointer */
        *(volatile uint32_t *)0x20001304 |= 0x8000;                   /* as the stock handler does */
        Q5->served++;
        ((void (*)(void))(0x14da | 1))();                             /* usb_ep0_send_data */
        return;
    }
    ((void (*)(void))(0x156a | 1))();                                 /* stock usb_req_get_descriptor */
}
static void q5_rearm(void)
{
    volatile uint32_t *ctl = (volatile uint32_t *)(0x4005c018u + 4u * 5u);
    uint32_t c = *ctl;
    if ((int32_t)c < 0 && (c >> 29) == 4) *ctl = 0xa0000000u | (Q5->keys ? 32u : 8u);   /* p8q: key packets are 32 bytes */
    else Q5->busy++;
}
static void q5_irq(uint32_t s)
{
    if (Q5->on != Q5_ON) return;
    if (Q5->keys) Q5->dly++;                              /* r1: every USB interrupt while the mirror runs */
    if (!(s & 0x1000)) return;
    uint32_t t = now_us() | 1;
    Q5->n5++;
    uint32_t e0 = E2E->t0;                               /* r5: the host has read the measured press */
    if (e0) {
        uint32_t d = t - e0;
        E2E->t0 = 0;
        if (E2E->ta) { uint32_t g = t - E2E->ta; if (g < 20000u) { if (E2E->armed) { E2E->sumI += g; E2E->nI++; } else { E2E->sumB += g; E2E->nB++; } } E2E->ta = 0; }
        if (d < 20000u) { E2E->sum += d; E2E->n++; if (!E2E->mn || d < E2E->mn) E2E->mn = d; if (d > E2E->mx) E2E->mx = d; }
    }
    if (Q5->tl) {
        uint32_t d = t - Q5->tl;
        if (d < 128) { volatile uint16_t *b = &Q5->g[d >> 2]; if (*b != 0xffff) (*b)++; }
        else Q5->over++;
    }
    Q5->tl = t;
    if (Q5->nmax && Q5->n5 >= Q5->nmax) { Q5->on = 0; Q5->t_end = t; return; }
    if (Q5->keys) { if (!Q5->tick) q5_rearm(); return; }   /* r1: event mode: no re-arm on ACK */                /* p8q: no USB SRAM write in the interrupt (its address register is shared with a 0xa70 it may cut into): ep_send writes the data */
    if (Q5->tick) return;                                 /* p8n: the scan tick hands the endpoint back */
    uint32_t dl = Q5->dly;                                /* v107b: hand the endpoint back dl us after this ACK */
    for (uint32_t k = 0; dl && k < 4000u && (now_us() | 1) - t < dl; k++) ;
    q5_rearm();
}
static void q5_cmd(volatile uint8_t *pk, int op)
{
    if (op == 0xC5) { Q5->t_win = now_us(); Q5->win = Q5_WIN; Q5->served = 0; pk[5] = 0; }
    if (op == 0xC6) { Q5->win = 0; Q5->on = 0; pk[5] = 0; }   /* p8n: C6 also stops the probe */
    if (op == 0xC7) {
        uint32_t w = Q5->win, tw = Q5->t_win, sv = Q5->served;
        for (unsigned i = 0; i < sizeof(q5_t) / 4; i++) ((volatile uint32_t *)Q5)[i] = 0;
        Q5->win = w; Q5->t_win = tw; Q5->served = sv;
        uint32_t dl = pk[6];
        Q5->tick = pk[7] == 1 || pk[7] == 4;              /* p8n: 04 DE C7 0 0 1 = tick re-arm; r1: 4 = key event mode */
        Q5->keys = pk[7] == 3 || pk[7] == 4;              /* p8p: 04 DE C7 0 0 3 = key reports (stream), no end */
        Q5->dly = dl > 100 ? 100 : dl; Q5->nmax = Q5->keys ? 0 : dl ? 8000 : 20000;
        if (Q5->keys) { bk_init(); Q5->dly = 0; }
        Q5->t0 = now_us() | 1; Q5->t_end = Q5->t0; Q5->on = Q5_ON;
        if (Q5->keys ? EP_ARM(5, (const uint8_t *)BK, 32) : EP_ARM(5, q5_zero, 8)) Q5->busy++;
        pk[5] = 0;
    }
    int page = pk[5] % 3;
    volatile uint8_t *o = pk + 8;
    o[0] = 'Q'; o[1] = '5'; o[2] = Q5->on == Q5_ON; o[3] = (uint8_t)page;
    if (page == 0) {
        uint32_t v[10] = { Q5->n5, Q5->t0, Q5->t_end, Q5->over, Q5->busy, Q5->served, (uint32_t)q5_window(),
                           *(volatile uint32_t *)(0x4005c018u + 4u * 5u), Q5->dly, Q5->nmax };
        for (int i = 0; i < 10; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> 8 * b);
    } else {
        for (int i = 0; i < 16; i++) { uint16_t v = Q5->g[(page - 1) * 16 + i]; o[4 + i * 2] = (uint8_t)v; o[5 + i * 2] = (uint8_t)(v >> 8); }
    }
    pk[4] = 0xCD;                                         /* a re-run only reports */
}
static void rs_cmd(volatile uint8_t *pk)
{
    if (pk[4] == 0xD5) { lt_cmd(pk); return; }           /* v104 lat */
    if (pk[4] == 0xF1 || pk[4] == 0xF2 || pk[4] == 0xF3) {                /* p9n: test key injector / clear latency stats */
        volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
        uint32_t nn = pk[16] | pk[17] << 8;
        if (pk[4] == 0xF3 || (pk[4] == 0xF1 && !nn && ij[7])) {   /* p9q: stop, but never with the test key left down */
            if (ij[6]) { ij[1] = 1; ij[0] = 0x494e4a31u; } else { ij[0] = 0; ij[1] = 0; }
        } else if (pk[4] == 0xF1) {                      /* pk[5] col, pk[6] bit, pk[16..17] toggles, pk[18..19] period us */
            ij[0] = 0; ij[4] = pk[5] < 15 ? pk[5] : 14; ij[5] = 1u << (pk[6] & 7); ij[2] = pk[18] | pk[19] << 8;
            if (ij[2] < 200u) ij[2] = 200u;
            ij[1] = (pk[16] | pk[17] << 8) & ~1u; ij[3] = now_us() + 1000u; ij[6] = 0;
            ij[0] = ij[1] ? 0x494e4a31u : 0; ij[7] = ij[1] ? 0x41524d31u : 0;
        } else {
            for (int i = 0; i < 8; i++) ((volatile uint32_t *)0x200045b0u)[i] = 0;
            for (int i = 0; i < 24; i++) ((volatile uint32_t *)0x20004640u)[i] = 0;
            for (int i = 0; i < 8; i++) ((volatile uint32_t *)0x200046c0u)[i] = 0;
        }
        for (int i = 8; i < 64; i++) pk[i] = 0;
        pk[8] = 'I'; pk[9] = 'J'; for (int i = 0; i < 8; i++) { uint32_t v = ij[i]; pk[12 + i * 4] = (uint8_t)v; pk[13 + i * 4] = (uint8_t)(v >> 8); pk[14 + i * 4] = (uint8_t)(v >> 16); pk[15 + i * 4] = (uint8_t)(v >> 24); }
        return;
    }
    if (pk[4] >= 0xF5 && pk[4] <= 0xF7) {                /* s0: RAM lab at HOT_AT: F5 write, F6 call, F7 RAM key path on / off */
        uint32_t o = pk[5] | pk[6] << 8, op_ = pk[4], n = pk[7], a[4]; uint8_t b[40];
        for (int i = 0; i < 40; i++) b[i] = pk[16 + i];
        for (int i = 0; i < 4; i++) a[i] = b[4 * i] | b[4 * i + 1] << 8 | b[4 * i + 2] << 16 | (uint32_t)b[4 * i + 3] << 24;
        pk[4] = 0xAA; for (int i = 5; i < 64; i++) pk[i] = 0;
        pk[8] = 'l';
        if (op_ == 0xF5 && n <= 40 && o + n <= HOT_MAX && HS->magic != HOT_OK) {
            for (uint32_t i = 0; i < n; i++) ((volatile uint8_t *)HOT_AT)[o + i] = b[i];
            pk[8] = 'L'; pk[9] = 'W';
        } else if (op_ == 0xF6 && o < HOT_MAX) {
            uint32_t pm = lt_cs();
            uint32_t r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))((HOT_AT + o) | 1u))(a[0], a[1], a[2], a[3]);
            lt_ce(pm);
            pk[8] = 'L'; pk[9] = 'C'; for (int k = 0; k < 4; k++) pk[12 + k] = (uint8_t)(r >> (8 * k));
        } else if (op_ == 0xF7) {                        /* o: 0 off, 1 on; n bit 0: from the scan interrupt too; a[0] entry */
            HS->magic = 0;
            if (o == 2 && rs_on(2)) { hot_arm(1); if (n >> 1 & 3) HS->irq = n >> 1 & 3; if (n & 8) HS->irq = 0; }   /* the block from flash again; n: 2 irq, 4 not from the main loop */
            if (o == 1) {
                uint32_t pm = lt_cs();
                for (unsigned i = 0; i < sizeof(hs_t) / 4; i++) ((volatile uint32_t *)HS)[i] = 0;
                HS->entry = a[0] | 1u; HS->tick = a[1]; HS->irq = n & 1; HS->magic = HOT_OK;
                lt_ce(pm);
            }
            pk[8] = 'L'; pk[9] = 'H';
        }
        return;
    }
    int op = pk[4], st = pk[5], vr = pk[6];
    if (op == 0xA5) {                                    /* v82: keep the payload, it sits in the reply area */
        uint8_t buf[40]; uint32_t n = pk[7] > 40 ? 40 : pk[7];
        for (uint32_t i = 0; i < n; i++) buf[i] = pk[16 + i];
        if (RS->mode == 0 && (uint32_t)st + n <= RAMSCAN_MAX) {
            for (uint32_t i = 0; i < n; i++) ((volatile uint8_t *)RAMSCAN_AT)[st + i] = buf[i];
            RS->copied = 0;
            pk[4] = 0xAA; pk[5] = pk[6] = pk[7] = 0;
            for (int i = 8; i < 64; i++) pk[i] = 0;
            pk[8] = 'W'; pk[9] = (uint8_t)n;
        } else { pk[4] = 0xAA; for (int i = 8; i < 64; i++) pk[i] = 0; pk[8] = 'w'; }
        return;
    }
    if (op == 0xA6) {                                    /* v82: call 0x20007d00 + pk[5] (thumb), r0..r3 = pk[16..31], interrupts off,
                                                            then two far flash functions; reply 'C' r0 and the stages reached */
        uint32_t a[4];
        for (int i = 0; i < 4; i++) a[i] = pk[16 + 4 * i] | pk[17 + 4 * i] << 8 | pk[18 + 4 * i] << 16 | (uint32_t)pk[19 + 4 * i] << 24;
        uint32_t tgt = (RAMSCAN_AT + (uint32_t)st) | 1u, far = vr;
        pk[4] = 0xAA; pk[5] = pk[6] = pk[7] = 0;
        for (int i = 8; i < 64; i++) pk[i] = 0;
        if (RS->mode != 0 || st >= RAMSCAN_MAX) { pk[8] = 'c'; return; }
        __asm volatile("cpsid i" ::: "memory");
        FLT->stage = 0x800;
        uint32_t r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))tgt)(a[0], a[1], a[2], a[3]);
        FLT->stage = 0x900;
        uint32_t t = far & 1 ? now_us() : 0;
        FLT->stage = 0xa00;
        __asm volatile("cpsie i" ::: "memory");
        pk[8] = 'C';
        for (int b = 0; b < 4; b++) { pk[12 + b] = (uint8_t)(r >> (8 * b)); pk[16 + b] = (uint8_t)(t >> (8 * b)); }
        return;
    }
    if ((op >= 0xC5 && op <= 0xC7) || op == 0xCD) { q5_cmd(pk, op); return; }   /* v107: bulk probe */
    if (op == 0xC3 || op == 0xCB) { p3_cmd(pk, op); return; }       /* v105f: three-endpoint poll probe */
    if (op == 0xC1 || op == 0xCA) {                                   /* v100: poll probe start / report */
        if (op == 0xC1) {
            for (int i = 0; i < 14; i++) ((volatile uint32_t *)PP)[i] = 0;
            PP->t0 = now_us(); PP->on = 0x50503031u; pp_arm(1); pp_arm(2);
        }
        volatile uint8_t *o = pk + 8;
        o[0] = 'P'; o[1] = 'P'; o[2] = PP->on != 0;
        for (int i = 0; i < 13; i++) { uint32_t v = ((volatile uint32_t *)PP)[1 + i]; for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v >> 8 * b); }
        pk[4] = 0xCA;                                                 /* a re-run only reports */
        return;
    }
    pk[4] = 0xAA; pk[5] = 0; pk[6] = 0;                             /* a re-run of this packet only reports */
    if (op == 0xA0 || op == 0xB0) {
        if (RS->hs) UI->dirty = D_ALL;                   /* v91: screen was frozen */
        RS->hs = 0; if (op == 0xA0) RS->mode = 0;
        if (UI->scan8) { UI->scan8 = 0; scan8_apply(); }
        if (op == 0xA0) { LP_ON = 0x5AFA0039u; LPCTRL = 0x5AFA0039u; }   /* RAM scan off: accelerator back on */
    }
    if (op == 0xB4 && rs_on(2)) {                        /* v89: LEDs untouched: the whole LED engine at double speed
                                                            (prescaler 11, v54 scan8), so the key scan runs every ~130 us;
                                                            the flash accelerator stays off for the whole mode (no crash) */
        UI->scan8 = 1; scan8_apply();
    }
    if (op == 0xB5 && s8_known((uint32_t)st)) {          /* v105e-p8: 8 kHz prescaler (see scan8_apply), at once if on */
        S8PRE = (uint8_t)st; scan8_apply();
    }
    if (op == 0xB8 && rs_on(2)) {                        /* v88: fast tick, LEDs off. byte 5: 0 = 125 us, 1 = 250 us, 2 = 187 us;
                                                            byte 6 bit 0: flash accelerator stays off for the whole mode */
        RS->hs_mr0 = (uint16_t)(st >= 3 ? st * 2 - 1 : st == 1 ? 499 : st == 2 ? 374 : 249);   /* v91: st >= 3: wait st us */
        RS->hs_led = (uint8_t)(vr >> 1 & 1); RS->hs_odd = 0; RS->hs_d = 0;   /* byte 6 bit 1: LEDs and screen on (v96) */
        if (UI->scan8) { UI->scan8 = 0; scan8_apply(); }  /* v102: hs_mr0 is in 2 MHz counts */
        RS->hs = 1;
    }
    if (op == 0xA8 || op == 0xA9) {
        __asm volatile("cpsid i" ::: "memory");
        RS->mode = 0;
        RS->copied = (uint8_t)rs_copy();
        RS->settle = (uint8_t)(st ? st : (UI->settle * 3 > 255 ? 255 : UI->settle * 3));
        RS->variant = vr; RS->hs_mr0 = 249;
        /* v92: the accelerator stays off while the RAM scan is on. Switching it back on before the return to flash
           faulted or not depending on where the flash code lay (v79 ok, v80/81 and v91 reset every time) */
        if (vr == 4) LP_ON = 0x5AFA0039u;                /* v95: scan from flash: the accelerator stays on */
        else { LP_ON = 0x5AFA0031u; *(volatile uint32_t *)0x40062000 = 0x5AFA0031u; }
        for (int c = 0; c < 16; c++) { RS->rawk[c] = 0xffffffffu; RS->sh[c] = 0; }
        RS->passes = RS->mism = RS->mism_cols = RS->ram_sum = RS->ram_max = RS->fl_sum = RS->fl_max = RS->n = 0;
        RS->mism2 = RS->edges = RS->prevmask = 0; for (int c = 0; c < 16; c++) RS->prev[c] = UI->sh[c];
        RS->magic = RS_MAGIC;
        if (RS->copied && UI->fast && UI->scan_k == 15) RS->mode = op == 0xA8 ? 1 : 2;
        if (vr == 3 && RS->copied) {                      /* v81: one pass here (USB context, interrupts off), no scan IRQ use */
            RS->mode = 0;
            FLT->stage = 0x500;
            RS->once_r0 = ((uint32_t (*)(volatile uint8_t *, uint32_t *, uint32_t, const uint16_t *))(RAMSCAN_AT | 1))
                (RS->sh, RS->rawk, RS->settle, COLBIT);
            FLT->stage = 0x600;
            (void)now_us();
            FLT->stage = 0x700;
        }
        if (RS->mode == 2) for (int c = 0; c < 16; c++) UI->rawk[c] = 0xffffffffu;
        __asm volatile("cpsie i" ::: "memory");
    }
    volatile uint8_t *o = pk + 8;
    for (int i = 0; i < 56; i++) o[i] = 0;
    if (op == 0xAB || op == 0xAC) { flt_report(o, op == 0xAC); return; }
    o[0] = 'R'; o[1] = 'S'; o[2] = RS->magic == RS_MAGIC ? RS->mode : 0xff; o[3] = RS->settle; o[4] = RS->copied;
    o[5] = UI->settle; o[6] = UI->fast; o[7] = UI->scan_k; o[52] = (uint8_t)(RS->hs | UI->scan8 << 1 | (*(volatile uint32_t *)(LEDTMR[0] + 8) & 31) << 3);   /* p8: prescaler now */ o[53] = LP_ON == 0x5AFA0031u; o[54] = (uint8_t)(RS->hs_mr0 >> 1); o[55] = RS->hs_was;
    uint32_t n = RS->n ? RS->n : 1;
    uint32_t v[11] = { RS->passes, RS->mism, RS->mism_cols, RS->ram_sum / n, RS->ram_max, RS->fl_sum / n, RS->fl_max,
                      RS->mism2, RS->edges, RS->variant, RS->once_r0 };
    for (int i = 0; i < 11; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
}
/* v79: HardFault record. RAM is not cleared by a reset, so the record survives the reset the stock handler does.
   0x20007f40..0x20007f80, above RS; read with 04 DE AB, cleared with 04 DE AC. */
#define FLT_MAGIC 0x464c5437u
__attribute__((used)) void fx_fault_c(uint32_t *f, uint32_t exc_lr)
{
    if (FLT->magic != FLT_MAGIC) { FLT->magic = FLT_MAGIC; FLT->count = 0; }
    FLT->count++; FLT->exc_lr = exc_lr; FLT->sp = (uint32_t)f;
    if ((uint32_t)f >= 0x20000000u && (uint32_t)f <= 0x20007fe0u) {
        FLT->r0 = f[0]; FLT->r1 = f[1]; FLT->r2 = f[2]; FLT->r3 = f[3];
        FLT->r12 = f[4]; FLT->lr = f[5]; FLT->pc = f[6]; FLT->psr = f[7];
    } else FLT->pc = 0xdeadbeefu;
    ((void (*)(void))(0x968 | 1))();                    /* stock handler: system reset */
}
__attribute__((naked, used)) void fx_hardfault(void)
{
    __asm volatile(".syntax unified\n"
                   "movs r0, #4\n mov r1, lr\n tst r0, r1\n beq 1f\n mrs r0, psp\n b 2f\n"
                   "1: mrs r0, msp\n 2: ldr r2, =fx_fault_c\n bx r2\n .ltorg\n .syntax divided");
}
static void flt_report(volatile uint8_t *o, int clear)   /* 14 words = 56 bytes: magic .. sp_call */
{
    for (int i = 0; i < 14; i++) { uint32_t v = ((volatile uint32_t *)FLT)[i]; for (int k = 0; k < 4; k++) o[i * 4 + k] = (uint8_t)(v >> (8 * k)); }
    if (clear) { FLT->magic = 0; FLT->stage = 0; }
}
static int rs_on(int mode) { return RS->magic == RS_MAGIC && RS->mode == mode; }
static int hs_active(void) { return RS->magic == RS_MAGIC && RS->hs ? 1 + RS->hs_led : 0; }   /* 2: with LEDs */
/* v98: scan speed, Settings menu and 04 D2. 0 = stock (4 kHz), 1 = 8 kHz with LEDs and screen, 2 = 12 kHz, LEDs off,
   the screen drawn only when something changes. Never saved: every reset starts at 0, so a mode that went wrong
   cannot come back by itself. Waits in us, measured: 121 -> 8000 passes/s (IRQ 66 %), 77 -> 12000 (78 %). */
/* v102: 8 kHz is the whole LED engine at double speed (prescaler 11 on all five timers, as 04 DE B4) with the RAM/flash
   pass: every LED row is still one whole PWM period, so colours and brightness stay as at 4 kHz, and the IRQ keeps about
   the same share of the CPU as at 4 kHz. The v96 fast tick with LEDs (hs_led) lit each row for ~1.3 PWM periods with the
   pins off in the middle (wrong colours) and took 66 % of the CPU; it stays available through 04 DE B8 only. */
/* v106 16k: 3 = 16 kHz: the 12 kHz tick with wait 57 us (tick period = wait + ~5.5 us: 58 measured 15750 ticks/s) run
   by the v105b lean tick from RAM (12 kHz from flash took 78 % of the CPU, the lean tick ~58 % at 15.7 kHz) */
#define HS16_MR0 124u                                    /* s13: 125 counts of 0.5 us, the timer runs on by itself: exactly 16000 ticks/s (was 57 us from the restart in each tick: ~14500) */
static int t16_load(void); static void t16_start(void); static void t16_sync(int after);   /* s13 */
static int scan_mode(void)
{
    int h = hs_active();
    return h == 1 ? (RS->hs_mr0 == HS16_MR0 ? 3 : 2) : h == 2 || (UI->scan8 && rs_on(2)) ? 1 : 0;
}
/* p9i: mode 4 (04 D2 only) = 16 kHz with the lean tick run in place from flash and the flash accelerator ON: no RAM
   code runs at all, so the RAM -> flash return that faults with the accelerator on (v56, v105b) never happens, and
   everything else (key path, main loop, USB) runs at full speed instead of ~1/2. Mode 3 = the RAM tick as before. */
#define FL16 (*(volatile uint32_t *)0x200045e8u)
#define FL16_ON 0x464c3136u
#define RA16_ON 0x52413136u
static void irq_prio(void);
static void scan_mode_set0(int m);
/* s3: ~1 s instead of the stock ~0.25 s while the flash accelerator is off: a full screen redraw takes a main-loop turn of
   up to ~0.2 s then */
static void wdt_long(int on)
{
    *(volatile uint32_t *)0x4001000cu = 0x5AFA55AAu;
    *(volatile uint32_t *)0x40010008u = on ? 0x5AFA00FFu : 0x5AFA003Eu;
    *(volatile uint32_t *)0x4001000cu = 0x5AFA55AAu;
}
static void scan_mode_set(int m)
{
    if (m == 2) return;                   /* s9: 12 kHz is gone (dark LEDs, slower and heavier than 16 kHz) */
    if (m == 5) m = 3;                    /* p9y: mode 5 dropped: main loop got ~7 % of the CPU (3: ~50 %), keys no faster */
    uint32_t want = 0;   /* p9j: 5 = RAM tick, accelerator on outside it */
    if (m == 5) m = 3;
    if (m == 3 && scan_mode() == 3 && FL16 != want) scan_mode_set0(0);   /* switching tick kind */
    FL16 = want;
    /* s1: the key path from RAM at 8 and 16 kHz. Not at 12 kHz (LEDs dark, slower than 8 kHz from RAM): there the flash
       way skips scans while the main loop is behind; without that pause the main loop starved (watchdog, 2026-12-31) */
    /* s5: the block is loaded before the change; the interrupt priorities follow at once, not a main-loop turn later */
    int same = m == scan_mode(), ok = 0;
    if (!same) { if (S_TRACE && TRON != 0x54524f4eu) { *(volatile uint32_t *)0x200043f8u = 0; *(volatile uint32_t *)0x200043f4u = 0; TRON = 0x54524f4eu; } trm(0x10 + m); }
    /* s13: at 16 kHz part of the block belongs to its tick (t16_over): not touched before that one is off */
    if (!same) { HS->magic = 0; if (m == 1 && LN->go != LN_GO) ok = hot_load(); }
    trm(0x20); if (m > 0) wdt_long(1);
    trm(0x21); scan_mode_set0(m); trm(0x22);
    if (scan_mode() == 0 && !rs_on(2)) wdt_long(0);      /* s9: 4 kHz from RAM keeps the long one */
    if (!same && !ok && m == 1) ok = hot_load();         /* s13: from 16 kHz: hot_tick back in its place */
    if (!same && m == 3) ok = 1;                         /* t16_load has checked it */
    if (ok && m == scan_mode()) HS->magic = HOT_OK;
    irq_prio(); trm(0x23);
}
/* s9: 4 kHz with the scan and the key path from RAM (scan_mode() stays 0: nothing about the speed or the LEDs changes) */
static __attribute__((noinline)) int ram4(int on)
{
    if (on) {
        if (!hot_load()) return 0;
        wdt_long(1);
        rs_arm(1, 2);
        if (rs_on(2)) { HS->magic = HOT_OK; irq_prio(); return 1; }
    }
    HS->magic = 0;
    uint32_t pm = lt_cs();
    RS->mode = 0; LP_ON = 0x5AFA0039u; LPCTRL = 0x5AFA0039u;
    lt_ce(pm);
    wdt_long(0); irq_prio();
    return 0;
}
/* every main-loop turn (hx_service). UI->ms counts half milliseconds. */
static __attribute__((noinline)) void ram_auto(void)
{
    uint32_t t = UI->ms;
    if (UI->magic != UI_MAGIC) return;
    if (!HS->t0) { HS->t0 = t | 1u; return; }
    if (!HS->due) { if ((int32_t)(t - HS->t0) < 60000) return; HS->due = 1; }
    if (scan_mode() == 0 && !RS->hs) {
        int want = CONN == 0 && RG->strikes < 3 && HS->due == 1;
        if (want && !rs_on(2)) { if (!ram4(1)) HS->due = 2; }   /* 2: it could not be armed: not again before the next reset */
        else if (CONN != 0 && rs_on(2)) ram4(0);
    }
    uint32_t on = rs_on(2) ? 1u : 0u;
    if (on != RG->on) { RG->on = on; HS->t_on = t; }
    if (on && RG->strikes && t - HS->t_on > 1200000u) RG->strikes = 0;
}
static void scan_mode_set0(int m)
{
    if (m < 0 || m > 3 || m == scan_mode()) return;
    if (scan_mode() == 3) {                              /* v106 16k: leaving 16 kHz: lean tick off again */
        /* s7: both off in one go. With LN->go off and RS->hs still on for a few instructions, a tick in between was the slow
           12 kHz kind at the 16 kHz period: longer than its period, so it ran back to back, the main loop never got to
           RS->hs = 0 and the watchdog reset the keyboard (about 1 in 10 changes; seen in the s6 trace, 2026-12-31) */
        t16_sync(0);                                     /* s13: the ticks not yet taken off the locks */
        uint32_t pm = lt_cs();
        if (RS->hs) UI->dirty = D_ALL;
        t16_lamp(0);                                     /* s14 */
        RS->hs = 0; LN->go = 0;
        for (int c = 0; c < 16; c++) { UI->rawk[c] = 0xffffffffu; UI->rawprev[c] = UI->sh[c]; }   /* s13: the other scans start afresh */
        lt_ce(pm);
        if (LT->magic == LT_MAGIC) LT->on &= (uint8_t)~LT_LEAN;
        RS->settle = 2;                                  /* v106b: back to the menu's settle */
    }
    if (RS->magic == RS_MAGIC && RS->hs) UI->dirty = D_ALL;
    RS->hs = 0;
    if (UI->scan8) { UI->scan8 = 0; scan8_apply(); }
    if (!m) { RS->mode = 0; LP_ON = 0x5AFA0039u; LPCTRL = 0x5AFA0039u; return; }
    if (!rs_on(2)) rs_arm(1, 2);
    if (!rs_on(2)) return;
    if (m == 1) { UI->scan8 = 1; scan8_apply(); return; }
    RS->hs_mr0 = 77 * 2 - 1; RS->hs_led = 0; RS->hs_odd = 0; RS->hs_d = 0;
    if (m == 3) {                                        /* s13: the RAM tick or nothing (was 12 kHz as a fallback until s9) */
        if (LT->magic != LT_MAGIC) { lt_boot(); LT->magic = LT_MAGIC; }   /* first: lt_boot clears LN->go */
        if (!t16_load()) { RS->mode = 0; LP_ON = 0x5AFA0039u; LPCTRL = 0x5AFA0039u; return; }
        LT->on |= LT_LEAN; LT->ver = 3;
        uint32_t pm = lt_cs();
        RS->hs_mr0 = HS16_MR0; RS->hs_was = 1; RS->hs = 1;
        t16_start();
        lt_ce(pm);
        return;
    }
    RS->hs_was = 0;                                      /* the dark tick switches the LEDs off when it starts */
    RS->hs = 1;
}

static void ramscan_init(void)
{
    const uint8_t *s = (const uint8_t *)((uint32_t)ramscan_src & ~1u), *e = (const uint8_t *)((uint32_t)ramscan_end & ~1u);
    uint32_t n = (uint32_t)(e - s);
    UI->ramok = 0;
    if (!RAMSCAN_ENABLE) return;                         /* v57: off until RAM execution is proven on this chip */
    if (e <= s || n > RAMSCAN_MAX) return;
    uint8_t *d = (uint8_t *)RAMSCAN_AT;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
    for (int c = 0; c < 16; c++) UI->rawk[c] = 0xffffffffu;
    UI->ramok = 1;
}
static int col_busy(void);
#define SH_FRESH_US 200u                             /* v102: see fx_scantick */
static void ram_pass(void)
{
    pass_stat();
    UI->t_sh = now_us() | 1;
    uint32_t ch;
    if (HS->magic == HOT_OK && (HS->irq & 1) && HS->tick && RS->variant == 0) {
        /* s1: scan and key work in one go in RAM: 1 = the pass is used up, 0 = only scanned, HS->ch has the columns */
        tri(5); uint32_t pm = lt_cs(); lp_fix(); uint32_t r = ((uint32_t (*)(void))HS->tick)();
        lt_ce(pm); tri(6);
        if (r) { HS->nirq++; HS->pend26++; return; }
        ch = HS->ch;
    } else {
    tri(7); uint32_t pm = lt_cs();                               /* s5: nothing may cut into the RAM scan, as at 16 kHz (p8j) */
    ch = RS->variant == 4 ? flscan(UI->sh, UI->rawk, RS->settle, COLBIT)
                : ((uint32_t (*)(volatile uint8_t *, uint32_t *, uint32_t, const uint16_t *))(RAMSCAN_AT | 1))
                  (UI->sh, UI->rawk, RS->settle, COLBIT);
    lt_ce(pm); tri(8); }
    {   /* s0: the test key injector (04 DE F1) at 8 kHz too */
        volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
        if (ij[0] == 0x494e4a31u && !SCAN_FLAG && !UI->sh_full) {
            uint32_t now = now_us();
            if ((int32_t)(now - ij[3]) >= 0) {
                UI->sh[ij[4]] ^= (uint8_t)ij[5]; ij[6] ^= 1u; ch |= 1u << ij[4];
                ij[3] = now + ij[2]; if (--ij[1] == 0) ij[0] = 0;
            }
        }
    }
    if (ch) {
        uint32_t t = now_us() | 1;
        for (int c = 0; c < 15; c++) if ((ch >> c) & 1) {
            if (UI->sh[c] != UI->rawprev[c]) { UI->rawprev[c] = UI->sh[c]; if (!UI->t_col[c]) UI->t_col[c] = t; }
        }
    } else if (!col_busy()) return;                      /* v91: nothing changed and nothing counting: stock sees no pass */
    UI->sh_full = 1;
    if (!UI->t_ready) UI->t_ready = now_us();
    if (!SCAN_FLAG) publish();
    hot_irq();                                           /* s0 */
}
void fx_scantick(void)
{
    if (UI->magic != UI_MAGIC) {                          /* before ui_init: stock behaviour */
        if (!SCAN_FLAG) {
            int c = SCAN_COL; if (c > 14) c = 0;
            SCAN_BUF[c] = read_col(c);
            if (++c >= 15) { c = 0; SCAN_FLAG = 1; }
            SCAN_COL = (uint8_t)c;
        }
        return;
    }
    if (SCAN_FLAG) peak_sample();
    knob_tick(); knob_irq();
    if (UI->sh_full) {                                    /* a full pass is waiting */
        if (SCAN_FLAG) UI->sh_waits++;                    /* main loop still busy: keep scanning, the shadow stays */
        else publish();                                   /*   fresh (each column is debounced on its own) */
    }
    int k = UI->scan_k; if (k < 1 || k > 15) k = 1;
    int c = UI->sh_col; if (c > 14) c = 0;
    /* v102: above 4 kHz the IRQ took 2/3 to 3/4 of the CPU and the main loop, which takes the passes, sends the report
       and draws the effects, fell behind (latency x2 at 8 kHz, over 1 ms at 12 kHz). While it still has not taken the
       last pass and the newest pass is fresh, this tick reads nothing and gives the time back. */
    if ((UI->scan8 || hs_active()) && SCAN_FLAG && c == 0 && UI->t_sh && now_us() - UI->t_sh < SH_FRESH_US) {
        UI->sh_skips++;
        return;
    }
    if (UI->fast) fast_setup();
    if (UI->fast && rs_on(2) && k == 15 && c == 0) {    /* v78: whole pass from RAM, only after 04 DE A9 */
        ram_pass();
        k = 0;
    }
    int shadow = UI->fast && rs_on(1) && k == 15 && c == 0;
    uint32_t t0 = shadow ? now_us() : 0;
    while (k-- > 0) {
        UI->sh[c] = UI->fast ? fast_read(c) : read_col(c);
        if (++c >= 15) {
            c = 0;
            UI->sh_full = 1;
            UI->t_sh = now_us() | 1;
            if (!UI->t_ready) UI->t_ready = now_us();
            if (!SCAN_FLAG) publish();
            break;
        }
    }
    UI->sh_col = (uint8_t)c;
    if (shadow) {                                         /* v78: RAM reader on its own buffers, compared only */
        uint32_t t1 = now_us();
        uint32_t spv; __asm volatile("mov %0, sp" : "=l"(spv));
        FLT->sp_call = spv; FLT->stage = 0x100 + RS->passes;   /* 1xx: inside the RAM call */
        ((uint32_t (*)(volatile uint8_t *, uint32_t *, uint32_t, const uint16_t *))(RAMSCAN_AT | 1))
            (RS->sh, RS->rawk, RS->settle, COLBIT);
        FLT->stage = 0x200 + RS->passes;                  /* 2xx: returned */
        if (RS->variant == 2) {                           /* v81: touch flash as data, then wait, before running flash code that is far away */
            (void)*(volatile uint32_t *)0x1a6a0; (void)*(volatile uint32_t *)0x1a6c0;
            for (volatile int w = 0; w < 20; w++) {}
            __asm volatile("isb" ::: "memory");
        }
        FLT->stage = 0x280 + (RS->passes & 0x7f);
        uint32_t t2 = RS->variant == 1 ? t1 + 1 : now_us(), df = t1 - t0, dr = t2 - t1;
        RS->fl_sum += df; RS->ram_sum += dr; RS->n++;
        if (df > RS->fl_max) RS->fl_max = df;
        if (dr > RS->ram_max) RS->ram_max = dr;
        if (RS->passes++ > 0) {                           /* the first RAM pass only fills its buffer */
            uint32_t mm = 0;
            for (int i = 0; i < 15; i++) {
                if (RS->sh[i] != UI->sh[i]) { RS->mism++; RS->mism_cols |= 1u << i; mm |= 1u << i; }
                if (UI->sh[i] != RS->prev[i]) { RS->edges++; RS->prev[i] = UI->sh[i]; }
            }
            if (mm & RS->prevmask) RS->mism2++;           /* same column wrong two passes running: a real misread */
            RS->prevmask = mm;
        }
        FLT->stage = 0x300 + RS->passes;                  /* 3xx: pass done */
    }
    if (UI->fast && UI->verify) {                         /* self-check one column per tick against the stock reader */
        int vc = UI->vcol; if (vc > 14) vc = 0;
        uint8_t a = rs_on(2) ? UI->sh[vc] : fast_read(vc);
        SCAN_COL = (uint8_t)vc;
        uint8_t b = (uint8_t)((uint32_t (*)(void))(0x3afc | 1))();
        UI->v_checks++; if (a != b) UI->v_miss++;
        UI->vcol = (uint8_t)(vc + 1 > 14 ? 0 : vc + 1);
        SCAN_COL = (uint8_t)c;
    }
}
/* main loop, right after 0x390c consumed a pass: publish a waiting one now instead of at the next tick */
static int publish_waiting(void)
{
    if (UI->magic != UI_MAGIC) return 0;
    int done = 0;
    __asm volatile("cpsid i" ::: "memory");
    if (UI->sh_full && !SCAN_FLAG) { publish(); done = 1; }
    __asm volatile("cpsie i" ::: "memory");
    return done;
}

/* ---------- v25: hand-off points inside our LED effects ---------- */
void fx_scan_now(void)
{
    if (UI->magic != UI_MAGIC) return;
    scan_now();
}

uint32_t fx_ticks(void) { return UI->ms; }
uint32_t fx_now_us(void) { return UI->magic == UI_MAGIC ? now_us() : 0; }
void fx_draw_start(uint32_t t) { if (UI->magic == UI_MAGIC) UI->dt_tstart = t; }
void fx_draw_times(uint32_t t1, uint32_t t2, uint32_t t3, uint32_t t4)
{
    if (UI->magic != UI_MAGIC) return;
    UI->dt_sum[1] += t2 - t1; UI->dt_sum[2] += t3 - t2; UI->dt_sum[3] += t4 - t3; UI->dt_sum[0] += t1 - UI->dt_tstart;
    UI->dt_n++;
}
void fx_prof_draw(uint32_t t0)
{
    if (UI->magic != UI_MAGIC) return;
    UI->dt_sum[5] += now_us() - t0;
    uint32_t d = now_us() - t0;
    if (d < 1000000) { UI->prof_sum[6] += d; UI->prof_n[6]++; if (d > UI->prof_max[6]) UI->prof_max[6] = d; }
}

/* ---------- v28: eager debounce + SOCD ----------
   0x391c (start of the per-column body of the stock consumer 0x390c) now calls fx_col(c) and skips the stock body.
   Normal mode is the stock logic (column counter, threshold fx_dbthr_c). Eager mode (debounce value 1): a changed
   key is sent at once and then ignored for LOCK_US, so contact bounce cannot make a second event. */
#define C_RAW  ((volatile uint8_t *)0x2000136f)
#define C_PREV ((volatile uint8_t *)0x2000137e)
#define C_STAB ((volatile uint8_t *)0x2000138d)
#define C_CNT  ((volatile uint8_t *)0x20001360)
void fx_key(void); void fx_after_key(void);
static void col_emit(int c, uint8_t v, uint8_t changed)    /* what stock does at 0x39b2..0x39c4 */
{
    *(volatile uint32_t *)0x20000084 = changed;
    if (!changed) return;
    C_STAB[c] = v;
    if (UI->magic == UI_MAGIC) {                         /* v61: knob hold / key lock */
        changed = key_gate(c, v, changed);
        *(volatile uint32_t *)0x20000084 = changed;
        if (!changed) return;
    }
    EV[3] = (uint8_t)c;
    *(volatile uint32_t *)0x20000080 = v;
    /* p9s: stock 0x38be (rows 0..7: a changed bit -> EV[5] = col * 8 + row, EV[9] = pressed, EV[6] = keymap 0x13c88,
       then 0x362a and 0x3388, i.e. fx_key and fx_after_key; 0x80 / 0x84 shift right one row each step), the same
       memory state, but once no change is left the remaining rows are one step */
    /* r2: the same, with the row bits in registers: 0x80 / 0x84 / EV[4] are written as stock has them at each key
       event and at the end (EV[4] = 8, both words 0: v and changed are 8-bit) */
    volatile uint32_t *vv = (volatile uint32_t *)0x20000080, *cc = (volatile uint32_t *)0x20000084;
    /* r3: the stock loop with its three variables in registers between key events; around an event they are
       written out and read back (a stock handler may change them) */
    uint32_t vr = v, cr = changed, b = 0;
    EV[4] = 0;
    while (b < 8) {
        if (!cr) { vr >>= (8 - b); b = 8; break; }
        if (cr & 1) {
            *vv = vr; *cc = cr; EV[4] = (uint8_t)b;
            uint8_t k = (uint8_t)(EV[3] * 8 + b);
            EV[5] = k; EV[9] = (uint8_t)(vr & 1); EV[6] = ((const uint8_t *)0x13c88)[k];
            fx_key(); fx_after_key();
            vr = *vv; cr = *cc; b = EV[4];
        }
        vr >>= 1; cr >>= 1; b = (uint8_t)(b + 1);
    }
    *vv = vr; *cc = cr; EV[4] = (uint8_t)b;
}
static int eager_on(void) { return UI->magic == UI_MAGIC && (DB_RAW == (0x80 | DB_EAGER) || UI->rt); }
static int col_busy(void)                                 /* v91: a debounce count, a lock or the knob still needs passes */
{
    uint32_t b = mu_ok() ? (uint32_t)(MU->kdown | MU->krel) : 0;
    for (int c = 0; c < 15; c++) b |= C_CNT[c] | UI->lkm[c];
    return b != 0;
}
static void fx_col_one(int c);
void fx_key_rest(void);
/* s0: main loop: what the RAM path left for later, in key order: LED reaction, stock 0x362a, statistics */
static void hot_rest(void)
{
    while ((int32_t)(HS->qh - HS->qt) > 0) {
        volatile hev_t *q = &HS->q[HS->qt & 7];
        uint8_t k = q->k;
        if (q->press & 2) {                              /* s13, t16.S: t = SysTick when it saw the change, t0 = UI->ms, td = SysTick with the report on its way */
            uint32_t a = q->t, b = q->td, t = q->t0 * 500u + (23999u - a) / 48u, u = t + (a >= b ? a - b : a + 24000u - b) / 48u;
            uint32_t pm = lt_cs(); q->t = u; q->t0 = q->td = t | 1u; q->press &= 1; lt_ce(pm);   /* s16: hid_ack may look at it */
        }
        if (LN->go == LN_GO) {                           /* what the 16 kHz tick leaves out */
            HS->evs++; HS->fast++; HS->pend26++; LT->t_key = UI->ms; *(volatile uint16_t *)0x20000074 = 0;
            ((void (*)(void))(0x4564 | 1))();            /* as stock on a key: not idle */
        }
        EV[3] = k >> 3; EV[4] = k & 7; EV[5] = k; EV[9] = q->press; EV[6] = q->code;
        if (q->t0 && q->press && lat_on() && q->t - q->t0 <= 200000u) lat_add(q->t0, q->t - q->t0);
        if (q->td) {                                     /* scan saw the change -> report built, as bk_take1 */
            uint32_t d = q->t - q->td; volatile uint32_t *ks = (volatile uint32_t *)0x200045b0u;
            if (d < 100000u) { ks[0]++; ks[1] += d; if (d > ks[2]) ks[2] = d; ks[d < 150u ? 3 : d < 300u ? 4 : d < 600u ? 5 : 6]++; }
        }
        uint32_t tc = UI->t_col[k >> 3]; UI->t_col[k >> 3] = 0;   /* a newer change of this column keeps its time stamp */
        fx_key_rest();
        if (tc) UI->t_col[k >> 3] = tc;
        EV[6] = q->rcode; EV[4] = 8;
        ((volatile uint8_t *)0x200045ecu)[1] = q->code;  /* KD[1] as fx_key_defer leaves it */
        HS->qt++;
    }
    if (HS->pend26) {
        uint32_t pm = lt_cs(), n = HS->pend26; HS->pend26 = 0; lt_ce(pm);
        while (n--) ((void (*)(void))(0x26f6 | 1))();
    }
}
/* p9f: stock 0x390c is
       if (EV[2]) { for (c = 0; c < 15; c++) <column body, patched to fx_col(c)>; 0x26f6(); EV[2] = 0; }
       if (*0x2000006f) { *0x2000006f = 0; 0x25c2(); }
   (its tail 'b 0x31f6' -> 'b 0x2bba' is only the shared 'pop {r3-r7, pc}'). Here the same, but a column with
   nothing to do (raw = stable = previous, no debounce count, no lock) costs a few instructions instead of a call
   (~800 -> ~250 a pass); the knob column still gets its tick first. One base for the four stock arrays. */
static void fx_consume(void)
{
    volatile uint8_t *ev = (volatile uint8_t *)0x20000040;
    hot_rest();
    if (ev[2]) {
        t16_sync(0);                                     /* s13 */
        if (!(HS->irq & 2) && hot_try()) hot_rest();
        else if (UI->magic == UI_MAGIC) {
            /* p9h: pass 1 (no branches): bit k set when RAW != STAB or RAW != PREV; then columns with a debounce
               count or a lock (word tests, both are almost always all zero); only those get fx_col_one, in order. */
            /* p9x: RAW, PREV (+15) and STAB (+30) from one base, unrolled, a branch only where a column differs
               (~7 instructions a column instead of 16) */
            const uint8_t *p = (const uint8_t *)0x2000136f;
            __asm volatile("" : "+l"(p));                /* r2: keep it a base register (was one literal per byte) */
            uint32_t m = 0;
#define P9X_COL(k) { uint32_t v = p[k]; if (v != p[30 + (k)] || v != p[15 + (k)]) m |= 1u << (k); }
            P9X_COL(0) P9X_COL(1) P9X_COL(2) P9X_COL(3) P9X_COL(4) P9X_COL(5) P9X_COL(6)
            P9X_COL(7) P9X_COL(8) P9X_COL(9) P9X_COL(10) P9X_COL(11) P9X_COL(12) P9X_COL(13)
#undef P9X_COL
            const uint32_t *cw = (const uint32_t *)0x20001360;   /* CNT[0..11] as words, [12..13] as bytes */
            if (cw[0] | cw[1] | cw[2] | ((const uint8_t *)0x20001360)[12] | ((const uint8_t *)0x20001360)[13])
                for (int k = 0; k < 14; k++) if (((const uint8_t *)0x20001360)[k]) m |= 1u << k;
            const uint32_t *lw = (const uint32_t *)UI->lkm;
            if (lw[0] | lw[1] | lw[2] | lw[3])
                for (int k = 0; k < 14; k++) if (UI->lkm[k]) m |= 1u << k;
            /* only up to the highest busy column. An idle column's t_col (first raw change, a latency statistic only)
               is no longer cleared here: a bounce that settled leaves it set until that column's next event */
            for (int k = 0; m >> k; k++) if (m >> k & 1) fx_col_one(k);
            fx_col_one(14);                              /* knob column: kbtn_tick every pass */
        } else {
            for (int k = 0; k < 15; k++) fx_col_one(k);
        }
        ((void (*)(void))(0x26f6 | 1))();
        ev[2] = 0;
        t16_sync(1);                                     /* s13 */
    }
    if (*(volatile uint8_t *)0x2000006f) { *(volatile uint8_t *)0x2000006f = 0; ((void (*)(void))(0x25c2 | 1))(); }
}
void fx_col(int c)
{
    fx_col_one(c);                                       /* only reached if stock 0x390c runs (not any more) */
}
/* p9c / p9s: lock lengths in passes for the measured pass time and rapid-trigger level, cached at 0x200045dc */
static void lock_refresh(void)
{
    uint32_t pass = UI->scan_avg ? UI->scan_avg : 350;   /* v43: real us (same lock as before) */
    volatile uint8_t *lc = (volatile uint8_t *)0x200045dcu;   /* [0..1] pass, [2] rt + 1, [3] n, [4] nr */
    if (lc[3] && pass == (uint32_t)(lc[0] | lc[1] << 8) && (uint8_t)(UI->rt + 1) == lc[2]) return;
    uint8_t n = (uint8_t)(LOCK_US / pass + 1);
    /* v40 fake rapid trigger: a release (bit goes 0) is locked only RT_REL_US, so the key can fire again almost
       at once; a press keeps the full lock, the contact bounces on closing */
    uint32_t rus = UI->rt < 7 ? RT_US[UI->rt] : 0;
    uint8_t nr = UI->rt ? (uint8_t)((rus + pass - 1) / pass) : n;   /* v61: release lock rounded up to whole passes */
    uint32_t pm = lt_cs();                               /* the tick's fast path reads them */
    lc[0] = (uint8_t)pass; lc[1] = (uint8_t)(pass >> 8); lc[2] = (uint8_t)(UI->rt + 1); lc[3] = n; lc[4] = nr;
    lt_ce(pm);
}
static void fx_col_one(int c)
{
    uint8_t v = C_RAW[c];
    if (c == KNOB_COL && UI->magic == UI_MAGIC) kbtn_tick();   /* v61 */
    if (v == C_STAB[c] && v == C_PREV[c] && !C_CNT[c] && !UI->lkm[c] && UI->magic == UI_MAGIC) {
        UI->t_col[c] = 0; return;                        /* v91: idle column, same result as both paths below */
    }
    int eager = eager_on();
    if (UI->magic == UI_MAGIC && v == C_STAB[c]) {
        UI->t_col[c] = 0;                                /* nothing pending: a bounce is not a key */
        /* v43 fast path: column as it was and no lock running (most columns of most passes) */
        if (eager && !UI->lkm[c]) { C_PREV[c] = v; C_CNT[c] = 0; return; }
    }
    if (eager) {
        C_PREV[c] = v; C_CNT[c] = 0;
        volatile uint8_t *lk = UI->lock + c * 6;
        uint8_t locked = 0, left = 0;
        {   /* r2: same as the 6-step loop, unrolled */
#define R2_LK(b) { uint32_t x = lk[b]; if (x) { locked |= (uint8_t)(1 << (b)); x--; lk[b] = (uint8_t)x; if (x) left = 1; } }
            R2_LK(0) R2_LK(1) R2_LK(2) R2_LK(3) R2_LK(4) R2_LK(5)
#undef R2_LK
        }
        /* p9p: a change held back by a running lock (release within the press lock, ...) keeps the column busy, so a
           pass comes after the lock ends and sends it. Before, no pass came (idle columns are not handed on) and the
           key stayed as it was until some other key changed: stuck. */
        if ((v ^ C_STAB[c]) & locked & 0x3f) left = 1;
        UI->lkm[c] = left;
        uint8_t ch = (uint8_t)((v ^ C_STAB[c]) & ~locked & 0x3f);
        if (!ch) return;
        /* p9s: the lock counts (two divisions, ~160 instructions) are kept up to date by the main loop (lock_refresh,
           every menu task turn), not counted here on a key event */
        volatile uint8_t *lc = (volatile uint8_t *)0x200045dcu;   /* [0..1] pass, [2] rt + 1, [3] n, [4] nr */
        if (!lc[3]) lock_refresh();
        uint8_t n = lc[3], nr = lc[4];
        for (uint32_t b = 0; ch >> b; b++) if (ch >> b & 1) lk[b] = (v >> b & 1) ? n : nr;   /* r2: up to the top changed bit */
        UI->lkm[c] = 1;
        col_emit(c, (uint8_t)(C_STAB[c] ^ ch), ch);
        return;
    }
    if (v != C_PREV[c]) { C_PREV[c] = v; C_CNT[c] = 1; return; }
    if (!C_CNT[c]) return;
    uint8_t n = (uint8_t)(C_CNT[c] + 1);
    C_CNT[c] = n;
    if (n < fx_dbthr_c()) return;
    C_CNT[c] = 0;
    col_emit(c, v, (uint8_t)(C_STAB[c] ^ v));
}

/* SOCD (last input wins) for A/D and W/S: pressing one side releases the other; releasing it brings the other back
   if it is still held. Key index = column * 8 + row (EV[5]); 0x362a + 0x3388 is what 0x38be runs for one key. */
static const uint8_t SOCD_IDX[4] = { 11, 27, 18, 19 };     /* A D W S */
void set_socd(int on)
{
    UI->socd = (uint8_t)(on ? 1 : 0);
    uint8_t b = on ? 0xB1 : 0xB0;
    if (SAVED_SOCD != b) fx_flashw(0x9000, &b, 0x67, 1);
    UI->dirty = D_ALL;
}
void set_rt(int on)
{
    UI->rt = (uint8_t)(on > 0 && on <= 6 ? on : 0);
    uint8_t b = (uint8_t)(0xC0 + UI->rt);
    if (SAVED_RT != b) fx_flashw(0x9000, &b, 0x68, 1);
    UI->dirty = D_ALL;
}
static void key_synth(int i, int press)
{
    uint8_t s3 = EV[3], s4 = EV[4], s5 = EV[5], s6 = EV[6], s9 = EV[9];
    uint8_t k = SOCD_IDX[i];
    EV[3] = k >> 3; EV[4] = k & 7; EV[5] = k; EV[6] = *(const uint8_t *)(0x13c88 + k); EV[9] = (uint8_t)press;
    ((void (*)(void))(0x362a | 1))();
    ((void (*)(void))(0x3388 | 1))();
    EV[3] = s3; EV[4] = s4; EV[5] = s5; EV[6] = s6; EV[9] = s9;
    if (press) UI->socd_log |= (uint8_t)(1 << i); else UI->socd_log &= (uint8_t)~(1 << i);
}
static int socd_index(void)
{
    if (UI->magic != UI_MAGIC) return -1;
    uint32_t k = EV[5];                                  /* p9g: A D W S are 11 27 18 19: one mask test rejects the rest */
    if (k >= 32 || !((1u << 11 | 1u << 27 | 1u << 18 | 1u << 19) >> k & 1)) return -1;
    for (int i = 0; i < 4; i++) if (EV[5] == SOCD_IDX[i] && EV[6] == *(const uint8_t *)(0x13c88 + SOCD_IDX[i])) return i;
    return -1;
}
/* returns 1 when the event must not reach the stock handler */
static int socd_pre(void)
{
    int i = socd_index();
    if (i < 0) return 0;
    uint8_t m = (uint8_t)(1 << i), o = (uint8_t)(1 << (i ^ 1));
    if (EV[9]) {
        UI->socd_phys |= m;
        if (UI->socd && (UI->socd_log & o)) key_synth(i ^ 1, 0);
        UI->socd_log |= m;
        return 0;
    }
    UI->socd_phys &= (uint8_t)~m;
    if (!(UI->socd_log & m)) { EV[6] = 0; return 1; }  /* already released for the other side: drop it */
    UI->socd_log &= (uint8_t)~m;
    return 0;
}
static void socd_post(void)
{
    int i = socd_index();
    if (i < 0 || EV[9] || !UI->socd) return;
    uint8_t o = (uint8_t)(1 << (i ^ 1));
    if ((UI->socd_phys & o) && !(UI->socd_log & o)) key_synth(i ^ 1, 1);
}

static void lat_reset(void)
{
    UI->lat_sum = UI->lat_n = UI->lat_min = UI->lat_max = 0;
    for (int i = 0; i < 8; i++) UI->lat_hist[i] = 0;
    UI->dirty = D_ALL;
}

/* 04 EF: peak sampler report, 'PK', count, then up to 5 (pc, lr) of the newest samples; restarts after each read */
static void peak_report(volatile uint8_t *o, int reset)
{
    o[0] = 'P'; o[1] = 'K';
    uint32_t n = UI->pk_n;
    for (int b = 0; b < 4; b++) o[4 + b] = (uint8_t)(n >> (8 * b));
    int k = n > 5 ? 5 : (int)n;
    for (int i = 0; i < k; i++) {
        int j = (int)((n - 1 - i) & 15);
        for (int b = 0; b < 4; b++) { o[8 + i * 8 + b] = (uint8_t)(UI->pk_pc[j] >> (8 * b)); o[12 + i * 8 + b] = (uint8_t)(UI->pk_lr[j] >> (8 * b)); }
    }
    if (reset) UI->pk_n = 0;
}

/* ---------- v33: hand-off inside the stock LED output loop ----------
   0xb380..0xb3ce scales every LED by the brightness (one 0x13670 = __aeabi_uidiv call per LED) and takes ~1.7 ms with
   no hand-off. 0xb3a2 now calls fx_div_poll: every 32nd call hands a finished key scan on, then divides as before. */
/* v105e-p8c: smart red. Stock scales red by 2/3 here (x2, then this division by 3) so that white is not pink; a
   pure red therefore never got more than ~2/3 of the PWM. Now only the part of the red that mixes with green or blue
   keeps the 2/3: m = max(G, B) of this LED, x = min(4m, 3R) (green or blue at 3/4 of the red or more counts as
   white: aulad sends white as 255, 217, 184), red = s * (9R - x) / 9R. Pure red: full; white / purple: 2/3 as stock;
   orange and the like in between. One division per LED as before; every call still hands a finished scan on. */
uint32_t fx_red_c(uint32_t v2, uint32_t i)
{
    if (UI->magic == UI_MAGIC) scan_only();
    uint32_t s = v2 >> 1;                                /* stock: ((R * level * brightness) >> 16) * 2 */
    uint32_t r = ((volatile uint8_t *)0x20001b3c)[i];
    uint32_t g = ((volatile uint8_t *)0x20001bba)[i], b = ((volatile uint8_t *)0x20001c38)[i];
    uint32_t m = g > b ? g : b;
    if (!r) return s * 2 / 3;
    uint32_t x = 4 * m; if (x > 3 * r) x = 3 * r;
    return s * (9 * r - x) / (9 * r);
}
/* replaces bl __aeabi_uidiv at 0xb3a2 (r0 = scaled red x 2, r1 = 3, r4 = LED index); r0-r3 are free after it as
   after the stock division */
__attribute__((naked)) void fx_div_poll(void)
{
    __asm volatile(
        "push {r4, lr}\n\t"
        "mov r1, r4\n\t"
        "bl fx_red_c\n\t"
        "pop {r4, pc}\n");
}

/* ---------- v36: hand-off at the head of the stock LED compositor loop (0xb13a: 0xb1f4..0xb38c) ----------
   v33's division hook only sits on one branch; with some modes / LEDs off the loop takes others. 0xb384
   ("ldr r0,=0x8f7d; ldrb r0,[r0]" = LED count, read every iteration) now calls fx_ledloop, which returns the same
   count and hands a finished key scan on every 8th iteration. r1-r3 are kept. */
uint32_t fx_ledloop_c(void)
{
    if (UI->magic == UI_MAGIC) scan_only();          /* v49: every LED (was every 8th) */
    return *(const volatile uint8_t *)0x8f7d;
}
__attribute__((naked)) void fx_ledloop(void)
{
    __asm volatile("push {r1, r2, r3, lr}\n\tbl fx_ledloop_c\n\tpop {r1, r2, r3, pc}\n");
}

/* ---------- v37: hand-off inside the bit-banged I2C (RTC / power chip) delays ----------
   On the GIF home page the stock display reads the RTC every frame: the I2C code (0x13278..0x13574) spins in the
   delay 0x7dca between clock edges, ~1-1.5 ms per read. Its 18 delay calls now go through fx_i2c_delay: hand a
   finished key scan on (main loop only, never inside an interrupt), then the same delay. r1-r3 are kept. */
void fx_i2c_delay_c(void)
{
    uint32_t ipsr; __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    if (!(ipsr & 0x3f) && UI->magic == UI_MAGIC) scan_only();
}
__attribute__((naked)) void fx_i2c_delay(void)
{
    __asm volatile(
        "push {r0, r1, r2, r3, r4, lr}\n\t"
        "bl fx_i2c_delay_c\n\t"
        "ldr r4, [sp, #20]\n\t"
        "mov lr, r4\n\t"
        "ldr r4, =0x7dcb\n\t"
        "mov ip, r4\n\t"
        "pop {r0, r1, r2, r3, r4}\n\t"
        "add sp, #4\n\t"
        "bx ip\n\t"
        ".ltorg\n");
}

/* ---------- v52: key event -> USB ----------
   A key event (stock 0x362a) only writes the report (EP1: 8 bytes at 0x200000a1) and sets 0x2000005f = 1; the main
   loop part 0x2e2 (last in the loop, after the LED effect and the display) writes it to the endpoint with 0xa70 and
   clears the flag. So a report waited for the rest of the main loop. Now fx_scan hands it on at once (usb_flush).
   0xa70 returns 1 while the endpoint still holds the previous report (host has not read it): the flag stays set and
   the next scan pass (or 0x2e2) tries again. Measured: event -> armed, armed -> host ACK (USB IRQ, INSTS bit 8/9). */
#define EP1_FLAG (*(volatile uint8_t *)0x2000005f)
#define EP2_FLAG (*(volatile uint8_t *)0x20000063)
#define USB_INSTS (*(volatile uint32_t *)0x4005c004)
#define CONN (*(volatile uint8_t *)0x200000e6)
static void sat(uint8_t *c);
static void us_add(int i, uint32_t d)
{
    if (d > 1000000) return;
    if (i == 0 && d >= 5000) { sat(&UI->usr[2]); return; }   /* v54: an event without a keyboard report (Fn, knob) */
    static const uint16_t edge[5] = { 250, 500, 1000, 2000, 5000 };
    int b = 0; while (b < 5 && d >= edge[b]) b++;
    UI->us_h[i][b]++; UI->us_n[i]++; UI->us_sum[i] += d; if (d > UI->us_max[i]) UI->us_max[i] = d;
}
static void usb_mark(void) { if (UI->magic == UI_MAGIC && !UI->t_ev) UI->t_ev = now_us() | 1; }
static void sat(uint8_t *c) { if (*c < 255) (*c)++; }
static int ep_send(int ep, const uint8_t *buf, int len);
/* p8q: copy BK into EP5's USB SRAM (as 0xa70 does, word by word through 0x11f6), without touching EP5CTL: the USB
   interrupt re-arms with the count only. Called where the EP1/EP2 report goes to USB, in the same context. */
static void bk_sram(void)
{
    if (*(volatile uint32_t *)0x20004500 != 0x51353035u) return;   /* Q5->on */
    uint32_t a = ((volatile uint32_t *)0x20000280)[5 - 1];
    volatile uint32_t *s = (volatile uint32_t *)0x4005c084u;   /* r2: stock 0x11f6 inline */
    for (int i = 0; i < 32; i += 4, a += 4) {
        s[0] = a; s[1] = BK[i] | BK[i + 1] << 8 | (uint32_t)BK[i + 2] << 16 | (uint32_t)BK[i + 3] << 24; s[2] = 1;
        while (s[2] & 1) ;
    }
    uint32_t ta0 = Q5->tarm;
    if (q5_ev()) q5_arm_idle();                           /* r1: event mode: the new state goes out on the next poll */
    uint32_t st = E2E->stage;                            /* r5: a measured press is in the buffer now */
    if (st) { E2E->armed = Q5->tarm != ta0; E2E->ta = now_us() | 1; E2E->t0 = st; E2E->stage = 0; }
}
/* p8x: the EP1 report into the bulk mirror (and EP5 SRAM) as soon as it exists: from fx_after_key right after
   0x3388 built it, not when EP1 is free again (that waited ~280 us for the host to read the last one) */
static void bk_take1_body(const uint8_t *buf)
{
    int same = 1; for (int i = 0; i < 8; i++) if (BK[2 + i] != buf[i]) same = 0;
    if (same) return;
                           /* p8p: bulk mirror */
        uint32_t td = *(volatile uint32_t *)0x200045a0u;   /* p8u: scan saw the change -> this report, us, in BK[26..29] */
        if (td) { uint32_t now = now_us(), d = now - td, tf = *(volatile uint32_t *)0x200045a4u, te = UI->t_ev;
                  uint32_t f = tf ? tf - td : 0xffff, e = te ? (now - te) >> 2 : 255;   /* p8w: stages */
                  if (d > 0xffff) d = 0xffff; if (f > 0xffff) f = 0xffff; if (e > 255) e = 255;
                  *(volatile uint32_t *)0x200045a0u = 0; *(volatile uint32_t *)0x200045a4u = 0;
                  BK[26] = (uint8_t)d; BK[27] = (uint8_t)(d >> 8); BK[28] = (uint8_t)f; BK[29] = (uint8_t)(f >> 8); BK[31] = (uint8_t)e; BK[30]++; }
            for (int i = 0; i < 8; i++) BK[2 + i] = buf[i];
    BK[1]++; bk_sram();
}
/* p9c: the mirror (BK and EP5 SRAM through the shared indirect registers) is written by the main loop, the tick's
   fast path and the USB interrupt: one at a time */
/* p9l diag at 0x20004640: per key event (td -> report built): who built it and what held the fast path back.
   [0] n fast-path built, [1] sum us, [2] n main-loop built, [3] sum us, [4..9] events where the fast path was held
   at least once by: KEYP, LT->busy, in_scan, pass not published (EV[2] 0), 0x151 != 0, td gone; [10] ticks seen
   while pending, [11] current event's hold mask, [12] in fast path flag, [13] first fast-path try us sum, [14] n */
#define DG ((volatile uint32_t *)0x20004640u)
static void bk_take1(const uint8_t *buf)
{
    if (*(volatile uint32_t *)0x20004500 != 0x51353035u) {   /* p9g: no bulk mirror (Q5 off): nothing to copy, */
        /* p9k: scan saw the change -> report built, us, at 0x200045b0: n, sum, max, bins <150 <300 <600 >=600 */
        uint32_t td = *(volatile uint32_t *)0x200045a0u;
        if (td) {
            uint32_t d = now_us() - td; volatile uint32_t *ks = (volatile uint32_t *)0x200045b0u;
            if (d < 100000u) { ks[0]++; ks[1] += d; if (d > ks[2]) ks[2] = d; ks[d < 150u ? 3 : d < 300u ? 4 : d < 600u ? 5 : 6]++;
                if (DG[12]) { DG[0]++; DG[1] += d; } else { DG[2]++; DG[3] += d; }
                for (int i = 0; i < 6; i++) if (DG[11] >> i & 1) DG[4 + i]++; }
            DG[11] = 0;
        }
        *(volatile uint32_t *)0x200045a0u = 0; *(volatile uint32_t *)0x200045a4u = 0;   /* only the tick's "report pending" */
        return;
    }
    uint32_t pm = lt_cs(); bk_take1_body(buf); lt_ce(pm);
}
int fx_ep_send(int ep, const uint8_t *buf, int len)   /* stock 0x2e2 sites */
{
    LT->busy++;                                          /* v104 lat */
    int r = ep_send(ep, buf, len);
    LT->busy--;
    if (!r && UI->magic == UI_MAGIC) sat(&UI->usr[3]);
    return r;
}
/* r2: stock 0xa70 (endpoint arm) for the key endpoints, same register writes in the same order: CTL checks, each word
   through the indirect USB SRAM registers (0x4005c084 address, 0x88 data, 0x8c go + busy), then CTL = A0000000 + len.
   A stalled endpoint (rare) still goes through stock. ~35 instructions instead of ~120. */
static int ep_arm(int ep, const uint8_t *buf, int len)
{
    volatile uint32_t *ctl = (volatile uint32_t *)0x4005c018u + ep;
    if ((int32_t)*ctl >= 0) return 2;
    if ((*ctl >> 29) != 4) return 1;
    if (((volatile uint8_t *)0x20000010)[ep]) return ((int (*)(int, const uint8_t *, int))(0xa70 | 1))(ep, buf, len);
    if (((volatile uint32_t *)0x20000298)[ep] < (uint32_t)len) return 5;
    uint32_t a = ((volatile uint32_t *)0x20000280)[ep - 1];
    volatile uint32_t *s = (volatile uint32_t *)0x4005c084u;
    for (int i = 0; i < len; i += 4, a += 4) {
        s[0] = a; s[1] = buf[i] | buf[i + 1] << 8 | buf[i + 2] << 16 | (uint32_t)buf[i + 3] << 24; s[2] = 1;
        while (s[2] & 1) ;
    }
    *ctl = 0xa0000000u + (uint32_t)len;
    return 0;
}
static int ep_send(int ep, const uint8_t *buf, int len)
{
    if (ep == 1 && len == 8) bk_take1(buf);             /* p8x: only when it changed (fx_after_key took it first) */
    else if (ep == 2 && len == 16 && *(volatile uint32_t *)0x20004500 == 0x51353035u) { for (int i = 0; i < 16; i++) BK[10 + i] = buf[i]; BK[1]++; bk_sram(); }   /* p9g: only with the mirror on */
    return (ep == 1 || ep == 2) && len <= 64 ? ep_arm(ep, buf, len)   /* r2: no event -> armed / armed -> ACK stats */
                                              : ((int (*)(int, const uint8_t *, int))(0xa70 | 1))(ep, buf, len);
}
/* v100: poll probe (04 DE C1): both key endpoints are re-armed with the report they hold on every host ACK, so each
   poll returns data; counts the ACKs per endpoint and when EP2's ACK comes after EP1's (16 us bins): tells whether the
   host polls 0x81 and 0x82 in the same 125 us microframe or spread. Stops by itself after 16000 ACKs. */
/* s16: scan -> the PC has read the key report, on the normal way (EP1: its ACK, INSTS bit 8); until now only over bulk. While the measurement runs
   (lat_on). The scan tick does nothing for it: every key it sent has left a note for the main loop (HS->q: when the scan saw the change), looked at
   here, before hot_rest had it or after. hq = the first note not counted yet. If the newest change is not out yet (it waits for room, or went into
   the buffer right behind this ACK), only the notes before it are done: one, or, when some waited at the last ACK already, those (hw); in doubt a note is
   counted one ACK later, never too early. The time ends
   when this interrupt runs, so it is a little longer than the real one, never shorter. */
static void hid_ack(uint32_t s)
{
    uint32_t t = now_us(), pm = lt_cs(), h = HS->qh, c = *(volatile uint32_t *)0x4005c01cu, w = EP1_FLAG, q = E2E->hq, e = h;
    lt_ce(pm);
    if ((s & 0x200) || Q5->on == Q5_ON) { E2E->hq = h; E2E->hw = 0; return; }   /* EP2 (sixth key and up, knob) or bulk (q5_irq): not from here */
    if (w || c >> 29 == 5) {
        e = E2E->hw ? E2E->hw : q + 1; if ((int32_t)(h - e) < 1) e = h - 1;
        E2E->hw = w && c >> 29 == 5 ? e + 1 : h;         /* one is in the buffer already and more wait behind it: that one next */
    }
    else E2E->hw = 0;
    for (; (int32_t)(e - q) > 0; q++) {
        volatile hev_t *v = &HS->q[q & 7];
        if (h - q > 7 || !(v->press & 1)) continue;      /* overwritten, or a release (the counter takes presses, as lat_add) */
        uint32_t a = v->press & 2 ? v->t0 * 500u + (((23999u - v->t) * 43691u) >> 21) : v->t0, d = t - a;
        if (!a || d >= 20000u) continue;
        E2E->sum += d; E2E->n++; if (!E2E->mn || d < E2E->mn) E2E->mn = d;
        if (d > E2E->mx) E2E->mx = d;
    }
    E2E->hq = q;
}
void fx_usbirq(void)
{
    uint32_t s = USB_INSTS; tri(9);
    if ((s & 0x300) && lat_on()) hid_ack(s);
    if (UI->magic == UI_MAGIC) {
        if ((s & 0x100) && UI->t_arm1) { us_add(1, now_us() - UI->t_arm1); UI->t_arm1 = 0; }
        if ((s & 0x200) && UI->t_arm2) { us_add(1, now_us() - UI->t_arm2); UI->t_arm2 = 0; }
    }
    /* v104 lat: with the scan above USB, control requests (04 commands change scan settings) still run whole, as
       before: IRQ19 waits (its request stays pending) only while the stock handler does non-endpoint work */
    int g = (s & ~0x300u) && lt_on(LT_PRIO) && (*(volatile uint32_t *)0xe000e100 & (1u << 19));
    if (g) *(volatile uint32_t *)0xe000e180 = 1u << 19;
    ((void (*)(void))(0xf00 | 1))();
    if (g) *(volatile uint32_t *)0xe000e100 = 1u << 19;
    if (PP->on != 0x50503031u && P3->on != P3_ON) lt_ack(s);   /* v104 lat 3; v105f: not while probing */
    tri(10); p3_irq(s);                                           /* v105f */
    q5_irq(s);                                           /* v107 */
    if (PP->on == 0x50503031u) PP->bits |= s;
    if (PP->on == 0x50503031u && (s & 0x300)) {
        uint32_t t = now_us();
        if (s & 0x100) { PP->n1++; PP->t1 = t; pp_arm(1); }
        if (s & 0x200) {
            PP->n2++; pp_arm(2);
            uint32_t g = t - PP->t1;
            if (PP->t1 && g < 128) PP->gap[g >> 5]++;
        }
        if (PP->n1 + PP->n2 >= 16000) { PP->on = 0; PP->t_end = t; }
    }
}
static void usb_flush(void)
{
    if (UI->magic != UI_MAGIC || !UI->fastusb || CONN != 0) return;
    LT->busy++;                                          /* v104 lat */
    usb_flush_eps();
    LT->busy--;
}
static void usb_flush_eps(void)
{
    if (EP1_FLAG == 1 && !ep_send(1, (const uint8_t *)0x200000a1, 8)) EP1_FLAG = 0;    /* r2: usr[] counters dropped */
    if (EP2_FLAG == 1 && !ep_send(2, (const uint8_t *)0x2000139c, 16)) EP2_FLAG = 0;
}
/* 04 E1 [A1 on / A0 off] [A5 reset]: 'U' 'S' fastusb, then per stat (event->armed, armed->ACK) n avg max (u32) and
   6 counts (u16): <0.25 0.25-0.5 0.5-1 1-2 2-5 >=5 ms */
/* v54: the LED row timer (CT16B 0x40006000, MR0 = 255, IRQ = one LED row + one full key scan) and the three PWM
   timers all count 1 MHz (prescaler 23). Prescaler 11 runs the whole LED engine twice as fast: same duty cycles
   (same brightness), rows refreshed twice as often, key scan every 128 us instead of 256 us. */
/* v102: five timers. Stock init (0x8c6e) sets prescaler 23 on all five; 0x40000000 was missing here, so at double speed
   its PWM channels ran at half the speed of the rows: wrong colours and brightness */
static const uint32_t LEDTMR[5] = { 0x40006000, 0x40000000, 0x40002000, 0x40004000, 0x4000a000 };
/* v105e-p8: the stock LED IRQ restarts the row timer when it is done, so a tick is the timer period plus the IRQ's
   own time: prescaler 11 (64 us) + ~93 us with LEDs = ~6340 ticks/s, not 8000. 04 DE B5 N picks the 8 kHz prescaler
   (5 = 32 us -> ~8000/s, 7, 9, 11 = as before). RAM only; v105e-p8b: 5 after every reset (measured 8000 ticks/s, IRQ 73 %). All five timers get the same value,
   so every LED row is still one whole PWM period (colours right); the rows are lit a shorter part of a tick (dimmer). */
static int s8_known(uint32_t v) { return v == 5 || v == 7 || v == 9 || v == 11; }
static void scan8_apply(void)
{
    if (UI->magic != UI_MAGIC) return;
    uint32_t p = UI->scan8 ? (s8_known(S8PRE) ? S8PRE : 11u) : 23u;  /* p8d: 11 unless 04 DE B5 chose another */
    for (int i = 0; i < 5; i++) {
        volatile uint32_t *pre = (volatile uint32_t *)(LEDTMR[i] + 8);
        uint32_t v = *pre, q = i && i < 4 && LN->go == LN_GO && LMP->on ? LED16_PRE : p;   /* s14: the three PWM timers at 16 kHz with lights */
        if ((s8_known(v) || v == 23) && v != q) *pre = q; /* only our known values (a sleeping timer is left alone) */
    }
}
static void usb_report(volatile uint8_t *o, int sw, int reset)
{
    ui_init();
    if (sw == 0xA1 || sw == 0xA0) UI->fastusb = sw == 0xA1;
    int s8 = USBPKT[6];                                   /* request byte 6 */
    if (s8 == 0xA8 || s8 == 0xA4) { UI->scan8 = s8 == 0xA8; scan8_apply(); }
    o[0] = 'U'; o[1] = 'S'; o[2] = UI->fastusb; o[3] = UI->scan8;
    for (int i = 0; i < 2; i++) {
        volatile uint8_t *p = o + 4 + i * 24;
        uint32_t v[3] = { UI->us_n[i], UI->us_n[i] ? UI->us_sum[i] / UI->us_n[i] : 0, UI->us_max[i] };
        for (int k = 0; k < 3; k++) for (int b = 0; b < 4; b++) p[k * 4 + b] = (uint8_t)(v[k] >> (8 * b));
        for (int k = 0; k < 6; k++) { p[12 + k * 2] = (uint8_t)UI->us_h[i][k]; p[13 + k * 2] = (uint8_t)(UI->us_h[i][k] >> 8); }
    }
    for (int k = 0; k < 4; k++) o[52 + k] = UI->usr[k];
    if (sw == 0xD1 && UI->pr_n) for (int k = 0; k < 3; k++) { uint32_t a = UI->pr_sum[k] / UI->pr_n; o[52 + k] = (uint8_t)(a / 4 > 255 ? 255 : a / 4); }
    if (reset) { UI->pr_sum[0] = UI->pr_sum[1] = UI->pr_sum[2] = UI->pr_n = 0; }
    if (reset) for (int k = 0; k < 4; k++) UI->usr[k] = 0;
    if (reset) for (int i = 0; i < 2; i++) { UI->us_n[i] = UI->us_sum[i] = UI->us_max[i] = 0; for (int k = 0; k < 6; k++) UI->us_h[i][k] = 0; }
}
void fx_key_end(void) { }                              /* p9h: v53 diag (t_ev -> key end) dropped: a now_us per key */
/* v53: 0x38ee "bl 0x3388" right after each key event (0x362a): 0x3388 writes the report and sets its flag. The report
   goes to the endpoint here, not after the rest of the matrix pass (~150 us on the keyboard). */
/* r2: stock 0x3388 (key -> report) for plain keys, same RAM result. Derived from the stock code and checked state byte
   by state byte (tools/r2/sens.py: every byte 0x3388 reads, all 256 values): only these change what it does for the
   key codes in RF_PLAIN (the ones of the stock keymap that 0x3388 / 0x2f5a / 0x2a7a / 0x2796 give no special
   meaning; r3: + 0x01, the injected test key's code): EV[0], EV[8] (Fn), EV[11] (NKRO mode), EV[12], EV[13] (layer / Mac), EV[16] bit 0 (Win lock), 0x67,
   0x99..0x9d, 0xe6, 0xf3, 0x1f9 == 13. Any of them set, or another key code: stock. tools/r2/eq.py proves the rest. */
static const uint32_t RF_PLAIN[8] = { 0xfffffff2u, 0xdffff7ffu, 0x0007f83fu, 0x00000010u, 0x00000000u, 0x00000000u, 0x00000000u, 0x0000006fu };
static inline __attribute__((always_inline)) int rep_ok(void)
{
    const volatile uint8_t *e = (const volatile uint8_t *)0x20000040;
    __asm volatile("" : "+l"(e));                        /* r3: one base register for every byte */
    uint32_t c = e[6];
    if (!(RF_PLAIN[c >> 5] >> (c & 31) & 1)) return 0;
    uint32_t x = e[0] | e[8] | e[11] | e[12] | e[13] | (e[16] & 1u) | e[0x27] | e[0x59] | e[0x5a] | e[0x5b] | e[0x5c] |
                 e[0x5d] | e[0xa6] | e[0xb3];            /* 0x67, 0x99..0x9d, 0xe6, 0xf3 */
    return !x && e[0x1b9] != 13;                         /* 0x1f9 */
}
static void rep_do(void);
static int rep_fast(void)
{
    if (!rep_ok()) return 0;
    rep_do();
    return 1;
}
static void rep_do(void)
{
    volatile uint8_t *e = (volatile uint8_t *)0x20000040;
    uint32_t c = e[6];
    ((void (*)(void))(0x4564 | 1))();                    /* its timer value (0x108), as stock */
    *(volatile uint16_t *)0x20000074 = 0;
    uint32_t p = e[9], bit = 1u << (c & 7);
    volatile uint8_t *rep = (volatile uint8_t *)0x200000a1;   /* boot report: mods, 0, 6 slots (stock uses 5) */
    if (c >= 0xe0) {                                     /* 0x23f6 modifier branch */
        if (c == 0xe2 || c == 0xe6) e[15] = p ? 1 : 0;   /* Alt held (0x3388) */
        e[31] = 1;
        if (p == 1) rep[0] |= (uint8_t)bit; else rep[0] &= (uint8_t)~bit;
        return;
    }
    uint32_t n = e[7];
    volatile uint8_t *s = rep + 2, *nk = (volatile uint8_t *)0x2000139c;
    if (p == 1) {
        if (n < 5) {
            for (uint32_t i = 0; i < n; i++) if (s[i] == c) return;
            s[n] = (uint8_t)c; e[7] = (uint8_t)(n + 1); e[31] = 1;
            return;
        }
        e[0x23] = 1; nk[0] = 1; nk[1 + (c >> 3)] |= (uint8_t)bit;   /* sixth key on: NKRO report (EP2) */
        return;
    }
    if (n) {
        if (s[n] == c) { s[n] = 0; e[31] = 1; e[7] = (uint8_t)(n - 1); }   /* stock compares one past the last slot, then NKRO too */
        else {
            for (uint32_t i = 0; i < n; i++) if (s[i] == c) {
                uint32_t j = i;
                for (; (int32_t)j < (int32_t)(n - 1); j++) s[j] = s[j + 1];
                s[j] = 0; e[31] = 1; e[7] = (uint8_t)(n - 1);
                return;
            }
        }
    }
    e[0x23] = 1; nk[0] = 1; nk[1 + (c >> 3)] &= (uint8_t)~bit;
    return;
}
/* r3: report first. For a key that rep_fast takes and SOCD leaves alone, fx_key's own work (latency stat, ripple,
   stock 0x362a = the reacting LED effect, ~150 instructions) runs after the report went to USB. Same memory result:
   0x362a reads none of what rep_fast writes and writes nothing rep_fast / 0x4564 reads (tools/r2/rwset.py, all 32
   effect modes); it sees the key code from before the test-key swap, as in fx_key. KD: [0] armed, [1] that code. */
#define KD ((volatile uint8_t *)0x200045ecu)
void fx_key_rest(void);                                  /* fx.c: fx_key after the SOCD test */
int fx_key_defer(void)                                   /* fx.c fx_key, first thing: 1 = done here, the rest later */
{
    KD[0] = 0;                                           /* armed only by this very event */
    if (socd_index() >= 0) return 0;
    uint8_t c0 = EV[6];
    volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;   /* p9n test key, as fx_key does after 0x362a */
    uint32_t k = EV[5], tk = ij[7] == 0x41524d31u && k == ij[4] * 8 + (31 - __builtin_clz(ij[5] | 1));
    if (tk) EV[6] = 1;
    if (!rep_ok()) { EV[6] = c0; return 0; }
    if (tk && !EV[9] && !ij[0] && !ij[6]) ij[7] = 0;
    if (lat_on()) lat_key(EV[9]);                        /* r4: measured before the report; the later call finds t_col 0 */
    KD[1] = c0; KD[0] = 1;
    return 1;
}
void fx_after_key(void)
{
    LT->t_key = UI->ms;                                  /* v104 lat 5 */
    if (KD[0]) rep_do();                                 /* r3: fx_key_defer checked rep_ok just before, nothing ran since */
    else if (!rep_fast()) ((void (*)(void))(0x3388 | 1))();   /* r2 */
    if (EP1_FLAG == 1) { LT->busy++; bk_take1((const uint8_t *)0x200000a1); LT->busy--; }   /* p8x; busy: lt_ack (USB IRQ) must not cut into the SRAM write */
    usb_flush();
    if (CONN == 2 && UI->magic == UI_MAGIC && HX->magic == HX_MAGIC && (EP1_FLAG == 1 || EP2_FLAG == 1)) {
        if (!HX->rk_t) HX->rk_t = now_us();
        if (!*(volatile uint8_t *)0x200000e4) HX->rk_busy++;   /* module still busy with the last frame */
        rk_call(1);
    }
    if (KD[0]) { KD[0] = 0; uint8_t e6 = EV[6]; EV[6] = KD[1]; fx_key_rest(); EV[6] = e6; }   /* r3: the deferred part */
}
/* v55: LED row / key scan IRQ (vector 0x8c, stock 0x60f4), timed */
/* v87: 8 kHz key scan with the LEDs off. The LED row timer CT16B 0x40006000 counts 2 MHz (prescaler 23) up to MR0
   (stock 255) and its IRQ normally does one LED row plus one key scan; the stock handler stops it and starts it again
   at the end, so a tick is its own run time + 128 us = ~250 us. Here the LED engine is left stopped (duties 0, the
   PWM timers off) and the timer is restarted at entry with MR0 = 249: a tick every 125 us whatever the scan takes. */
#define HS_MR0 249u
static void hs_leds_off(void)
{
    ((void (*)(void))(0x60c6 | 1))();                    /* v94: stock: every LED row select off (v93 kept the last row lit) */
    ((void (*)(void))(0x8c34 | 1))();                    /* stock: all PWM duties 0 */
    for (int i = 1; i < 5; i++) { volatile uint32_t *t = (volatile uint32_t *)LEDTMR[i]; t[0] = 0; t[1] = 0; }   /* the four PWM timers */
}
static void hs_tick(void)
{
    volatile uint32_t *t = (volatile uint32_t *)0x40006000;
    if (!(t[0xA8 / 4] & 1)) { t[0xAC / 4] = 1; return; }
    if (RS->hs_led) {                                    /* v96: LEDs and screen stay on */
        RS->hs_was = 1;                                  /* leaving: stock MR0 back */
        if ((RS->hs_odd ^= 1)) {                         /* stock tick: next LED row, our scan inside (fx_scantick hook) */
            /* it restarts the timer at its end, so its own time is counted off the wait. MR0 is written before:
               written while the timer runs it only counts from the next period (v96 ran at 5.9 kHz) */
            uint32_t d = RS->hs_d, t0 = now_us();
            t[0x20 / 4] = 0x5A000000u | (d + 20 < RS->hs_mr0 ? RS->hs_mr0 - d : 20u);
            ((void (*)(void))(0x60f4 | 1))();
            RS->hs_d = (uint16_t)((now_us() - t0) * 2 + 8);
            return;
        }
        t[0] = 0; t[1] = 0;                              /* scan tick: the row stays lit around the scan */
        t[0x20 / 4] = 0x5A000000u | RS->hs_mr0;
        t[0] |= 1;
        t[0xAC / 4] = 1;
        ((void (*)(void))(0x60c6 | 1))();                /* as stock around its scan: row selects off, PWM off the pins */
        ((void (*)(void))(0x8d42 | 1))();
        fx_scantick();
        ((void (*)(void))(0x8c00 | 1))();                /* PWM back, the same row selected again */
        ((void (*)(void))(0x5e7a | 1))();
        return;
    }
    t[0] = 0; t[1] = 0;
    if (!RS->hs_was || LMP->on) { RS->hs_was = 1; LMP->on = 0; hs_leds_off(); }
    t[0x20 / 4] = 0x5A000000u | RS->hs_mr0;
    t[0] |= 1;                                           /* runs again from 0 now */
    t[0xAC / 4] = 1;                                     /* MR0 flag */
    /* v93: as stock around its scan: PWM off the pins for the scan (v88 skipped it: one key read in many columns),
       then back on (v92 left them as GPIO: a colour line stayed on and a column lit at full current) */
    ((void (*)(void))(0x8d42 | 1))();
    fx_scantick();
    ((void (*)(void))(0x8c00 | 1))();
}
/* p9r: the pass with the change was used (report built or not: Fn, media keys): the tick scans again at once */
static void tick_fast(void)
{
    /* p9y: the pass with the change was used (report built or not: Fn, media keys): the tick scans again at once
       instead of after the 1.5 ms limit. (p9r/p9x also slowed the tick while waiting: no gain, and p9x lost releases) */
    *(volatile uint32_t *)0x200045a0u = 0; *(volatile uint32_t *)0x200045a4u = 0;
}
/* ---------- s13: the 16 kHz tick, flash side ---------- (the tick itself: t16.c, RAM 0x20004800)
   Until s12: the v105b lean tick, all 15 columns one by one, ~55 us of every 69. */
static int t16_guards(void)                              /* rep_ok's state bytes: 0 = plain keys go the plain way */
{
    const volatile uint8_t *e = (const volatile uint8_t *)0x20000040;
    __asm volatile("" : "+l"(e));
    return (e[0] | e[8] | e[11] | e[12] | e[13] | (e[16] & 1u) | e[0x27] | e[0x59] | e[0x5a] | e[0x5b] | e[0x5c] | e[0x5d] | e[0xa6] | e[0xb3]) || e[0x1b9] == 13;
}
/* May the 16 kHz tick send plain keys itself? All that ready() and guards() of hot.c ask, worked out by the main loop once a
   turn and after every pass it did itself; the tick only looks at the answer. What gets switched on in between counts up
   to one turn (< 1 ms) later: as if the key had come that much earlier. */
static void t16_cfg(void)
{
    const volatile uint32_t *cw = (const volatile uint32_t *)0x20001360;
    LN->act = (Q5->on == Q5_ON ? 4u : 0) | (MU->kdown | MU->krel || *(volatile uint32_t *)0x200046a0u == 0x494e4a31u ? 8u : 0);
    LN->no = (uint8_t)(LN->cway | !(HS->magic == HOT_OK && (HS->irq & 1) && UI->magic == UI_MAGIC && MU->magic == MU_MAGIC && rs_on(2) && CONN == 0 && UI->fastusb &&
        Q5->on != Q5_ON && (DB_RAW == (0x80 | DB_EAGER) || UI->rt) && *(volatile uint8_t *)0x200045dfu && !(MU->kdown | MU->krel | MU->klock) &&
        !gm_playing() && *(volatile uint8_t *)0x20000151 && !t16_guards() && !(cw[0] | cw[1] | cw[2] | (cw[3] & 0x00ffffffu)) &&
        !(*(volatile uint8_t *)0x20000011 | *(volatile uint8_t *)0x20000012) && *(volatile uint32_t *)0x2000029cu >= 8 && *(volatile uint32_t *)0x200002a0u >= 16));
}
static void t16_keys(void)                               /* T16K, from the stock keymap and the rules of plain() in hot.c */
{
    for (uint32_t k = 0; k < 120; k++) {
        uint32_t code = *(const uint8_t *)(0x13c88 + k), c = k >> 3, b = 1u << (k & 7), f = code;
        if (!(RF_PLAIN[code >> 5] >> (code & 31) & 1)) f |= code == 0x2b || code == 0x3d ? K_ALT : K_MAIN;   /* Tab, F4: special only with Alt held (0x34a6) */
        if (c == KNOB_COL && (b & KNOB_BIT)) f |= K_MAIN;
        if (c >= 12 && (b & (c == 13 ? 0x38 : 0x20))) f |= K_NAV;
        for (uint32_t i = 0; i < 4; i++) if (k == SOCD_IDX[i]) f |= K_SOCD | i << 8;
        T16K[k] = (uint16_t)f;
    }
}
static int t16_load(void)                                /* the 16 kHz block (after the 4 / 8 kHz one in flash) takes its place in RAM */
{
    const volatile hot_hdr_t *h = (const volatile hot_hdr_t *)HOT_SRC;
    LN->go = 0; LN->copied = 2;
    if (h->magic != HOT_OK || h->len > HOT_MAX) return 0;
    LN->copied = 3;
    h = (const volatile hot_hdr_t *)(HOT_SRC + sizeof(hot_hdr_t) + h->len);
    if (!ram_load(h)) return 0;
    LN->entry = LN->tick = HS->tick; HS->tick = 0;                /* called straight from the interrupt; ram_pass must not take it for hot_tick */
    h = (const volatile hot_hdr_t *)((uint32_t)(h + 1) + h->len); /* s14: the tick with lights; without it 16 kHz stays dark */
    LMP->plain = LN->tick; LMP->on = LMP->n = 0; LMP->entry = ram_copy(h, LED_AT, LED_MAX) ? h->tick | 1u : 0;
    LN->copied = 5;
    if (*(volatile uint32_t *)0xe000e014 != 23999u) return 0;   /* now_us counts on it */
    t16_keys();
    LN->copied = 1;
    return 1;
}
/* s14: are there lights to show? Brightness 0, or switched off by the stock code (sleep): no */
static int t16_lit(void) { return LMP->entry && S[0x11] && !S[0x1e]; }
/* the other tick from the next one on. Either way it starts from: all rows off, PWM off the pins, its timers stopped at 0 */
static __attribute__((noinline)) void t16_lamp(int on)
{
    if (LN->go != LN_GO || !LMP->entry || LMP->on == (uint32_t)on) return;
    uint32_t pm = lt_cs(), e = on ? LMP->entry : LMP->plain;
    hs_leds_off();
    ((void (*)(void))(0x8d42 | 1))();
    if (on) for (int i = 1; i < 4; i++) {
        volatile uint32_t *t = (volatile uint32_t *)LEDTMR[i];
        t[2] = LED16_PRE; t[0] = 2;                      /* counter and prescaler from 0, as the stock set-up 0x8c6e */
        for (int k = 0; k < 100 && t[0] & 2; k++) ;
        t[0] = 0; t[1] = 0;
    }
    if (LN->entry == LN->tick) LN->entry = e;            /* else: the timed one (04 DF), which calls LN->tick */
    LN->tick = e; LMP->on = (uint32_t)on; LMP->n++;
    lt_ce(pm);
}
/* interrupts off: LEDs dark, PWM off the column pins for good (row selects are off, so nothing lights), the timer from 0 */
static void t16_start(void)
{
    volatile uint32_t *t = (volatile uint32_t *)0x40006000;
    LN->n = LN->lost = LN->t1 = LN->col = LN->fb = 0; for (int c = 0; c < 16; c++) LN->base[c] = 0; LN->full = LN->fa = LN->miss = LN->put = LN->half = LN->evt = LN->susp = LN->inj = 0; LN->lpw = LN->sync = LN->wdt = LN->feeds = 0;
    LN->mn = LN->ms = LN->mmax = 0; LN->hb = UI->ms;
    LN->pa = 0x40044000u; LN->pb = 0x40046000u; LN->pc = 0x40048000u; LN->pd = 0x4004a000u; LN->ga = 0xf0; LN->gc = 0x43ff; LN->ic = 0x400060ACu;
    LN->lp = 0x40062000u; LN->nh = 0; LN->fm = 0x7fff; LN->due = LN->step = 1; LN->kn = 0xffffffffu;
    LN->pm = LN->cway = LN->act = 0; LN->no = 1; LN->pub = SCAN_FLAG ? 0x100u : 0; UI->sh_full = 0;
    int h = 0;
    for (int c = 0; c < 15; c++) {                       /* raw rows as the last scan left them; the columns with a held key */
        uint32_t v = UI->sh[c], k = (v & 3) << 14 | (v >> 2 & 1) << 19 | (v >> 3 & 1) << 23 | (v >> 4 & 1) << 21 | (v >> 5 & 1) << 20;
        if (v != *(volatile uint8_t *)(0x2000138du + c)) LN->pm |= 1u << c;
        if (!k) continue;
        LN->held[h++] = k | (uint32_t)c; LN->nh = (uint32_t)h; LN->fm &= ~(1u << c);
        if (0x00c3u >> c & 1) LN->ga &= ~(uint32_t)COLBIT[c]; else LN->gc &= ~(uint32_t)COLBIT[c];
    }
    LN->held[h] = 0;
    UI->t_scan = 0; UI->t_sh = 0; UI->scan_avg = 62; UI->sh_col = 0;
    t[0] = 0; t[1] = 0;
    hs_leds_off();
    ((void (*)(void))(0x8d42 | 1))();                    /* stock: PWM off the pins */
    fast_setup();
    GPA[0x28 / 4] = 0xf0; GPC[0x28 / 4] = 0x43ff;
    t[0x20 / 4] = 0x5A000000u | RS->hs_mr0;
    t[0] |= 1; t[0xAC / 4] = 1;
    LN->go = LN_GO;
}
/* fx_consume, before and after a pass: the main loop has the key locks now. The ticks that went by are taken off first
   (the pass itself takes one more), and the tick looks at the new locks at once. */
static void t16_sync(int after)
{
    if (LN->go != LN_GO) return;
    uint32_t pm = lt_cs(), e = LN->step - LN->due;
    if (!after) {
        LN->n += e; LN->step = LN->due;
        uint32_t T = LN->n + LN->lost;
        for (int c = 0; c < 15; c++) {
            uint32_t k = (uint8_t)(T - LN->base[c]); LN->base[c] = (uint8_t)T;
            if (k > 1 && UI->lkm[c]) for (int b = 0; b < 6; b++) {
                uint32_t q = UI->lock[c * 6 + b]; if (q) UI->lock[c * 6 + b] = (uint8_t)(q > k - 1 ? q - (k - 1) : 0); }
        }
    } else {
        t16_cfg();
        if (!SCAN_FLAG) LN->pub = 0;
        uint32_t d = 0;
        for (int c = 0; c < 15; c++) if (UI->sh[c] != *(volatile uint8_t *)(0x2000138du + c)) d |= 1u << c;
        LN->pm = d;                                      /* what came meanwhile, or is still held back by a lock */
        if (LN->due > 1) { LN->step -= LN->due - 1; LN->due = 1; }
    }
    lt_ce(pm);
}
/* p8t: an EP5 ACK interrupt can be lost (the stock handler clears INSTS after fx_usbirq read it), and then EP5 sat
   idle for good. Every LED / scan tick: in bulk key mode, an idle EP5 (CTL state 4, after an ACK) is handed back. */
__attribute__((noinline)) void q5_kick(void)
{
    if (Q5->on != Q5_ON || !Q5->keys) return;
    if (Q5->tick) {                                       /* r1 event mode: heartbeat only */
        uint32_t c = *Q5_EP5CTL;
        if ((int32_t)c >= 0 || (c >> 29) != 4 || now_us() - Q5->t_end < Q5_HB_US) return;
        uint32_t pm = lt_cs(); q5_arm_idle(); lt_ce(pm);
        return;
    }
    uint32_t pm = lt_cs();
    volatile uint32_t *c = (volatile uint32_t *)0x4005c02cu;
    uint32_t v = *c;
    if ((int32_t)v < 0 && (v >> 29) == 4) { *c = 0xa0000000u | 32u; Q5->tarm++; }
    lt_ce(pm);
}
/* every 64 ticks (4 ms) one of four things: watchdog, our settings still valid, pins and timer as they must be, real rate */
static __attribute__((noinline)) void t16_house(void)
{
    uint32_t n = LN->n;
    switch (n >> 6 & 3) {
    case 0:                                              /* p8i: fed as long as the main loop is alive (hx_service stamps LN->hb): stuck > 2 s = reset */
        if (*(volatile uint32_t *)0x40010008 != 0xffu) { *(volatile uint32_t *)0x40010008 = 0x5AFA00FFu; LN->wdt++; }
        if (UI->ms - LN->hb < 4000u) { *(volatile uint32_t *)0x4001000cu = 0x5AFA55AAu; LN->feeds++; }
        break;
    case 1:                                              /* a lab command changed something: hs_tick at its own speed from the next tick on */
        if (RS->magic != RS_MAGIC || !RS->hs || RS->hs_led || RS->mode != 2 || RS->variant != 0 || !UI->fast || UI->verify ||
            UI->scan_k != 15 || UI->sh_col != 0 || LP_ON != 0x5AFA0031u) { t16_lamp(0); RS->hs_mr0 = 77 * 2 - 1; LN->go = 0; LN->fb++; }
        break;
    case 2: {
        volatile uint32_t *p = (volatile uint32_t *)0x40006000;
        if (n & 256u) {                                  /* one half each time */
            if (LMP->on) break;                          /* s14: they are on the pins between two scans */
            *(volatile uint32_t *)0x400020a4 = 0;        /* as stock 0x8d42: PWM off the column pins */
            *(volatile uint32_t *)0x40000098 = 0x5A000000u; *(volatile uint32_t *)0x40004098 = 0x5A000000u;
            p[0x98 / 4] = 0x5A000000u; *(volatile uint32_t *)0x4000a098 = 0x5A000000u;
            break;
        }
        uint32_t pm = lt_cs();
        fast_setup();
        if ((p[8] & 0xffffu) != RS->hs_mr0 || !(p[0] & 1u)) { p[0] = 0; p[1] = 0; p[8] = 0x5A000000u | RS->hs_mr0; p[0] |= 1u; LN->sync++; }
        lt_ce(pm);
        break; }
    default:
        if (n & 256u) {                                  /* every 512 ticks: the real time of one */
            uint32_t t = now_us(), g = t - LN->t1;
            if (LN->t1 && g < 100000u) UI->scan_avg = (uint16_t)(g >> 9);
            LN->t1 = t | 1u;
            break;
        }
        if (!LN->full) LN->tfull = UI->ms;
        else if (UI->ms - LN->tfull > 20000u) {          /* the quick test gets its columns back */
            uint32_t a = 0, b = 0;
            for (int c = 0; c < 15; c++) if (LN->fm >> c & 1) { if (0x00c3u >> c & 1) a |= COLBIT[c]; else b |= COLBIT[c]; }
            LN->ga = a; LN->gc = b; LN->full = 0;
        }
        break;
    }
}
/* what the RAM tick could not do itself. 1: knob, 4: bulk endpoint, 8: rare things, 16: house */
__attribute__((used, noinline)) void fx_led16(uint32_t r)
{
    FLT->stage = 0xC04;
    if (r & 1) { knob_tick(); knob_irq(); }
    if (r & 4) q5_kick();
    if (r & 8) {
        volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;   /* p9n: test key injector: the next tick takes it as a change */
        if (!SCAN_FLAG && mu_ok() && (MU->kdown | MU->krel)) { publish(); LN->pub = 0x100; }   /* the knob button needs passes */
        if (ij[0] == 0x494e4a31u && !SCAN_FLAG && !LN->inj) {
            uint32_t now = now_us();
            if ((int32_t)(now - ij[3]) >= 0) {
                uint32_t pm = lt_cs(), b = 0;
                while (ij[5] >> (b + 1)) b++;
                if (ij[7] == 0x41524d31u) T16K[ij[4] * 8 + b] |= K_INJ;
                UI->sh[ij[4]] ^= (uint8_t)ij[5]; ij[6] ^= 1u; LN->inj = ij[4] + 1u; LN->step -= LN->due - 1u; LN->due = 1;
                lt_ce(pm);
                ij[3] = now + ij[2]; if (--ij[1] == 0) ij[0] = 0;
            }
        }
    }
    if (r & 16) t16_house();
    FLT->stage = 0xC06;
}
/* the tick with everything it does, timed (from the first 04 DF on): takes the place of the RAM tick in LN->entry */
__attribute__((used, noinline)) uint32_t t16_timed(volatile uint32_t *p)
{
    uint32_t a = *(volatile uint32_t *)0xe000e018, r = ((uint32_t (*)(volatile uint32_t *))LN->tick)(p);
    __asm volatile("cpsie i" ::: "memory");
    if (r) fx_led16(r);
    uint32_t d = a - *(volatile uint32_t *)0xe000e018; if (d >> 31) d += 24000u;
    LN->mn++; LN->ms += d; if (d > LN->mmax) LN->mmax = d;
    return 0;
}
__attribute__((used)) void fx_ledirq_c(void)
{
    if (UI->magic != UI_MAGIC) { ((void (*)(void))(0x60f4 | 1))(); return; }
    q5_kick();
    tri(2);
    uint32_t t = now_us();
    if (RS->magic == RS_MAGIC && RS->hs && rs_on(2)) hs_tick();
    else {
        if (RS->hs_was) {                                /* leaving 8 kHz: stock timing and LEDs back */
            RS->hs_was = 0;
            *(volatile uint32_t *)0x40006020 = 0x5A0000FFu;
        }
        tri(3); ((void (*)(void))(0x60f4 | 1))(); tri(4);
    }
    uint32_t d = now_us() - t;
    UI->cp_isr_sum += d; UI->cp_isr_n++; if (d > UI->cp_isr_max) UI->cp_isr_max = d;
}
/* the interrupt itself. At 16 kHz: interrupts off (only the radio UART and USB could cut in; their handlers run from flash,
   which may be asleep then), into the RAM tick, back; almost always it returns 0 and that is all. */
_Static_assert(LN_GO == 0x20004700u && __builtin_offsetof(ln_t, entry) == 8 && __builtin_offsetof(ln_t, pa) == 0x20, "fx_ledirq reads these");
__attribute__((naked, used)) void fx_ledirq(void)
{
    __asm volatile(".syntax unified\n\t"
        "ldr r0, 8f\n\t"
        "ldr r1, [r0]\n\t"
        "cmp r0, r1\n\t"                                 /* LN->go == LN_GO */
        "bne 2f\n\t"
        "push {r4, lr}\n\t"
        "cpsid i\n\t"
        "ldr r1, [r0, #8]\n\t"                           /* LN->entry */
        "adds r0, #0x20\n\t"
        "blx r1\n\t"
        "cpsie i\n\t"
        "cmp r0, #0\n\t"
        "bne 1f\n\t"
        "pop {r4, pc}\n"
        "1:\tbl fx_led16\n\t"
        "pop {r4, pc}\n"
        "2:\tldr r1, 8f+4\n\tbx r1\n\t"
        ".p2align 2\n8:\t.word 0x20004700, fx_ledirq_c\n\t.syntax divided");
}
/* 04 DF [A5 reset]: 'C' 'P', then window us, LED IRQ n / sum / max, fx_scan n / sum (u32) */
static void cpu_report(volatile uint8_t *o, int reset)
{
    ui_init();
    int t16 = LN->go == LN_GO;                           /* s13: at 16 kHz the tick is only timed once someone asks: from the first 04 DF on */
    if (t16) { UI->cp_isr_n = LN->mn; UI->cp_isr_sum = LN->ms / 48u; UI->cp_isr_max = LN->mmax / 48u; }
    uint32_t v[7] = { now_us() - UI->cp_t0, UI->cp_isr_n, UI->cp_isr_sum, UI->cp_isr_max, UI->cp_scan_n, UI->cp_scan_sum,
                      UI->sh_skips };                    /* v102: ticks skipped while the main loop was busy */
    o[0] = 'C'; o[1] = 'P';
    for (int i = 0; i < 7; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
    if (reset) { UI->cp_isr_sum = UI->cp_isr_n = UI->cp_isr_max = UI->cp_scan_sum = UI->cp_scan_n = UI->sh_skips = 0; UI->cp_t0 = now_us(); }
    if (t16 && (reset || LN->entry != (uint32_t)t16_timed)) { uint32_t pm = lt_cs(); LN->mn = LN->ms = LN->mmax = 0; LN->entry = (uint32_t)t16_timed; UI->cp_t0 = now_us(); lt_ce(pm); }
}

/* p9c: stock 0xbb20 (key-press LED colour) called 0x7fc0 = srand(timer) before every rand(): it fills a 55-word
   table each time (~620 instructions on the key path). Seed once per boot; rand() then just runs on. */
void fx_srand(uint32_t seed)
{
    if (*(volatile uint32_t *)0x200045d8u == 0x53524e44u) return;
    ((void (*)(uint32_t))(0x7fc0 | 1))(seed);
    *(volatile uint32_t *)0x200045d8u = 0x53524e44u;
}

/* p9e: replaces stock 0x3226 (a linear search of the key translation table, ~330 instructions per key event):
   the index of the first entry for EV[6] is precomputed by make_image (fx_remap_idx, hooks.c), same result */
extern const unsigned char fx_remap_idx[256];
uint32_t fx_remap_find(void) { return fx_remap_idx[EV[6]]; }
