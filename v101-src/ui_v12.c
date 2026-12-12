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

#define STRIP 16
#define SBUF  ((uint16_t *)0x20005000)                  /* 128 x 16 RGB565 strip (4 KB, free RAM) */
#define UI    ((ui_t *)0x20006000)
#define UI_MAGIC 0x55494931u

typedef struct {
    uint32_t magic;
    volatile uint32_t ms;            /* incremented by fx_systick (1 ms SysTick) */
    uint32_t next_rtc, popup_until;
    uint8_t active, dirty, popup, mode_prev, caps_prev, os_prev, conn_prev, bat_prev, chg_prev, min_prev, day_prev;
    uint8_t sec, min, hour, day, mon, year, wday, rtc_ok;
    int strip_y;
} ui_t;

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
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) SBUF[(y - sy0) * 128 + x] = c;
}
/* anti-aliased rounded rectangle, corners of radius r, 4x4 supersampled */
static void rrect(int x0, int y0, int x1, int y1, int r, uint16_t c)
{
    if (y1 < sy0 || y0 > sy0 + STRIP - 1) return;
    int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int y = y0; y <= y1; y++) {
        if (y < sy0 || y >= sy0 + STRIP) continue;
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
    int w = 0;
    while (*s) { const glyph_t *g = glyph(f, utf8(&s)); if (g) w += g->adv; }
    return w;
}
/* align: 0 left, 1 centre, 2 right of x; y = baseline */
static void text(const font_t *f, int x, int y, const char *s, uint16_t c, int align)
{
    if (align) x -= text_w(f, s) >> (align == 1 ? 1 : 0);
    if (y - f->asc > sy0 + STRIP || y + f->desc < sy0) return;
    while (*s) {
        const glyph_t *g = glyph(f, utf8(&s));
        if (!g) continue;
        const uint8_t *b = f->bits + g->off;
        for (int j = 0; j < g->h; j++) {
            int yy = y + g->yo + j;
            if (yy < sy0 || yy >= sy0 + STRIP) continue;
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
static void lcd_byte(uint8_t v)
{
    CS_PORT[0x28 / 4] = 0x100;
    SPI0_DR = v;
    while (SPI0_SR & 0x10) {}
    (void)SPI0_DR;
    CS_PORT[0x24 / 4] = 0x100;
}
static void flush_strip(int rows)
{
    ((void (*)(int, int, int, int))(0x6906 | 1))(0, sy0, 127, sy0 + rows - 1);
    for (int i = 0; i < rows * 128; i++) { uint16_t v = SBUF[i]; lcd_byte(v >> 8); lcd_byte(v); }
}

/* ---- content ---- */
static const char *const MODE_NAME[] = {
    "Sabit", "Yağmur + Şimşek", "Kara Delik", "Şimşek", "Düşen Işıklar", "Meteor", "Pacifica",
    "Kutup Işıkları", "Mum", "Tuşla Şimşek" };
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
static const char *mode_name(int m) { return m < 0 ? "Özel" : m < (int)(sizeof MODE_NAME / sizeof *MODE_NAME) ? MODE_NAME[m] : "Kapalı"; }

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
    else { p = sput(p, "BT"); if (BT_CH >= 1 && BT_CH <= 3) { *p++ = ' '; num(p, BT_CH, 1); } }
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
        p = sput(b, DAYS[UI->wday]); p = sput(p, ", "); p = num(p, UI->day, 1); *p++ = ' ';
        sput(p, MONTHS[(UI->mon + 11) % 12]);
        text(&f_date, 64, vc(&f_date, 75), b, C_DIM, 1);
    }
    rrect(6, 94, 121, 121, 8, C_CARD);
    rrect(13, 103, 21, 111, 4, C_ACC);
    int m = mode_now();
    text(&f_body, 27, vc(&f_body, 107), mode_name(m), C_TEXT, 0);
    if (m >= 0) { num(b, m, 1); text(&f_date, 115, vc(&f_date, 107), b, C_DIM, 2); }
}

static void mode_screen(void)
{
    status_bar();
    int m = mode_now();
    text(&f_small, 64, vc(&f_small, 36), "IŞIK MODU", C_DIM, 1);
    const char *nm = mode_name(m);
    if (text_w(&f_title, nm) <= 120) text(&f_title, 64, vc(&f_title, 60), nm, C_TEXT, 1);
    else text(&f_sub, 64, vc(&f_sub, 60), nm, C_TEXT, 1);
    if (m >= 0 && m < (int)(sizeof MODE_DESC / sizeof *MODE_DESC))
        text(&f_date, 64, vc(&f_date, 82), MODE_DESC[m], C_DIM, 1);
    int n = NACTIVE + FIRST_MODE, x0 = 64 - (n * 8) / 2 + 2;
    for (int i = 0; i < n; i++) {
        int x = x0 + i * 8;
        if (i == m) rrect(x - 2, 104, x + 6, 108, 2, C_ACC);
        else rrect(x, 104, x + 4, 108, 2, C_CARD);
    }
}

static void caps_screen(void)
{
    home();
    rect(0, 24, 127, 88, C_BG);
    int on = (LOCKS >> 1) & 1;
    rrect(14, 40, 113, 84, 10, on ? C_ACC : C_DIM);
    rrect(15, 41, 112, 83, 9, C_CARD);
    text(&f_body, 64, vc(&f_body, 56), "Aa", on ? C_ACC : C_DIM, 1);
    text(&f_small, 64, vc(&f_small, 72), on ? "BÜYÜK HARF AÇIK" : "BÜYÜK HARF KAPALI", C_TEXT, 1);
}

static void render(int y0, int y1)
{
    for (sy0 = y0; sy0 <= y1; sy0 += STRIP) {
        for (int i = 0; i < 128 * STRIP; i++) SBUF[i] = C_BG;
        if (UI->popup == POP_MODE) mode_screen();
        else if (UI->popup == POP_CAPS) caps_screen();
        else home();
        int rows = y1 + 1 - sy0; if (rows > STRIP) rows = STRIP;
        flush_strip(rows);
    }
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

static void ui_init(void)
{
    if (UI->magic == UI_MAGIC) return;
    uint8_t *p = (uint8_t *)UI;
    for (unsigned i = 0; i < sizeof(ui_t); i++) p[i] = 0;
    UI->magic = UI_MAGIC;
    UI->mode_prev = S[2]; UI->caps_prev = LOCKS & 2;
}

void fx_systick(void)
{
    if (UI->magic == UI_MAGIC) UI->ms++;
    ((void (*)(void))(0x7e00 | 1))();
}

static int after(uint32_t t) { return (int32_t)(UI->ms - t) >= 0; }

void fx_display(void)
{
    ui_init();
    if (OS == 1 || OS == 2) OS = 0;                     /* Mac and iOS removed: Windows layout, shown as Linux */
    int page = PAGE;
    if (!(page == 0x01 || page == 0x0c) || DISP_BLOCK == 5) {
        UI->active = 0;
        ((void (*)(void))(0xeef6 | 1))();
        return;
    }
    Q_TAIL = Q_HEAD;                                     /* home pages are ours: drop stock draw messages */
    if (BLIT_READY != 1) return;                         /* a stock DMA blit is still running */
    if (!UI->active) {
        UI->active = 1; UI->dirty = D_ALL; UI->popup = POP_NONE;
        UI->mode_prev = S[2]; UI->caps_prev = LOCKS & 2; UI->next_rtc = UI->ms;
    }
    if (after(UI->next_rtc)) {
        UI->next_rtc = UI->ms + 500;
        read_rtc();
        if (UI->min != UI->min_prev) { UI->min_prev = UI->min; UI->dirty |= D_CLOCK; }
    }
    if (S[2] != UI->mode_prev) {
        UI->mode_prev = S[2];
        UI->popup = POP_MODE; UI->popup_until = UI->ms + 1600; UI->dirty = D_ALL;
    }
    if ((LOCKS & 2) != UI->caps_prev) {
        UI->caps_prev = LOCKS & 2;
        UI->popup = POP_CAPS; UI->popup_until = UI->ms + 1300; UI->dirty = D_ALL;
    }
    if (UI->popup && after(UI->popup_until)) { UI->popup = POP_NONE; UI->dirty = D_ALL; }
    uint8_t st = (uint8_t)(OS * 16 + CONN * 4 + BT_CH), bat = BAT_PCT;
    if (st != UI->os_prev || bat != UI->bat_prev || CHARGING != UI->chg_prev) {
        UI->os_prev = st; UI->bat_prev = bat; UI->chg_prev = CHARGING; UI->dirty |= D_STATUS;
    }
    uint8_t d = UI->dirty;
    if (!d) return;
    UI->dirty = 0;
    if ((d & D_ALL) || UI->popup) { render(0, 127); return; }
    if (d & D_STATUS) render(0, 19);
    if (d & D_CLOCK) render(24, 87);
}
