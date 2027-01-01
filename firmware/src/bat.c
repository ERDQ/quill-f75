/* ---------- v105h: battery level on Del, PgUp, PgDn, End (written by add_bat.py) ----------
   The four keys are one gauge, End at the bottom, Del at the top, 256 units (25 %) a key. Drawn in the LED
   compositor (fx_ledloop at its first LED), so it sits on top of every lighting mode and is scaled by the
   brightness like the rest; the four LEDs' own values are put back when the compositor's loop ends, so no effect
   ever sees the gauge. Main loop only. */
#define SAVED_BATK (*(const volatile uint8_t *)0x906b)     /* 0xE0 = off, anything else = on (fresh image: on) */
typedef struct {
    uint32_t magic, t;               /* t: UI->ms of the last frame */
    uint16_t fill, red;              /* shown level 0..1024; red mix in ms 0..BAT_RED_MS */
    uint8_t low, seen, held, want;   /* want: 1 = switch off, 2 = on (04 D2, done in the main loop) */
    uint8_t sv[16];                  /* the four LEDs' own R G B M while the gauge is over them */
    uint32_t frames;
} bat_t;
_Static_assert(sizeof(bat_t) <= 0x40, "bat_t");
#define BAT ((volatile bat_t *)0x20004600)                 /* free RAM: stack top 0x20002d60, LN 0x20004700 */
#define BAT_MAGIC 0x42415431u
#define BAT_RED_MS 1536                                    /* green -> red (and back) in ~1.5 s */
#define BAT_LOW 15
#define BAT_OK 17                                          /* back to green from here (the reading moves +-1 %) */
static const uint8_t BAT_LED[4] = { 98, 77, 56, 35 };      /* End, PgDn, PgUp, Del: row * 21 + column 14 */
static int bat_enabled(void) { return SAVED_BATK != 0xE0; }
static void bat_init(void)
{
    if (BAT->magic == BAT_MAGIC) return;
    volatile uint8_t *z = (volatile uint8_t *)BAT;
    for (unsigned k = 0; k < sizeof(bat_t); k++) z[k] = 0;
    BAT->magic = BAT_MAGIC; BAT->t = UI->ms;
}
static void bat_set(int on)
{
    uint8_t b = on ? 0xE1 : 0xE0;
    if (SAVED_BATK != b) fx_flashw(0x9000, &b, 0x6b, 1);
    UI->dirty = D_ALL;
}
static void bat_service(void)                              /* main loop (hx_service) */
{
    if (BAT->magic != BAT_MAGIC || !BAT->want) return;
    uint8_t w = BAT->want; BAT->want = 0;
    bat_set(w == 2);
}
static void bat_frame_in(void)                             /* compositor, before its first LED */
{
    if (UI->magic != UI_MAGIC) return;
    bat_init();
    uint32_t now = UI->ms, dt = now - BAT->t;
    BAT->t = now;
    if (dt > 100) dt = 100;
    int pct = BAT_PCT > 100 ? 100 : BAT_PCT, chg = CHARGING != 0;
    if (pct) BAT->seen = 1;                                /* 0 before the first reading after boot: wait */
    if (!bat_enabled() || S[2] == 0 || klocked() || (!BAT->seen && !chg)) return;
    if (!chg && pct < BAT_LOW) BAT->low = 1;
    else if (chg || pct >= BAT_OK) BAT->low = 0;
    int tgt = pct * 1024 / 100, f = BAT->fill, st = (int)dt;            /* fill moves 1 unit a ms: ~1 s for all */
    if (f < tgt) { f += st; if (f > tgt) f = tgt; } else if (f > tgt) { f -= st; if (f < tgt) f = tgt; }
    BAT->fill = (uint16_t)f;
    int r = BAT->red;
    if (BAT->low) { r += st; if (r > BAT_RED_MS) r = BAT_RED_MS; } else { r -= st; if (r < 0) r = 0; }
    BAT->red = (uint16_t)r;
    int m = r * 256 / BAT_RED_MS;                          /* 0 green .. 256 red */
    int cr = 28 + ((255 - 28) * m >> 8), cg = 215 + ((18 - 215) * m >> 8), cb = 96 + ((8 - 96) * m >> 8);
    int kp = -1, pw = 0;
    if (chg && pct < 100) {                                /* charging: the key the level is in breathes */
        kp = f >> 8; if (kp > 3) kp = 3;
        uint32_t ph = now % 2000u; int tri = (int)(ph < 1000u ? ph : 2000u - ph);
        pw = tri * tri / 1000;                             /* 0..1000, eased */
    }
    for (int k = 0; k < 4; k++) {
        int i = BAT_LED[k];
        int lv = f - k * 256; if (lv < 0) lv = 0; if (lv > 256) lv = 256;
        int w = 24 + (232 * lv >> 8);
        if (k == kp) w += (256 - w) * pw / 1000;
        BAT->sv[k * 4] = R[i]; BAT->sv[k * 4 + 1] = G[i]; BAT->sv[k * 4 + 2] = B[i]; BAT->sv[k * 4 + 3] = M[i];
        R[i] = (uint8_t)(cr * w >> 8); G[i] = (uint8_t)(cg * w >> 8); B[i] = (uint8_t)(cb * w >> 8); M[i] = 255;
    }
    BAT->held = 1; BAT->frames++;
}
static void bat_frame_out(void)                            /* compositor loop done: the effect's own values back */
{
    if (BAT->magic != BAT_MAGIC || !BAT->held) return;
    for (int k = 0; k < 4; k++) {
        int i = BAT_LED[k];
        R[i] = BAT->sv[k * 4]; G[i] = BAT->sv[k * 4 + 1]; B[i] = BAT->sv[k * 4 + 2]; M[i] = BAT->sv[k * 4 + 3];
    }
    BAT->held = 0;
}
