/* Stock v1.10 + measurement only (no behaviour change): same counters and USB replies as the custom firmware,
   so `aula-rgb --latency / --wait / --perf / --status` read both the same way.
   - SysTick: count ticks (0.5 ms), then stock 0x7e00
   - LED IRQ scan block 0x6146: the exact stock logic (one column per tick, stop while a pass waits),
     plus a timestamp of the first raw change per column and of the finished pass
   - main loop 0x7ca: stock 0x390c, timed (pass period, wait of the finished pass)
   - key event 0x38ea: stock 0x362a, timed (first raw change -> key event)
   - USB 0x41ec: 04 E9 / EA / EC / E6 answered here, everything else stock 0x3fe0 */
#include <stdint.h>

#define ST ((st_t *)0x20006000)
#define ST_MAGIC 0x53544b31u
#define EV ((volatile uint8_t *)0x20000040)
#define S  ((volatile uint8_t *)0x20000150)
#define USBPKT ((volatile uint8_t *)0x2000131c)
#define SCAN_FLAG (*(volatile uint8_t *)0x20000042)
#define SCAN_COL  (*(volatile uint8_t *)0x20000185)
#define SCAN_BUF  ((volatile uint8_t *)0x2000136f)
#define DB_RAW    (*(volatile uint8_t *)0x20000052)
#define SYST_RVR (*(volatile uint32_t *)0xe000e014)
#define SYST_CVR (*(volatile uint32_t *)0xe000e018)

typedef struct {
    uint32_t magic;
    volatile uint32_t ms;
    uint8_t rawprev[16];
    uint32_t t_col[16];
    uint32_t t_pub, t_scan, scan_sum, scan_n, scan_avg, scan_max;
    uint32_t lat_sum, lat_n, lat_min, lat_max;
    uint16_t lat_hist[8];
    uint32_t wt_n, wt_sum, wt_max, wt_hist[10];
} st_t;

static void init(void)
{
    if (ST->magic == ST_MAGIC) return;
    uint8_t *p = (uint8_t *)ST;
    for (unsigned i = 0; i < sizeof(st_t); i++) p[i] = 0;
    ST->magic = ST_MAGIC;
}

void st_systick(void)
{
    if (ST->magic == ST_MAGIC) ST->ms++;
    ((void (*)(void))(0x7e00 | 1))();
}

static uint32_t now_us(void)
{
    uint32_t m, c, p;
    do { m = ST->ms; c = SYST_CVR; p = *(volatile uint32_t *)0xe000ed04 & (1u << 26); } while (m != ST->ms);
    uint32_t r = SYST_RVR + 1;
    if (p && c > r / 2) m++;
    return m * ((r * 43691u) >> 21) + (((r - 1 - c) * 43691u) >> 21);
}

/* LED timer IRQ: replaces 0x6146..0x6169 (same logic as stock) */
void st_scantick(void)
{
    if (SCAN_FLAG) return;
    int c = SCAN_COL; if (c > 14) c = 0;
    uint8_t v = (uint8_t)((uint32_t (*)(void))(0x3afc | 1))();
    SCAN_BUF[c] = v;
    if (ST->magic == ST_MAGIC && v != ST->rawprev[c]) { ST->rawprev[c] = v; if (!ST->t_col[c]) ST->t_col[c] = now_us() | 1; }
    if (++c >= 15) { c = 0; SCAN_FLAG = 1; if (ST->magic == ST_MAGIC) ST->t_pub = now_us(); }
    SCAN_COL = (uint8_t)c;
}

/* main loop: stock key matrix consumer 0x390c */
void st_scan(void)
{
    init();
    if (SCAN_FLAG) {
        uint32_t t = now_us();
        if (ST->t_scan) {
            uint32_t g = t - ST->t_scan;
            if (g > ST->scan_max) ST->scan_max = g;
            if (g < 100000) { ST->scan_sum += g; if (++ST->scan_n >= 512) { ST->scan_avg = ST->scan_sum / ST->scan_n; ST->scan_sum = ST->scan_n = 0; } }
        }
        ST->t_scan = t;
        if (ST->t_pub) {
            uint32_t w = t - ST->t_pub; ST->t_pub = 0;
            if (w < 1000000) {
                static const uint16_t edge[9] = { 250, 500, 750, 1000, 1500, 2000, 3000, 5000, 10000 };
                int b = 0; while (b < 9 && w >= edge[b]) b++;
                ST->wt_hist[b]++; ST->wt_n++; ST->wt_sum += w; if (w > ST->wt_max) ST->wt_max = w;
            }
        }
    }
    ((void (*)(void))(0x390c | 1))();
}

/* stock key event 0x362a */
void st_key(void)
{
    if (ST->magic == ST_MAGIC) {
        int c = EV[3] & 15;
        if (ST->t_col[c]) {
            uint32_t d = now_us() - ST->t_col[c];
            ST->t_col[c] = 0;
            if (EV[9] && d <= 200000) {
                ST->lat_sum += d; ST->lat_n++;
                if (!ST->lat_min || d < ST->lat_min) ST->lat_min = d;
                if (d > ST->lat_max) ST->lat_max = d;
                static const uint16_t edge[7] = { 1000, 2000, 3000, 5000, 8000, 12000, 20000 };
                int b = 0; while (b < 7 && d >= edge[b]) b++;
                ST->lat_hist[b]++;
            }
        }
    }
    ((void (*)(void))(0x362a | 1))();
}

static void put32(volatile uint8_t *o, uint32_t v) { for (int b = 0; b < 4; b++) o[b] = (uint8_t)(v >> (8 * b)); }
static uint32_t db_thr(void)
{
    uint8_t v = DB_RAW;
    switch (v) { case 1: return 3; case 3: return 7; case 4: return 9; case 5: return 11; default: return 5; }
}

int st_usbcmd(uint8_t cmd, uint16_t arg)
{
    if (cmd == 0xE9 || cmd == 0xEA || cmd == 0xEC || cmd == 0xE6) {
        init();
        int reset = USBPKT[4] == 0xA5;
        volatile uint8_t *o = USBPKT + 8;
        for (int i = 8; i < 64; i++) USBPKT[i] = 0;
        if (cmd == 0xE9) {                    /* minimal status: enough for flash_guard / aula-rgb --status */
            o[0] = 'F'; o[1] = '7'; o[2] = 1; o[3] = S[2]; o[4] = S[0]; o[13] = 20;
            const char *n = "STOCK+TEST"; for (int i = 0; n[i]; i++) o[14 + i] = (uint8_t)n[i];
        } else if (cmd == 0xEA) {
            o[0] = 'P'; o[1] = 'F'; o[2] = 2; o[3] = (uint8_t)db_thr(); o[4] = DB_RAW; o[7] = 1;
            put32(o + 8, ST->scan_avg); put32(o + 12, ST->scan_max); put32(o + 28, ST->ms); put32(o + 32, SYST_RVR);
            ST->scan_max = 0;
        } else if (cmd == 0xEC) {
            o[0] = 'L'; o[1] = 'T'; o[2] = 1; o[3] = 1; o[4] = (uint8_t)db_thr();
            uint32_t v[5] = { ST->lat_n, ST->lat_n ? ST->lat_sum / ST->lat_n : 0, ST->lat_min, ST->lat_max, ST->scan_avg };
            for (int i = 0; i < 5; i++) put32(o + 8 + i * 4, v[i]);
            for (int i = 0; i < 8; i++) { o[28 + i * 2] = (uint8_t)ST->lat_hist[i]; o[29 + i * 2] = (uint8_t)(ST->lat_hist[i] >> 8); }
            if (reset) { ST->lat_sum = ST->lat_n = ST->lat_min = ST->lat_max = 0; for (int i = 0; i < 8; i++) ST->lat_hist[i] = 0; }
        } else {
            o[0] = 'W'; o[1] = 'T';
            put32(o + 4, ST->wt_n); put32(o + 8, ST->wt_n ? ST->wt_sum / ST->wt_n : 0); put32(o + 12, ST->wt_max);
            for (int i = 0; i < 10; i++) put32(o + 16 + i * 4, ST->wt_hist[i]);
            if (reset) { ST->wt_n = ST->wt_sum = ST->wt_max = 0; for (int i = 0; i < 10; i++) ST->wt_hist[i] = 0; }
        }
        USBPKT[4] = 0;
        return 1;
    }
    return ((int (*)(uint8_t, uint16_t))(0x3fe0 | 1))(cmd, arg);
}
