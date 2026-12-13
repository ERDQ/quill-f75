#!/usr/bin/env python3
"""v105h: battery level on the right-hand column (Del, PgUp, PgDn, End). Run inside the patch folder after
add_lat.py, add_lean.py and add_fbar.py.

  - the four keys are one gauge, End at the bottom, Del at the top, 25 % a key: a full key is lit, the key the
    level is in is lit in part, the rest stay faintly lit so the gauge's place shows
  - green; below 15 % (and not charging) it fades to red over ~1.5 s, back to green at 17 % or when charging
  - charging: the key the level is in breathes slowly (2 s)
  - drawn on top of every lighting mode, after the effect and before the brightness scaling, so it follows the
    brightness setting. The effect itself never sees it: the four LEDs' own values go back right after the
    compositor, so effects that keep state in the LED arrays (per-key custom mode, stock effects) are untouched
  - not shown with the lighting off (mode 0), while the keys are locked (red breath), and at 12/16 kHz scan,
    where the whole LED engine is off
  - Settings > "Pil tuşları" / "Battery keys" switches it (saved at 0x906b: 0xE0 = off, anything else = on, so a
    fresh image starts on). 04 D2: second mask byte [5] bit 1 sets it from byte [17]; reply byte [16] (packet
    byte 24) = on
  - runs in the main loop only (LED compositor), nothing in the key-scan interrupt

ui.c and hx.c come fresh from the build commands (.pre_aurora / .pre_lat copies); bat.c is written by this
script. Stops without writing anything when an anchor is missing (different source version)."""
import os, sys

BAT_C = r'''/* ---------- v105h: battery level on Del, PgUp, PgDn, End (written by add_bat.py) ----------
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
'''

ED = {}
ED['ui.c'] = [
("""static int mus_enabled(void); static void set_mus(int on); static int fbar_enabled(void);   /* v65, v105e: mus.c */""",
 """static int mus_enabled(void); static void set_mus(int on); static int fbar_enabled(void);   /* v65, v105e: mus.c */
static int bat_enabled(void); static void bat_set(int on);   /* v105h: bat.c */"""),
("""    const char *k[14] = {""", """    const char *k[15] = {"""),
("""                         T("Tarama", "Scan"), T("Gecikme testi", "Latency test") };""",
 """                         T("Tarama", "Scan"), T("Pil tuşları", "Battery keys"), T("Gecikme testi", "Latency test") };"""),
("""    const char *v[14] = {""", """    const char *v[15] = {"""),
("""cn, SCAN_LBL[scan_mode()], ">" };""",
 """cn, SCAN_LBL[scan_mode()],
                          bat_enabled() ? T("Açık", "On") : T("Kapalı", "Off"), ">" };   /* v105h */"""),
("""    if (UI->dbm == 4) sel = 14;""",
 """    if (UI->dbm == 10) sel = 14;                        /* v105h: Battery keys row */
    if (UI->dbm == 4) sel = 15;"""),
("""fbar_enabled() * 99991""", """fbar_enabled() * 99991 + bat_enabled() * 13337"""),
("""            if (ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }
        } else if (UI->dbm == 4) {                       /* Latency test row selected */
            if (ev == EV_LEFT) { UI->dbm = 9; ev_pop(); return; }""",
 """            if (ev == EV_RIGHT) { UI->dbm = 10; ev_pop(); return; }
        } else if (UI->dbm == 10) {                      /* v105h: Battery keys row: press switches it */
            if (ev == EV_LEFT) { UI->dbm = 9; ev_pop(); return; }
            if (ev == EV_PRESS) { bat_set(!bat_enabled()); ev_pop(); return; }
            if (ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }
        } else if (UI->dbm == 4) {                       /* Latency test row selected */
            if (ev == EV_LEFT) { UI->dbm = 10; ev_pop(); return; }"""),
("""#include "mus.c"
#include "hx.c\"""", """#include "mus.c"
#include "bat.c"                                  /* v105h: battery keys (written by add_bat.py) */
#include "hx.c\""""),
("""uint32_t fx_ledloop_c(void)
{
    if (UI->magic == UI_MAGIC) scan_only();          /* v49: every LED (was every 8th) */
    return *(const volatile uint8_t *)0x8f7d;
}
__attribute__((naked)) void fx_ledloop(void)
{
    __asm volatile("push {r1, r2, r3, lr}\\n\\tbl fx_ledloop_c\\n\\tpop {r1, r2, r3, pc}\\n");
}""",
 """/* v105h: r5 is the compositor's LED counter (0 at the first check, the count at the last): the battery gauge goes
   over the four LEDs before the first one and their own values come back after the last. */
uint32_t fx_ledloop_c(uint32_t i)
{
    if (UI->magic == UI_MAGIC) scan_only();          /* v49: every LED (was every 8th) */
    uint32_t n = *(const volatile uint8_t *)0x8f7d;
    if (i == 0) bat_frame_in(); else if (i >= n) bat_frame_out();
    return n;
}
__attribute__((naked)) void fx_ledloop(void)
{
    __asm volatile("push {r1, r2, r3, lr}\\n\\tmovs r0, r5\\n\\tbl fx_ledloop_c\\n\\tpop {r1, r2, r3, pc}\\n");
}"""),
]
ED['hx.c'] = [
("""   reply [8..]: 'S' 'T' 1 debounce socd rt music brightness speed,""",
 """   v105h: [5] bit1 [17] battery keys 0/1 (saved), reply [16] battery keys on
   reply [8..]: 'S' 'T' 1 debounce socd rt music brightness speed,"""),
("""    o[15] = (uint8_t)scan_mode();""",
 """    o[15] = (uint8_t)scan_mode();
    o[16] = (uint8_t)bat_enabled();                 /* v105h */"""),
("""    if (pk[5] & 1) scan_mode_set(pk[16]);           /* v98: at once, no flash write */""",
 """    if (pk[5] & 1) scan_mode_set(pk[16]);           /* v98: at once, no flash write */
    if (pk[5] & 2) { bat_init(); BAT->want = pk[17] ? 2 : 1; }   /* v105h: flash write in the main loop */"""),
("""    if (!HX->set_mask) return;""", """    bat_service();                                  /* v105h */
    if (!HX->set_mask) return;"""),
]


def main():
    here = sys.argv[1] if len(sys.argv) > 1 else '.'
    src = {f: open(os.path.join(here, f)).read() for f in ED}
    if 'fbar_enabled' not in src['ui.c']:
        sys.exit('ui.c has no fbar: run add_lat.py, add_lean.py and add_fbar.py first; nothing written')
    if 'bat_enabled' in src['ui.c'] or 'bat_enabled' in src['hx.c']:
        sys.exit('ui.c or hx.c already has the battery keys: copy them back from ui.c.pre_aurora / hx.c.pre_lat '
                 'first, then run add_lat.py, add_lean.py, add_fbar.py and this again; nothing written')
    out = {}
    for f, eds in ED.items():
        t = src[f]
        for i, (a, b) in enumerate(eds):
            n = t.count(a)
            if n != 1:
                sys.exit('%s: anchor %d found %d times; nothing written (different source version?)' % (f, i + 1, n))
            t = t.replace(a, b)
        out[f] = t
    open(os.path.join(here, 'bat.c'), 'w').write(BAT_C)
    print('wrote bat.c')
    for f, t in out.items():
        open(os.path.join(here, f), 'w').write(t)
        print('patched', f)
    print('v105h battery keys applied: Del, PgUp, PgDn, End show the battery; Settings > Pil tuşları switches it')


if __name__ == '__main__':
    main()
