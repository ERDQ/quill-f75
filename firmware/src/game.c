/* ---------- r7: reflex game (Settings > Reflex game) ----------
   A key lights up, press it: 10 rounds, average / best / record on the screen. While a round runs no key press reaches
   the computer (key_gate, the way the knob key lock does it: MU->sup also swallows the matching releases); a press
   counts from the moment the main loop hands the key on, the light from the moment its PWM value is written.
   Esc ends the game, turning the knob leaves the page, three timeouts in a row end it too, so keys always come back.
   A wrong or an early press costs GM_PEN_US on that round.
   The LEDs are written straight into the stock PWM values (what 0xb128 does for the indicator keys): the brightness
   setting does not matter (works at 0) and the effect arrays, colour and settings are not touched. While the game
   owns the LEDs the stock draw 0xdb8e is skipped (fx_loop_db8e); its next frame writes every LED again.
   At 12 / 16 kHz the LEDs are dark: the game goes down to 4 kHz and puts the old speed back when it is left.
   Main loop only (at 4 / 8 kHz the key consumer runs there too). Included from ui.c before mus.c. */
#define GM_ROUNDS 10
#define GM_PEN_US 200000u
#define GM_LIMIT_US 2000000u                       /* not pressed: the round counts as this */
#define GM_STEP_US 600000u                         /* 3, 2, 1 */
#define GM_SHOW_US 350000u                         /* result of a round, also how long a wrong key stays red */
#define GM_ESC 0x29
enum { GM_IDLE, GM_COUNT, GM_WAIT, GM_LIT, GM_SHOW, GM_DONE };
typedef struct {
    uint32_t magic, t, wait, wrong_t, drawn, pen, sum;   /* t: start of the state (us) */
    uint16_t last, best, avg, rec;                 /* ms; rec 0 = none */
    uint8_t st, step, round, target, wrong, errs, misses, streak;   /* wrong: key index, 0xff = none */
    uint8_t rev, quit, fresh, hit, newrec, scan_back, dirty, pad;   /* rev: screen changed; scan_back: old scan mode + 1 */
} gm_t;
_Static_assert(sizeof(gm_t) <= 0x40, "gm_t");
#define GM ((volatile gm_t *)0x20002f00)           /* free RAM: stock stack top 0x20002d60 .. 0x20003000 */
#define GM_MAGIC 0x474D3031u
#define SAVED_REC ((const volatile uint8_t *)0x906d)   /* 0xA7, ms low, ms high (a firmware flash clears it) */
#define PWM_R ((volatile uint16_t *)0x200017ca)
#define PWM_G ((volatile uint16_t *)0x200018f0)
#define PWM_B ((volatile uint16_t *)0x20001a16)
static uint32_t now_us(void);
static int scan_mode(void);
static void scan_mode_set(int m);
static int klocked(void);
static void ensure_state(void);

static void gm_init(void)
{
    if (GM->magic == GM_MAGIC) return;
    volatile uint8_t *z = (volatile uint8_t *)GM;
    for (unsigned i = 0; i < sizeof(gm_t); i++) z[i] = 0;
    GM->magic = GM_MAGIC; GM->wrong = 0xff;
    GM->rec = SAVED_REC[0] == 0xA7 ? (uint16_t)(SAVED_REC[1] | SAVED_REC[2] << 8) : 0;
}
static int gm_playing(void) { return GM->magic == GM_MAGIC && GM->st >= GM_COUNT && GM->st <= GM_SHOW; }
static int gm_page(void) { return UI->magic == UI_MAGIC && UI->dbm == 11 && PAGE == PG_CONFIG; }   /* r8 */
static uint8_t gm_led(int k) { return T2[T1[k * 2] * 8 + T1[k * 2 + 1]]; }
static uint8_t gm_hid(int k) { return ((const uint8_t *)0x13c88)[k]; }
static void gm_state(int st) { GM->st = (uint8_t)st; GM->t = now_us(); GM->dirty = 1; }
static void gm_screen(void) { GM->rev++; UI->dirty = D_ALL; }

/* letters, digits, punctuation, Enter, Backspace, Tab, Space: HID 0x04..0x38 without Esc */
static int gm_can(int k)
{
    uint8_t h = gm_hid(k), l = gm_led(k);
    return h >= 0x04 && h <= 0x38 && h != GM_ESC && l < NLED && l != 20;
}
static void gm_next(void)                          /* dark, then a new key after a random time */
{
    int k = GM->target;
    for (int i = 0; i < 200; i++) { int n = (int)(rnd() % 120u); if (n != GM->target && gm_can(n)) { k = n; break; } }
    GM->target = (uint8_t)k;
    GM->wait = 700000u + rnd() % 1600000u;
    gm_state(GM_WAIT);
}
static void gm_start(void)
{
    gm_init();
    ensure_state();
    ST->rng ^= now_us(); if (!ST->rng) ST->rng = 0x9e3779b9u;
    GM->round = GM->errs = GM->misses = GM->streak = GM->newrec = GM->quit = GM->hit = 0;
    GM->sum = GM->pen = 0; GM->last = GM->best = GM->avg = 0; GM->wrong = GM->target = 0xff;
    GM->step = 3;
    gm_state(GM_COUNT);
    gm_screen();
}
static void gm_round_end(uint32_t us, int hit)
{
    us += GM->pen; GM->pen = 0;
    GM->sum += us;
    GM->last = (uint16_t)(us / 1000u);
    GM->hit = (uint8_t)hit; GM->round++;
    if (hit) { GM->streak = 0; if (!GM->best || GM->last < GM->best) GM->best = GM->last; }
    else { GM->misses++; GM->streak++; }
    gm_state(GM_SHOW);
    gm_screen();
}
static void gm_finish(void)
{
    GM->avg = GM->round ? (uint16_t)(GM->sum / GM->round / 1000u) : 0;
    if (GM->round == GM_ROUNDS && !GM->misses && (!GM->rec || GM->avg < GM->rec)) {
        GM->rec = GM->avg; GM->newrec = 1;
        uint8_t b[3] = { 0xA7, (uint8_t)GM->rec, (uint8_t)(GM->rec >> 8) };
        gm_state(GM_DONE);                         /* before the flash write: keys go to the computer again */
        fx_flashw(0x9000, b, 0x6d, 3);
    } else gm_state(GM_DONE);
    gm_screen();
}
static void gm_key(int k)                          /* key_gate: a press while a game runs (it goes nowhere else) */
{
    uint32_t now = now_us();
    *(volatile uint16_t *)0x20000074 = 0;          /* stock idle counter, as every key does (no sleep on 2.4G) */
    if (gm_hid(k) == GM_ESC) { GM->quit = 1; return; }
    if (GM->st == GM_LIT && k == GM->target) { gm_round_end(now - GM->t, 1); return; }
    if (GM->st != GM_LIT && GM->st != GM_WAIT) return;
    if (GM->errs < 255) GM->errs++;
    if (GM->pen < 20u * GM_PEN_US) GM->pen += GM_PEN_US;
    GM->wrong = (uint8_t)k; GM->wrong_t = now; GM->dirty = 1;
    if (GM->st == GM_WAIT) GM->t = now;            /* too early: the wait starts again, so hammering gains nothing */
}
static void gm_leave(void)
{
    GM->st = GM_IDLE; GM->quit = 0; GM->wrong = 0xff;
    if (GM->scan_back) { int m = GM->scan_back - 1; GM->scan_back = 0; scan_mode_set(m); }
}
static void gm_tick(void)                          /* every main loop, from the menu task */
{
    if (GM->magic != GM_MAGIC) return;
    if (UI->dbm != 11) { if (GM->st != GM_IDLE || GM->scan_back) gm_leave(); return; }
    if (!gm_playing()) return;
    if (GM->quit || klocked()) { gm_leave(); gm_screen(); return; }
    int m = scan_mode();
    if (m >= 2) { GM->scan_back = (uint8_t)(m + 1); scan_mode_set(0); }   /* LEDs are dark at 12 / 16 kHz */
    *(volatile uint16_t *)(0x200001f4 + 0x1a) = 0; /* menu idle timer: stay on this page */
    uint32_t now = now_us(), d = now - GM->t;
    if (GM->wrong != 0xff && now - GM->wrong_t >= GM_SHOW_US) { GM->wrong = 0xff; GM->dirty = 1; }
    switch (GM->st) {
    case GM_COUNT:
        if (d < GM_STEP_US) break;
        if (--GM->step == 0) { gm_next(); gm_screen(); break; }
        gm_state(GM_COUNT); gm_screen();
        break;
    case GM_WAIT:
        if (d >= GM->wait && GM->wrong == 0xff) { gm_state(GM_LIT); GM->fresh = 1; }   /* t is set again when it is lit */
        break;
    case GM_LIT:
        if (!GM->fresh && d >= GM_LIMIT_US) gm_round_end(GM_LIMIT_US, 0);
        break;
    case GM_SHOW:
        if (d < GM_SHOW_US) break;
        if (GM->round >= GM_ROUNDS || GM->streak >= 3) gm_finish();
        else { gm_next(); gm_screen(); }
        break;
    }
}

static void gm_set(int k, uint8_t r, uint8_t g, uint8_t b)
{
    if (k >= 120) return;
    uint8_t l = gm_led(k);
    if (l < NLED && l != 20) { PWM_R[l] = r; PWM_G[l] = g; PWM_B[l] = b; }
}
/* instead of the stock draw: 1 = the game owns the LEDs. Written on a change and every 20 ms */
static int gm_leds(void)
{
    if (!gm_playing() || S[0x1e]) return 0;        /* S+0x1e: stock has the LEDs switched off (sleep) */
    uint32_t now = now_us();
    if (!GM->dirty && now - GM->drawn < 20000u) return 1;
    GM->dirty = 0; GM->drawn = now;
    for (int i = 0; i < NLED; i++) PWM_R[i] = PWM_G[i] = PWM_B[i] = 0;
    switch (GM->st) {
    case GM_COUNT: gm_set(1 + GM->step * 8, 110, 231, 183); break;         /* the keys 3, 2, 1 (index column * 8 + 1) */
    case GM_LIT:   gm_set(GM->target, 200, 255, 255); break;
    case GM_SHOW:  if (GM->hit) gm_set(GM->target, 0, 255, 40); else gm_set(GM->target, 255, 0, 0); break;
    }
    if (GM->wrong != 0xff) gm_set(GM->wrong, 255, 0, 0);
    if (GM->st == GM_LIT && GM->fresh) { GM->fresh = 0; GM->t = now_us(); }
    return 1;
}

static char *gm_ms(char *p, int v) { p = num(p, v, 1); return sput(p, " ms"); }
static void page_game(void)
{
    char b[40], *p;
    title(T("Refleks oyunu", "Reflex game"));
    if (GM->magic != GM_MAGIC) return;
    int cy = vc(&f_title, 54);
    if (GM->st == GM_IDLE) {
        text(&f_body, 64, vc(&f_body, 48), T("Yanan tuşa bas", "Hit the lit key"), C_TEXT, 1);
        text(&f_small, 64, vc(&f_small, 66), T("10 tur, yanlış +200 ms", "10 rounds, wrong +200 ms"), C_DIM, 1);
        if (GM->rec) { p = sput(b, T("Rekor ", "Record ")); gm_ms(p, GM->rec); text(&f_body, 64, vc(&f_body, 88), b, C_ACC, 1); }
        text(&f_small, 64, vc(&f_small, 117), T("Knob'a bas: başla", "Press knob: start"), C_DIM, 1);
        return;
    }
    if (GM->st == GM_COUNT) {
        num(b, GM->step, 1);
        text(&f_title, 64, cy, b, C_ACC, 1);
        text(&f_small, 64, vc(&f_small, 80), T("Hazırlan", "Get ready"), C_DIM, 1);
        text(&f_small, 64, vc(&f_small, 117), T("Esc: çık", "Esc: quit"), C_DIM, 1);
        return;
    }
    if (GM->st == GM_DONE) {
        gm_ms(b, GM->avg);
        text(&f_title, 64, cy, b, GM->newrec ? C_ACC : C_TEXT, 1);
        text(&f_small, 64, vc(&f_small, 34), GM->newrec ? T("Yeni rekor!", "New record!") : T("Ortalama", "Average"),
             GM->newrec ? C_ACC : C_DIM, 1);
        if (GM->best) { p = sput(b, T("en iyi ", "best ")); gm_ms(p, GM->best); } else sput(b, "-");
        text(&f_small, 64, vc(&f_small, 76), b, C_DIM, 1);
        p = num(b, GM->errs, 1); p = sput(p, T(" hata, ", " wrong, ")); p = num(p, GM->misses, 1); sput(p, T(" kaçan", " missed"));
        text(&f_small, 64, vc(&f_small, 89), b, C_DIM, 1);
        if (GM->rec && !GM->newrec) { p = sput(b, T("rekor ", "record ")); gm_ms(p, GM->rec); text(&f_small, 64, vc(&f_small, 102), b, C_DIM, 1); }
        text(&f_small, 64, vc(&f_small, 118), T("Knob'a bas: yeniden", "Press knob: again"), C_DIM, 1);
        return;
    }
    /* a round: the last time, big; how far the game is */
    if (!GM->round) text(&f_title, 64, cy, "...", C_DIM, 1);
    else if (GM->hit) { gm_ms(b, GM->last); text(&f_title, 64, cy, b, C_TEXT, 1); }
    else text(&f_title, 64, cy, T("Kaçtı", "Missed"), C_RED, 1);
    p = num(b, GM->round, 1); p = sput(p, " / "); num(p, GM_ROUNDS, 1);
    text(&f_small, 64, vc(&f_small, 80), b, C_DIM, 1);
    rrect(14, 94, 114, 98, 2, C_CARD);
    if (GM->round) rrect(14, 94, 14 + GM->round * 100 / GM_ROUNDS, 98, 2, C_ACC);
    text(&f_small, 64, vc(&f_small, 117), T("Esc: çık", "Esc: quit"), C_DIM, 1);
}
