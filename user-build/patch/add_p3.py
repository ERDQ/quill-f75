#!/usr/bin/env python3
"""v105f/v105g: three-endpoint poll probe (04 DE C3). Run inside the patch folder after add_lat.py, add_lean.py and
add_fbar.py. Only adds a probe: nothing changes until the host sends 04 DE C3.

Question it answers: in one 125 us window, in which order does the host controller poll 0x81, 0x84 and 0x86, and
does the 64 byte packet on 0x84 push the next endpoint about 50 us later? The idea behind it (two keyboards with a
long packet between them, two reports per 125 us) only works if 0x86 comes after 0x84 and lands ~60 us after 0x81.

  04 DE C3     start: EP1 is armed with the boot report it holds (8 B), EP4 with 64 zero bytes, EP6 with 8 zero
               bytes, and each is armed again on every host ACK, so every poll returns data. Stops by itself after
               24000 ACKs (~1 s at 8 kHz each). Needs f75_poll with eps=0x81,0x84,0x86 exp=0, aulad stopped.
  04 DE CB p   report page p: 0 counts, 1 gaps EP1 ACK -> EP4 ACK, 2 gaps EP1 ACK -> EP6 ACK, 3 gaps EP4 -> EP6;
               gaps in 8 us bins 0..127 us (u16 each).

v105g: after each ACK the endpoint is handed back with EPnCTL = ACK | count only (the data stays in the USB
SRAM), no 64 byte copy in the interrupt: rules out the keyboard's own re-arm time as the reason for low poll rates.

Probe state at 0x20004400 (free RAM between the stock stack top 0x20002d60 and the lean state 0x20004700).
ui.c comes fresh from the build commands (.pre_aurora copy), so no backup is kept. Stops without writing anything
when an anchor is missing (different source version)."""
import os, sys

PP_ARM = """static void pp_arm(int ep)
{
    if (ep == 1) { EP_ARM(1, (const uint8_t *)0x200000a1, 8); return; }
    int r = EP_ARM(2, (const uint8_t *)0x2000139c, 16);
    PP->r2[r == 0 ? 0 : r == 1 ? 1 : 2]++;
}
"""
P3_CODE = """/* v105f: three-endpoint poll probe (04 DE C3 start, 04 DE CB p report page p), see add_p3.py */
typedef struct {
    uint32_t on, n1, n4, n6, t0, t_end, bits, busy, t1, t4;
    uint16_t g[3][16];                                    /* EP1->EP4, EP1->EP6, EP4->EP6 ACK gaps, 8 us bins */
} p3_t;
#define P3 ((volatile p3_t *)0x20004400)
#define P3_ON 0x50503033u
static const uint8_t p3_zero[64] = { 0 };
static void p3_arm(int ep)                               /* first arm: copies the data into the USB SRAM */
{
    int r = ep == 1 ? EP_ARM(1, (const uint8_t *)0x200000a1, 8) : EP_ARM(ep, p3_zero, ep == 4 ? 64 : 8);
    if (r) P3->busy++;
}
static void p3_rearm(int ep)                             /* v105g: after an ACK the data is still in the USB SRAM: */
{                                                        /* hand it back to the host (EPnCTL = ACK | count) without copying */
    volatile uint32_t *ctl = (volatile uint32_t *)(0x4005c018u + 4u * (uint32_t)ep);
    uint32_t c = *ctl;
    if ((int32_t)c < 0 && (c >> 29) == 4) *ctl = 0xa0000000u | (ep == 4 ? 64u : 8u);
    else P3->busy++;
}
static void p3_gap(int k, uint32_t from, uint32_t t)
{
    uint32_t d = t - from;
    if (from && d < 128) { volatile uint16_t *b = &P3->g[k][d >> 3]; if (*b != 0xffff) (*b)++; }
}
static void p3_irq(uint32_t s)
{
    if (P3->on != P3_ON) return;
    P3->bits |= s;
    if (!(s & 0x2900)) return;
    uint32_t t = now_us() | 1;
    if (s & 0x100) { P3->n1++; P3->t1 = t; p3_rearm(1); }
    if (s & 0x800) { P3->n4++; p3_gap(0, P3->t1, t); P3->t4 = t; p3_rearm(4); }
    if (s & 0x2000) { P3->n6++; p3_gap(1, P3->t1, t); p3_gap(2, P3->t4, t); p3_rearm(6); }
    if (P3->n1 + P3->n4 + P3->n6 >= 24000) { P3->on = 0; P3->t_end = t; }
}
static void p3_cmd(volatile uint8_t *pk, int op)
{
    if (op == 0xC3) {
        for (unsigned i = 0; i < sizeof(p3_t) / 4; i++) ((volatile uint32_t *)P3)[i] = 0;
        P3->t0 = now_us() | 1; P3->on = P3_ON;
        p3_arm(1); p3_arm(4); p3_arm(6);
        pk[5] = 0;
    }
    int page = pk[5] & 3;
    volatile uint8_t *o = pk + 8;
    o[0] = 'P'; o[1] = '3'; o[2] = P3->on == P3_ON; o[3] = (uint8_t)page;
    if (page == 0) {
        uint32_t v[8] = { P3->n1, P3->n4, P3->n6, P3->t0, P3->t_end, P3->bits, P3->busy, sizeof(p3_t) };
        for (int i = 0; i < 8; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> 8 * b);
    } else {
        for (int i = 0; i < 16; i++) { uint16_t v = P3->g[page - 1][i]; o[4 + i * 2] = (uint8_t)v; o[5 + i * 2] = (uint8_t)(v >> 8); }
    }
    pk[4] = 0xCB;                                         /* a re-run only reports */
}
"""

ED = [
    (PP_ARM, PP_ARM + P3_CODE),
    ("""    if (op == 0xC1 || op == 0xCA) {                                   /* v100: poll probe start / report */""",
     """    if (op == 0xC3 || op == 0xCB) { p3_cmd(pk, op); return; }       /* v105f: three-endpoint poll probe */
    if (op == 0xC1 || op == 0xCA) {                                   /* v100: poll probe start / report */"""),
    ("""    if (PP->on != 0x50503031u) lt_ack(s);                /* v104 lat 3 */""",
     """    if (PP->on != 0x50503031u && P3->on != P3_ON) lt_ack(s);   /* v104 lat 3; v105f: not while probing */
    p3_irq(s);                                           /* v105f */"""),
]


def main():
    here = sys.argv[1] if len(sys.argv) > 1 else '.'
    p = os.path.join(here, 'ui.c')
    t = open(p).read()
    if 'P3_ON' in t:
        sys.exit('ui.c already has the v105f probe: copy ui.c back from ui.c.pre_aurora first, then run add_lat.py, '
                 'add_lean.py, add_fbar.py and this again; nothing written')
    if 'fbar_enabled' not in t:
        sys.exit('run add_fbar.py first (v105f builds on v105e); nothing written')
    for i, (a, b) in enumerate(ED):
        n = t.count(a)
        if n != 1:
            sys.exit('ui.c: anchor %d found %d times; nothing written (different source version?)' % (i + 1, n))
        t = t.replace(a, b)
    open(p, 'w').write(t)
    print('patched ui.c')
    print('v105g p3 applied: 04 DE C3 three-endpoint poll probe (fast re-arm)')


if __name__ == '__main__':
    main()
