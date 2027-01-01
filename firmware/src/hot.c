/* s0: the key path that runs from RAM (see HOT_AT in ui.c). Linked at HOT_AT on its own: fx.c is included only for its
   types and register names, --gc-sections drops everything hot_scan does not reach. Rules: no call and no data read into
   flash (all tables are in here), interrupts stay off (the caller masked them), settle() before every return. It first
   checks the whole pass without writing anything; if one thing is out of the ordinary the flash code does the pass.
   Same memory result as fx_consume's column part + fx_key_defer + fx_after_key (tools/s/hot_eq.py). */
#include "fx.c"
#include "hot_tab.h"                                     /* HK: stock keymap 0x13c88; HCHK: flash words to read back; H4964 */
#define NI __attribute__((noinline))
#define AI static inline __attribute__((always_inline))
#define E8 ((volatile uint8_t *)0x20000040)
/* 2026-12-31 on the keyboard: after ~17 us in RAM without a flash access, going back to flash crashes at once; with one
   read before the return 5000 of 5000 were fine (17..200 us, 8 and 16 kHz). Eight different lines, all right in a row. */
#define TR(k) ((void)0)                                  /* s4-s7: a mark at 0x20007f74 that survives a reset */
AI uint32_t ipsr(void) { uint32_t r; __asm volatile("mrs %0, ipsr" : "=r"(r)); return r; }
static NI void settle(void)
{
    uint32_t good = 0, bad = 0; TR(8);
    for (uint32_t i = 0; i < 4000u && good < 8u; i++) {
        const uint32_t *c = HCHK[i & 7];
        if (*(const volatile uint32_t *)c[0] == c[1]) good++; else { good = 0; bad++; }
    }
    TR(9); if (bad) { HS->bad += bad; HS->badn++; if (bad > HS->badmax) HS->badmax = bad; }
}
static uint32_t NI back(int why) { HS->bail++; HS->why[why]++; settle(); return 0; }
AI void h_timer(void)                                    /* stock 0x4564 */
{
    volatile uint8_t *p = (volatile uint8_t *)0x200000e4; volatile uint32_t *w = (volatile uint32_t *)(p + 36);
    uint32_t s = p[18];
    if (s == 1) *w = 600; else if (s == 3) *w = H4964; else if (s) { *w = 3000; p[18] = 2; }
    if (!p[15]) *w = 100;
}
AI void h_rep(uint32_t c, uint32_t p)             /* rep_do */
{
    uint8_t *e = (uint8_t *)E8;
    h_timer();
    *(volatile uint16_t *)0x20000074 = 0;
    uint32_t bit = 1u << (c & 7);
    uint8_t *rep = (uint8_t *)0x200000a1;
    if (c >= 0xe0) {
        if (c == 0xe2 || c == 0xe6) e[15] = p ? 1 : 0;
        e[31] = 1;
        if (p) rep[0] |= (uint8_t)bit; else rep[0] &= (uint8_t)~bit;
        return;
    }
    uint32_t n = e[7];
    uint8_t *s = rep + 2, *nk = (uint8_t *)0x2000139c;
    if (p) {
        if (n < 5) {
            for (uint32_t i = 0; i < n; i++) if (s[i] == c) return;
            s[n] = (uint8_t)c; e[7] = (uint8_t)(n + 1); e[31] = 1;
            return;
        }
        e[0x23] = 1; nk[0] = 1; nk[1 + (c >> 3)] |= (uint8_t)bit;
        return;
    }
    if (n) {
        if (s[n] == c) { s[n] = 0; e[31] = 1; e[7] = (uint8_t)(n - 1); }
        else for (uint32_t i = 0; i < n; i++) if (s[i] == c) {
            uint32_t j = i;
            for (; (int32_t)j < (int32_t)(n - 1); j++) s[j] = s[j + 1];
            s[j] = 0; e[31] = 1; e[7] = (uint8_t)(n - 1);
            return;
        }
    }
    e[0x23] = 1; nk[0] = 1; nk[1 + (c >> 3)] &= (uint8_t)~bit;
}
AI int h_arm(uint32_t ep, const volatile uint8_t *buf, uint32_t len)   /* ep_arm; not 0: the flash code sends it */
{
    TR(4 + ep); volatile uint32_t *ctl = (volatile uint32_t *)0x4005c018u + ep;
    if ((int32_t)*ctl >= 0 || (*ctl >> 29) != 4) return 1;
    if (((volatile uint8_t *)0x20000010)[ep] || ((volatile uint32_t *)0x20000298)[ep] < len) return 1;
    uint32_t a = ((volatile uint32_t *)0x20000280)[ep - 1];
    volatile uint32_t *s = (volatile uint32_t *)0x4005c084u;
    for (uint32_t i = 0; i < len; i += 4, a += 4) {
        s[0] = a; s[1] = buf[i] | buf[i + 1] << 8 | buf[i + 2] << 16 | (uint32_t)buf[i + 3] << 24; s[2] = 1;
        while (s[2] & 1) ;
    }
    *ctl = 0xa0000000u + len; TR(7);
    return 0;
}
AI int h_socd(uint32_t k) { return k == 11 ? 0 : k == 27 ? 1 : k == 18 ? 2 : k == 19 ? 3 : -1; }   /* A D W S */
AI uint32_t h_code(uint32_t k)                           /* the code reported: the injected test key counts as 0x01 */
{
    volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
    if (ij[7] == 0x41524d31u && k >> 3 == ij[4] && 1u << (k & 7) == ij[5]) return 1;
    return HK[k];
}

/* everything that must hold whatever key it is; no writes. 0 = fine, else 1 + the reason */
static NI int ready(void)
{
    if (UI->magic != UI_MAGIC || MU->magic != MU_MAGIC || !rs_on(2) || CONN != 0 || !UI->fastusb ||
        *(volatile uint32_t *)0x20004500 == 0x51353035u) return 1;
    if (!(DB_RAW == (0x80 | DB_EAGER) || UI->rt) || !*(volatile uint8_t *)0x200045dfu) return 2;
    if (MU->kdown | MU->krel | MU->klock) return 3;
    if (GM->magic == GM_MAGIC && GM->st >= GM_COUNT && GM->st <= GM_SHOW) return 3;
    return 0;
}
static NI int guards(void)                                      /* rep_ok's guard bytes: 0 = plain keys go the plain way */
{
    const uint8_t *e = (const uint8_t *)E8; __asm volatile("" : "+l"(e));
    const uint8_t *f = e + 0x59; __asm volatile("" : "+l"(f));
    return (e[0] | e[8] | e[11] | e[12] | e[13] | (e[16] & 1u) | e[0x27] | f[0] | f[1] | f[2] | f[3] | f[4] |
            e[0xa6] | e[0xb3]) || e[0x1b9] == 13;
}
/* the changes x (not locked) of column c, new value v: may they go the plain way? 0 = yes. No writes. nsocd: SOCD keys so far */
static NI int plain(uint32_t c, uint32_t v, uint32_t x, uint32_t *nev, uint32_t *nsocd)
{
    if ((c == 14 && (x & KNOB_BIT)) || (x & ~v & MU->sup[c])) return 4;
    if (c >= 12) {
        uint32_t nb = x & (c == 13 ? 0x38 : 0x20);
        if ((nb & ~v & MU->fnnav[c - 12]) || ((nb & v) && (*(uint8_t *)(0x2000138d + 11) & 0x20))) return 5;
    }
    for (uint32_t b = 0; x >> b; b++) if (x >> b & 1) {
        uint32_t k = c * 8 + b, code = h_code(k); int i = h_socd(k);
        if (!(RF_PLAIN[code >> 5] >> (code & 31) & 1)) return 6;
        ++*nev;
        if (i >= 0 && code != 1) {
            uint32_t o = 1u << (i ^ 1);
            if ((*nsocd)++) return 7;
            if (v >> b & 1) { if (UI->socd && (UI->socd_log & o)) return 7; }
            else if (!(UI->socd_log >> i & 1) || (UI->socd && (UI->socd_phys & o) && !(UI->socd_log & o))) return 7;
        }
    }
    return 0;
}
AI uint32_t locks(uint32_t c, uint32_t *left)            /* one pass off every running lock of the column; the locked bits */
{
    uint8_t *lk = (uint8_t *)UI->lock + c * 6; uint32_t locked = 0, l = 0;
#define L1(b) { uint32_t q = lk[b]; if (q) { locked |= 1u << (b); lk[b] = (uint8_t)--q; l |= q; } }
    L1(0) L1(1) L1(2) L1(3) L1(4) L1(5)
#undef L1
    *left = l != 0;
    return locked;
}
/* the key events of column c: locks set, STAB, SOCD state, report, USB, queue for the main loop */
AI void events(uint32_t c, uint32_t v, uint32_t x)
{
    uint8_t *stab = (uint8_t *)0x2000138d, *lc = (uint8_t *)0x200045dcu, *lk = (uint8_t *)UI->lock + c * 6;
    UI->lkm[c] = 1; stab[c] ^= (uint8_t)x;
    for (uint32_t b = 0; x >> b; b++) if (x >> b & 1) lk[b] = (v >> b & 1) ? lc[3] : lc[4];
    for (uint32_t b = 0; x >> b; b++) if (x >> b & 1) {
        uint32_t k = c * 8 + b, p = v >> b & 1, rc = h_code(k); int i = h_socd(k);
        if (i >= 0 && rc != 1) {
            uint32_t mm = 1u << i;
            if (p) { UI->socd_phys |= (uint8_t)mm; UI->socd_log |= (uint8_t)mm; }
            else { UI->socd_phys &= (uint8_t)~mm; UI->socd_log &= (uint8_t)~mm; }
        }
        h_rep(rc, p);
        uint32_t td = 0;
        if (EP1_FLAG == 1) {
            td = *(volatile uint32_t *)0x200045a0u;
            if (!h_arm(1, (volatile uint8_t *)0x200000a1, 8)) EP1_FLAG = 0;
        }
        if (EP2_FLAG == 1 && !h_arm(2, (volatile uint8_t *)0x2000139c, 16)) EP2_FLAG = 0;
        hev_t *q = (hev_t *)&HS->q[HS->qh & 7];
        q->t = now_us();                                 /* the report is with the USB hardware */
        q->td = td; q->k = (uint8_t)k; q->code = HK[k]; q->press = (uint8_t)p; q->rcode = (uint8_t)rc;
        q->t0 = UI->t_col[c]; UI->t_col[c] = 0;
        HS->qh++; HS->evs++;
        volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
        if (rc == 1 && !p && !ij[0] && !ij[6]) ij[7] = 0;
    }
    LT->t_key = UI->ms;
}
/* a column's part of the pass, its changes already checked with plain() */
static NI void column(uint32_t c)
{
    uint8_t *raw = (uint8_t *)0x2000136f, *cnt = (uint8_t *)0x20001360;
    uint32_t v = raw[c], st = raw[c + 30], left;
    raw[c + 15] = (uint8_t)v; cnt[c] = 0;
    if (v == st) { UI->t_col[c] = 0; if (!UI->lkm[c]) return; }
    uint32_t locked = locks(c, &left), x = (v ^ st) & 0x3f;
    if (x & locked) left = 1;
    x &= ~locked;
    if (x) events(c, v, x); else UI->lkm[c] = (uint8_t)left;
}
static NI uint32_t lockbits(uint32_t c)
{
    const uint8_t *lk = (const uint8_t *)UI->lock + c * 6;
    return UI->lkm[c] ? (lk[0] ? 1u : 0) | (lk[1] ? 2u : 0) | (lk[2] ? 4u : 0) | (lk[3] ? 8u : 0) | (lk[4] ? 16u : 0) | (lk[5] ? 32u : 0) : 0;
}
/* busy: columns with something to do; d: columns that differ from the stable state */
static NI uint32_t busy(uint32_t *d)
{
    const uint8_t *p = (const uint8_t *)0x2000136f; __asm volatile("" : "+l"(p));
    uint32_t m = 0, dd = 0;
#define B1(k) { uint32_t v = p[k]; if (v != p[30 + (k)]) { m |= 1u << (k); dd |= 1u << (k); } else if (v != p[15 + (k)]) m |= 1u << (k); }
    B1(0) B1(1) B1(2) B1(3) B1(4) B1(5) B1(6) B1(7) B1(8) B1(9) B1(10) B1(11) B1(12) B1(13) B1(14)
#undef B1
    const uint32_t *cw = (const uint32_t *)0x20001360, *lw = (const uint32_t *)UI->lkm;
    if (cw[0] | cw[1] | cw[2] | (cw[3] & 0x00ffffffu)) for (uint32_t k = 0; k < 15; k++) if (((const uint8_t *)cw)[k]) m |= 1u << k;
    if (lw[0] | lw[1] | lw[2] | (lw[3] & 0x00ffffffu)) for (uint32_t k = 0; k < 15; k++) if (((const uint8_t *)lw)[k]) m |= 1u << k;
    *d = dd;
    return m;
}
/* a published pass (0x20000042 set), main loop or scan interrupt. 1 = its key work is done */
__attribute__((used)) uint32_t hot_scan(void)
{
    const uint8_t *raw = (const uint8_t *)0x2000136f;
    TR(ipsr() ? 1 : 2); int w = ready();
    if (w || !E8[2]) return back(w ? w - 1 : 0);
    uint32_t d, m = busy(&d), nev = 0, ns = 0, first = 16;
    /* first look: every change in this pass must be ordinary */
    for (uint32_t c = 0, q = d; q; c++, q >>= 1) if (q & 1) {
        uint32_t v = raw[c], x = (v ^ raw[c + 30]) & 0x3f & ~lockbits(c);
        if (x) { w = plain(c, v, x, &nev, &ns); if (w) return back(w - 1); if (first == 16) first = c; }
    }
    if (nev) {
        if (guards()) return back(5);
        if (HS->qh - HS->qt + nev > 8) return back(7);
        if (!(d & (d - 1))) { column(first); m &= ~(1u << first); }   /* the usual case, one key: its report first */
    }
    for (uint32_t c = 0; m; c++, m >>= 1) if (m & 1) column(c);
    *(volatile uint32_t *)0x200045a0u = 0; *(volatile uint32_t *)0x200045a4u = 0;   /* td: the pass is used */
    HS->n++;
    settle();
    return 1;
}
/* s1: 4 / 8 / 12 kHz scan interrupt (ram_pass): the matrix scan and, when exactly one column changed and the main loop
   is not in the key code, its report right away; the pass is never published then. 1 = used up; 0 = the flash code goes
   on with HS->ch (nothing else was written but sh / rawk, as by ramscan_src). */
AI uint32_t tick_scan(void) { return scan_body(UI->sh, UI->rawk, RS->settle, (const uint16_t *)HCOLBIT); }
__attribute__((used)) uint32_t hot_tick(void)
{
    uint32_t ch = tick_scan();
    uint8_t *sh = UI->sh, *raw = (uint8_t *)0x2000136f;
    volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
    if (ij[0] == 0x494e4a31u && !E8[2] && !UI->sh_full) { /* the test key injector, as in ram_pass */
        uint32_t now = now_us();
        if ((int32_t)(now - ij[3]) >= 0) {
            sh[ij[4]] ^= (uint8_t)ij[5]; ij[6] ^= 1u; ch |= 1u << ij[4];
            ij[3] = now + ij[2]; if (--ij[1] == 0) ij[0] = 0;
        }
    }
    HS->ch = ch;
    if (!ch || (ch & (ch - 1))) { settle(); return 0; }
    uint32_t t = now_us() | 1, c = 0;
    while (!(ch >> c & 1)) c++;
    if (KEYP || LT->busy || UI->in_scan || E8[2] || UI->sh_full || !*(volatile uint8_t *)0x20000151 || HS->qh - HS->qt > 2 || ready())
        { settle(); return 0; }
    uint32_t v = sh[c], x = (v ^ raw[c + 30]) & 0x3f & ~lockbits(c), nev = 0, ns = 0;
    const uint32_t *lw = (const uint32_t *)UI->lkm;
    if (lw[0] | lw[1] | lw[2] | (lw[3] & 0x00ffffffu))   /* a change held back by a lock elsewhere: the general way */
        for (uint32_t k = 0; k < 15; k++) if (k != c && raw[k] != raw[k + 30]) { settle(); return 0; }
    if (!x || plain(c, v, x, &nev, &ns) || guards()) { settle(); return 0; }
    raw[c] = (uint8_t)v;                                 /* as publish(): the other columns are the same already */
    UI->rawprev[c] = (uint8_t)v; if (!UI->t_col[c]) UI->t_col[c] = t;
    column(c);
    uint32_t d, m = busy(&d) & ~(1u << c);               /* the rest of the pass: locks of other columns */
    for (uint32_t k = 0; m; k++, m >>= 1) if (m & 1) column(k);
    *(volatile uint32_t *)0x200045a0u = 0; *(volatile uint32_t *)0x200045a4u = 0;
    UI->t_ready = 0; UI->t_pub = 0; HS->n++; HS->fast++;
    settle();
    return 1;
}
