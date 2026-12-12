/* ---------- v66: host extras: clock set, Claude Code usage page, 2.4G data tunnel ----------
   Included from ui.c right after mus.c. RAM 0x20006e00..0x20006eff (free: FW_DIAG ends 0x20006d40, DT 0x20006da4,
   ST starts 0x20007000).

   Commands (same 64-byte packet layout over the cable and through the 2.4G tunnel; byte 1 = command):
     D0 clock:  [4] year % 100, [5] month 1-12, [6] day, [7] hour, [8] minute, [9] second, [10] weekday 0 = Sunday
     D1 usage:  [4] flags (bit0 5-hour window known, bit1 weekly known), [5] 5-hour %, [6] weekly %,
                [8..11] seconds until the 5-hour reset, [12..15] seconds until the weekly reset (little endian)
     reply:     4..63 cleared, 8 'H' 9 'X' 10 version
   2.4G: the receiver forwards a 32-byte output report to the radio, which hands the main MCU a 34-byte UART frame
   81 <report 32> <sum of the 33 bytes before>; stock 0x4934 passes it to 0x5862 (receiver mode only). The call at
   0x4b62 now goes to fx_rf: reports E0 / E1 are ours, everything else stays stock.
     E0 off len data[29]   : copy len (<= 29) bytes to the tunnel buffer at off (< 64)
     E1 len sum            : run the tunnel buffer as a cable packet (len bytes, sum = their byte sum): D0, D1, E5 */
#define HX_MAGIC 0x48583031u
typedef struct {
    uint32_t magic;
    uint8_t tun[64];
    uint8_t ug_flags, p5, p7, ug_new;
    uint32_t ug_t;                                  /* UI->ms when the usage arrived (0.5 ms ticks) */
    uint32_t r5, r7;                                /* seconds until the resets, at ug_t */
    uint32_t ug_drawn;                              /* minute of the last usage page draw */
    uint32_t rf_frames, rf_bad, rf_exec, rf_other;  /* diagnostics (04 E8) */
    uint32_t clk_sets;
    uint8_t pg_drawn;                               /* extra home page (MU->mpage) on the screen */
} hx_t;
#define HX ((hx_t *)0x20006e00)
#define TICKS_S 2000u                               /* UI->ms runs at 2 kHz */

static void hx_init(void)
{
    if (HX->magic == HX_MAGIC) return;
    uint8_t *p = (uint8_t *)HX;
    for (unsigned i = 0; i < sizeof(hx_t); i++) p[i] = 0;
    HX->magic = HX_MAGIC;
}
static int mpage_num(void) { return mu_ok() ? MU->mpage : 0; }
static int ug_avail(void) { return HX->magic == HX_MAGIC && (HX->ug_flags & 3); }
static uint8_t tobcd(int v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }

/* stock 0x6f80 does the same: PCF8563 registers 2..8 (BCD) from the RTC buffer, written by 0x13404(0xa2, 2, 7) */
static int clock_set(volatile uint8_t *pk)
{
    int y = pk[4], mo = pk[5], d = pk[6], h = pk[7], mi = pk[8], s = pk[9], wd = pk[10];
    if (y > 99 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59 || wd > 6) return 0;
    RTC_BUF[0] = tobcd(s); RTC_BUF[1] = tobcd(mi); RTC_BUF[2] = tobcd(h); RTC_BUF[3] = tobcd(d);
    RTC_BUF[4] = (uint8_t)wd; RTC_BUF[5] = tobcd(mo); RTC_BUF[6] = tobcd(y);
    ((void (*)(int, int, int))(0x13404 | 1))(0xa2, 2, 7);
    UI->next_rtc = UI->ms;                          /* read it back and redraw at once */
    UI->dirty = D_ALL;
    HX->clk_sets++;
    return 1;
}

static void hx_cmd(volatile uint8_t *pk)
{
    hx_init();
    uint8_t cmd = pk[1];
    int ok = 1;
    if (cmd == 0xD0) ok = clock_set(pk);
    else if (cmd == 0xD1) {
        HX->ug_flags = pk[4] & 3;
        HX->p5 = pk[5] > 100 ? 100 : pk[5];
        HX->p7 = pk[6] > 100 ? 100 : pk[6];
        HX->r5 = (uint32_t)pk[8] | (uint32_t)pk[9] << 8 | (uint32_t)pk[10] << 16 | (uint32_t)pk[11] << 24;
        HX->r7 = (uint32_t)pk[12] | (uint32_t)pk[13] << 8 | (uint32_t)pk[14] << 16 | (uint32_t)pk[15] << 24;
        HX->ug_t = UI->ms;
        HX->ug_new = 1;
    }
    for (int i = 4; i < 64; i++) pk[i] = 0;
    pk[8] = 'H'; pk[9] = 'X'; pk[10] = 1; pk[11] = (uint8_t)ok;
}

/* replaces bl 0x5862 at 0x4b62 (34-byte receiver frame, receiver mode) */
#define RF_FRAME ((volatile uint8_t *)0x200025b8)
void fx_rf(void)
{
    hx_init();
    volatile uint8_t *f = RF_FRAME;
    uint8_t c = f[1];
    if (f[0] != 0x81 || (c != 0xE0 && c != 0xE1)) { HX->rf_other++; ((void (*)(void))(0x5862 | 1))(); return; }
    uint8_t s = 0;
    for (int i = 0; i < 33; i++) s = (uint8_t)(s + f[i]);
    HX->rf_frames++;
    if (s != f[33]) { HX->rf_bad++; return; }
    volatile uint8_t *r = f + 1;                    /* the 32-byte report */
    if (c == 0xE0) {
        unsigned off = r[1], n = r[2];
        if (n > 29 || off + n > 64) { HX->rf_bad++; return; }
        for (unsigned i = 0; i < n; i++) HX->tun[off + i] = r[3 + i];
        return;
    }
    unsigned n = r[1];
    uint8_t sum = 0;
    if (n < 2 || n > 64) { HX->rf_bad++; return; }
    for (unsigned i = 0; i < n; i++) sum = (uint8_t)(sum + HX->tun[i]);
    if (sum != r[2]) { HX->rf_bad++; return; }
    for (unsigned i = n; i < 64; i++) HX->tun[i] = 0;
    HX->rf_exec++;
    uint8_t cmd = HX->tun[1];
    if (cmd == 0xD0 || cmd == 0xD1) hx_cmd(HX->tun);
    else if (cmd == 0xE5) music_cmd(HX->tun);
    for (unsigned i = 0; i < 64; i++) HX->tun[i] = 0;   /* a lost chunk must not mix with the next packet */
}

/* ---- usage page (home, right of the music page): Claude Code 5-hour and weekly limits ---- */
static uint32_t ug_left(uint32_t r)                 /* seconds left now */
{
    uint32_t el = (UI->ms - HX->ug_t) / TICKS_S;
    return el >= r ? 0 : r - el;
}
static char *dur(char *p, uint32_t s)               /* "2 sa 14 dk" / "3 g 4 sa" / "12 dk" */
{
    uint32_t d = s / 86400, h = s / 3600 % 24, m = s / 60 % 60;
    if (d) { p = num(p, (int)d, 1); p = sput(p, T(" g ", "d ")); p = num(p, (int)h, 1); return sput(p, T(" sa", "h")); }
    if (h) { p = num(p, (int)h, 1); p = sput(p, T(" sa ", "h ")); p = num(p, (int)m, 1); return sput(p, T(" dk", "m")); }
    p = num(p, (int)(m ? m : (s ? 1 : 0)), 1); return sput(p, T(" dk", "m"));
}
static uint16_t ug_col(int pc) { return pc >= 90 ? C_RED : pc >= 70 ? RGB(255, 184, 77) : C_ACC; }
static void ug_block(int y, const char *name, int known, int pc, uint32_t r)
{
    char b[24], *p;
    text(&f_body, 10, vc(&f_body, y + 7), name, C_TEXT, 0);
    if (!known) { text(&f_body, 117, vc(&f_body, y + 7), "-", C_DIM, 2); return; }
    uint32_t left = ug_left(r);
    if (r && !left) pc = 0;                         /* the window has reset since the host's last packet */
    p = num(b, pc, 1); sput(p, "%");
    text(&f_body, 117, vc(&f_body, y + 7), b, ug_col(pc), 2);
    rrect(10, y + 17, 117, y + 22, 3, C_CARD);
    int w = pc * 107 / 100; if (w > 2) rrect(10, y + 17, 10 + w, y + 22, 3, ug_col(pc));
    if (!r) return;                                 /* reset time unknown */
    p = sput(b, T("sıfırlanma ", "resets in "));
    if (left) dur(p, left); else sput(b, T("sıfırlandı", "has reset"));
    text(&f_small, 10, vc(&f_small, y + 31), b, C_DIM, 0);
}
static void usage_page(void)
{
    title("Claude Code");
    if (!ug_avail()) { text(&f_body, 64, vc(&f_body, 70), T("Veri yok", "No data"), C_DIM, 1); return; }
    ug_block(28, T("5 saatlik", "5-hour"), HX->ug_flags & 1, HX->p5, HX->r5);
    ug_block(74, T("Haftalık", "Weekly"), (HX->ug_flags >> 1) & 1, HX->p7, HX->r7);
    uint32_t age = (UI->ms - HX->ug_t) / TICKS_S;
    if (age > 1800) text(&f_small, 64, vc(&f_small, 121), T("veri eski", "data is old"), C_DIM, 1);
}
static void hx_tick(void)                           /* once a main loop from display_body */
{
    if (HX->magic != HX_MAGIC || !mu_ok()) return;
    /* music (1) <-> usage (2) keeps the overlay on, so the display loop sees no change: redraw here */
    if (MU->mpage != HX->pg_drawn) { HX->pg_drawn = MU->mpage; UI->dirty |= D_ALL; }
    if (MU->mpage != 2) return;
    uint32_t minute = (UI->ms - HX->ug_t) / (TICKS_S * 60);
    if (HX->ug_new || minute != HX->ug_drawn) { HX->ug_new = 0; HX->ug_drawn = minute; UI->dirty |= D_ALL; }
}
