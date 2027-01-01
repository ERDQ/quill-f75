/* ---------- v61: now playing (host 04 E5), F1..F12 progress bar, knob long-press key lock ----------
   Lives in RAM 0x20006400..0x20006cff (free: UI ends at 0x2000638c, ST starts at 0x20007000; it was power-on
   garbage on every check). Outside ui_t, so UI_MAGIC stays. Included from ui.c. */
#define MU_MAGIC 0x4D55534Cu                     /* v62: layout changed */
#define MU_W 64                                   /* cover: 64 x 64, 4 bits a pixel, 16-colour RGB565 palette */
typedef struct {
    uint32_t magic;
    uint8_t on, flags, cover, meta_new;            /* flags: 1 playing, 2 F-key bar, 4 cover valid */
    uint8_t was_on, klock, klock_drawn, kdown;
    uint8_t kfired, krel, sup_any, ovr_gif;
    uint8_t mpage, fnnav[3], pad2[4];            /* v62: music page shown right of the GIF; Fn+arrow keys held (cols 12..14) */
    uint16_t pos_ds, dur_s;                        /* position (0.1 s) at t_upd, length (s) */
    uint32_t t_upd, sec_drawn, kt, krel_t;
    uint8_t acc[4];                                /* bar colour R G B */
    uint8_t sup[16];                               /* per column: presses dropped while locked (their releases too) */
    char title[48], artist[48];
    uint16_t pal[16];
    uint8_t pix[MU_W * MU_W / 2];
} mu_t;
#define MU ((mu_t *)0x20006400)
#define D_MUSIC 8
#define KLOCK_US 800000u                           /* hold the knob this long: lock / unlock */
#define KNOB_COL 14
#define KNOB_BIT 1

static int mu_ok(void) { return MU->magic == MU_MAGIC; }
static void mu_init(void)
{
    if (mu_ok()) return;
    uint8_t *p = (uint8_t *)MU;
    for (unsigned i = 0; i < sizeof(mu_t); i++) p[i] = 0;
    MU->magic = MU_MAGIC;
}
/* v105e fbar: music is always on (no switch). The byte at 0x9069 that was Settings > Music (v65) is now
   Settings > F-key song: 0xD2 = no song progress on Esc, F1..F12, anything else = shown (a fresh image starts on).
   0xD2, not the old music-off 0xD0, so a keyboard that had music switched off still shows the F-key song.
   The bar shows when the host asks for it (04 E5 sub 0x11 flag 2) and this switch is on.
   04 E5 reply: byte 10 = 3, byte 11 = 1 (music on: the host may colour the backlight), byte 12 = F-key song. */
#define SAVED_MUS (*(const volatile uint8_t *)0x9069)
static int mus_enabled(void) { return 1; }
static int fbar_enabled(void) { return SAVED_MUS != 0xD2; }
static void set_mus(int on)                       /* v105e: the F-key song switch (name kept for hx.c) */
{
    uint8_t b = on ? 0xD1 : 0xD2;
    if (SAVED_MUS != b) fx_flashw(0x9000, &b, 0x69, 1);
    UI->dirty = D_ALL;
}
static int music_on(void) { return mu_ok() && mus_enabled() && MU->on && now_us() - MU->t_upd < 20000000u; }
static int klocked(void) { return mu_ok() && MU->klock; }
static int mpage_on(void) { return mu_ok() && MU->mpage; }
static uint32_t mus_pos_ds(void)
{
    uint32_t p = MU->pos_ds;
    if (MU->flags & 1) p += (now_us() - MU->t_upd) / 100000u;
    uint32_t d = (uint32_t)MU->dur_s * 10u;
    return d && p > d ? d : p;
}

/* 04 E5 sub ...  (byte 4 = sub; the reply clears 4..63, so a re-run of the packet is sub 0 = nothing)
   0x11 meta: [5] flags, [8..9] pos 0.1 s, [10..11] length s, [12..14] bar RGB, [16..63] title (UTF-8, 0-ended)
   0x12 artist: [8..55]    0x13 palette: [8..39] 16 x RGB565 LE    0x14 pixels: [5] chunk n -> pix[n*48 .. +48]
   0x1F off */
static void music_cmd(volatile uint8_t *pk)
{
    mu_init();
    uint8_t sub = pk[4];
    if (sub == 0x11) {
        uint8_t f = pk[5];
        int newmeta = 0;
        for (int i = 0; i < 47; i++) { char c = (char)pk[16 + i]; if (MU->title[i] != c) newmeta = 1; MU->title[i] = c; if (!c) break; }
        MU->title[47] = 0;
        if ((f ^ MU->flags) & 6) newmeta = 1;
        MU->flags = f & 0x7f;
        /* v66: bit 7 = set the backlight to the bar colour here (2.4G host: it cannot read Settings > Music) */
        if ((f & 0x80) && mus_enabled()) queue_rgb(0x80000000u | (uint32_t)pk[12] << 16 | (uint32_t)pk[13] << 8 | pk[14]);
        MU->pos_ds = (uint16_t)(pk[8] | pk[9] << 8); MU->dur_s = (uint16_t)(pk[10] | pk[11] << 8);
        MU->acc[0] = pk[12]; MU->acc[1] = pk[13]; MU->acc[2] = pk[14];
        MU->t_upd = now_us();
        if (!MU->on) newmeta = 1;
        MU->on = 1;
        if (newmeta) MU->meta_new = 1;
    } else if (sub == 0x12) {
        for (int i = 0; i < 47; i++) { char c = (char)pk[8 + i]; if (MU->artist[i] != c) MU->meta_new = 1; MU->artist[i] = c; if (!c) break; }
        MU->artist[47] = 0;
    } else if (sub == 0x13) {
        for (int i = 0; i < 16; i++) MU->pal[i] = (uint16_t)(pk[8 + i * 2] | pk[9 + i * 2] << 8);
    } else if (sub == 0x14) {
        unsigned o = pk[5] * 48u;
        for (unsigned i = 0; i < 48 && o + i < sizeof MU->pix; i++) MU->pix[o + i] = pk[8 + i];
        if (pk[5] == 42) MU->meta_new = 1;                 /* last chunk: draw the new cover */
    } else if (sub == 0x1F) {
        MU->on = 0;
    }
    for (int i = 4; i < 64; i++) pk[i] = 0;
    pk[8] = 'M'; pk[9] = 'U'; pk[10] = 3; pk[11] = 1; pk[12] = (uint8_t)fbar_enabled();   /* v105e */
}

/* called once a main loop from display_body: what needs drawing again */
static void music_tick(void)
{
    if (!mu_ok()) return;
    int on = music_on();
    if (on != MU->was_on) { MU->was_on = (uint8_t)on; UI->dirty |= D_ALL; }
    if (MU->meta_new) { MU->meta_new = 0; UI->dirty |= D_ALL; }
    if (MU->klock != MU->klock_drawn) { MU->klock_drawn = MU->klock; UI->dirty |= D_ALL; }
    if (on) { uint32_t s = mus_pos_ds() / 10; if (s != MU->sec_drawn) { MU->sec_drawn = s; UI->dirty |= D_MUSIC; } }
}

static void fit(char *d, const font_t *f, const char *s, int maxw)
{
    int w = 0, i = 0, dots = text_w(f, "..");
    const char *p = s;
    if (text_w(f, s) <= maxw) { while (*s && i < 47) d[i++] = *s++; d[i] = 0; return; }
    while (*p) {
        const char *q = p;
        const glyph_t *g = glyph(f, utf8(&p));
        int a = g ? g->adv : 0;
        if (w + a + dots > maxw) break;
        scan_only();
        w += a;
        while (q < p && i < 44) d[i++] = *q++;
    }
    d[i++] = '.'; d[i++] = '.'; d[i] = 0;
}
static char *mmss(char *p, uint32_t s)
{
    p = num(p, (int)(s / 60), 1); *p++ = ':'; return num(p, (int)(s % 60), 2);
}
static uint16_t acc565(void)
{
    uint8_t r = MU->acc[0], g = MU->acc[1], b = MU->acc[2];
    if (r < 40 && g < 40 && b < 40) return C_ACC;
    return RGB(r, g, b);
}
static void music_page(void)
{
    char b[48], *p;
    if (!music_on()) {                                   /* v62: own menu page, also opened with nothing playing */
        title(T("Müzik", "Music"));
        text(&f_body, 64, vc(&f_body, 70), T("Şarkı çalmıyor", "Nothing playing"), C_DIM, 1);
        return;
    }
    /* cover */
    int x0 = 32, y0 = 6;
    if (MU->flags & 4) {
        for (int y = 0; y < MU_W; y++) {
            int yy = y0 + y - sy0;
            if ((unsigned)yy >= STRIP) continue;
            const uint8_t *row = MU->pix + y * (MU_W / 2);
            uint16_t *o = SBUF + yy * 128 + x0;
            for (int x = 0; x < MU_W; x += 2) { uint8_t v = row[x >> 1]; o[x] = MU->pal[v >> 4]; o[x + 1] = MU->pal[v & 15]; }
        }
    } else {
        rrect(x0, y0, x0 + 63, y0 + 63, 10, C_CARD);
        text(&f_title, 64, vc(&f_title, y0 + 32), "~", C_DIM, 1);
    }
    if (sy0 + STRIP > 70 && sy0 < 102) {                /* v63: the shortened texts only for strips that show them */
        fit(b, &f_body, MU->title[0] ? MU->title : "-", 120);
        text(&f_body, 64, vc(&f_body, 82), b, C_TEXT, 1);
        fit(b, &f_small, MU->artist, 120);
        text(&f_small, 64, vc(&f_small, 96), b, C_DIM, 1);
    }
    /* bar + times (D_MUSIC redraws rows 104..127 every second) */
    uint32_t pd = mus_pos_ds(), dd = (uint32_t)MU->dur_s * 10u;
    rrect(10, 106, 117, 109, 2, C_CARD);
    if (dd) { int w = (int)(pd * 107u / dd); if (w > 1) rrect(10, 106, 10 + w, 109, 2, acc565()); }
    p = mmss(b, pd / 10); (void)p;
    text(&f_small, 10, vc(&f_small, 119), b, C_DIM, 0);
    if (dd) { b[0] = '-'; mmss(b + 1, (dd - pd) / 10); text(&f_small, 117, vc(&f_small, 119), b, C_TEXT, 2); }
    if (!(MU->flags & 1)) text(&f_small, 64, vc(&f_small, 119), T("Durdu", "Paused"), C_DIM, 1);
}
static void lock_screen(void)
{
    status_bar();
    rrect(52, 34, 75, 52, 4, C_RED);                     /* padlock */
    rrect(56, 24, 71, 42, 7, C_RED);
    rrect(59, 27, 68, 42, 5, C_BG);
    rrect(52, 36, 75, 54, 4, C_RED);
    text(&f_sub, 64, vc(&f_sub, 74), T("Klavye kilitli", "Keyboard locked"), C_TEXT, 1);
    text(&f_small, 64, vc(&f_small, 96), T("Açmak için knob'a", "Hold the knob"), C_DIM, 1);
    text(&f_small, 64, vc(&f_small, 109), T("basılı tut", "to unlock"), C_DIM, 1);
}

/* LEDs, after the effect frame (fx_draw_body): lock = slow red breath, music = progress on Esc, F1..F12 (LED 0..12) */
static void mus_leds(volatile uint8_t *r, volatile uint8_t *g, volatile uint8_t *bl, volatile uint8_t *m, int n, uint32_t frame)
{
    if (!mu_ok()) return;
    if (MU->klock) {
        uint32_t ph = frame & 127; uint32_t lv = 8 + (ph < 64 ? ph : 127 - ph);   /* 8..71 */
        for (int i = 0; i < n; i++) { r[i] = (uint8_t)lv; g[i] = 0; bl[i] = 0; m[i] = 255; }
        return;
    }
    if (!music_on() || !(MU->flags & 2) || !MU->dur_s || !fbar_enabled()) return;   /* v105e: F-key song switch */
    uint32_t u = mus_pos_ds() * 3328u / ((uint32_t)MU->dur_s * 10u);     /* v63: 0..3328 = 13 keys (Esc, F1..F12) x 256 */
    uint8_t ar = MU->acc[0], ag = MU->acc[1], ab = MU->acc[2];
    if (ar < 40 && ag < 40 && ab < 40) { ar = 110; ag = 231; ab = 183; }
    for (int k = 0; k < 13; k++) {
        int lv = (int)u - k * 256; if (lv < 0) lv = 0; if (lv > 256) lv = 256;
        int base = 20;                                       /* not reached yet: 20/256 of the colour */
        int w = base + ((256 - base) * lv >> 8);
        int i = k;                                           /* v63: internal LED = row * 21 + column: Esc 0, F1 1 .. F12 12 */
        r[i] = (uint8_t)(ar * w >> 8); g[i] = (uint8_t)(ag * w >> 8); bl[i] = (uint8_t)(ab * w >> 8); m[i] = 255;
    }
}

/* ---- knob button: short press goes out on release, a hold of KLOCK_US locks / unlocks all keys ---- */
static void emit_raw(int c, uint8_t v, uint8_t changed)   /* a key event without touching the debounce state */
{
    *(volatile uint32_t *)0x20000084 = changed;
    EV[3] = (uint8_t)c;
    *(volatile uint32_t *)0x20000080 = v;
    ((void (*)(void))(0x38be | 1))();
}
static void kbtn_tick(void)                                /* every scan pass (fx_col of the knob column) */
{
    if (!mu_ok()) return;
    uint32_t t = now_us();
    if (MU->kdown && !MU->kfired && t - MU->kt >= KLOCK_US && (MU->klock || !gm_page())) {   /* r8: no lock from the game page */
        MU->kfired = 1; MU->klock = (uint8_t)!MU->klock;
        UI->dirty |= D_ALL;
    }
    if (MU->krel && t - MU->krel_t >= 40000u && !(*(volatile uint8_t *)0x20000061 == 1 && t - MU->krel_t < 500000u)) {   /* s10: not before the press has gone out */
        MU->krel = 0; emit_raw(KNOB_COL, 0, KNOB_BIT); }   /* the delayed release */
}
/* filters one column's changes; returns the bits that still go to stock */
static uint8_t key_gate(int c, uint8_t v, uint8_t ch)
{
    mu_init();
    if (c == KNOB_COL && (ch & KNOB_BIT)) {
        ch &= (uint8_t)~KNOB_BIT;
        if (v & KNOB_BIT) { MU->kdown = 1; MU->kfired = 0; MU->kt = now_us(); }
        else if (MU->kdown) {
            MU->kdown = 0;
            if (!MU->kfired && !MU->klock && gm_page() && !(*(volatile uint8_t *)(0x2000138d + 11) & 0x20)) {
                /* r8: on the game page the knob is the start button, also in volume mode (0x2000004e = 0, stock would send
                   mute): the menu event goes straight into the ring, as Fn + Enter does */
                *(volatile uint16_t *)0x20000074 = 0;
                ((void (*)(int))(0x107a8 | 1))(12);
            } else if (!MU->kfired && !MU->klock && !MU->krel) {      /* short press: send press now, release in 40 ms */
                emit_raw(KNOB_COL, KNOB_BIT, KNOB_BIT);
                MU->krel = 1; MU->krel_t = now_us();
            }
        }
    }
    uint8_t press = (uint8_t)(ch & v), rel = (uint8_t)(ch & ~v);
    if (MU->klock) { MU->sup[c] |= press; ch &= (uint8_t)~press; }      /* locked: no new presses */
    if ((ch & v) && gm_playing()) {                                     /* r7: reflex game: presses go to the game only */
        uint8_t gp = (uint8_t)(ch & v);
        MU->sup[c] |= gp; ch &= (uint8_t)~gp;
        for (int b = 0; b < 8; b++) if (gp >> b & 1) gm_key(c * 8 + b);
    }
    uint8_t s = (uint8_t)(rel & MU->sup[c]);                            /* releases of dropped presses */
    if (s) { MU->sup[c] &= (uint8_t)~s; ch &= (uint8_t)~s; }
    /* v62: Fn + arrows = knob turn (left/up 9, right/down 8), Fn + Enter = knob press; the keys go nowhere else */
    if (c >= 12 && ch) {
        static const uint8_t NAVBITS[3] = { 0x20, 0x38, 0x20 };          /* 12: Left b5; 13: Enter b3 Up b4 Down b5; 14: Right b5 */
        uint8_t nb = (uint8_t)(ch & NAVBITS[c - 12]);
        uint8_t held = MU->fnnav[c - 12];
        uint8_t r2 = (uint8_t)(nb & ~v & held);                          /* releases of keys pressed with Fn */
        if (r2) { MU->fnnav[c - 12] &= (uint8_t)~r2; ch &= (uint8_t)~r2; }
        uint8_t p2 = (uint8_t)(nb & v);
        if (p2 && (*(volatile uint8_t *)(0x2000138d + 11) & 0x20)) {                                 /* Fn (col 11 row 5) is down */
            for (int b = 3; b <= 5; b++) if (p2 & (1 << b)) {
                int e = c == 12 ? 9 : c == 14 ? 8 : b == 3 ? 12 : b == 4 ? 9 : 8;
                ((void (*)(int))(0x107a8 | 1))(e);
            }
            MU->fnnav[c - 12] |= p2; ch &= (uint8_t)~p2;
        }
    }
    return ch;
}
