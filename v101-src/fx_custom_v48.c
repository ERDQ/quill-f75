/* fx_custom.c - user-made modes that live in a flash data page, written over USB (no firmware flash needed).
 * Included by fx.c after fx_lib.c.
 *
 * Store: CSTORE (1 KB page), NCUST slots of 48 bytes:
 *   0  0xC5 = slot in use
 *   1  pattern (P_*)
 *   2  colour: 0 = palette gradient, 1 = rainbow, 2 = palette, moving through time
 *   3  speed  (64 = normal)            4 scale (64 = normal)
 *   5  flags: 1 reverse, 2 mirror x, 4 mirror y, 8 invert
 *   6  floor: background level for the light patterns (sparkle, rain, scanner, radar)
 *   7  key reaction: 0 none, 1 glow, 2 ripple, 3 rainbow burst
 *   8..19 palette: 4 x RGB             20..23 reserved
 *   24..47 name, UTF-8, 0 terminated
 * The page is written with the stock page writer 0x1eda (read 1 KB, change, erase, program), from the main loop.
 */
#define CSTORE 0x3e000u
#define NCUST 16
#define CSLOT 48
#define CS_SLOT(n) ((const volatile uint8_t *)(CSTORE + (n) * CSLOT))

enum { P_WAVE_X, P_WAVE_Y, P_DIAG, P_RINGS, P_SPIRAL, P_VORTEX, P_PLASMA, P_CLOUDS, P_FLAMES, P_KALEIDO,
       P_CHECKER, P_STRIPES, P_BREATHE, P_SOLID, P_RADAR, P_SCANNER, P_SPARKLE, P_RAIN, NPAT };

typedef struct {
    uint32_t magic;
    uint32_t tacc;                         /* own phase, speed applied */
    uint8_t  last_rip, slot, pend_slot, pend;
    uint8_t  k[NLED];                      /* key reaction level per LED */
    uint8_t  kh[NLED];                     /* key reaction hue */
    struct { uint8_t x, y, live, pad; uint16_t r; } rp[6];
    uint8_t  buf[CSLOT];                   /* slot waiting to be written */
} cust_t;
#define CS ((cust_t *)0x20007800)
#define CS_MAGIC 0x43555354u

static int cust_used(int n) { return n >= 0 && n < NCUST && CS_SLOT(n)[0] == 0xC5 && CS_SLOT(n)[1] < NPAT; }

static uint8_t pat_value(int pat, int x, int y, uint32_t t, int sc)
{
    switch (pat) {
    case P_WAVE_X:  return sin8(x * 12 * sc / 64 + t * 2);
    case P_WAVE_Y:  return sin8(y * 40 * sc / 64 + t * 2);
    case P_DIAG:    return sin8((x + y * 2) * 10 * sc / 64 + t * 2);
    case P_RINGS:   return sin8(cdist(x, y) * 5 * sc / 64 - t * 4);
    case P_SPIRAL:  return (uint8_t)(cang(x, y) + cdist(x, y) * 2 * sc / 64 - t * 2);
    case P_VORTEX:  return sin8(cang(x, y) * 2 + cdist(x, y) * 6 * sc / 64 - t * 4);
    case P_PLASMA:  return (uint8_t)((sin8(x * 20 * sc / 64 + t) + sin8(y * 40 * sc / 64 - t * 2) +
                                      sin8((x + y) * 12 * sc / 64 + t * 3) + sin8(cdist(x, y) * 8 - t)) >> 2);
    case P_CLOUDS:  return noise8(x * 60 * sc / 64 + t * 2, y * 60 * sc / 64 + t);
    case P_FLAMES: {
        uint8_t n = noise8(x * 80 * sc / 64, y * 80 * sc / 64 + t * 4);
        int v = n - (5 - y) * 30 + 60; return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    case P_KALEIDO: {
        int ax = x * 16 - 160, ay = y * 16 - 40; if (ax < 0) ax = -ax; if (ay < 0) ay = -ay;
        ax = ax * sc / 64; ay = ay * sc / 64;
        return (uint8_t)((sin8(ax * 2 + t) + sin8(ay * 4 - t * 2) + sin8(ax + ay + t * 3)) / 3);
    }
    case P_CHECKER: return (uint8_t)(((x + y) & 1) ? sin8(t * 2) : 255 - sin8(t * 2));
    case P_STRIPES: return (uint8_t)(((x * 16 * sc / 64 + y * 8 + t * 2) >> 5) * 64);
    case P_BREATHE: { uint8_t v = sin8(t * 2); return scale8(v, v); }
    case P_SOLID:   return 0;
    case P_RADAR: { uint8_t d = (uint8_t)(t * 3 - cang(x, y)); return d < 100 ? (uint8_t)(255 - d * 255 / 100) : 0; }
    case P_SCANNER: {
        int pos = tri8(t * 2) * 20 * 16 >> 8; uint8_t d = absd(x * 16, pos);
        int w = 48 * sc / 64 + 8; return d < w ? (uint8_t)(255 - d * 255 / w) : 0;
    }
    default: return 0;
    }
}
static int pat_is_light(int pat) { return pat >= P_RADAR; }   /* value = brightness, colour from position */

static void cust_step_state(int pat, uint32_t step, const volatile uint8_t *d)
{
    if (pat == P_SPARKLE) {
        for (int i = 0; i < NLED; i++) ST->a[i] = scale8(ST->a[i], 215);
        int n = 1 + (d[4] >> 6);
        for (int k = 0; k < n; k++) if (rnd() & 1) ST->a[rnd() % NLED] = 255;
    } else if (pat == P_RAIN) {
        for (int i = NLED - 1; i >= 0; i--) ST->a[i] = scale8(ST->a[i], 200);
        ST->h[0] = (uint8_t)(ST->h[0] + (step * d[3] >> 8) + 1);           /* fall timer */
        if (ST->h[0] >= 40) {
            ST->h[0] = 0;
            for (int i = NLED - 1; i >= W; i--) if (ST->a[i - W] > 200) ST->a[i] = 255;
            for (int i = 0; i < W; i++) ST->a[i] = (rnd() % 12) == 0 ? 255 : scale8(ST->a[i], 120);
        }
    }
}

static void cust_keys(int react, const volatile uint8_t *pal, uint32_t t, uint32_t step)
{
    while (CS->last_rip != ST->rip_next) {
        int led = ST->rip[CS->last_rip & (NRIP - 1)].led; CS->last_rip++;
        if (led >= NLED) continue;
        int lx = led % W, ly = led / W;
        if (react == 2) {
            for (int q = 0; q < 6; q++) if (!CS->rp[q].live) { CS->rp[q].x = (uint8_t)lx; CS->rp[q].y = (uint8_t)ly; CS->rp[q].r = 0; CS->rp[q].live = 1; break; }
        } else {
            for (int y = ly - 1; y <= ly + 1; y++)
                for (int x = lx - 1; x <= lx + 1; x++) {
                    if (x < 0 || x >= W || y < 0 || y >= ROWS) continue;
                    int i = y * W + x; uint8_t v = (x == lx && y == ly) ? 255 : (react == 3 ? 160 : 90);
                    if (v > CS->k[i]) { CS->k[i] = v; CS->kh[i] = (uint8_t)(t * 3 + (x - lx) * 20 + (y - ly) * 40); }
                }
        }
    }
    uint32_t c3 = pk(pal[9], pal[10], pal[11]);
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            uint32_t add = 0;
            if (react == 1 && CS->k[i]) add = pk(CS->k[i], CS->k[i], CS->k[i]);
            if (react == 3 && CS->k[i]) add = dim32(hue32(CS->kh[i]), CS->k[i]);
            if (react == 2)
                for (int q = 0; q < 6; q++) if (CS->rp[q].live) {
                    int r = CS->rp[q].r >> 4; uint8_t e = absd(dist8((x - CS->rp[q].x) * 16, (y - CS->rp[q].y) * 16), r);
                    if (e < 14) add = add32(add, dim32(c3, scale8((uint8_t)(255 - e * 18), (uint8_t)(r > 120 ? 0 : 255 - r * 2))));
                }
            if (add) { uint32_t c = add32(pk(R[i], G[i], B[i]), add); put(i, c, c >> 8, c >> 16); }
            CS->k[i] = scale8(CS->k[i], 232);
            POLL(i);
        }
    for (int q = 0; q < 6; q++) if (CS->rp[q].live && (CS->rp[q].r += (uint16_t)(step >> 1)) > 130 * 16) CS->rp[q].live = 0;
}

static void cust_draw(int n, uint32_t step)
{
    if (CS->magic != CS_MAGIC || CS->slot != n) {
        uint8_t *b = (uint8_t *)CS; uint8_t pend = CS->magic == CS_MAGIC ? CS->pend : 0, ps = CS->pend_slot;
        uint8_t keep[CSLOT]; for (int k = 0; k < CSLOT; k++) keep[k] = CS->buf[k];
        for (unsigned k = 0; k < sizeof(cust_t); k++) b[k] = 0;
        CS->magic = CS_MAGIC; CS->slot = (uint8_t)n; CS->last_rip = ST->rip_next;
        CS->pend = pend; CS->pend_slot = ps; for (int k = 0; k < CSLOT; k++) CS->buf[k] = keep[k];
    }
    if (!cust_used(n)) { clear(); return; }
    const volatile uint8_t *d = CS_SLOT(n), *pal = d + 8;
    int pat = d[1], cm = d[2], sc = d[4] ? d[4] : 64, fl = d[5], floor = d[6];
    CS->tacc += step * (d[3] ? d[3] : 64) >> 6;
    uint32_t t = CS->tacc >> 8;
    if (fl & 1) t = (uint32_t)-(int32_t)t;
    cust_step_state(pat, step, d);
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            int xx = (fl & 2) && x > 10 ? 20 - x : x, yy = (fl & 4) && y > 2 ? 5 - y : y;
            uint8_t v = pat == P_SPARKLE || pat == P_RAIN ? ST->a[i] : pat_value(pat, xx, yy, t, sc);
            if (fl & 8) v = 255 - v;
            uint32_t c;
            if (pat_is_light(pat)) {
                uint8_t pos = (uint8_t)(xx * 8 + t / 2);
                c = cm == 1 ? hue32(pos) : grad((const uint8_t *)pal, cm == 2 ? tri8(t) : tri8(pos));
                c = dim32(c, qadd8(floor, scale8(v, (uint8_t)(255 - floor))));
            } else if (pat == P_SOLID) {
                c = cm == 1 ? hue32((uint8_t)t) : grad((const uint8_t *)pal, cm == 2 ? tri8(t) : 0);
            } else {
                c = cm == 1 ? hue32(v) : grad((const uint8_t *)pal, cm == 2 ? tri8(v + t) : v);
            }
            out(i, c); POLL(i);
        }
    if (d[7]) cust_keys(d[7], pal, t, step);
}

/* USB: queue a slot write (applied in the main loop by cust_service) */
static int cust_queue(int slot, const volatile uint8_t *src)
{
    if (slot < 0 || slot >= NCUST) return 0;
    if (CS->magic != CS_MAGIC) { uint8_t *b = (uint8_t *)CS; for (unsigned k = 0; k < sizeof(cust_t); k++) b[k] = 0; CS->magic = CS_MAGIC; CS->slot = 0xff; }
    for (int k = 0; k < CSLOT; k++) CS->buf[k] = src[k];
    CS->pend_slot = (uint8_t)slot; CS->pend = 1;
    return 1;
}
static void cust_service(void)
{
    if (CS->magic != CS_MAGIC || !CS->pend) return;
    int s = CS->pend_slot; CS->pend = 0;
    int same = 1;
    for (int k = 0; k < CSLOT; k++) if (CS_SLOT(s)[k] != CS->buf[k]) { same = 0; break; }
    if (!same) {
        uint8_t b[CSLOT]; for (int k = 0; k < CSLOT; k++) b[k] = CS->buf[k];
        ((void (*)(uint32_t, const uint8_t *, int, int))(0x1eda | 1))(CSTORE, b, s * CSLOT, CSLOT);
    }
    CS->slot = 0xff;                         /* redraw from the new data */
}
