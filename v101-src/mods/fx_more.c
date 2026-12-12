/* fx_more.c - extra light modes ("mods" set). Included by fx.c only when MORE_MODES is defined.
 * Written from scratch. Same output as the other effects: put() into R/G/B (index = row * W + col).
 *
 * more_draw(n, p, step): n = effect number inside this file (0 .. NMORE-1)
 *   p    = phase, 256 per animation cycle at the current speed setting (keeps counting up)
 *   step = phase units this frame (speed setting), 1/256 of p
 * Everything this file keeps between frames lives in MS (RAM 0x20007400, unused by stock and by ST/UI) or in
 * ST->a / ST->h (per-LED scratch, cleared on every mode change by fx.c).
 */

#define NPART 16
typedef struct {
    uint32_t magic;
    uint8_t  mode;                               /* effect the particles below belong to */
    uint8_t  last_rip;                           /* ST->rip_next seen: new key presses = difference */
    uint16_t rate;                               /* typing speed meter */
    int16_t  px[NPART], py[NPART];               /* particles, 1/64 key */
    int16_t  vx[NPART], vy[NPART];               /* 1/64 key per frame at normal speed */
    uint8_t  ph[NPART], pl[NPART];               /* hue, life / level */
    uint8_t  life[ROWS * W], nxt[ROWS * W];      /* game of life: age of each cell (0 = dead) */
    uint16_t gen, hist[4];
    uint8_t  sx[48], sy[48];                     /* snake body, head at shead */
    uint8_t  slen, shead, sdir, stimer;
    struct { uint8_t x, y, hue, live; uint16_t r; } ring[6];
    struct { uint8_t x, y, hue, live; uint16_t age; } cross[6];
    uint8_t  timer;
} more_t;
#define MS ((more_t *)0x20007400)
#define MS_MAGIC 0x4D4F5245u

/* ---------- helpers ---------- */
static uint32_t pk(uint32_t r, uint32_t g, uint32_t b) { return (r & 255) | (g & 255) << 8 | (b & 255) << 16; }
static uint32_t dim32(uint32_t c, uint8_t l) { return pk(scale8(c, l), scale8(c >> 8, l), scale8(c >> 16, l)); }
static uint32_t add32(uint32_t a, uint32_t b)
{
    return pk(qadd8(a & 255, b & 255), qadd8(a >> 8 & 255, b >> 8 & 255), qadd8(a >> 16 & 255, b >> 16 & 255));
}
static uint32_t mix32(uint32_t a, uint32_t b, uint8_t w)
{
    return pk(blend8(a, b, w), blend8(a >> 8, b >> 8, w), blend8(a >> 16, b >> 16, w));
}
static uint32_t hue32(uint8_t hh)
{
    uint32_t x = hh * 6u; uint8_t s = x >> 8, f = (uint8_t)x, q = 255 - f;
    switch (s) {
    case 0: return pk(255, f, 0);
    case 1: return pk(q, 255, 0);
    case 2: return pk(0, 255, f);
    case 3: return pk(0, q, 255);
    case 4: return pk(f, 0, 255);
    default: return pk(255, 0, q);
    }
}
static uint32_t grad(const uint8_t *c, uint8_t t)       /* 4-stop palette, t 0..255 */
{
    uint32_t u = t * 3u; int s = u >> 8; uint8_t f = (uint8_t)u;
    const uint8_t *a = c + s * 3;
    return pk(blend8(a[0], a[3], f), blend8(a[1], a[4], f), blend8(a[2], a[5], f));
}
static uint8_t h2(int x, int y)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (uint8_t)(h >> 24);
}
static uint8_t ease(uint8_t f) { uint32_t v = (uint32_t)f * f * (768u - 2u * f) >> 16; return v > 255 ? 255 : (uint8_t)v; }
static uint8_t noise8(uint32_t x, uint32_t y)            /* value noise, 256 units per cell */
{
    int xi = (int)(x >> 8), yi = (int)(y >> 8); uint8_t fx = ease((uint8_t)x), fy = ease((uint8_t)y);
    uint8_t a = blend8(h2(xi, yi), h2(xi + 1, yi), fx), b = blend8(h2(xi, yi + 1), h2(xi + 1, yi + 1), fx);
    return blend8(a, b, fy);
}
static uint8_t atan8(int dx, int dy)                     /* angle 0..255 (linear per octant) */
{
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (!ax && !ay) return 0;
    int a = ax >= ay ? ay * 32 / ax : 64 - ax * 32 / ay;
    if (dx < 0) a = 128 - a;
    if (dy < 0) a = 256 - a;
    return (uint8_t)a;
}
static uint8_t tri8(uint32_t p) { p &= 255; return (uint8_t)(p < 128 ? p * 2 : (255 - p) * 2); }
static uint8_t absd(int a, int b) { int d = a - b; if (d < 0) d = -d; return d > 255 ? 255 : (uint8_t)d; }
static void out(int i, uint32_t c) { put(i, c & 255, c >> 8 & 255, c >> 16 & 255); }
/* distance from the board centre (col 10, row 2.5) in 1/16 key */
static uint8_t cdist(int x, int y) { return dist8(x * 16 - 160, y * 16 - 40); }
static uint8_t cang(int x, int y) { return atan8(x * 16 - 160, (y * 16 - 40) * 2); }

/* ---------- per-pixel modes: colour = f(col, row, phase) ---------- */
typedef uint32_t (*shader_t)(int x, int y, uint32_t p);

static uint32_t s_rainbow_wave(int x, int y, uint32_t p) { (void)y; return hue32((uint8_t)(x * 12 + p * 2)); }
static uint32_t s_rainbow_rise(int x, int y, uint32_t p) { (void)x; return hue32((uint8_t)(y * 36 + p * 2)); }
static uint32_t s_rainbow_diag(int x, int y, uint32_t p) { return hue32((uint8_t)((x + y) * 10 - p * 2)); }
static uint32_t s_spiral(int x, int y, uint32_t p) { return hue32((uint8_t)(cang(x, y) + cdist(x, y) * 2 - p * 2)); }
static uint32_t s_vortex(int x, int y, uint32_t p)
{
    uint8_t d = cdist(x, y), v = sin8(cang(x, y) * 2 + d * 6 - p * 4);
    return dim32(hue32((uint8_t)(d * 3 + p)), qadd8(25, scale8(v, 230)));
}
static uint32_t s_cycle(int x, int y, uint32_t p) { (void)x; (void)y; return hue32((uint8_t)p); }
static uint32_t s_breathe(int x, int y, uint32_t p)
{
    (void)x; (void)y; uint8_t v = sin8(p * 2); v = scale8(v, v);
    return dim32(hue32((uint8_t)(p >> 2)), qadd8(12, v));
}
static uint32_t s_radar(int x, int y, uint32_t p)
{
    uint8_t d = (uint8_t)(p * 3 - cang(x, y));          /* angle behind the beam */
    uint8_t l = d < 100 ? (uint8_t)(255 - d * 255 / 100) : 0;
    uint8_t ring = cdist(x, y) > 150 ? 30 : 6;
    return pk(scale8(l, 40), qadd8(ring, l), scale8(l, 90));
}
static uint32_t s_rings(int x, int y, uint32_t p)
{
    return dim32(hue32((uint8_t)(p / 2 + cdist(x, y))), sin8(cdist(x, y) * 5 - p * 4));
}
static uint32_t s_tunnel(int x, int y, uint32_t p)
{
    uint8_t d = cdist(x, y);
    return dim32(hue32((uint8_t)(d * 6 - p * 3)), (uint8_t)(128 + (sin8(d * 10 - p * 6) >> 1)));
}
static const uint8_t PAL_CYBER[12] = { 5, 0, 40, 160, 0, 200, 0, 200, 255, 230, 240, 255 };
static uint32_t s_plasma_bloom(int x, int y, uint32_t p)
{
    uint32_t v = sin8(x * 20 + p) + sin8(y * 40 - p * 2) + sin8((x + y) * 12 + p * 3) + sin8(cdist(x, y) * 8 - p);
    return grad(PAL_CYBER, (uint8_t)(v >> 2));
}
static uint32_t s_neon_waves(int x, int y, uint32_t p)
{
    int y1 = sin8(x * 12 + p * 2) * 5 >> 8, y2 = sin8(x * 9 - p * 3 + 90) * 5 >> 8;
    uint8_t a = y == y1 ? 255 : (y - y1 == 1 || y1 - y == 1) ? 50 : 0;
    uint8_t b = y == y2 ? 255 : (y - y2 == 1 || y2 - y == 1) ? 50 : 0;
    return add32(pk(a, scale8(a, 20), scale8(a, 160)), pk(0, scale8(b, 220), b));
}
static uint32_t s_synthwave(int x, int y, uint32_t p)
{
    static const uint8_t sky[12] = { 255, 120, 20, 230, 30, 120, 90, 0, 120, 20, 0, 50 };
    uint32_t c = grad(sky, (uint8_t)(y * 51));
    if (y >= 3) {                                        /* grid floor: rows come towards you */
        c = pk(15, 0, 30);
        if (((y * 64 + p * 4) & 255) < 70) c = pk(255, 0, 200);
        if ((x + 1) % 4 == 0) c = add32(c, pk(0, 120, 200));
    } else if (y == 2 && x >= 8 && x <= 12) c = pk(255, 160, 30);   /* sun on the horizon */
    return c;
}
static uint32_t s_sunrise(int x, int y, uint32_t p)
{
    static const uint8_t sky[12] = { 10, 10, 60, 150, 40, 100, 255, 120, 30, 255, 230, 150 };
    int t = (int)tri8(p / 2) - (y - 2) * 50 - (cdist(x, 1) >> 2);
    return grad(sky, (uint8_t)(t < 0 ? 0 : t > 255 ? 255 : t));
}
static uint32_t s_forest(int x, int y, uint32_t p)
{
    uint8_t n = noise8(x * 80 + p * 2, y * 80 + (p >> 1));
    uint32_t base = pk(0, 40 + y * 8, 5);
    return n > 170 ? mix32(base, pk(200, 230, 60), (uint8_t)((n - 170) * 3)) : base;
}
static uint32_t s_deep_sea(int x, int y, uint32_t p)
{
    uint8_t a = noise8(x * 90 + p * 3, y * 90 + p), b = noise8(x * 70 - p * 2 + 999, y * 70 + p * 2);
    int d = absd(a, b) * 6; uint8_t v = d > 255 ? 0 : (uint8_t)(255 - d);
    return mix32(pk(0, 10, 60), pk(80, 220, 255), scale8(v, v));
}
static const uint8_t PAL_NEBULA[12] = { 0, 0, 5, 50, 0, 90, 200, 20, 140, 40, 60, 255 };
static uint32_t s_galaxy(int x, int y, uint32_t p)
{
    uint32_t c = grad(PAL_NEBULA, scale8(noise8(x * 60 + p, y * 60 + 500), 230));
    uint8_t s = h2(x, y * 7 + 3);
    if (s > 225) { uint8_t tw = sin8(p * 4 + s * 9); c = add32(c, pk(tw, tw, tw)); }
    return c;
}
static const uint8_t PAL_ICE[12] = { 0, 10, 50, 0, 90, 200, 120, 210, 255, 255, 255, 255 };
static uint32_t s_ice(int x, int y, uint32_t p) { return grad(PAL_ICE, noise8(x * 100 + p * 2, y * 100 - p)); }
static const uint8_t PAL_TOXIC[12] = { 0, 0, 0, 0, 70, 10, 90, 255, 0, 240, 255, 80 };
static uint32_t s_toxic(int x, int y, uint32_t p) { return grad(PAL_TOXIC, noise8(x * 80, y * 80 + p * 4)); }
static const uint8_t PAL_CANDY[12] = { 255, 80, 170, 170, 90, 255, 80, 190, 255, 255, 140, 200 };
static uint32_t s_candy(int x, int y, uint32_t p) { return grad(PAL_CANDY, noise8(x * 50 + p, y * 50 + p / 2)); }
static const uint8_t PAL_LAVA[12] = { 0, 0, 0, 120, 0, 0, 255, 70, 0, 255, 220, 40 };
static uint32_t s_lava_flow(int x, int y, uint32_t p) { return grad(PAL_LAVA, noise8(x * 70, y * 70 + p * 3)); }
static uint32_t s_ember(int x, int y, uint32_t p)
{
    uint8_t n = noise8(x * 120 + p, y * 120 + p * 2); n = scale8(n, n);
    return grad(PAL_LAVA, scale8(n, 200));
}
static uint32_t s_police(int x, int y, uint32_t p)
{
    (void)y; uint8_t ph = (uint8_t)(p * 4), on = (ph & 63) < 26;
    if (x < 10) return on && ph < 128 ? pk(255, 0, 0) : pk(10, 0, 0);
    if (x > 10) return on && ph >= 128 ? pk(0, 0, 255) : pk(0, 0, 10);
    return pk(0, 0, 0);
}
static uint32_t s_disco(int x, int y, uint32_t p)
{
    uint8_t c = h2(x + (int)(p >> 4) * 131, y);
    return dim32(hue32(c), c > 120 ? 255 : 30);
}
static uint32_t s_mosaic(int x, int y, uint32_t p)
{
    return dim32(hue32((uint8_t)(h2(x, y) + p / 2)), (uint8_t)(150 + (sin8(h2(y, x) + p * 2) * 105 >> 8)));
}
static uint32_t s_static(int x, int y, uint32_t p)
{
    (void)p; uint8_t g = h2(x * 29 + (int)ST->frame * 257, y);
    if (g < 180) g >>= 2;
    return pk(g, g, g);
}
static uint32_t s_barber(int x, int y, uint32_t p)
{
    switch (((x * 16 + y * 16 - p * 3) >> 5) & 3) {
    case 0: return pk(255, 0, 0);
    case 2: return pk(0, 40, 255);
    default: return pk(200, 200, 200);
    }
}
static uint32_t s_stripes(int x, int y, uint32_t p) { return hue32((uint8_t)(((x * 16 - y * 8 + p * 2) >> 5) * 48)); }
static uint32_t s_heartbeat(int x, int y, uint32_t p)
{
    uint8_t ph = (uint8_t)(p * 2), a = 0;
    if (ph < 32) a = sin8(ph * 4 + 192) ; else if (ph >= 48 && ph < 80) a = sin8((ph - 48) * 4 + 192) >> 1;
    if (ph >= 32 && ph < 48) a = 0;
    int d = cdist(x, y) * 2; uint8_t l = d > 255 ? 0 : (uint8_t)(255 - d);
    l = scale8(l, a);
    return pk(qadd8(10, l), 0, scale8(l, 30));
}
static uint32_t s_sonar(int x, int y, uint32_t p)
{
    uint8_t r = (uint8_t)(p * 3), e = absd(cdist(x, y), r);
    uint8_t l = e < 20 ? (uint8_t)(255 - e * 12) : 0;
    l = scale8(l, (uint8_t)(255 - r));
    return pk(0, qadd8(4, l), qadd8(10, scale8(l, 200)));
}
static uint32_t s_interference(int x, int y, uint32_t p)
{
    int ax = 5 * 16 + (sin8(p) >> 3), bx = 15 * 16 - (sin8(p + 64) >> 3);
    uint8_t d1 = dist8(x * 16 - ax, y * 16 - 32), d2 = dist8(x * 16 - bx, y * 16 - 48);
    uint8_t v = (uint8_t)((sin8(d1 * 6 - p * 4) + sin8(d2 * 6 - p * 4)) >> 1);
    return grad(PAL_ICE, v);
}
static uint32_t s_kaleido(int x, int y, uint32_t p)
{
    int ax = x * 16 - 160, ay = y * 16 - 40;
    if (ax < 0) ax = -ax;
    if (ay < 0) ay = -ay;
    uint32_t v = sin8(ax * 2 + p) + sin8(ay * 4 - p * 2) + sin8(ax + ay + p * 3);
    return hue32((uint8_t)(v / 3 + p));
}
static uint32_t s_equalizer(int x, int y, uint32_t p)
{
    uint8_t h = (uint8_t)((sin8(x * 37 + p * 3) + sin8(x * 91 + p * 5) + sin8(x * 13 - p * 2)) / 3);
    int lvl = 5 - y;                                   /* 0 = bottom row */
    if (lvl * 42 >= h) return pk(0, 0, 0);
    return lvl >= 4 ? pk(255, 0, 0) : lvl >= 3 ? pk(255, 180, 0) : pk(0, 255, 40);
}
static const uint8_t PAL_DAY[12] = { 5, 5, 40, 255, 110, 30, 60, 170, 255, 120, 30, 140 };
static uint32_t s_daycycle(int x, int y, uint32_t p)
{
    (void)x; return grad(PAL_DAY, (uint8_t)(tri8(p / 4) + (5 - y) * 6));
}
static uint32_t s_neon_edge(int x, int y, uint32_t p)
{
    int pos;                                           /* position along the border, clockwise from top left */
    if (y == 0) pos = x;
    else if (x == W - 1) pos = W - 1 + y;
    else if (y == ROWS - 1) pos = W - 1 + ROWS - 1 + (W - 1 - x);
    else if (x == 0) pos = 2 * (W - 1) + ROWS - 1 + (ROWS - 1 - y);
    else return dim32(hue32((uint8_t)(p * 2 + 128)), 25);
    return hue32((uint8_t)(pos * 5 + p * 3));
}
static uint32_t s_dual_scan(int x, int y, uint32_t p)
{
    (void)y; int a = tri8(p * 2) * 20 * 16 >> 8, b = 20 * 16 - a;
    uint8_t da = absd(x * 16, a), db = absd(x * 16, b);
    uint8_t la = da < 48 ? (uint8_t)(255 - da * 5) : 0, lb = db < 48 ? (uint8_t)(255 - db * 5) : 0;
    return pk(la, 0, lb);
}

static const shader_t SHADERS[] = {
    s_rainbow_wave, s_rainbow_rise, s_rainbow_diag, s_spiral, s_vortex, s_cycle, s_breathe, s_radar,
    s_rings, s_tunnel, s_plasma_bloom, s_neon_waves, s_synthwave, s_sunrise, s_forest, s_deep_sea,
    s_galaxy, s_ice, s_toxic, s_candy, s_lava_flow, s_ember, s_police, s_disco,
    s_mosaic, s_static, s_barber, s_stripes, s_heartbeat, s_sonar, s_interference, s_kaleido,
    s_equalizer, s_daycycle, s_neon_edge, s_dual_scan,
};
#define NSHADER ((int)(sizeof SHADERS / sizeof *SHADERS))

static void run_shader(shader_t f, uint32_t p)
{
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) { out(i, f(x, y, p)); POLL(i); }
}

/* ---------- particle / state modes ---------- */
static int rr(int n) { return (int)(rnd() % (uint32_t)n); }
static void fade_all(uint8_t k) { for (int i = 0; i < NLED; i++) ST->a[i] = scale8(ST->a[i], k); }
static void dot(int px, int py, uint8_t lvl, uint8_t hh)   /* particle at 1/64 key -> nearest LED, keeps brightest */
{
    int x = (px + 32) >> 6, y = (py + 32) >> 6;
    if (x < 0 || x >= W || y < 0 || y >= ROWS) return;
    int i = y * W + x;
    if (lvl >= ST->a[i]) { ST->a[i] = lvl; ST->h[i] = hh; }
}
static void show_ah(uint8_t sat_white)                    /* a = level, h = hue; 255 hue = white */
{
    for (int i = 0; i < NLED; i++) {
        uint32_t c = ST->h[i] == 255 || sat_white ? pk(255, 255, 255) : hue32(ST->h[i]);
        out(i, dim32(c, ST->a[i])); POLL(i);
    }
}
static int mv(int v, uint32_t step) { return v * (int)step >> 7; }   /* velocity scaled by the speed setting */
static int new_presses(int *leds)                          /* up to 4 keys pressed since last frame */
{
    int n = 0;
    while (MS->last_rip != ST->rip_next && n < 4) {
        leds[n++] = ST->rip[MS->last_rip & (NRIP - 1)].led;
        MS->last_rip++;
    }
    MS->last_rip = ST->rip_next;
    return n;
}

static void m_snow(uint32_t step)
{
    fade_all(150);
    for (int k = 0; k < 12; k++) {
        if (MS->pl[k] == 0) { MS->px[k] = (int16_t)(rr(W) * 64); MS->py[k] = (int16_t)(-rr(300)); MS->vy[k] = (int16_t)(3 + rr(4)); MS->pl[k] = 1; }
        MS->py[k] = (int16_t)(MS->py[k] + mv(MS->vy[k], step));
        MS->px[k] = (int16_t)(MS->px[k] + ((int)sin8(MS->py[k] + k * 40) - 128) / 64);
        if (MS->py[k] > ROWS * 64) MS->pl[k] = 0;
        dot(MS->px[k], MS->py[k], 255, 255);
    }
    for (int i = 0; i < NLED; i++) { out(i, add32(pk(0, 3, 15), pk(scale8(ST->a[i], 200), scale8(ST->a[i], 220), ST->a[i]))); POLL(i); }
}
static void m_fireflies(uint32_t p, uint32_t step)
{
    fade_all(200);
    for (int k = 0; k < 8; k++) {
        if (!MS->pl[k]) { MS->px[k] = (int16_t)(rr(W * 64)); MS->py[k] = (int16_t)(rr(ROWS * 64)); MS->ph[k] = (uint8_t)rnd(); MS->pl[k] = 1; }
        if ((rnd() & 15) == 0) { MS->vx[k] = (int16_t)(rr(9) - 4); MS->vy[k] = (int16_t)(rr(5) - 2); }
        MS->px[k] = (int16_t)(MS->px[k] + mv(MS->vx[k], step)); MS->py[k] = (int16_t)(MS->py[k] + mv(MS->vy[k], step));
        if (MS->px[k] < 0 || MS->px[k] > (W - 1) * 64) MS->vx[k] = (int16_t)-MS->vx[k], MS->px[k] = MS->px[k] < 0 ? 0 : (W - 1) * 64;
        if (MS->py[k] < 0 || MS->py[k] > (ROWS - 1) * 64) MS->vy[k] = (int16_t)-MS->vy[k], MS->py[k] = MS->py[k] < 0 ? 0 : (ROWS - 1) * 64;
        uint8_t l = sin8(p * 3 + MS->ph[k]);
        dot(MS->px[k], MS->py[k], qadd8(60, l), 0);
    }
    for (int i = 0; i < NLED; i++) { uint8_t a = ST->a[i]; out(i, add32(pk(0, 6, 2), pk(scale8(a, 190), a, scale8(a, 20)))); POLL(i); }
}
static void m_bubbles(uint32_t step)
{
    fade_all(170);
    for (int k = 0; k < 10; k++) {
        if (MS->pl[k] == 0) { MS->px[k] = (int16_t)(rr(W) * 64); MS->py[k] = (int16_t)(ROWS * 64 + rr(400)); MS->vy[k] = (int16_t)(4 + rr(5)); MS->pl[k] = 1; }
        MS->py[k] = (int16_t)(MS->py[k] - mv(MS->vy[k], step));
        MS->px[k] = (int16_t)(MS->px[k] + ((int)sin8(MS->py[k] * 2 + k * 50) - 128) / 50);
        if (MS->py[k] < -64) MS->pl[k] = 0;
        dot(MS->px[k], MS->py[k], 255, 0);
    }
    for (int i = 0; i < NLED; i++) { uint8_t a = ST->a[i]; out(i, add32(pk(0, 8, 30), pk(scale8(a, 120), scale8(a, 230), a))); POLL(i); }
}
static void m_warp(uint32_t step)
{
    fade_all(110);
    for (int k = 0; k < NPART; k++) {
        if (!MS->pl[k] || MS->px[k] < -64 || MS->px[k] > W * 64 || MS->py[k] < -64 || MS->py[k] > ROWS * 64) {
            MS->px[k] = 10 * 64; MS->py[k] = 160;
            uint8_t ang = (uint8_t)rnd();
            MS->vx[k] = (int16_t)(((int)sin8(ang + 64) - 128) / 12); MS->vy[k] = (int16_t)(((int)sin8(ang) - 128) / 30);
            MS->pl[k] = (uint8_t)(1 + rr(40));          /* start delay */
        }
        if (MS->pl[k] > 1) { MS->pl[k]--; continue; }
        MS->px[k] = (int16_t)(MS->px[k] + mv(MS->vx[k], step)); MS->py[k] = (int16_t)(MS->py[k] + mv(MS->vy[k], step));
        MS->vx[k] = (int16_t)(MS->vx[k] + MS->vx[k] / 8); MS->vy[k] = (int16_t)(MS->vy[k] + MS->vy[k] / 8);
        int d = dist8((MS->px[k] - 640) >> 2, (MS->py[k] - 160) >> 1);
        dot(MS->px[k], MS->py[k], (uint8_t)(d * 2 > 255 ? 255 : 40 + d), 255);
    }
    show_ah(1);
}
static void m_drops(uint32_t p, uint32_t step)
{
    if (++MS->timer > 18) {
        MS->timer = (uint8_t)rr(8);
        for (int k = 0; k < 6; k++) if (!MS->ring[k].live) {
            MS->ring[k].x = (uint8_t)rr(W); MS->ring[k].y = (uint8_t)rr(ROWS); MS->ring[k].r = 0; MS->ring[k].live = 1;
            MS->ring[k].hue = (uint8_t)(150 + rr(40)); break;
        }
    }
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            uint32_t c = pk(0, 4, 18 + (sin8(x * 10 + p) >> 4));
            for (int k = 0; k < 6; k++) if (MS->ring[k].live) {
                int r = MS->ring[k].r >> 4;
                uint8_t e = absd(dist8((x - MS->ring[k].x) * 16, (y - MS->ring[k].y) * 16), r);
                if (e < 12) c = add32(c, dim32(hue32(MS->ring[k].hue), scale8((uint8_t)(255 - e * 20), (uint8_t)(r > 100 ? 0 : 255 - r * 5 / 2))));
            }
            out(i, c); POLL(i);
        }
    for (int k = 0; k < 6; k++) if (MS->ring[k].live && (MS->ring[k].r += (uint16_t)(step >> 2)) > 100 * 16) MS->ring[k].live = 0;
}
static void m_confetti(void)
{
    fade_all(235);
    for (int n = 0; n < 2; n++) { int i = rr(NLED); ST->a[i] = 255; ST->h[i] = (uint8_t)rnd(); if (ST->h[i] == 255) ST->h[i] = 0; }
    show_ah(0);
}
static void m_glitter(uint32_t p)
{
    fade_all(200);
    if ((rnd() & 1) == 0) ST->a[rr(NLED)] = 255;
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            uint8_t a = ST->a[i];
            out(i, add32(dim32(hue32((uint8_t)(x * 4 + p / 2)), 70), pk(a, a, a))); POLL(i);
        }
}
static void m_balls(uint32_t step)
{
    fade_all(160);
    for (int k = 0; k < 3; k++) {
        if (!MS->pl[k]) { MS->px[k] = (int16_t)rr(W * 64); MS->py[k] = (int16_t)rr(ROWS * 64); MS->vx[k] = (int16_t)(8 + rr(8)); MS->vy[k] = (int16_t)(4 + rr(6)); MS->ph[k] = (uint8_t)(k * 85); MS->pl[k] = 1; }
        MS->px[k] = (int16_t)(MS->px[k] + mv(MS->vx[k], step)); MS->py[k] = (int16_t)(MS->py[k] + mv(MS->vy[k], step));
        if (MS->px[k] < 0) { MS->px[k] = 0; MS->vx[k] = (int16_t)-MS->vx[k]; }
        if (MS->px[k] > (W - 1) * 64) { MS->px[k] = (W - 1) * 64; MS->vx[k] = (int16_t)-MS->vx[k]; }
        if (MS->py[k] < 0) { MS->py[k] = 0; MS->vy[k] = (int16_t)-MS->vy[k]; }
        if (MS->py[k] > (ROWS - 1) * 64) { MS->py[k] = (ROWS - 1) * 64; MS->vy[k] = (int16_t)-MS->vy[k]; }
        dot(MS->px[k], MS->py[k], 255, MS->ph[k]);
    }
    show_ah(0);
}
static void m_pong(uint32_t step)
{
    if (!MS->pl[0]) { MS->px[0] = 640; MS->py[0] = 128; MS->vx[0] = 12; MS->vy[0] = 5; MS->pl[0] = 1; MS->py[1] = MS->py[2] = 128; }
    MS->px[0] = (int16_t)(MS->px[0] + mv(MS->vx[0], step)); MS->py[0] = (int16_t)(MS->py[0] + mv(MS->vy[0], step));
    if (MS->py[0] < 0) { MS->py[0] = 0; MS->vy[0] = (int16_t)-MS->vy[0]; }
    if (MS->py[0] > (ROWS - 1) * 64) { MS->py[0] = (ROWS - 1) * 64; MS->vy[0] = (int16_t)-MS->vy[0]; }
    if (MS->px[0] < 64) { MS->px[0] = 64; MS->vx[0] = (int16_t)-MS->vx[0]; MS->vy[0] = (int16_t)(rr(11) - 5); }
    if (MS->px[0] > (W - 2) * 64) { MS->px[0] = (W - 2) * 64; MS->vx[0] = (int16_t)-MS->vx[0]; MS->vy[0] = (int16_t)(rr(11) - 5); }
    for (int s = 1; s <= 2; s++) {                     /* paddles follow the ball, a bit late */
        int d = MS->py[0] - MS->py[s];
        MS->py[s] = (int16_t)(MS->py[s] + (d > 6 ? 6 : d < -6 ? -6 : d));
    }
    int bx = (MS->px[0] + 32) >> 6, by = (MS->py[0] + 32) >> 6, p1 = (MS->py[1] + 32) >> 6, p2 = (MS->py[2] + 32) >> 6;
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            uint32_t c = x == 10 && (y & 1) ? pk(20, 20, 20) : pk(0, 0, 0);
            if (x == 0 && (y == p1 || y == p1 + 1)) c = pk(0, 180, 255);
            if (x == W - 1 && (y == p2 || y == p2 + 1)) c = pk(255, 60, 0);
            if (x == bx && y == by) c = pk(255, 255, 255);
            out(i, c); POLL(i);
        }
}
static void m_snake(uint32_t step)
{
    if (!MS->slen) { MS->slen = 10; MS->shead = 0; MS->sx[0] = 3; MS->sy[0] = 2; MS->sdir = 0; for (int k = 1; k < 48; k++) MS->sx[k] = MS->sy[k] = 255; }
    MS->stimer = (uint8_t)(MS->stimer + (step >> 3));
    while (MS->stimer >= 40) {
        MS->stimer -= 40;
        if ((rnd() & 7) == 0) MS->sdir = (uint8_t)((MS->sdir + ((rnd() & 1) ? 1 : 3)) & 3);
        int x = MS->sx[MS->shead], y = MS->sy[MS->shead];
        x += MS->sdir == 0 ? 1 : MS->sdir == 2 ? -1 : 0; y += MS->sdir == 1 ? 1 : MS->sdir == 3 ? -1 : 0;
        if (x < 0) x = W - 1;
        if (x >= W) x = 0;
        if (y < 0) y = ROWS - 1;
        if (y >= ROWS) y = 0;
        MS->shead = (uint8_t)((MS->shead + 1) % 48); MS->sx[MS->shead] = (uint8_t)x; MS->sy[MS->shead] = (uint8_t)y;
    }
    for (int i = 0; i < NLED; i++) ST->a[i] = 0;
    for (int k = 0; k < MS->slen; k++) {
        int j = (MS->shead + 48 - k) % 48;
        if (MS->sx[j] == 255) break;
        int i = MS->sy[j] * W + MS->sx[j];
        if (!ST->a[i]) { ST->a[i] = (uint8_t)(255 - k * 18); ST->h[i] = (uint8_t)(k * 20 + ST->frame); }
    }
    show_ah(0);
}
static void m_life(uint32_t step)
{
    uint8_t *L = MS->life, *N = MS->nxt;
    if (MS->gen == 0) for (int i = 0; i < NLED; i++) L[i] = (rnd() & 3) == 0;
    MS->stimer = (uint8_t)(MS->stimer + (step >> 3));
    if (MS->stimer >= 120) {
        MS->stimer = 0; MS->gen++;
        uint16_t hsh = 0;
        for (int y = 0; y < ROWS; y++)
            for (int x = 0; x < W; x++) {
                int n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        if (!dx && !dy) continue;
                        int xx = x + dx, yy = y + dy;
                        if (xx < 0) xx = W - 1;
                        if (xx >= W) xx = 0;
                        if (yy < 0) yy = ROWS - 1;
                        if (yy >= ROWS) yy = 0;
                        n += L[yy * W + xx] != 0;
                    }
                int i = y * W + x;
                N[i] = L[i] ? (n == 2 || n == 3 ? (uint8_t)(L[i] < 250 ? L[i] + 1 : 250) : 0) : (n == 3);
                if (N[i]) hsh = (uint16_t)(hsh * 31 + i + 1);
            }
        for (int i = 0; i < NLED; i++) L[i] = N[i];
        /* still, blinking or dead (same as 2 or 4 generations ago) or very old: start again */
        if (hsh == MS->hist[1] || hsh == MS->hist[3] || !hsh || MS->gen > 400) MS->gen = 0;
        MS->hist[3] = MS->hist[2]; MS->hist[2] = MS->hist[1]; MS->hist[1] = MS->hist[0]; MS->hist[0] = hsh;
    }
    for (int i = 0; i < NLED; i++) {
        uint8_t t = L[i] ? (L[i] > 25 ? 255 : (uint8_t)(L[i] * 10)) : 0;
        ST->a[i] = L[i] ? 255 : scale8(ST->a[i], 140);
        out(i, L[i] ? hue32((uint8_t)(96 - t / 3)) : dim32(pk(0, 40, 120), ST->a[i])); POLL(i);
    }
}
static void m_rainbow_rain(uint32_t step)
{
    fade_all(175);
    for (int x = 0; x < W; x++) {
        int k = x % NPART;                             /* 16 drops over 21 columns: columns share */
        if (x >= NPART) continue;
        if (!MS->pl[k]) { MS->px[k] = (int16_t)(rr(W) * 64); MS->py[k] = (int16_t)(-rr(600)); MS->vy[k] = (int16_t)(6 + rr(10)); MS->ph[k] = (uint8_t)rnd(); MS->pl[k] = 1; }
        MS->py[k] = (int16_t)(MS->py[k] + mv(MS->vy[k], step));
        if (MS->py[k] > ROWS * 64) MS->pl[k] = 0;
        dot(MS->px[k], MS->py[k], 255, MS->ph[k] == 255 ? 0 : MS->ph[k]);
    }
    show_ah(0);
}
/* ---------- key reactive ---------- */
static void m_key_glow(uint32_t p)
{
    int leds[4], n = new_presses(leds);
    fade_all(246);
    for (int k = 0; k < n; k++) {
        int l = leds[k], lx = l % W, ly = l / W;
        for (int y = ly - 1; y <= ly + 1; y++)
            for (int x = lx - 1; x <= lx + 1; x++) {
                if (x < 0 || x >= W || y < 0 || y >= ROWS) continue;
                int i = y * W + x; uint8_t v = (x == lx && y == ly) ? 255 : 110;
                if (v > ST->a[i]) { ST->a[i] = v; ST->h[i] = (uint8_t)(p * 2); }
            }
    }
    for (int i = 0; i < NLED; i++) { out(i, add32(pk(2, 2, 8), dim32(hue32(ST->h[i]), ST->a[i]))); POLL(i); }
}
static void m_key_cross(uint32_t p, uint32_t step)
{
    int leds[4], n = new_presses(leds);
    for (int k = 0; k < n; k++) {
        int j = 0; uint16_t old = 0;
        for (int q = 0; q < 6; q++) { if (!MS->cross[q].live) { j = q; break; } if (MS->cross[q].age > old) old = MS->cross[q].age, j = q; }
        MS->cross[j].x = (uint8_t)(leds[k] % W); MS->cross[j].y = (uint8_t)(leds[k] / W); MS->cross[j].age = 0;
        MS->cross[j].live = 1; MS->cross[j].hue = (uint8_t)(p * 3);
    }
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            uint32_t c = pk(0, 0, 3);
            for (int q = 0; q < 6; q++) if (MS->cross[q].live) {
                int a = MS->cross[q].age, d = -1;
                if (y == MS->cross[q].y) d = absd(x, MS->cross[q].x);
                else if (x == MS->cross[q].x) d = absd(y, MS->cross[q].y);
                if (d < 0) continue;
                int front = a >> 5, e = d - front; if (e < 0) e = -e;
                int lv = 255 - e * 70 - (a >> 2); if (d <= front) lv = lv > 60 ? lv : 255 - (a >> 2) - (front - d) * 25;
                if (lv > 0) c = add32(c, dim32(hue32(MS->cross[q].hue), (uint8_t)(lv > 255 ? 255 : lv)));
            }
            out(i, c); POLL(i);
        }
    for (int q = 0; q < 6; q++) if (MS->cross[q].live && (MS->cross[q].age += (uint16_t)(step >> 2)) > 900) MS->cross[q].live = 0;
}
static const uint8_t PAL_RATE[12] = { 0, 30, 160, 0, 200, 80, 255, 200, 0, 255, 0, 30 };
static void m_typing_speed(uint32_t p)
{
    int leds[4], n = new_presses(leds);
    uint32_t r = MS->rate + n * 900u;
    r -= r >> 7;                                       /* slow decay: a steady typist settles at a level */
    MS->rate = (uint16_t)(r > 65000 ? 65000 : r);
    uint8_t lv = (uint8_t)(MS->rate >> 8 > 255 ? 255 : MS->rate >> 8);
    int i = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < W; x++, i++) {
            uint8_t w = sin8(x * 12 + y * 20 + p * (2 + (lv >> 5)));
            out(i, dim32(grad(PAL_RATE, lv), (uint8_t)(110 + (w * 145 >> 8)))); POLL(i);
        }
}
static void m_key_fireworks(uint32_t step)
{
    int leds[4], n = new_presses(leds);
    for (int k = 0; k < n; k++) {
        uint8_t hh = (uint8_t)rnd(); if (hh == 255) hh = 0;
        for (int s = 0; s < 4; s++) {
            int j = rr(NPART);
            MS->px[j] = (int16_t)(leds[k] % W * 64); MS->py[j] = (int16_t)(leds[k] / W * 64);
            uint8_t ang = (uint8_t)(s * 64 + rr(40));
            MS->vx[j] = (int16_t)(((int)sin8(ang + 64) - 128) / 10); MS->vy[j] = (int16_t)(((int)sin8(ang) - 128) / 14 - 4);
            MS->pl[j] = 255; MS->ph[j] = hh;
        }
    }
    fade_all(185);
    for (int j = 0; j < NPART; j++) if (MS->pl[j]) {
        MS->px[j] = (int16_t)(MS->px[j] + mv(MS->vx[j], step)); MS->py[j] = (int16_t)(MS->py[j] + mv(MS->vy[j], step));
        MS->vy[j]++;                                    /* gravity */
        MS->pl[j] = MS->pl[j] > 10 ? (uint8_t)(MS->pl[j] - 10) : 0;
        dot(MS->px[j], MS->py[j], MS->pl[j], MS->ph[j]);
    }
    show_ah(0);
}

enum { M_SNOW = NSHADER, M_FIREFLIES, M_BUBBLES, M_WARP, M_DROPS, M_CONFETTI, M_GLITTER, M_BALLS, M_PONG, M_SNAKE,
       M_LIFE, M_RAINBOW_RAIN, M_KEY_GLOW, M_KEY_CROSS, M_TYPING, M_FIREWORKS, NMORE };

static void more_draw(int n, uint32_t p, uint32_t step)
{
    if (MS->magic != MS_MAGIC || MS->mode != n || ST->frame == 1) {
        uint8_t *b = (uint8_t *)MS;
        for (unsigned k = 0; k < sizeof(more_t); k++) b[k] = 0;
        MS->magic = MS_MAGIC; MS->mode = (uint8_t)n; MS->last_rip = ST->rip_next;
    }
    if (n < NSHADER) { run_shader(SHADERS[n], p); return; }
    switch (n) {
    case M_SNOW:         m_snow(step); break;
    case M_FIREFLIES:    m_fireflies(p, step); break;
    case M_BUBBLES:      m_bubbles(step); break;
    case M_WARP:         m_warp(step); break;
    case M_DROPS:        m_drops(p, step); break;
    case M_CONFETTI:     m_confetti(); break;
    case M_GLITTER:      m_glitter(p); break;
    case M_BALLS:        m_balls(step); break;
    case M_PONG:         m_pong(step); break;
    case M_SNAKE:        m_snake(step); break;
    case M_LIFE:         m_life(step); break;
    case M_RAINBOW_RAIN: m_rainbow_rain(step); break;
    case M_KEY_GLOW:     m_key_glow(p); break;
    case M_KEY_CROSS:    m_key_cross(p, step); break;
    case M_TYPING:       m_typing_speed(p); break;
    case M_FIREWORKS:    m_key_fireworks(step); break;
    default:             clear(); break;
    }
}
