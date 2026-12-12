/* fx_lib.c - colour / noise / geometry helpers shared by fx_custom.c and fx_more.c (included by fx.c) */
/* ---------- helpers ---------- */
static uint32_t pk(uint32_t r, uint32_t g, uint32_t b) { return (r & 255) | (g & 255) << 8 | (b & 255) << 16; }
static uint32_t dim32(uint32_t c, uint8_t l) { return pk(scale8(c, l), scale8(c >> 8, l), scale8(c >> 16, l)); }
static uint32_t add32(uint32_t a, uint32_t b)
{
    return pk(qadd8(a & 255, b & 255), qadd8(a >> 8 & 255, b >> 8 & 255), qadd8(a >> 16 & 255, b >> 16 & 255));
}
__attribute__((unused)) static uint32_t mix32(uint32_t a, uint32_t b, uint8_t w)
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

