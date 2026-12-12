#!/usr/bin/env python3
"""v104: latency switches 3, 4, 5 (+ mode screen dot fix) on the Quill sources. Run inside the patch folder
(where fx.c, ui.c, hx.c are). Every switch lives in RAM only and starts OFF after every reset or replug, so the
keyboard behaves exactly like before until 04 DE D5 turns a switch on (tools/lat.py).

  bit 0 (1)  ACK resend: a report that found the endpoint busy goes out from the USB interrupt the moment the
             host takes the previous one, not on the next main-loop pass
  bit 1 (2)  priorities: the key scan / LED row interrupt (IRQ19) above USB; USB above the rest only with bit 3
  bit 3 (8)  ... and every other interrupt and SysTick below USB (needs bit 1)
  bit 2 (4)  lighting save (brightness, speed, mode, Fn colour...) waits until no key event for 300 ms (2 s max),
             so the 5-13 ms flash stall does not land in the middle of typing

Idempotent: a second run changes nothing. Keeps <file>.pre_lat copies. Stops without writing anything when an
anchor is missing (different source version)."""
import os, shutil, sys

MARK = 'v104 lat'
ED = {}

# ---------------------------------------------------------------- ui.c
ED['ui.c'] = [
# 1. struct + switches, right after ui_t
("""_Static_assert(sizeof(ui_t) <= 0x400, "ui_t runs into the next struct");
""",
"""_Static_assert(sizeof(ui_t) <= 0x400, "ui_t runs into the next struct");
/* v104 lat: latency switches (04 DE D5), RAM only at 0x20006f00 (free: HX ends 0x20006eff, ST starts 0x20007000).
   fx_rs_boot clears it on every reset, so every boot starts with all of them off. */
typedef struct {
    uint32_t magic; uint8_t on, busy, qn, ver;
    uint32_t t_key, t_q;                 /* last key event, when the waiting save was queued (UI->ms) */
    uint32_t ack1, ack2, ack_skip, defer, flush, merge, patch;
    uint8_t q[20];                       /* the waiting lighting save (0x8000, 20 bytes) */
} lt_t;
_Static_assert(sizeof(lt_t) <= 0x100, "lt_t runs into ST");
#define LT ((volatile lt_t *)0x20006f00)
#define LT_MAGIC 0x4C543034u
enum { LT_ACK = 1, LT_PRIO = 2, LT_SAVE = 4, LT_PRIO2 = 8 };
static int lt_on(int b) { return LT->magic == LT_MAGIC && (LT->on & b); }
static void lt_service(void);
static void lt_boot(void);
"""),
# 2. rrect: no pixel outside the 128-wide strip (with 28 modes the mode-screen dots start at x = -46 and wrote below SBUF)
("""        for (int x = x0; x <= x1; x++) {
            int cx = x < x0 + r ? x0 + r : x > x1 - r ? x1 - r + 1 : -1;
""",
"""        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x > 127) continue;              /* v104: clip (mode dots ran off the left edge) */
            int cx = x < x0 + r ? x0 + r : x > x1 - r ? x1 - r + 1 : -1;
"""),
# 3. main-loop guard around the matrix consumer (writes the reports) and its hand-off
("""    ((void (*)(void))(0x390c | 1))();
    if (UI->t_ev) UI->pr_sum[1] += now_us() - UI->t_ev;
    usb_flush();                                         /* v52: the new report goes to USB now */
""",
"""    LT->busy++;                                          /* v104 lat: the USB interrupt leaves the reports alone */
    ((void (*)(void))(0x390c | 1))();
    if (UI->t_ev) UI->pr_sum[1] += now_us() - UI->t_ev;
    usb_flush();                                         /* v52: the new report goes to USB now */
    LT->busy--;
"""),
# 4. boot: switches off
("""    RS->magic = 0; RS->mode = 0; RS->hs = 0; RS->hs_was = 0;   /* every reset starts at the stock 4 kHz scan */
""",
"""    RS->magic = 0; RS->mode = 0; RS->hs = 0; RS->hs_was = 0;   /* every reset starts at the stock 4 kHz scan */
    lt_boot();                                           /* v104 lat: every switch off */
"""),
# 5. the switch command, before rs_cmd
("""static void rs_cmd(volatile uint8_t *pk)
{
""",
"""/* ---------- v104 lat ---------- */
static int ep_send(int ep, const uint8_t *buf, int len);
static void lt_boot(void) { volatile uint32_t *p = (volatile uint32_t *)LT; for (unsigned i = 0; i < sizeof(lt_t) / 4; i++) p[i] = 0; }
static uint32_t lt_cs(void) { uint32_t p; __asm volatile("mrs %0, primask\\n\\tcpsid i" : "=r"(p) :: "memory"); return p; }
static void lt_ce(uint32_t p) { __asm volatile("msr primask, %0" :: "r"(p) : "memory"); }
/* 3: USB interrupt, after the stock handler: the host just took EPn's report, so a newer one waiting for the busy
   endpoint (flag still 1) goes now. Not while the main loop is building or sending a report (LT->busy). */
static void lt_ack(uint32_t s)
{
    if (!(s & 0x300) || !lt_on(LT_ACK)) return;
    if (UI->magic != UI_MAGIC || !UI->fastusb || *(volatile uint8_t *)0x200000e6 != 0) return;
    volatile uint8_t *f1 = (volatile uint8_t *)0x2000005f, *f2 = (volatile uint8_t *)0x20000063;
    if (LT->busy) { if (((s & 0x100) && *f1 == 1) || ((s & 0x200) && *f2 == 1)) LT->ack_skip++; return; }
    if ((s & 0x100) && *f1 == 1 && !ep_send(1, (const uint8_t *)0x200000a1, 8)) { *f1 = 0; LT->ack1++; }
    if ((s & 0x200) && *f2 == 1 && !ep_send(2, (const uint8_t *)0x2000139c, 16)) { *f2 = 0; LT->ack2++; }
}
/* 5: from fx_flashw. 1 = handled here (queued or merged), 0 = write it now. Only the stock lighting save
   (led_save_settings 0xded4, bl at 0xdfbe: 0x8000 + 0, 20 bytes, every byte from RAM) is held back; any other
   write to page 0x8000 first writes the waiting one. led_save_page_8000 (bl 0xb716) builds its buffer from flash:
   the bytes it read get the waiting values. */
static int lt_flashw(uint32_t page, const uint8_t *src, int off, int len, uint32_t who)
{
    who &= ~1u;
    if (page != 0x8000) return 0;
    if (LT->qn) {
        if (who == 0xdfc2 && off == 0 && len == 20) {
            uint32_t p = lt_cs();
            if (LT->qn) { for (int i = 0; i < 20; i++) LT->q[i] = src[i]; LT->merge++; lt_ce(p); return 1; }
            lt_ce(p);
        } else {
            uint8_t w[20]; int had = 0;
            uint32_t p = lt_cs();
            if (LT->qn) { for (int i = 0; i < 20; i++) w[i] = LT->q[i]; had = 1; }
            lt_ce(p);
            lt_service_now();
            if (had && who == 0xb71a && off == 0 && len == 20 && (uint32_t)src == 0x200017b6u) {
                static const uint8_t fromflash[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 16, 17 };
                for (unsigned i = 0; i < sizeof fromflash; i++) ((volatile uint8_t *)src)[fromflash[i]] = w[fromflash[i]];
                LT->patch++;
            }
            return 0;
        }
    }
    if (!lt_on(LT_SAVE) || who != 0xdfc2 || off != 0 || len != 20) return 0;
    if (UI->magic != UI_MAGIC || UI->ms - LT->t_key >= 300u) return 0;       /* not typing: write now */
    if (src[10] != *(const volatile uint8_t *)0x800a) return 0;             /* connection changes: write now */
    uint32_t p = lt_cs();
    for (int i = 0; i < 20; i++) LT->q[i] = src[i];
    LT->t_q = UI->ms; LT->qn = 1; LT->defer++;
    lt_ce(p);
    return 1;
}
static void lt_service_now(void)
{
    uint8_t w[20];
    uint32_t p = lt_cs();
    if (!LT->qn) { lt_ce(p); return; }
    for (int i = 0; i < 20; i++) w[i] = LT->q[i];
    LT->qn = 0;
    lt_ce(p);
    fx_flashw(0x8000, w, 0, 20);                         /* skips it when flash already holds it */
    LT->flush++;
}
/* main loop (hx_service): write the waiting save after 300 ms without a key event, 2 s at the latest */
static void lt_service(void)
{
    if (!LT->qn) return;
    if (!lt_on(LT_SAVE) || UI->magic != UI_MAGIC || UI->ms - LT->t_key >= 300u || UI->ms - LT->t_q >= 2000u) lt_service_now();
}
/* 04 DE D5 [ctl]: ctl bit 7 = set the switches to ctl & 0x0f, bit 6 = zero the counters. Reply 'L' 'T' on busy
   queued fastusb ver, then u32: ACK resends EP1, EP2, ACKs skipped (main loop busy), saves held, written, merged,
   patched, NVIC_IPR0, IPR2, IPR4, SHPR3 */
static void lt_cmd(volatile uint8_t *pk)
{
    int v = pk[5];
    if (v & 0x80) {
        if (LT->magic != LT_MAGIC) { lt_boot(); LT->magic = LT_MAGIC; }
        LT->on = (uint8_t)(v & 0x0f); LT->ver = 1;
    }
    if (v & 0x40) { LT->ack1 = LT->ack2 = LT->ack_skip = LT->defer = LT->flush = LT->merge = LT->patch = 0; }
    pk[4] = 0xD5; pk[5] = pk[6] = pk[7] = 0;            /* a re-run of this packet only reports */
    volatile uint8_t *o = pk + 8;
    for (int i = 0; i < 56; i++) o[i] = 0;
    o[0] = 'L'; o[1] = 'T'; o[2] = LT->magic == LT_MAGIC ? LT->on : 0; o[3] = LT->busy; o[4] = LT->qn;
    o[5] = UI->magic == UI_MAGIC ? UI->fastusb : 0xff; o[6] = 1;
    uint32_t r[11] = { LT->ack1, LT->ack2, LT->ack_skip, LT->defer, LT->flush, LT->merge, LT->patch,
                       *(volatile uint32_t *)0xe000e400, *(volatile uint32_t *)0xe000e408, *(volatile uint32_t *)0xe000e410,
                       *(volatile uint32_t *)0xe000ed20 };
    for (int i = 0; i < 11; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(r[i] >> (8 * b));
}
static void rs_cmd(volatile uint8_t *pk)
{
    if (pk[4] == 0xD5) { lt_cmd(pk); return; }           /* v104 lat */
"""),
# 6. stock 0x2e2 hand-off guarded too
("""int fx_ep_send(int ep, const uint8_t *buf, int len)   /* stock 0x2e2 sites */
{
    int r = ep_send(ep, buf, len);
""",
"""int fx_ep_send(int ep, const uint8_t *buf, int len)   /* stock 0x2e2 sites */
{
    LT->busy++;                                          /* v104 lat */
    int r = ep_send(ep, buf, len);
    LT->busy--;
"""),
# 7. USB interrupt: IRQ19 kept out of non-endpoint work while it outranks USB; ACK resend
("""    ((void (*)(void))(0xf00 | 1))();
    if (PP->on == 0x50503031u) PP->bits |= s;
""",
"""    /* v104 lat: with the scan above USB, control requests (04 commands change scan settings) still run whole, as
       before: IRQ19 waits (its request stays pending) only while the stock handler does non-endpoint work */
    int g = (s & ~0x300u) && lt_on(LT_PRIO) && (*(volatile uint32_t *)0xe000e100 & (1u << 19));
    if (g) *(volatile uint32_t *)0xe000e180 = 1u << 19;
    ((void (*)(void))(0xf00 | 1))();
    if (g) *(volatile uint32_t *)0xe000e100 = 1u << 19;
    if (PP->on != 0x50503031u) lt_ack(s);                /* v104 lat 3 */
    if (PP->on == 0x50503031u) PP->bits |= s;
"""),
# 8. usb_flush guarded
("""    if (UI->magic != UI_MAGIC || !UI->fastusb || CONN != 0) return;
    if (EP1_FLAG == 1) {""",
"""    if (UI->magic != UI_MAGIC || !UI->fastusb || CONN != 0) return;
    LT->busy++;                                          /* v104 lat */
    usb_flush_eps();
    LT->busy--;
}
static void usb_flush_eps(void)
{
    if (EP1_FLAG == 1) {"""),
# 9. key event time (typing = a key event in the last 300 ms)
("""void fx_after_key(void)
{
    ((void (*)(void))(0x3388 | 1))();
""",
"""void fx_after_key(void)
{
    LT->t_key = UI->ms;                                  /* v104 lat 5 */
    ((void (*)(void))(0x3388 | 1))();
"""),
]
# forward declarations that the inserted code needs
ED['ui.c'].insert(1, ("""static void lt_service(void);
static void lt_boot(void);
""", """static void lt_service(void);
static void lt_service_now(void);
static void lt_boot(void);
static void usb_flush_eps(void);
"""))

# ---------------------------------------------------------------- hx.c
ED['hx.c'] = [
("""static void irq_prio(void)
{
    if (NVIC_IPR(2) == 0x40404000u) return;
    for (int i = 0; i < 8; i++) NVIC_IPR(i) = i == 2 ? 0x40404000u : 0x40404040u;   /* IRQ8 = byte 0 of IPR2 */
    SCB_SHPR3 = (SCB_SHPR3 & 0x00ffffffu) | 0x40000000u;                              /* SysTick */
}
""",
"""/* v104 lat 4 (04 DE D5 bit 1): USB (IRQ1) one level under the key scan / LED rows (IRQ19, 0x40), so a scan tick
   never waits for the USB handler; bit 3 also puts every other interrupt and SysTick under USB (0xc0). UART stays 0.
   Both off: the v72 table above. Checked every main loop, so switching takes effect at once. */
static void irq_prio(void)
{
    int f = lt_on(LT_PRIO), f2 = f && lt_on(LT_PRIO2);
    uint32_t b = f2 ? 0xc0u : 0x40u, u = f ? 0x80u : 0x40u;
    uint32_t all = b * 0x01010101u;
    uint32_t i0 = (all & ~0x0000ff00u) | u << 8;                 /* IRQ1 = USB */
    uint32_t i2 = all & ~0x000000ffu;                            /* IRQ8 = UART: 0 */
    uint32_t i4 = (all & ~0xff000000u) | 0x40u << 24;            /* IRQ19 = LED rows + key scan */
    if (NVIC_IPR(0) == i0 && NVIC_IPR(2) == i2 && NVIC_IPR(4) == i4 && (SCB_SHPR3 >> 24) == b) return;
    for (int i = 0; i < 8; i++) NVIC_IPR(i) = i == 0 ? i0 : i == 2 ? i2 : i == 4 ? i4 : all;
    SCB_SHPR3 = (SCB_SHPR3 & 0x00ffffffu) | b << 24;            /* SysTick */
}
"""),
("""static void hx_service(void)                        /* main loop (fx_menutask) */
{
    irq_prio();
""",
"""static void hx_service(void)                        /* main loop (fx_menutask) */
{
    irq_prio();
    lt_service();                                   /* v104 lat 5: the held lighting save */
"""),
]

# ---------------------------------------------------------------- fx.c
ED['fx.c'] = [
("""void fx_flashw(uint32_t page, const uint8_t *src, int off, int len)
{
    uint32_t who = (uint32_t)__builtin_return_address(0);
""",
"""static int lt_flashw(uint32_t page, const uint8_t *src, int off, int len, uint32_t who);   /* v104 lat, ui.c */
void fx_flashw(uint32_t page, const uint8_t *src, int off, int len)
{
    uint32_t who = (uint32_t)__builtin_return_address(0);
    if (lt_flashw(page, src, off, len, who)) return;     /* v104 lat 5: held while typing */
"""),
]


def main():
    here = sys.argv[1] if len(sys.argv) > 1 else '.'
    src = {f: open(os.path.join(here, f)).read() for f in ED}
    if all('lt_flashw' in src['fx.c'] and 'LT_PRIO2' in src['hx.c'] and 'lt_cmd' in src['ui.c'] for _ in [0]):
        print('already applied (v104 lat), nothing to do'); return
    out = {}
    for f, eds in ED.items():
        t = src[f]
        for i, (a, b) in enumerate(eds):
            n = t.count(a)
            if n != 1:
                sys.exit('%s: anchor %d found %d times; nothing written (different source version?)' % (f, i + 1, n))
            t = t.replace(a, b)
        out[f] = t
    for f, t in out.items():
        p = os.path.join(here, f)
        if not os.path.exists(p + '.pre_lat'): shutil.copy2(p, p + '.pre_lat')
        open(p, 'w').write(t)
        print('patched', f)
    print('done: build with make_image.py as usual; every switch is off until tools/lat.py turns it on')


if __name__ == '__main__':
    main()
