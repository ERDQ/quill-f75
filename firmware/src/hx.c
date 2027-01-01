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
#define FW_VERSION "105e-s16\0\0\0"                /* p8f: shown by aulad / Quickshell; max 11 chars */
#define HX_MAGIC 0x48583034u                       /* v75: bump whenever hx_t grows (new fields were never zeroed) */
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
    uint8_t set_mask, set_v[8];                     /* v67: 04 D2 changes waiting for the main loop */
    uint8_t conn_pend;                              /* v67: screen menu choice + 1 waiting to be saved (0 = none) */
    uint32_t conn_t;
    uint8_t ring[8][7];                             /* v68: first bytes of the last 2.4G frames: sum ok, f[1..6] */
    uint8_t rpos;
    /* r6: the v71 raw receive log xlog[4][44] is gone: with it hx_t was 0x19c bytes and ran over LT (0x20006f00) and
       E2E (0x20006f80). On 2.4G every long radio buffer landed in LT, LT->qn (a lighting save is waiting) became
       non-zero and lt_service wrote 20 bytes of radio data to flash page 0x8000, an erase each time. */
    uint32_t xcount, xfound, xmoved;                /* buffers longer than 12 bytes, with a frame, frame moved */
    uint32_t led_glued;                             /* r6: Caps / lock states taken from glued status messages */
    /* v74: 2.4G key latency = key report built (fx_after_key) -> handed to the radio module by stock 0x45e4 */
    uint32_t rk_t, rk_n, rk_sum, rk_max, rk_fast, rk_busy;
    uint16_t rk_hist[6];                            /* <0.25, 0.25-0.5, 0.5-1, 1-2, 2-5, >=5 ms */
    uint8_t scan_wl;                                /* p8f: scan mode + 1 to bring back when the cable returns (0 = none) */
} hx_t;
_Static_assert(sizeof(hx_t) <= 0x100, "hx_t runs into LT");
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

/* ---- v67: connection without the slide switch (also for a broken lever) ----
   Stock reads the switch in two places: at boot (0x2024, pins sampled until stable) and in its poll 0x20a4, which on
   a change does the whole USB / BT / 2.4G hand-over itself. Both pin reads now come from fx_sw: the saved choice
   (0x906a: F1 cable, F2 Bluetooth, F3 2.4G, anything else = the switch) or else the real pins. Bits as stock:
   bit0 = 2.4G (P0.10 low), bit1 = BT (P2.2 low), none = cable. No RAM is used: it runs before our init. */
#define SAVED_CONN (*(const volatile uint8_t *)0x906a)
static int conn_saved(void) { uint8_t b = SAVED_CONN; return b >= 0xF1 && b <= 0xF4 ? b - 0xF0 : 0; }
/* p8f: 'Auto' (F4): cable when USB power is present, else 2.4G. Stock's charge detect 0x2184 reads the same pin:
   P2.17 low = cable plugged in (it sets 0x20000059 from it). Read raw here; stock poll 0x20a4 debounces 20 polls. */
static int cable_in(void) { return !(*(volatile uint32_t *)0x40046000 & (1u << 17)); }
static uint32_t sw_pins(void)
{
    uint32_t r = 0;
    if (!(*(volatile uint32_t *)0x40044000 & (1u << 10))) r |= 1;
    if (!(*(volatile uint32_t *)0x40046000 & (1u << 2))) r |= 2;
    return r;
}
__attribute__((used)) uint32_t fx_sw(void)
{
    int c = conn_saved();
    if (c == 4) return cable_in() ? 0 : 1;
    return c == 1 ? 0 : c == 2 ? 2 : c == 3 ? 1 : sw_pins();
}
static void conn_save(int c)                        /* 0 switch, 1 cable, 2 BT, 3 2.4G, 4 auto (p8f) */
{
    uint8_t b = c >= 1 && c <= 4 ? (uint8_t)(0xF0 + c) : 0x00;
    if (SAVED_CONN != b) fx_flashw(0x9000, &b, 0x6a, 1);
}
static const char *conn_name(int c)
{
    return c == 1 ? T("Kablo", "Cable") : c == 2 ? "Bluetooth" : c == 3 ? "2.4G" : c == 4 ? T("Otomatik", "Auto") : "Switch";
}
static int conn_shown(void) { return HX->magic == HX_MAGIC && HX->conn_pend ? HX->conn_pend - 1 : conn_saved(); }
static int conn_pending(void) { return HX->magic == HX_MAGIC ? HX->conn_pend : 0; }
static void conn_press(void)                        /* screen menu: each press = next choice, saved 1.5 s later */
{
    hx_init();
    HX->conn_pend = (uint8_t)((conn_shown() + 1) % 5 + 1);
    HX->conn_t = UI->ms;
    UI->dirty = D_ALL;
}

/* ---- v67: 04 D2 settings (Quickshell / aulad menu) ----
   04 D2 mask: [4] bits of the fields to change, values at [8..]:
     bit0 [8] debounce threshold 1..30 (1 = instant)   bit1 [9] SOCD 0/1   bit2 [10] rapid trigger 0..6
     bit3 [11] music card 0/1   bit4 [12] brightness 0..5   bit5 [13] speed 0..5   bit6 latency test reset
     bit7 [15] connection 0 switch, 1 cable, 2 Bluetooth, 3 2.4G, 4 auto (cable if plugged in, else 2.4G)
   v98: [5] second mask: bit0 [16] scan speed 0 = 4 kHz, 1 = 8 kHz with LEDs, 2 = 12 kHz LEDs off (not saved),
     v106: 3 = 16 kHz LEDs off (lean tick from RAM, not saved)
   reply [8..]: 'S' 'T' 1 debounce socd rt music brightness speed, [17..18] scan pass us (debounce in ms), [19] pending,
     [20] connection choice, [21] connection now (0 cable, 1 BT, 2 2.4G), [22] switch position (fx_sw bits),
     [23] scan speed (v98)
   The changes are made in the main loop (flash writes, stock brightness / speed code), so a read right after a
   write can still show the old values: [19] = changes still waiting. */
#define BRIGHT (*(volatile uint8_t *)0x20000161)
#define SPEED  (*(volatile uint8_t *)0x20000163)
static void set_report(volatile uint8_t *o)
{
    o[0] = 'S'; o[1] = 'T'; o[2] = 1;
    o[3] = (uint8_t)db_thr(); o[4] = UI->socd; o[5] = UI->rt; o[6] = (uint8_t)fbar_enabled();   /* v105e: F-key song */
    o[7] = BRIGHT; o[8] = SPEED; o[9] = (uint8_t)UI->scan_avg; o[10] = (uint8_t)(UI->scan_avg >> 8);
    o[11] = HX->set_mask;
    o[12] = (uint8_t)conn_shown(); o[13] = *(volatile uint8_t *)0x200000e6; o[14] = (uint8_t)sw_pins();
    o[15] = (uint8_t)scan_mode();
    for (int i = 0; i < 11; i++) o[16 + i] = (uint8_t)FW_VERSION[i];   /* p8f: [24..34] firmware version, NUL padded (fits the 2.4G reply) */
}
static void set_cmd(volatile uint8_t *pk)
{
    hx_init(); ui_init();
    uint8_t m = pk[4];
    for (int i = 0; i < 7; i++) if (m & (1 << i)) HX->set_v[i] = pk[8 + i];
    if (m & 0x80) HX->set_v[7] = pk[15];
    HX->set_mask |= m;
    if (pk[5] & 1) scan_mode_set(pk[16]);           /* v98: at once, no flash write */
    for (int i = 4; i < 64; i++) pk[i] = 0;
    set_report(pk + 8);
}
static void db_set(int v)
{
    if (v < DB_LO || v > DB_MAX) return;
    uint8_t b = (uint8_t)(0x80 | v);
    if (*(volatile uint8_t *)0x9008 != b) fx_flashw(0x9000, &b, 8, 1);   /* same as the screen menu */
    DB_RAW = b;
    if (UI->dbm == 2) UI->dbv = (uint8_t)v;
}
/* v72: every IRQ ran at priority 0, so the UART (radio module, IRQ8, 115200 baud = a byte every 87 us) waited
   behind the LED / key-scan IRQ19 (~250 us with our scan) and lost bytes: 2.4G frames came in 28-30 bytes long.
   Now every IRQ and SysTick sit one level lower (0x40) - their order among themselves is unchanged - and only the
   short UART handler (IRQ8) stays at 0, so it can cut in. Cortex-M0: word access only. */
#define NVIC_IPR(i) (*(volatile uint32_t *)(0xe000e400 + 4 * (i)))
#define SCB_SHPR3 (*(volatile uint32_t *)0xe000ed20)
/* v104 lat 4 (04 DE D5 bit 1): USB (IRQ1) one level under the key scan / LED rows (IRQ19, 0x40), so a scan tick
   never waits for the USB handler; bit 3 also puts every other interrupt and SysTick under USB (0xc0). UART stays 0.
   Both off: the v72 table above. Checked every main loop, so switching takes effect at once. */
static void irq_prio(void)
{
    int f = lt_on(LT_PRIO), f2 = f && lt_on(LT_PRIO2);
    uint32_t b = f2 ? 0xc0u : 0x40u, u = f ? 0x80u : 0x40u;
    if (*(volatile uint32_t *)0x20004500 == 0x51353035u) u = 0;   /* p8m: bulk probe running (Q5->on): USB above the scan IRQ */
    if (LN->go == LN_GO) u = 0;   /* p9c: 16 kHz fast path: the tick must never cut into the USB handler (it sends reports) */
    if (*(volatile uint32_t *)0x20004200 == 0x484f5432u && u > 0x40u) u = 0x40u;     /* s5: the RAM key path sends reports from the tick at 8 kHz too */
    uint32_t all = b * 0x01010101u;
    uint32_t i0 = (all & ~0x0000ff00u) | u << 8;                 /* IRQ1 = USB */
    uint32_t i2 = all & ~0x000000ffu;                            /* IRQ8 = UART: 0 */
    uint32_t i4 = (all & ~0xff000000u) | 0x40u << 24;            /* IRQ19 = LED rows + key scan */
    if (NVIC_IPR(0) == i0 && NVIC_IPR(2) == i2 && NVIC_IPR(4) == i4 && (SCB_SHPR3 >> 24) == b) return;
    for (int i = 0; i < 8; i++) NVIC_IPR(i) = i == 0 ? i0 : i == 2 ? i2 : i == 4 ? i4 : all;
    SCB_SHPR3 = (SCB_SHPR3 & 0x00ffffffu) | b << 24;            /* SysTick */
}
/* p8f: 8 kHz / 12 kHz scan only on the cable. On 2.4G / BT the radio link is far slower than 4 kHz anyway, and the
   fast RAM scan (flash accelerator off, IRQ 60-75 %) starved the main loop: the radio module's Caps Lock state
   messages were missed, so the Caps LED went wrong. Wireless -> back to 4 kHz and remember the choice; cable ->
   restore it. A fast mode chosen while wireless is remembered the same way. */
static void scan_conn(void)
{
    hx_init();
    if (CONN != 0) { int m = scan_mode(); if (m) { HX->scan_wl = (uint8_t)(m + 1); scan_mode_set(0); } }
    else if (HX->scan_wl) { int m = HX->scan_wl - 1; HX->scan_wl = 0; scan_mode_set(m); }
}
static void ram_auto(void);                              /* s9, ui.c */
static void hx_service(void)                        /* main loop (fx_menutask) */
{
    irq_prio();
    lt_service();                                   /* v104 lat 5: the held lighting save */
    scan_conn();
    ram_auto();                                          /* s9 */
    LN->hb = UI->ms;                                /* p8i: main loop heartbeat for the 16 kHz watchdog feed */
    if (HX->magic != HX_MAGIC) return;
    if (HX->conn_pend && UI->ms - HX->conn_t > 3000u) { conn_save(HX->conn_pend - 1); HX->conn_pend = 0; UI->dirty = D_ALL; }
    if (!HX->set_mask) return;
    uint8_t m = HX->set_mask; HX->set_mask = 0;
    uint8_t *v = HX->set_v;
    if (m & 1) db_set(v[0]);
    if (m & 2) set_socd(v[1] != 0);
    if (m & 4) set_rt(v[2] <= 6 ? v[2] : 0);
    if (m & 8) set_mus(v[3] != 0);
    if ((m & 16) && v[4] <= 5) { BRIGHT = v[4]; MENU8(0xa) = v[4]; ((void (*)(void))(0xb000 | 1))(); }
    if ((m & 32) && v[5] <= 5) { SPEED = v[5]; MENU8(0xb) = v[5]; S[4] = 1; }
    if (m & 64) lat_reset();
    if ((m & 128) && v[7] <= 4) { HX->conn_pend = 0; conn_save(v[7]); }
    if (m & 48) ((void (*)(void))(0xded4 | 1))();   /* stock: save the lighting settings */
    UI->dirty = D_ALL;
}

static void hx_cmd(volatile uint8_t *pk)
{
    hx_init();
    uint8_t cmd = pk[1];
    int ok = 1;
    if (cmd == 0xD2) { set_cmd(pk); return; }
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
static void tun_run(volatile uint8_t *pk)            /* a whole cable-style packet that came over the radio */
{
    uint8_t cmd = pk[1];
    HX->rf_exec++;
    if (cmd == 0xD0 || cmd == 0xD1 || cmd == 0xD2) hx_cmd(pk);
    else if (cmd == 0xE5) music_cmd(pk);
    else if (cmd == 0xE8) {                         /* v74: read 27 bytes of RAM / flash over the radio */
        uint32_t a = pk[4] | pk[5] << 8 | pk[6] << 16 | (uint32_t)pk[7] << 24;
        int ok = (a >= 0x20000000u && a + 27 <= 0x20008000u) || a + 27 <= 0x40000u;
        for (int i = 0; i < 27; i++) pk[8 + i] = ok ? *(volatile uint8_t *)(a + i) : 0;
    }
}
/* v68: the receiver only forwards report types it knows (E0 / E1 never arrived). The tunnel now rides in an LED
   report: 05 TAG ..., a sub-command stock does not use (stock 05 10 = preset). Legacy E0 / E1 still accepted.
     05 E0 off len data[<=26] .. sum   chunk into the buffer        05 E1 n sum          run the buffer
     05 E2 packet[0..27] .. sum        run these bytes as a packet (D0 / D1 / D2 fit in one report) */
/* v71: stock 0x45e4 takes a radio buffer only when it is exactly 34 bytes (0x81 + report + sum) or 3/6/9/12 bytes
   (status messages); any other length is dropped (cmp r0,#0x22 at 0x4aea). The radio module glues status messages
   to the frame, so the length is often 37 and the frame was lost. Patched there: bl fx_rxlen (keeps r1); b 0x4b50.
   Every length then reaches the 2.4G dispatch; a frame found anywhere in the buffer is moved to the start. */
#define RX_LEN ((volatile uint8_t *)0x20000277)
static void fx_rxlen_c(void)
{
    hx_init();
    unsigned n = *RX_LEN;
    volatile uint8_t *f = RF_FRAME;
    int at = -1;
    if (n > 64) n = 64;
    for (unsigned k = 0; k + 34 <= n && at < 0; k++) {
        if (f[k] != 0x81) continue;
        uint8_t t = 0;
        for (int i = 0; i < 33; i++) t = (uint8_t)(t + f[k + i]);
        if (t == f[k + 33]) at = (int)k;
    }
    if (n > 12) HX->xcount++;
    if (at >= 0) HX->xfound++;
    if (at > 0) { for (int i = 0; i < 34; i++) f[i] = f[at + i]; HX->xmoved++; }
}
/* r6: Caps Lock over 2.4G. The radio module reports the host's lock state once per change as a 3-byte status message
   5A <leds> <sum>. Stock handles only the last message of a buffer (6 / 9 / 12 bytes: it drops the first ones) and
   fx_rxlen drops what is glued to a 34-byte frame, so a Caps change could get lost and the light stayed wrong until
   the next one. Before stock 0x45e4 looks at a waiting buffer (0x2000027a), walk it from the start: whole status
   messages and whole frames only, stop at anything else, and take every 5A state (the last one wins, as in stock:
   0x4a3e, values 0..7 to 0x20001308). The buffer itself is not changed. */
#define RX_READY (*(volatile uint8_t *)0x2000027a)
#define RF_LEDS  (*(volatile uint8_t *)0x20001308)
static void rf_leds(void)
{
    unsigned n = *RX_LEN, k = 0;
    if (!RX_READY || n <= 3 || CONN != 2) return;
    if (n > 64) n = 64;
    volatile uint8_t *f = RF_FRAME;
    while (k + 3 <= n) {
        if (f[k] == 0x81) {
            uint8_t t = 0;
            if (k + 34 > n) return;
            for (int i = 0; i < 33; i++) t = (uint8_t)(t + f[k + i]);
            if (t != f[k + 33]) return;
            k += 34;
            continue;
        }
        if ((uint8_t)(f[k] + f[k + 1]) != f[k + 2] && !(f[k] == 0x61 && f[k + 1] == 0x0d && f[k + 2] == 0x0a)) return;
        if (f[k] == 0x5a && f[k + 1] < 8) { RF_LEDS = f[k + 1]; HX->led_glued++; }
        k += 3;
    }
}
/* the stock code after the patch needs r1 = 0x20000277: a 64-bit return value comes back in r0:r1 */
__attribute__((used)) uint64_t fx_rxlen(void)
{
    fx_rxlen_c();
    return (uint64_t)0x20000277u << 32;
}

/* v69: answer like stock 0x5862 does for every report it takes: the report is kept at 0x200014b5 (read by the
   ack choice after the call, 0x4b66), the reply buffer 0x20001495 = its first 3 bytes, zeros, sum of 0..30 at 31,
   and 0x2000014e = 1 sends it back through the radio. The host waits for these 3 bytes (like the vendor app). */
static void rf_reply(volatile uint8_t *r)
{
    volatile uint8_t *last = (volatile uint8_t *)0x200014b5, *rep = (volatile uint8_t *)0x20001495;
    /* v73: echo the whole report, so the host can tell this chunk's answer from a late one of an earlier
       packet's chunk at the same offset (only 05 E0 off was echoed before) */
    for (int i = 0; i < 32; i++) { last[i] = r[i]; rep[i] = i < 31 ? r[i] : 0; }
    uint8_t s = 0;
    for (int i = 0; i < 31; i++) s = (uint8_t)(s + rep[i]);
    rep[31] = s;
    *(volatile uint8_t *)0x2000014e = 1;
}
void fx_rf(void)
{
    hx_init();
    volatile uint8_t *f = RF_FRAME;
    /* v70: the radio module sometimes glues a 3-byte status message in front of the frame (seen: 74 0D 81 ...,
       77 0A 81 ...), so look for 81 + a good sum at the first few offsets */
    int at = -1;
    for (int k = 0; k < 4 && at < 0; k++) {
        if (f[k] != 0x81) continue;
        uint8_t t = 0;
        for (int i = 0; i < 33; i++) t = (uint8_t)(t + f[k + i]);
        if (t == f[k + 33]) at = k;
    }
    uint8_t *g = HX->ring[HX->rpos++ & 7];
    g[0] = (uint8_t)(at + 1); for (int i = 1; i < 7; i++) g[i] = f[i - 1];
    if (at > 0) f += at;                            /* stock reads 0x200025b8 itself: give it the frame too */
    if (at > 0) for (int i = 0; i < 34; i++) RF_FRAME[i] = f[i];
    if (at > 0) f = RF_FRAME;
    uint8_t s = 0;
    for (int i = 0; i < 33; i++) s = (uint8_t)(s + f[i]);
    volatile uint8_t *r = f + 1;                    /* the 32-byte report */
    int k = 0;                                      /* offset of TAG in the report */
    if (f[0] == 0x81 && (r[0] == 0xE0 || r[0] == 0xE1)) k = 0;
    else if (f[0] == 0x81 && r[0] == 0x05 && r[1] >= 0xE0 && r[1] <= 0xE2) k = 1;
    else { HX->rf_other++; ((void (*)(void))(0x5862 | 1))(); return; }
    HX->rf_frames++;
    if (s != f[33]) { HX->rf_bad++; return; }
    rf_reply(r);
    uint8_t tag = r[k];
    volatile uint8_t *a = r + k + 1;                /* arguments */
    unsigned room = 31 - (k + 3);                   /* data bytes a chunk can carry (byte 31 = sum) */
    if (tag == 0xE2) {
        uint8_t pk[64];
        unsigned n = 31 - (k + 1);
        for (unsigned i = 0; i < 64; i++) pk[i] = i < n ? a[i] : 0;
        tun_run(pk);
        /* v73: the answer goes back too: reply = 05 E2 04, the command (pk[1]), then its reply bytes pk[8..34]
           (D2: 'S' 'T' 1 + settings, read by aulad over the radio) */
        volatile uint8_t *rep = (volatile uint8_t *)0x20001495;
        rep[3] = pk[1];
        for (int i = 0; i < 27; i++) rep[4 + i] = pk[8 + i];
        uint8_t t = 0;
        for (int i = 0; i < 31; i++) t = (uint8_t)(t + rep[i]);
        rep[31] = t;
        return;
    }
    if (tag == 0xE0) {
        unsigned off = a[0], n = a[1];
        if (n > room || off + n > 64) { HX->rf_bad++; return; }
        for (unsigned i = 0; i < n; i++) HX->tun[off + i] = a[2 + i];
        return;
    }
    unsigned n = a[0];
    uint8_t sum = 0;
    if (n < 2 || n > 64) { HX->rf_bad++; return; }
    for (unsigned i = 0; i < n; i++) sum = (uint8_t)(sum + HX->tun[i]);
    if (sum != a[1]) { HX->rf_bad++; return; }
    for (unsigned i = n; i < 64; i++) HX->tun[i] = 0;
    tun_run(HX->tun);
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
