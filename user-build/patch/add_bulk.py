#!/usr/bin/env python3
"""v107/v107b: bulk endpoint probe. Run inside the patch folder after add_lat.py, add_lean.py, add_fbar.py and add_p3.py.

Question it answers: does this computer's USB controller ask a full-speed *bulk* IN endpoint more often than the
125 us floor of interrupt endpoints? Bulk endpoints have no polling interval: while a read is waiting, the controller
keeps asking whenever the bus is free.

Nothing changes until the host asks for it:
  04 DE C5     for the next 30 s, a configuration request gets a configuration with a fifth interface: interface 4,
               vendor class 0xff, one bulk IN endpoint 0x85 (64 B). Interfaces 0-3 stay byte for byte the same.
               The host only sees it after a USB reset (the probe tool does one). After the 30 s, or after 04 DE C6,
               the next reset or replug gives the normal 4-interface configuration again.
  04 DE C6     end the 30 s window now.
  04 DE C7 0 d start: EP5 is armed with 8 zero bytes and armed again after every host ACK (EPnCTL only, no copy).
               Counts ACKs and the time between two ACKs in 4 us bins. d = 0: re-arm at once, stop after 20000
               ACKs. v107b: d = 1..100 waits d us after the ACK before re-arming (busy wait in the USB interrupt,
               so it stops after 8000 ACKs); the host's INs meanwhile get NAKs. Answers whether the controller
               keeps asking inside one 125 us slot, i.e. whether the second packet can be placed at ~62 us.
  04 DE CD p   report page p: 0 counts, 1 gap bins 0-63 us, 2 gap bins 64-127 us (u16 each).

EP5 is already set up by the stock USB init (64 B buffer at USB SRAM 0x140) and enabled by SET_CONFIGURATION;
only the descriptor never named it. The configuration request is redirected at its one call site (bl at 0x17f6 in
usb_standard_request -> fx_getdesc), which answers with the 5-interface descriptor only inside the window and
otherwise calls the stock usb_req_get_descriptor (0x156a) unchanged. make_image.py checks that the first 116 bytes
of the new descriptor equal the stock one except wTotalLength and bNumInterfaces.

Probe state at 0x20004500 (free RAM after the v105f probe at 0x20004400, before the lean state at 0x20004700).
Stops without writing anything when an anchor is missing (different source version)."""
import os, sys

CFG = ('09 02 84 00 05 01 00 a0 32 '
       '09 04 00 00 01 03 01 01 00  09 21 11 01 00 01 22 41 00  07 05 81 03 40 00 01 '
       '09 04 01 00 01 03 01 02 00  09 21 11 01 00 01 22 9e 00  07 05 82 03 40 00 01 '
       '09 04 02 00 02 03 00 00 00  09 21 11 01 00 01 22 23 00  07 05 84 03 40 00 01  07 05 03 03 40 00 01 '
       '09 04 03 00 01 03 00 00 00  09 21 11 01 00 01 22 1e 00  07 05 86 03 40 00 01 '
       '09 04 04 00 01 ff 00 00 00  07 05 85 02 40 00 00')
CFG_BYTES = bytes.fromhex(CFG)
assert len(CFG_BYTES) == 0x84

Q5_CODE = """/* v107b: bulk endpoint probe (04 DE C5 window, C6 end, C7 d start with re-arm delay d us, CD p report), see add_bulk.py */
const uint8_t q5_cfg[132] = { %s };
typedef struct {
    uint32_t on, win, t_win, n5, t0, t_end, tl, over, busy, served, dly, nmax;
    uint16_t g[32];                                       /* time between two EP5 ACKs, 4 us bins 0..127 us */
} q5_t;
#define Q5 ((volatile q5_t *)0x20004500)
#define Q5_ON 0x51353035u
#define Q5_WIN 0x57494e35u
static const uint8_t q5_zero[8] = { 0 };
static int q5_window(void)
{
    return Q5->win == Q5_WIN && now_us() - Q5->t_win < 30000000u;
}
/* bl at 0x17f6 (usb_standard_request, case 6 GET_DESCRIPTOR); runs in the USB interrupt */
void fx_getdesc(void)
{
    if (*(volatile uint8_t *)0x200012f7 == 2 && *(volatile uint8_t *)0x200012f6 == 0 &&
        *(volatile uint8_t *)0x200012f8 == 0 && q5_window()) {
        *(volatile uint32_t *)0x2000001c = sizeof(q5_cfg);           /* length, cut to wLength by send_data */
        *(volatile uint32_t *)0x20000018 = (uint32_t)q5_cfg;          /* data pointer */
        *(volatile uint32_t *)0x20001304 |= 0x8000;                   /* as the stock handler does */
        Q5->served++;
        ((void (*)(void))(0x14da | 1))();                             /* usb_ep0_send_data */
        return;
    }
    ((void (*)(void))(0x156a | 1))();                                 /* stock usb_req_get_descriptor */
}
static void q5_rearm(void)
{
    volatile uint32_t *ctl = (volatile uint32_t *)(0x4005c018u + 4u * 5u);
    uint32_t c = *ctl;
    if ((int32_t)c < 0 && (c >> 29) == 4) *ctl = 0xa0000000u | 8u;
    else Q5->busy++;
}
static void q5_irq(uint32_t s)
{
    if (Q5->on != Q5_ON || !(s & 0x1000)) return;
    uint32_t t = now_us() | 1;
    Q5->n5++;
    if (Q5->tl) {
        uint32_t d = t - Q5->tl;
        if (d < 128) { volatile uint16_t *b = &Q5->g[d >> 2]; if (*b != 0xffff) (*b)++; }
        else Q5->over++;
    }
    Q5->tl = t;
    if (Q5->n5 >= Q5->nmax) { Q5->on = 0; Q5->t_end = t; return; }
    uint32_t dl = Q5->dly;                                /* v107b: hand the endpoint back dl us after this ACK */
    for (uint32_t k = 0; dl && k < 4000u && (now_us() | 1) - t < dl; k++) ;
    q5_rearm();
}
static void q5_cmd(volatile uint8_t *pk, int op)
{
    if (op == 0xC5) { Q5->t_win = now_us(); Q5->win = Q5_WIN; Q5->served = 0; pk[5] = 0; }
    if (op == 0xC6) { Q5->win = 0; pk[5] = 0; }
    if (op == 0xC7) {
        uint32_t w = Q5->win, tw = Q5->t_win, sv = Q5->served;
        for (unsigned i = 0; i < sizeof(q5_t) / 4; i++) ((volatile uint32_t *)Q5)[i] = 0;
        Q5->win = w; Q5->t_win = tw; Q5->served = sv;
        uint32_t dl = pk[6];
        Q5->dly = dl > 100 ? 100 : dl; Q5->nmax = dl ? 8000 : 20000;
        Q5->t0 = now_us() | 1; Q5->on = Q5_ON;
        if (EP_ARM(5, q5_zero, 8)) Q5->busy++;
        pk[5] = 0;
    }
    int page = pk[5] %% 3;
    volatile uint8_t *o = pk + 8;
    o[0] = 'Q'; o[1] = '5'; o[2] = Q5->on == Q5_ON; o[3] = (uint8_t)page;
    if (page == 0) {
        uint32_t v[10] = { Q5->n5, Q5->t0, Q5->t_end, Q5->over, Q5->busy, Q5->served, (uint32_t)q5_window(),
                           *(volatile uint32_t *)(0x4005c018u + 4u * 5u), Q5->dly, Q5->nmax };
        for (int i = 0; i < 10; i++) for (int b = 0; b < 4; b++) o[4 + i * 4 + b] = (uint8_t)(v[i] >> 8 * b);
    } else {
        for (int i = 0; i < 16; i++) { uint16_t v = Q5->g[(page - 1) * 16 + i]; o[4 + i * 2] = (uint8_t)v; o[5 + i * 2] = (uint8_t)(v >> 8); }
    }
    pk[4] = 0xCD;                                         /* a re-run only reports */
}
""" % ', '.join('0x%02x' % b for b in CFG_BYTES)

RS_ANCHOR = """static void rs_cmd(volatile uint8_t *pk)
{"""
ED = [
    (RS_ANCHOR, Q5_CODE + RS_ANCHOR),
    ("""    if (op == 0xC3 || op == 0xCB) { p3_cmd(pk, op); return; }       /* v105f: three-endpoint poll probe */""",
     """    if ((op >= 0xC5 && op <= 0xC7) || op == 0xCD) { q5_cmd(pk, op); return; }   /* v107: bulk probe */
    if (op == 0xC3 || op == 0xCB) { p3_cmd(pk, op); return; }       /* v105f: three-endpoint poll probe */"""),
    ("""    p3_irq(s);                                           /* v105f */""",
     """    p3_irq(s);                                           /* v105f */
    q5_irq(s);                                           /* v107 */"""),
]

MI_ANCHOR = """    img[USB_SITE:USB_SITE + 4] = enc_bl(USB_SITE, syms['fx_usbcmd'] & ~1)"""
MI_ADD = """
    if 'fx_getdesc' in syms:                                        # v107: bulk probe (add_bulk.py)
        GETDESC_SITE, CFG_AT, CFG_LEN = 0x17f6, 0x13a6e, 0x74
        assert bl(img, GETDESC_SITE) == 0x156a, 'v107: get_descriptor call site moved'
        img[GETDESC_SITE:GETDESC_SITE + 4] = enc_bl(GETDESC_SITE, syms['fx_getdesc'] & ~1)
        q5a = syms['q5_cfg']
        q5n, q5o = bytes(img[q5a:q5a + 0x84]), bytes(img[CFG_AT:CFG_AT + CFG_LEN])
        assert q5o[:2] == b'\\x09\\x02' and q5o[2] == CFG_LEN and q5o[4] == 4, 'v107: stock configuration not found'
        assert q5n[2] == 0x84 and q5n[4] == 5, 'v107: new configuration header'
        assert q5n[:2] + q5n[3:4] + q5n[5:CFG_LEN] == q5o[:2] + q5o[3:4] + q5o[5:], 'v107: interfaces 0-3 differ'
        assert q5n[CFG_LEN:] == bytes.fromhex('0904040001ff00000007058502400000'), 'v107: tail'
        print('v107: configuration request redirected at %#x -> fx_getdesc, 5-interface descriptor at %#x' % (GETDESC_SITE, q5a))"""

MI_ALLOWED = """    allowed = list(sites) + [KEY_SITE]"""
MI_ALLOWED_NEW = """    allowed = ([0x17f6] if 'fx_getdesc' in syms else []) + list(sites) + [KEY_SITE]"""


def main():
    here = sys.argv[1] if len(sys.argv) > 1 else '.'
    p = os.path.join(here, 'ui.c')
    m = os.path.join(here, 'make_image.py')
    t = open(p).read()
    mi = open(m).read()
    if 'Q5_ON' in t:
        sys.exit('ui.c already has the v107 probe: copy ui.c back from ui.c.pre_aurora first, then run add_lat.py, '
                 'add_lean.py, add_fbar.py, add_p3.py and this again; nothing written')
    if 'P3_ON' not in t:
        sys.exit('run add_p3.py first (v107 builds on v105g); nothing written')
    for i, (a, b) in enumerate(ED):
        n = t.count(a)
        if n != 1:
            sys.exit('ui.c: anchor %d found %d times; nothing written (different source version?)' % (i + 1, n))
        t = t.replace(a, b)
    if 'fx_getdesc' not in mi:
        if mi.count(MI_ANCHOR) != 1 or mi.count(MI_ALLOWED) != 1:
            sys.exit('make_image.py: anchor not found; nothing written (different source version?)')
        mi = mi.replace(MI_ANCHOR, MI_ANCHOR + MI_ADD).replace(MI_ALLOWED, MI_ALLOWED_NEW)
    open(p, 'w').write(t)
    open(m, 'w').write(mi)
    print('patched ui.c, make_image.py')
    print('v107b bulk probe applied: 04 DE C5 window, C7 d start (re-arm delay d us), CD report')


if __name__ == '__main__':
    main()
