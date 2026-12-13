#!/usr/bin/env python3
"""v105 lean: switch 7 on top of v104 lat (run add_lat.py first). Run inside the patch folder (fx.c, ui.c, hx.c).

  bit 4 (16) lean fast tick: in the 12 kHz mode / 04 DE B8 fast tick with the LEDs off, the whole tick (timer restart,
             PWM pins off/on, RAM scan, pass bookkeeping, publish) runs from RAM (0x20004800) instead of the flash
             path (fx_ledirq -> hs_tick -> fx_scantick -> ram_pass, ~900 flash instructions at ~2.5 cycles each).
             Time stamps come from a cheap SysTick read (no loop, no divide). The knob and the peak sampler run from
             flash on every 4th tick only. Everything else (4 kHz, 8 kHz, the fast tick with LEDs, the verify mode, the
             flash scan variant) keeps the old path: the RAM code checks that first and hands back.

RAM only, OFF after every reset or replug, like the v104 switches (tools/lat.py lean). Idempotent; keeps
<file>.pre_lean copies; stops without writing anything when an anchor is missing."""
import os, shutil, sys

MARK = 'v105 lean'
ED = {}

ED['ui.c'] = [
# 1. switch bit + state block
("""enum { LT_ACK = 1, LT_PRIO = 2, LT_SAVE = 4, LT_PRIO2 = 8 };
""",
"""enum { LT_ACK = 1, LT_PRIO = 2, LT_SAVE = 4, LT_PRIO2 = 8, LT_LEAN = 16 };
/* v105 lean: the lean fast tick (switch 7). Code copied to LEAN_AT (free RAM between the stock stack top 0x20002d60
   and SBUF 0x20005000), its state just below it. LN->go must hold LN_GO: random RAM after a power-on cannot turn it on,
   and lt_boot clears it on every reset. */
typedef struct { uint32_t go, n, slow, t1, d, copied, fb, tset; uint32_t tab[45]; uint32_t lpw, fbm, fbu, rst, wdt; } ln_t;   /* tab: per column port, bit, settle */
_Static_assert(sizeof(ln_t) <= 0x100, "ln_t runs into the lean code");
#define LN ((volatile ln_t *)0x20004700)
#define LN_GO 0x4C4E3035u
#define LEAN_AT 0x20004800u
#define LEAN_MAX 0x800u
"""),
# 2. every reset: lean off
("""static void lt_boot(void) { volatile uint32_t *p = (volatile uint32_t *)LT; for (unsigned i = 0; i < sizeof(lt_t) / 4; i++) p[i] = 0; }
""",
"""static void lt_boot(void) { volatile uint32_t *p = (volatile uint32_t *)LT; for (unsigned i = 0; i < sizeof(lt_t) / 4; i++) p[i] = 0;
                            LN->go = 0;     /* v105 lean */
                            /* v105d: why this reset happened (SYS0_RSTST, sticky: stock never clears it), kept in
                               LN->rst, then cleared (write 1 to clear) so the next reset shows only its own reason; lt_cmd calls this
                               again, after the clear, so a 0 there keeps the value from boot */
                            { uint32_t r = *(volatile uint32_t *)0x40060014; if (r) { LN->rst = r; *(volatile uint32_t *)0x40060014 = r; } } }
static void lean_arm(int on);                /* v105 lean */
"""),
# 3. 04 DE D5: bit 4 too, and the lean state in the reply
("""        LT->on = (uint8_t)(v & 0x0f); LT->ver = 1;
""",
"""        LT->on = (uint8_t)(v & 0x1f); LT->ver = 3;
        lean_arm((v & LT_LEAN) != 0);                    /* v105 lean: copy the code to RAM (or stop using it) */
"""),
("""    for (int i = 0; i < 11; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(r[i] >> (8 * b));
}
static void rs_cmd(volatile uint8_t *pk)""",
"""    for (int i = 0; i < 11; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(r[i] >> (8 * b));
    o[6] = 3;                                            /* v105 lean: armed, copy result, lean ticks ran, ticks handed back */
    o[52] = LN->go == LN_GO; o[53] = (uint8_t)LN->copied; o[54] = LN->n != 0; o[55] = LN->fb != 0;
    o[7] = (uint8_t)(LN->lpw > 255 ? 255 : LN->lpw);   /* v105c: LPCTRL writes the lean tick had to make */
}
static void rs_cmd(volatile uint8_t *pk)"""),
# 4. the lean tick itself, the copy, and the stub in fx_ledirq
("""void fx_ledirq(void)
{
    if (UI->magic != UI_MAGIC) { ((void (*)(void))(0x60f4 | 1))(); return; }
""",
"""/* ---------- v105 lean fast tick (switch 7, 04 DE D5 bit 4) ----------
   The same work as hs_tick (LEDs off) + fx_scantick + ram_pass for the RAM scan, in one function that runs from RAM.
   It must stay self-contained (no calls, no division: a BL would point into nowhere once copied); lean_arm checks the
   copy and refuses a build whose code has a BL in it. Returns: bit 0 = run the knob now (every 4th tick), bit 1 = a
   pass is waiting (peak sampler), 0x80 = not for this mode: take the old path. With fin = 1 it only adds the flash
   part of a slow tick to the IRQ time (04 DF). */
static inline __attribute__((always_inline)) uint32_t ln_now(void)
{
    /* now_us without the re-read loop: nothing that changes UI->ms (SysTick) can run inside this IRQ. SysTick runs at
       48 MHz / 24000 (lean_arm checks RVR), one UI->ms is 500 us; x / 48 as (x * 43691) >> 21 */
    uint32_t m = UI->ms, c = *(volatile uint32_t *)0xe000e018;
    if ((*(volatile uint32_t *)0xe000ed04 & (1u << 26)) && c > 12000u) m++;
    return m * 500u + (((23999u - c) * 43691u) >> 21);
}
__attribute__((noinline, used, section(".text.zlean")))
/* v105b: the old RAM pass (ramscan_src) writes LPCTRL on entry and again just before it returns to flash, and reads
   flash in every column; the first lean build ran ~1-2 us stretches in RAM with neither and the keyboard reset at
   the first fast tick. Here too: LPCTRL on entry and before every return, and a flash read every few dozen
   instructions. FLT->stage 0xC0x marks how far a tick got (04 DE AB reads it after a reset). */
#define LN_FT() ((void)*(volatile const uint16_t *)COLBIT)
/* v105c: write LPCTRL only when it differs (the low half reads back: 0x0031 on the keyboard), then read flash a few
   times. v105b wrote it on entry and again a few instructions before every return to flash, and at 16 kHz crashed
   about once a minute, always a few instructions after the return (flash read wrong: stage C04, a pc and lr that no
   real call makes). v106 / v106b crashed the same way at once: only the layout differed. A write, even of the same
   value, seems to leave the flash unreliable for a moment. Normally nothing changes LPCTRL, so now there is no write. */
#define LN_LP(v) do { if ((*(volatile uint32_t *)0x40062000 & 0xffffu) != ((v) & 0xffffu)) { \
        *(volatile uint32_t *)0x40062000 = (v); LN_FT(); LN_FT(); LN_FT(); LN_FT(); LN_FT(); LN_FT(); LN_FT(); LN_FT(); \
        LN->lpw++; } } while (0)
#define LN_RET(x) do { LN_FT(); LN_LP(LP_ON); LN_FT(); return (x); } while (0)
uint32_t lean_src(uint32_t fin)
{
    volatile uint32_t *t = (volatile uint32_t *)0x40006000;
    if (fin) {
        uint32_t d = LN->d + (ln_now() - LN->t1);
        UI->cp_isr_sum += d - LN->d; if (d > UI->cp_isr_max) UI->cp_isr_max = d;
        LN_FT();
        return 0;
    }
    LN_FT();
    if (RS->magic != RS_MAGIC || !RS->hs || RS->hs_led || !RS->hs_was || RS->mode != 2 || RS->variant != 0) {
        LN->fb++; LN->fbm++; LN_FT(); return 0x80; }
    LN_FT();
    if (!UI->fast || UI->verify || UI->scan_k != 15 || UI->sh_col != 0 || LP_ON != 0x5AFA0031u) {
        LN->fb++; LN->fbu++; LN_FT(); return 0x80; }
    LN_LP(0x5AFA0031u);                                  /* as ramscan_src, v105c: only if it changed */
    /* v105d: v105c still reset at 16 kHz after ~1 min with no HardFault record and the watchdog flag set in SYS0_RSTST:
       at ~85 % IRQ load a long main-loop step (bit-banged I2C, screen, flash save) misses the stock timeout (TC 0x3e).
       While the lean tick runs, the timeout is the longest the WDT allows (TC 0xff, ~4x); stock wdt_init puts 0x3e back */
    if (*(volatile uint32_t *)0x40010008 != 0xffu) { *(volatile uint32_t *)0x40010008 = 0x5AFA00FFu; LN->wdt++; }
    FLT->stage = 0xC01;
    LN_FT();
    if (!(t[0xA8 / 4] & 1)) { t[0xAC / 4] = 1; LN_RET(0); }
    uint32_t t0 = ln_now(), r = 0;
    LN_FT();
    t[0] = 0; t[1] = 0;                                  /* as hs_tick: restart from 0 with the wait */
    t[0x20 / 4] = 0x5A000000u | RS->hs_mr0;
    t[0] |= 1;
    t[0xAC / 4] = 1;
    LN_FT();
    if (SCAN_FLAG) r = 2;
    if (UI->sh_full) {                                    /* a pass waited: hand it on first (as fx_scantick) */
        if (SCAN_FLAG) UI->sh_waits++;
        else {
            for (int i = 0; i < 15; i++) { SCAN_BUF[i] = UI->sh[i]; LN_FT(); }
            UI->sh_full = 0; SCAN_FLAG = 1;
            UI->t_pub = UI->t_ready ? UI->t_ready : t0; UI->t_ready = 0;
        }
    }
    LN_FT();
    if (SCAN_FLAG && UI->t_sh && t0 - UI->t_sh < SH_FRESH_US) { UI->sh_skips++; goto out; }
    LN_FT();
    GPA[1] |= 0xf0; GPC[1] |= 0x43ff;                     /* fast_setup */
    if (UI->t_scan) {                                     /* pass_stat */
        uint32_t g = t0 - UI->t_scan;
        if (g > UI->scan_max) UI->scan_max = g;
        if (g < 100000) {
            UI->scan_sum += g;
            LN_FT();
            if (++UI->scan_n >= 512) { UI->scan_avg = (uint16_t)(UI->scan_sum >> 9); UI->scan_sum = 0; UI->scan_n = 0; }
        }
    }
    UI->t_scan = t0;
    UI->t_sh = t0 | 1;
    LN_FT();
    /* stock 0x8d42: PWM off the LED pins for the scan */
    *(volatile uint32_t *)0x400020a4 = 0;
    *(volatile uint32_t *)0x40000098 = 0x5A000000u; *(volatile uint32_t *)0x40004098 = 0x5A000000u;
    *(volatile uint32_t *)0x40006098 = 0x5A000000u; *(volatile uint32_t *)0x4000a098 = 0x5A000000u;
    LN_FT();
    if (LN->tset != RS->settle + 1u) {                    /* column table: port, bit, settle loop count */
        for (int c = 0; c < 15; c++) {
            LN->tab[c * 3] = ((0x00c3u >> c) & 1) ? 0x40044000u : 0x40048000u;
            LN->tab[c * 3 + 1] = COLBIT[c]; LN->tab[c * 3 + 2] = RS->settle;
        }
        LN->tset = RS->settle + 1u;
    }
    LN_FT();
    *(volatile uint32_t *)0x40044028 = 0xf0; *(volatile uint32_t *)0x40048028 = 0x43ff;   /* all columns low */
    /* scan_body by hand: the same reads in the same order (column high, settle loop reading flash, rows B D A,
       column low, one more flash read), ~40 instead of ~65 instructions a column; only the raw port bits here,
       the 6 row bits are decoded below for the columns that changed */
    register uint32_t a0 __asm("r0") = (uint32_t)LN->tab, a1 __asm("r1") = (uint32_t)UI->rawk;
    register uint32_t a2 __asm("r2") = (uint32_t)COLBIT, a3 __asm("r3") = (uint32_t)(LN->tab + 45);
    __asm volatile(
        ".syntax unified\\n\\t"
        "push {r4-r7, lr}\\n\\t"
        "mov r4, r8\\n\\tmov r5, r9\\n\\tmov r6, r10\\n\\tmov r7, r11\\n\\tpush {r4-r7}\\n\\t"
        "mov r4, r12\\n\\tpush {r4}\\n\\t"
        "mov r12, r2\\n\\tmov r11, r3\\n\\t"
        "ldr r4, 8f\\n\\tmov r8, r4\\n\\tldr r4, 8f+4\\n\\tmov r9, r4\\n\\tldr r4, 8f+8\\n\\tmov r10, r4\\n\\t"
        "movs r2, #0\\n\\tmovs r4, #1\\n\\tmov lr, r4\\n"
        "1:\\n\\t"
        "ldmia r0!, {r4, r5, r6}\\n\\t"
        "str r5, [r4, #0x24]\\n\\t"                         /* column high */
        "mov r3, r12\\n"
        "2:\\n\\tldrh r7, [r3]\\n\\tsubs r6, r6, #1\\n\\tbhi 2b\\n\\t"   /* settle, reading flash */
        "mov r6, r8\\n\\tldr r6, [r6]\\n\\t"                  /* B */
        "mov r7, r9\\n\\tldr r7, [r7]\\n\\t"                  /* D */
        "mov r3, r10\\n\\tldr r3, [r3]\\n\\t"                 /* A */
        "str r5, [r4, #0x28]\\n\\t"                         /* column low */
        "mov r4, r12\\n\\tldrh r4, [r4]\\n\\t"
        "ldr r5, 8f+12\\n\\tands r6, r5\\n\\t"
        "ldr r5, 8f+16\\n\\tands r7, r5\\n\\tlsls r7, r7, #4\\n\\torrs r6, r7\\n\\t"
        "ldr r5, 8f+20\\n\\tands r3, r5\\n\\tlsls r3, r3, #2\\n\\torrs r6, r3\\n\\t"
        "ldr r7, [r1]\\n\\tcmp r7, r6\\n\\tbeq 3f\\n\\t"
        "str r6, [r1]\\n\\tmov r7, lr\\n\\torrs r2, r7\\n"
        "3:\\n\\tadds r1, r1, #4\\n\\tmov r7, lr\\n\\tlsls r7, r7, #1\\n\\tmov lr, r7\\n\\t"
        "cmp r0, r11\\n\\tbne 1b\\n\\t"
        "mov r4, r12\\n\\tldrh r4, [r4]\\n\\t"                   /* v105b: flash once more before the pops */
        "pop {r4}\\n\\tmov r12, r4\\n\\t"
        "pop {r4-r7}\\n\\tmov r8, r4\\n\\tmov r9, r5\\n\\tmov r10, r6\\n\\tmov r11, r7\\n\\t"
        "pop {r4-r7}\\n\\tpop {r3}\\n\\tmov lr, r3\\n\\t"
        "b 9f\\n\\t.p2align 2\\n"
        "8:\\n\\t.word 0x40046000, 0x4004a000, 0x40044000, 0x0008C000, 0x00080000, 0x000C0000\\n"
        "9:\\n\\t"
        : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3) :: "cc", "memory");
    uint32_t ch = a2;
    FLT->stage = 0xC02;
    /* stock 0x8c00: PWM back on the pins (duties are 0: LEDs stay dark) */
    *(volatile uint32_t *)0x40000098 = 0x5A00000Fu; *(volatile uint32_t *)0x40002098 = 0x5A000000u;
    *(volatile uint32_t *)0x40004098 = 0x5A00000Fu; *(volatile uint32_t *)0x4000a098 = 0x5A000000u;
    *(volatile uint32_t *)0x400020a4 = 0x7f0;
    LN_FT();
    *(volatile uint32_t *)0x40000098 |= 0x5AF00000u; *(volatile uint32_t *)0x40004098 |= 0x5AF00000u;
    *(volatile uint32_t *)0x4000a098 |= 0x5A000000u;
    LN_FT();
    if (ch) {
        for (int c = 0; c < 15; c++) if (LN_FT(), (ch >> c) & 1) {
            uint32_t k = UI->rawk[c];
            UI->sh[c] = (uint8_t)(((k >> 14) & 1) | ((k >> 15) & 1) << 1 | ((k >> 19) & 1) << 2 |
                                  ((k >> 23) & 1) << 3 | ((k >> 21) & 1) << 4 | ((k >> 20) & 1) << 5);
            LN_FT();
            if (UI->sh[c] != UI->rawprev[c]) { UI->rawprev[c] = UI->sh[c]; if (!UI->t_col[c]) UI->t_col[c] = t0 | 1; }
        }
    } else {                                              /* col_busy: nothing changed and nothing counting: no pass */
        uint32_t b = MU->magic == MU_MAGIC ? (uint32_t)(MU->kdown | MU->krel) : 0;
        for (int c = 0; c < 15; c++) { b |= C_CNT[c] | UI->lkm[c]; LN_FT(); }
        if (!b) goto out;
    }
    LN_FT();
    UI->sh_full = 1;
    if (!UI->t_ready) UI->t_ready = t0;
    if (!SCAN_FLAG) {
        for (int i = 0; i < 15; i++) { SCAN_BUF[i] = UI->sh[i]; LN_FT(); }
        UI->sh_full = 0; SCAN_FLAG = 1;
        UI->t_pub = UI->t_ready; UI->t_ready = 0;
    }
out:
    FLT->stage = 0xC03;
    LN_FT();
    if ((++LN->n & 3) == 0) { r |= 1; LN->slow++; }
    uint32_t t1 = ln_now(), d = t1 - t0;
    LN->t1 = t1; LN->d = d;
    LN_FT();                                             /* v105c: the LPCTRL check made this stretch longer */
    UI->cp_isr_sum += d; UI->cp_isr_n++; if (d > UI->cp_isr_max) UI->cp_isr_max = d;
    LN_RET(r);
}
__attribute__((section(".text.zlean_end"))) void lean_end(void) {}
/* copy the lean tick to RAM; LN->copied: 1 ok, 2 too big / misaligned, 3 has a BL, 4 copy differs, 5 SysTick not 2 kHz */
static void lean_arm(int on)
{
    LN->go = 0;
    if (!on) { *(volatile uint32_t *)0x40010008 = 0x5AFA003Eu; return; }   /* v105d: stock watchdog timeout back */
    const uint16_t *s = (const uint16_t *)((uint32_t)lean_src & ~1u), *e = (const uint16_t *)((uint32_t)lean_end & ~1u);
    uint32_t n = (uint32_t)((const uint8_t *)e - (const uint8_t *)s);
    LN->n = LN->slow = LN->fb = 0; LN->tset = 0; LN->lpw = LN->fbm = LN->fbu = LN->wdt = 0;
    if (*(volatile uint32_t *)0xe000e014 != 23999u) { LN->copied = 5; return; }
    if (e <= s || n > LEAN_MAX || ((uint32_t)s & 3)) { LN->copied = 2; return; }
    for (uint32_t i = 0; i + 1 < n / 2; i++)              /* BL / BLX imm: 0xF000-0xF7FF followed by 0xD000/0xF800 */
        if ((s[i] & 0xF800u) == 0xF000u && (s[i + 1] & 0xD000u) == 0xD000u) { LN->copied = 3; return; }
    volatile uint8_t *d = (volatile uint8_t *)LEAN_AT; const uint8_t *b = (const uint8_t *)s;
    for (uint32_t i = 0; i < n; i++) d[i] = b[i];
    for (uint32_t i = 0; i < n; i++) if (d[i] != b[i]) { LN->copied = 4; return; }
    __asm volatile("dsb\\n\\tisb" ::: "memory");
    LN->copied = 1; LN->go = LN_GO;
}
void fx_ledirq(void)
{
    if (UI->magic != UI_MAGIC) { ((void (*)(void))(0x60f4 | 1))(); return; }
    if (LN->go == LN_GO) {                                /* v105 lean */
        uint32_t r = ((uint32_t (*)(uint32_t))(LEAN_AT | 1))(0);
        if (!(r & 0x80)) {
            FLT->stage = 0xC04;                           /* back in flash */
            if (r & 1) {
                knob_tick();
                if (r & 2) peak_sample();
                FLT->stage = 0xC05;
                ((uint32_t (*)(uint32_t))(LEAN_AT | 1))(1);
                FLT->stage = 0xC06;
            }
            return;
        }
    }
"""),
]


def main():
    here = os.getcwd()
    for f in ED:
        if not os.path.exists(os.path.join(here, f)):
            sys.exit('%s not found: run this inside the patch folder' % f)
    src = {f: open(f).read() for f in ED}
    if 'v104 lat' not in src['ui.c']:
        sys.exit('v104 lat is not applied: run add_lat.py first')
    if MARK in src['ui.c'] and 'lean_src' in src['ui.c']:
        print('already applied: nothing to do'); return
    out = {}
    for f, eds in ED.items():
        s = src[f]
        for i, (a, b) in enumerate(eds):
            if s.count(a) != 1:
                sys.exit('%s edit %d: anchor found %d times (expected 1): nothing written' % (f, i + 1, s.count(a)))
            s = s.replace(a, b)
        out[f] = s
    for f, s in out.items():
        if not os.path.exists(f + '.pre_lean'): shutil.copy(f, f + '.pre_lean')
        open(f, 'w').write(s)
        print('patched', f)
    print('v105 lean applied: build as usual; turn it on with  tools/lat.py lean  (RAM only, off after a replug)')


if __name__ == '__main__':
    main()
