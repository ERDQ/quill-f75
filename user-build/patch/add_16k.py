#!/usr/bin/env python3
"""v106 16k: a fourth scan speed, 16 kHz (LEDs off, wait 57 us, the v105b lean fast tick from RAM), on the Settings
menu's Scan row and 04 D2 (second mask bit 0, [16] = 3). Like the other speeds it is never saved: every reset starts
at 4 kHz. Leaving 16 kHz switches the lean tick off again. Run after add_lat.py and add_lean.py.
usage: python3 add_16k.py [dir]     (dir = the patch tree, default .); keeps <file>.pre_16k copies; stops without writing
anything when an anchor is missing."""
import os, shutil, sys

MARK = 'v106 16k'
EDITS = {'ui.c': [
("""static const char *const SCAN_LBL[3] = { "4 kHz", "8 kHz", "12 kHz" };""",
 """static const char *const SCAN_LBL[4] = { "4 kHz", "8 kHz", "12 kHz", "16 kHz" };   /* v106 16k */"""),
("""            if (ev == EV_PRESS) { scan_mode_set((scan_mode() + 1) % 3); UI->dirty = D_ALL; ev_pop(); return; }""",
 """            if (ev == EV_PRESS) { scan_mode_set((scan_mode() + 1) % 4); UI->dirty = D_ALL; ev_pop(); return; }   /* v106 16k */"""),
("""static int scan_mode(void) { int h = hs_active(); return h == 1 ? 2 : h == 2 || (UI->scan8 && rs_on(2)) ? 1 : 0; }
static void scan_mode_set(int m)
{
    if (m < 0 || m > 2 || m == scan_mode()) return;""",
 """/* v106 16k: 3 = 16 kHz: the 12 kHz tick with wait 57 us (tick period = wait + ~5.5 us: 58 measured 15750 ticks/s) run
   by the v105b lean tick from RAM (12 kHz from flash took 78 % of the CPU, the lean tick ~58 % at 15.7 kHz) */
#define HS16_MR0 (57u * 2 - 1)
/* v106b: the lean column loop goes from one column low to the next column's read in 23 + 3 + 3*settle instructions,
   the old RAM pass in 48 at settle 2. Settle 8 (26 + 24 = 50) gives the rows the old time to fall (else 1 then 2).
   v106 did it with extra flash reads after each column instead: that build crashed on the keyboard, so the lean
   code is again byte for byte the v105b one that ran to 15750 ticks/s. */
#define S16_SETTLE 8
static int scan_mode(void)
{
    int h = hs_active();
    return h == 1 ? (RS->hs_mr0 == HS16_MR0 ? 3 : 2) : h == 2 || (UI->scan8 && rs_on(2)) ? 1 : 0;
}
static void scan_mode_set(int m)
{
    if (m < 0 || m > 3 || m == scan_mode()) return;
    if (scan_mode() == 3) {                              /* v106 16k: leaving 16 kHz: lean tick off again */
        lean_arm(0);
        if (LT->magic == LT_MAGIC) LT->on &= (uint8_t)~LT_LEAN;
        RS->settle = 2;                                  /* v106b: back to the menu's settle */
    }"""),
("""    if (m == 1) { UI->scan8 = 1; scan8_apply(); return; }
    RS->hs_mr0 = 77 * 2 - 1;""",
 """    if (m == 1) { UI->scan8 = 1; scan8_apply(); return; }
    RS->hs_mr0 = 77 * 2 - 1;
    if (m == 3) {                                        /* v106 16k: only with the lean tick armed, else 12 kHz */
        if (LT->magic != LT_MAGIC) { lt_boot(); LT->magic = LT_MAGIC; }   /* first: lt_boot clears LN->go */
        lean_arm(1);
        if (LN->go == LN_GO) { RS->hs_mr0 = HS16_MR0; RS->settle = S16_SETTLE; LT->on |= LT_LEAN; LT->ver = 3; }
    }"""),
("""        LT->on = (uint8_t)(v & 0x1f); LT->ver = 3;
        lean_arm((v & LT_LEAN) != 0);""",
 """        if (scan_mode() == 3) v |= LT_LEAN;             /* v106 16k: 16 kHz needs it: stays on until the speed changes */
        LT->on = (uint8_t)(v & 0x1f); LT->ver = 3;
        lean_arm((v & LT_LEAN) != 0);"""),
], 'hx.c': [
("""   v98: [5] second mask: bit0 [16] scan speed 0 = 4 kHz, 1 = 8 kHz with LEDs, 2 = 12 kHz LEDs off (not saved)""",
 """   v98: [5] second mask: bit0 [16] scan speed 0 = 4 kHz, 1 = 8 kHz with LEDs, 2 = 12 kHz LEDs off (not saved),
     v106: 3 = 16 kHz LEDs off (lean tick from RAM, not saved)"""),
]}


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else '.'
    src = {f: open(os.path.join(d, f)).read() for f in EDITS}
    if MARK in src['ui.c']:
        print('already applied: nothing to do'); return
    if 'v105 lean' not in src['ui.c'] or 'lean_src' not in src['ui.c']:
        raise SystemExit('run add_lat.py and add_lean.py first')
    for f, eds in EDITS.items():
        for a, b in eds:
            if src[f].count(a) != 1: raise SystemExit('%s: anchor not found once, nothing written:\n%s' % (f, a[:120]))
            src[f] = src[f].replace(a, b)
    for f in EDITS:
        p = os.path.join(d, f)
        if not os.path.exists(p + '.pre_16k'): shutil.copy(p, p + '.pre_16k')
        open(p, 'w').write(src[f]); print('patched', f)
    print('v106 16k applied: build as usual; Settings > Scan now goes 4 / 8 / 12 / 16 kHz (or tools/scan.py 3)')


main()
