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
    int8_t kq; uint8_t kinit, kpad[2];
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
    if (m >= FIRST_MODE && m < FIRST_MODE + NACTIVE && ACTIVE[m - FIRST_MODE] == AURORA) return "Aurora";  /* v103 */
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
static const char *const SCAN_LBL[3] = { "4 kHz", "8 kHz", "12 kHz" };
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
uint32_t fx_dbthr_c(void);
static int db_thr(void) { return DB_RAW == (0x80 | DB_EAGER) ? DB_EAGER : (int)fx_dbthr_c(); }
static void db_label(char *p, int thr)                /* "4.1 ms" from the measured scan pass time, else "5 tur" */
{
    if (thr == DB_EAGER) { sput(p, T("Anında", "Instant")); return; }
    uint32_t us = (uint32_t)(thr - 1) * UI->scan_avg;
    if (!UI->scan_avg) { p = num(p, thr, 1); sput(p, T(" tur", " passes")); return; }
    p = num(p, (int)(us / 1000), 1); *p++ = '.'; p = num(p, (int)(us % 1000 / 100), 1); sput(p, " ms");
}

static int mus_enabled(void); static void set_mus(int on);   /* v65, mus.c */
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
    const char *k[14] = { T("Sistem", "System"), T("Işık modu", "Light mode"), T("Renk", "Colour"),
                         T("Parlaklık", "Brightness"), T("Hız", "Speed"), T("Ses", "Volume"), T("Dil", "Language"),
                         "Debounce", "SOCD", T("Hızlı tetik", "Rapid trigger"), T("Müzik", "Music"), T("Bağlantı", "Connection"),
                         T("Tarama", "Scan"), T("Gecikme testi", "Latency test") };
    const char *v[14] = { v_os, nb, v_col, 0, 0, 0, T("Türkçe", "English"), db, UI->socd ? T("Açık", "On") : T("Kapalı", "Off"),
                          UI->rt && UI->rt < 7 ? RT_LBL[UI->rt] : T("Kapalı", "Off"),
                          mus_enabled() ? T("Açık", "On") : T("Kapalı", "Off"), cn, SCAN_LBL[scan_mode()], ">" };
    (void)bl; (void)sl;
    if (UI->dbm == 1 || UI->dbm == 2) sel = 8;
    if (UI->dbm == 3) sel = 9;
    if (UI->dbm == 6) sel = 10;
    if (UI->dbm == 7) sel = 11;                         /* v65: Music row */
    if (UI->dbm == 8) sel = 12;                         /* v67: Connection row */
    if (UI->dbm == 9) sel = 13;                         /* v98: Scan row */
    if (UI->dbm == 4) sel = 14;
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
#include "mus.c"
#include "hx.c"                                   /* v66: clock, Claude usage page, 2.4G tunnel */

static uint32_t menu_sig(void)
{
    uint32_t h = PAGE;
    for (int i = 6; i <= 0xd; i++) h = h * 31 + MENU8(i);
    if (UI->dbm == 5) h = h * 31 + UI->lat_n * 131 + UI->ms / 500;
    h = h * 31 + UI->dbm * 64 + UI->socd * 7777 + UI->rt * 3333 + mus_enabled() * 99991 + conn_shown() * 55331 + conn_pending() * 7919 + UI->dbv + (UI->dbm == 2 ? UI->scan_avg / 100 * 4096 : 0);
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
    if (hs_active() == 1 && !UI->dirty) { scan_now(); return; }   /* v98: 12 kHz mode: drawn only on a change */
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
void fx_scan(void)
{
    ui_init();
    uint32_t t = now_us();
    fx_scan_body();
    UI->cp_scan_sum += now_us() - t; UI->cp_scan_n++;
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
    if (*(volatile uint8_t *)0x20000042 && UI->t_pub) {     /* v35: how long this finished pass waited */
        uint32_t w = now_us() - UI->t_pub;
        UI->t_pub = 0;
        if (w < 1000000) {
            static const uint16_t edge[9] = { 250, 500, 750, 1000, 1500, 2000, 3000, 5000, 10000 };
            int b = 0; while (b < 9 && w >= edge[b]) b++;
            UI->wt_hist[b]++; UI->wt_n++; UI->wt_sum += w; if (w > UI->wt_max) UI->wt_max = w;
        }
    }
    ((void (*)(void))(0x390c | 1))();
    if (UI->t_ev) UI->pr_sum[1] += now_us() - UI->t_ev;
    usb_flush();                                         /* v52: the new report goes to USB now */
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
void fx_menutask(void)
{
    ui_init();
    fx_service();                                        /* v41: queued mode select / custom slot write */
    scan8_apply();                                       /* v54: keep the timer speed (wake-up re-inits them) */
    save_host_rgb();
    int pending = MENU8(1) != MENU8(2);
    int ev = pending ? EV_RING[MENU8(2)] : -1;
    if (pending) { UI->evlog[UI->evpos & 7] = (uint8_t)ev; UI->evpos++; }
    if (PAGE != PG_CONFIG) UI->dbm = 0;
    mu_init();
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
            if (ev == EV_PRESS) { set_mus(!mus_enabled()); ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 8; ev_pop(); return; }
        } else if (UI->dbm == 8) {                       /* v67: Connection row: press = next choice (saved 1.5 s later) */
            if (ev == EV_LEFT) { UI->dbm = 7; ev_pop(); return; }
            if (ev == EV_PRESS) { conn_press(); ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 9; ev_pop(); return; }
        } else if (UI->dbm == 9) {                       /* v98: Scan row: press = next speed (not saved) */
            if (ev == EV_LEFT) { UI->dbm = 8; ev_pop(); return; }
            if (ev == EV_PRESS) { scan_mode_set((scan_mode() + 1) % 3); UI->dirty = D_ALL; ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }
        } else if (UI->dbm == 4) {                       /* Latency test row selected */
            if (ev == EV_LEFT) { UI->dbm = 9; ev_pop(); return; }
            if (ev == EV_PRESS) { UI->dbm = 5; ev_pop(); return; }
            if (ev == EV_RIGHT) UI->dbm = 0;             /* right: stock goes on from Language to the home page */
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
    if (from_home_left && PAGE == PG_CONFIG && MENU8(7) == 7) UI->dbm = 4;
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
static void lat_key(int press)
{
    int c = EV[3] & 15;
    if (UI->magic != UI_MAGIC || !UI->t_col[c]) return;
    uint32_t d = now_us() - UI->t_col[c];
    UI->t_col[c] = 0;
    if (!press || d > 200000) return;
    UI->lat_sum += d; UI->lat_n++;
    if (!UI->lat_min || d < UI->lat_min) UI->lat_min = d;
    if (d > UI->lat_max) UI->lat_max = d;
    static const uint16_t edge[7] = { 1000, 2000, 3000, 5000, 8000, 12000, 20000 };
    int b = 0; while (b < 7 && d >= edge[b]) b++;
    UI->lat_hist[b]++;
}

/* 04 EC: key latency report; restarts after each read */
static void lat_report(volatile uint8_t *o, int reset)   /* v35: reading no longer resets (packets may run twice) */
{
    ui_init();
    uint32_t v[5] = { UI->lat_n, UI->lat_n ? UI->lat_sum / UI->lat_n : 0, UI->lat_min, UI->lat_max, UI->scan_avg };
    o[0] = 'L'; o[1] = 'T'; o[2] = 1; o[3] = UI->scan_k; o[4] = (uint8_t)db_thr();
    for (int i = 0; i < 5; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
    for (int i = 0; i < 8; i++) { o[28 + i * 2] = (uint8_t)UI->lat_hist[i]; o[29 + i * 2] = (uint8_t)(UI->lat_hist[i] >> 8); }
    o[44] = UI->fast; o[45] = UI->settle; o[46] = UI->verify;
    for (int b = 0; b < 4; b++) { o[48 + b] = (uint8_t)(UI->v_checks >> (8 * b)); o[52 + b] = (uint8_t)(UI->v_miss >> (8 * b)); }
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
static void knob_decode(int n) { while (n--) ((void (*)(void))(0x21f0 | 1))(); }
static void knob_now(void)
{
    if (UI->knob_ms == UI->ms) return;
    UI->knob_ms = UI->ms;
    int q = UI->kq;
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
    knob_now();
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
void fx_loop_44c(void)  { prof(0, 0x44c); }
void fx_loop_db8e(void) { prof(1, 0xdb8e); }
/* v74: 2.4G. Stock hands a key report (flags 0x2000005f boot / 0x20000063 NKRO) to the radio module only when the
   main loop reaches 0x45e4 again, after the LED / screen work. Call it right after the report is built instead,
   and time key report -> radio for 04 E8 reads (HX rk_*). 0x45e4 sends one message per call, only when the
   module is ready (0x200000e4[0], set by SysTick a few ticks after the last frame left the UART). */
#define RK_F1 (*(volatile uint8_t *)0x2000005f)
#define RK_F2 (*(volatile uint8_t *)0x20000063)
static void rk_call(int fast)
{
    int pend = RK_F1 == 1 || RK_F2 == 1;
    if (fast) ((void (*)(void))(0x45e4 | 1))(); else prof(2, 0x45e4);
    if (!pend || !HX->rk_t || RK_F1 == 1 || RK_F2 == 1) return;
    uint32_t d = now_us() - HX->rk_t;
    HX->rk_t = 0;
    if (d > 1000000) return;
    HX->rk_n++; HX->rk_sum += d; if (d > HX->rk_max) HX->rk_max = d;
    if (fast) HX->rk_fast++;
    int b = d < 250 ? 0 : d < 500 ? 1 : d < 1000 ? 2 : d < 2000 ? 3 : d < 5000 ? 4 : 5;
    if (HX->rk_hist[b] < 0xffff) HX->rk_hist[b]++;
}
void fx_loop_45e4(void) { if (UI->magic == UI_MAGIC && HX->magic == HX_MAGIC) rk_call(0); else prof(2, 0x45e4); }
void fx_loop_194(void)  { prof(3, 0x194); }
void fx_loop_2e2(void)  { prof(4, 0x2e2); }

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
    *lp = 0x5AFA0031u;
    uint32_t changed = scan_body(sh, rawk, settle, colbit);
    *lp = *(volatile uint32_t *)0x20007f98;              /* v88: LP_ON: 0x5AFA0039, or 0x31 = stays off in the fast mode */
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
    RS->magic = 0; RS->mode = 0; RS->hs = 0; RS->hs_was = 0;   /* every reset starts at the stock 4 kHz scan */
    LP_ON = 0x5AFA0039u; RS->hs_mr0 = 249;
    UI->scan8 = 0;                                       /* v89: UI survives a reset that is not a power loss: never boot at double speed */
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
static void rs_cmd(volatile uint8_t *pk)
{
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
    o[5] = UI->settle; o[6] = UI->fast; o[7] = UI->scan_k; o[52] = RS->hs | UI->scan8 << 1; o[53] = LP_ON == 0x5AFA0031u; o[54] = (uint8_t)(RS->hs_mr0 >> 1); o[55] = RS->hs_was;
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
static int scan_mode(void) { int h = hs_active(); return h == 1 ? 2 : h == 2 || (UI->scan8 && rs_on(2)) ? 1 : 0; }
static void scan_mode_set(int m)
{
    if (m < 0 || m > 2 || m == scan_mode()) return;
    if (RS->magic == RS_MAGIC && RS->hs) UI->dirty = D_ALL;
    RS->hs = 0;
    if (UI->scan8) { UI->scan8 = 0; scan8_apply(); }
    if (!m) { RS->mode = 0; LP_ON = 0x5AFA0039u; LPCTRL = 0x5AFA0039u; return; }
    if (!rs_on(2)) rs_arm(1, 2);
    if (!rs_on(2)) return;
    if (m == 1) { UI->scan8 = 1; scan8_apply(); return; }
    RS->hs_mr0 = 77 * 2 - 1;
    RS->hs_led = 0; RS->hs_odd = 0; RS->hs_d = 0;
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
    uint32_t ch = RS->variant == 4 ? flscan(UI->sh, UI->rawk, RS->settle, COLBIT)
                : ((uint32_t (*)(volatile uint8_t *, uint32_t *, uint32_t, const uint16_t *))(RAMSCAN_AT | 1))
                  (UI->sh, UI->rawk, RS->settle, COLBIT);
    if (ch) {
        uint32_t t = now_us() | 1;
        for (int c = 0; c < 15; c++) if ((ch >> c) & 1) {
            if (UI->sh[c] != UI->rawprev[c]) { UI->rawprev[c] = UI->sh[c]; if (!UI->t_col[c]) UI->t_col[c] = t; }
        }
    } else if (!col_busy()) return;                      /* v91: nothing changed and nothing counting: stock sees no pass */
    UI->sh_full = 1;
    if (!UI->t_ready) UI->t_ready = now_us();
    if (!SCAN_FLAG) publish();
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
    knob_tick();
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
    ((void (*)(void))(0x38be | 1))();
}
static int eager_on(void) { return UI->magic == UI_MAGIC && (DB_RAW == (0x80 | DB_EAGER) || UI->rt); }
static int col_busy(void)                                 /* v91: a debounce count, a lock or the knob still needs passes */
{
    uint32_t b = mu_ok() ? (uint32_t)(MU->kdown | MU->krel) : 0;
    for (int c = 0; c < 15; c++) b |= C_CNT[c] | UI->lkm[c];
    return b != 0;
}
void fx_col(int c)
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
        for (int b = 0; b < 6; b++) if (lk[b]) { locked |= (uint8_t)(1 << b); if (--lk[b]) left = 1; }
        UI->lkm[c] = left;
        uint8_t ch = (uint8_t)((v ^ C_STAB[c]) & ~locked & 0x3f);
        if (!ch) return;
        uint32_t pass = UI->scan_avg ? UI->scan_avg : 350;   /* v43: real us (same lock as before) */
        uint8_t n = (uint8_t)(LOCK_US / pass + 1);
        /* v40 fake rapid trigger: a release (bit goes 0) is locked only RT_REL_US, so the key can fire again almost
           at once; a press keeps the full lock, the contact bounces on closing */
        uint32_t rus = UI->rt < 7 ? RT_US[UI->rt] : 0;
        uint8_t nr = UI->rt ? (uint8_t)((rus + pass - 1) / pass) : n;   /* v61: release lock rounded up to whole passes */
        for (int b = 0; b < 6; b++) if (ch & (1 << b)) lk[b] = (v & (1 << b)) ? n : nr;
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
void fx_div_poll_c(void) { if (UI->magic == UI_MAGIC) scan_only(); }   /* v49: every call (the check is 2 loads) */
__attribute__((naked)) void fx_div_poll(void)
{
    __asm volatile(
        "push {r0, r1, r2, r3, r4, lr}\n\t"
        "bl fx_div_poll_c\n\t"
        "ldr r4, [sp, #20]\n\t"
        "mov lr, r4\n\t"
        "ldr r4, =0x13671\n\t"
        "mov ip, r4\n\t"
        "pop {r0, r1, r2, r3, r4}\n\t"
        "add sp, #4\n\t"
        "bx ip\n\t"
        ".ltorg\n");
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
int fx_ep_send(int ep, const uint8_t *buf, int len)   /* stock 0x2e2 sites */
{
    int r = ep_send(ep, buf, len);
    if (!r && UI->magic == UI_MAGIC) sat(&UI->usr[3]);
    return r;
}
static int ep_send(int ep, const uint8_t *buf, int len)
{
    int r = ((int (*)(int, const uint8_t *, int))(0xa70 | 1))(ep, buf, len);
    if (!r && UI->magic == UI_MAGIC) {
        uint32_t t = now_us() | 1;
        if (UI->t_ev) { us_add(0, t - UI->t_ev); UI->pr_sum[2] += t - UI->t_ev; UI->pr_n++; UI->t_ev = 0; }
        if (ep == 1) UI->t_arm1 = t; else if (ep == 2) UI->t_arm2 = t;
    }
    return r;
}
/* v100: poll probe (04 DE C1): both key endpoints are re-armed with the report they hold on every host ACK, so each
   poll returns data; counts the ACKs per endpoint and when EP2's ACK comes after EP1's (16 us bins): tells whether the
   host polls 0x81 and 0x82 in the same 125 us microframe or spread. Stops by itself after 16000 ACKs. */
void fx_usbirq(void)
{
    uint32_t s = USB_INSTS;
    if (UI->magic == UI_MAGIC) {
        if ((s & 0x100) && UI->t_arm1) { us_add(1, now_us() - UI->t_arm1); UI->t_arm1 = 0; }
        if ((s & 0x200) && UI->t_arm2) { us_add(1, now_us() - UI->t_arm2); UI->t_arm2 = 0; }
    }
    ((void (*)(void))(0xf00 | 1))();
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
    if (EP1_FLAG == 1) { int r = ep_send(1, (const uint8_t *)0x200000a1, 8); sat(&UI->usr[r == 0 ? 0 : r == 1 ? 1 : 2]); if (!r) EP1_FLAG = 0; }
    if (EP2_FLAG == 1) { int r = ep_send(2, (const uint8_t *)0x2000139c, 16); sat(&UI->usr[r == 0 ? 0 : r == 1 ? 1 : 2]); if (!r) EP2_FLAG = 0; }
}
/* 04 E1 [A1 on / A0 off] [A5 reset]: 'U' 'S' fastusb, then per stat (event->armed, armed->ACK) n avg max (u32) and
   6 counts (u16): <0.25 0.25-0.5 0.5-1 1-2 2-5 >=5 ms */
/* v54: the LED row timer (CT16B 0x40006000, MR0 = 255, IRQ = one LED row + one full key scan) and the three PWM
   timers all count 1 MHz (prescaler 23). Prescaler 11 runs the whole LED engine twice as fast: same duty cycles
   (same brightness), rows refreshed twice as often, key scan every 128 us instead of 256 us. */
/* v102: five timers. Stock init (0x8c6e) sets prescaler 23 on all five; 0x40000000 was missing here, so at double speed
   its PWM channels ran at half the speed of the rows: wrong colours and brightness */
static const uint32_t LEDTMR[5] = { 0x40006000, 0x40000000, 0x40002000, 0x40004000, 0x4000a000 };
static void scan8_apply(void)
{
    if (UI->magic != UI_MAGIC) return;
    uint32_t p = UI->scan8 ? 11 : 23;
    for (int i = 0; i < 5; i++) {
        volatile uint32_t *pre = (volatile uint32_t *)(LEDTMR[i] + 8);
        uint32_t v = *pre;
        if ((v == 11 || v == 23) && v != p) *pre = p;     /* only our two known values (a sleeping timer is left alone) */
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
void fx_key_end(void) { if (UI->magic == UI_MAGIC && UI->t_ev) UI->pr_sum[0] += now_us() - UI->t_ev; }
/* v53: 0x38ee "bl 0x3388" right after each key event (0x362a): 0x3388 writes the report and sets its flag. The report
   goes to the endpoint here, not after the rest of the matrix pass (~150 us on the keyboard). */
void fx_after_key(void)
{
    ((void (*)(void))(0x3388 | 1))();
    usb_flush();
    if (CONN == 2 && UI->magic == UI_MAGIC && HX->magic == HX_MAGIC && (EP1_FLAG == 1 || EP2_FLAG == 1)) {
        if (!HX->rk_t) HX->rk_t = now_us();
        if (!*(volatile uint8_t *)0x200000e4) HX->rk_busy++;   /* module still busy with the last frame */
        rk_call(1);
    }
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
    if (!RS->hs_was) { RS->hs_was = 1; hs_leds_off(); }
    t[0x20 / 4] = 0x5A000000u | RS->hs_mr0;
    t[0] |= 1;                                           /* runs again from 0 now */
    t[0xAC / 4] = 1;                                     /* MR0 flag */
    /* v93: as stock around its scan: PWM off the pins for the scan (v88 skipped it: one key read in many columns),
       then back on (v92 left them as GPIO: a colour line stayed on and a column lit at full current) */
    ((void (*)(void))(0x8d42 | 1))();
    fx_scantick();
    ((void (*)(void))(0x8c00 | 1))();
}
void fx_ledirq(void)
{
    if (UI->magic != UI_MAGIC) { ((void (*)(void))(0x60f4 | 1))(); return; }
    uint32_t t = now_us();
    if (RS->magic == RS_MAGIC && RS->hs && rs_on(2)) hs_tick();
    else {
        if (RS->hs_was) {                                /* leaving 8 kHz: stock timing and LEDs back */
            RS->hs_was = 0;
            *(volatile uint32_t *)0x40006020 = 0x5A0000FFu;
        }
        ((void (*)(void))(0x60f4 | 1))();
    }
    uint32_t d = now_us() - t;
    UI->cp_isr_sum += d; UI->cp_isr_n++; if (d > UI->cp_isr_max) UI->cp_isr_max = d;
}
/* 04 DF [A5 reset]: 'C' 'P', then window us, LED IRQ n / sum / max, fx_scan n / sum (u32) */
static void cpu_report(volatile uint8_t *o, int reset)
{
    ui_init();
    uint32_t v[7] = { now_us() - UI->cp_t0, UI->cp_isr_n, UI->cp_isr_sum, UI->cp_isr_max, UI->cp_scan_n, UI->cp_scan_sum,
                      UI->sh_skips };                    /* v102: ticks skipped while the main loop was busy */
    o[0] = 'C'; o[1] = 'P';
    for (int i = 0; i < 7; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> (8 * b));
    if (reset) { UI->cp_isr_sum = UI->cp_isr_n = UI->cp_isr_max = UI->cp_scan_sum = UI->cp_scan_n = UI->sh_skips = 0; UI->cp_t0 = now_us(); }
}
