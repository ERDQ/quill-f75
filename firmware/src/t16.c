/* ---------- s13: the 16 kHz tick ----------
   Until s12 the tick read all 15 columns one after the other, ~55 us of every 69 us. Here:
   - every column WITHOUT a held key goes high at once and the six rows are read once: nothing there = no new key (the
     stock firmware drives all columns together too, 0x7ede)
   - every column WITH a held key is read alone and must show exactly its known rows (releases, a second key in it); with
     more than six of them one half in each tick
   Only when something differs the column is looked for and its key goes to the PC right away. That whole usual way is
   t16.S; here are the rare cases: t16_ev (what t16.S does not want to decide itself), t16_slow (housekeeping, changes that
   wait), t16_main (for the main loop). One key per tick: a second one of the same moment waits in LN->pm for the next tick,
   the USB endpoint takes one report at a time anyway. What is not plain (Fn, menu, game, wireless ..: LN->no) is handed to
   the main loop as a published pass; the tick itself never runs the long flash key code. All key data comes from reads of
   one column alone, with at least the settle times proven at 4 / 8 kHz: column high -> read 22 cycles, a column with keys
   low -> next read 86 (else "1" also gives "2"); here 24 and 100 (tools/u/t16pins.py).
   The timer runs on by itself (exactly 62.5 us). A block of its own, linked at HOT_AT: at 16 kHz it stands there instead of
   the 4 / 8 kHz one (hot.c). Same rules: interrupts masked by the caller, no call and no data read into flash, flash words
   read back until they are right before every return. fx.c is here only for its types and register names. */
#include "fx.c"
#include "hot_tab.h"
#define T16 __attribute__((noinline))
#define AI static inline __attribute__((always_inline))
#define E8 ((volatile uint8_t *)0x20000040)
__attribute__((used)) T16 void settle(void)                 /* as in hot.c */
{
    uint32_t good = 0, bad = 0;
    for (uint32_t i = 0; i < 4000u && good < 8u; i++) {
        const uint32_t *c = HCHK[i & 7];
        if (*(const volatile uint32_t *)c[0] == c[1]) good++; else { good = 0; bad++; }
    }
    if (bad) { HS->bad += bad; HS->badn++; if (bad > HS->badmax) HS->badmax = bad; }
}
#define HIDE(p) __asm volatile("" : "+l"(p))             /* keeps gcc from making one constant per field */
#include "t16_off.h"
#define CK(t, p, f) _Static_assert(__builtin_offsetof(t, f) == p##_##f, "t16_off.h: " #f);
CK(ln_t, L, n) CK(ln_t, L, base) CK(ln_t, L, step) CK(ln_t, L, pa) CK(ln_t, L, pc) CK(ln_t, L, ga) CK(ln_t, L, gc) CK(ln_t, L, lp) CK(ln_t, L, due)
CK(ln_t, L, nh) CK(ln_t, L, kn) CK(ln_t, L, fm) CK(ln_t, L, pm) CK(ln_t, L, no) CK(ln_t, L, full) CK(ln_t, L, susp) CK(ln_t, L, inj) CK(ln_t, L, act)
CK(ln_t, L, fa) CK(ln_t, L, miss) CK(ln_t, L, put) CK(ln_t, L, evt) CK(ln_t, L, lpw) CK(ln_t, L, sync) CK(ln_t, L, lost) CK(ln_t, L, pub) CK(ln_t, L, cway) CK(ln_t, L, q) CK(ln_t, L, held)
CK(ui_t, U, ms) CK(ui_t, U, sh) CK(ui_t, U, lock) CK(ui_t, U, socd) CK(ui_t, U, lkm) CK(hs_t, H, qh) CK(hs_t, H, qt) CK(hs_t, H, q)
CK(mu_t, M, fnnav) CK(mu_t, M, sup)
_Static_assert(__builtin_offsetof(ui_t, socd_log) == U_socd + 2 && __builtin_offsetof(lt_t, busy) == 5 && sizeof(hev_t) == 16 && LOCK_US / 62 < 80, "t16.S counts on it");
extern const uint32_t t16_tab[30];                       /* the columns: port, bit */
uint32_t t16_read(uint32_t c);                           /* column c alone: its raw rows */
uint32_t t16_tick(volatile uint32_t *pa);
#define KNF (*(volatile uint8_t *)0x20000061)            /* KN_FLAG */
#define TDP ((volatile uint32_t *)0x200045a0u)           /* [0] td, [1] tfx, [12] KEYP, [15] lock lengths: pass, rt + 1, n, nr (byte 16) */
#define STABP ((uint8_t *)0x2000138du)
#define LOCKP ((uint8_t *)0x2000612cu)
static T16 int t16_arm(uint32_t ep, const uint32_t *w, uint32_t len)   /* 1: on its way */
{
    volatile uint32_t *ctl = (volatile uint32_t *)0x4005c018u + ep, *s = (volatile uint32_t *)0x4005c084u; HIDE(s);
    if (*ctl >> 29 != 4) return 0;
    uint32_t a = ((volatile uint32_t *)0x20000280)[ep - 1];
    for (uint32_t i = 0; i < len; i += 4) {
        s[0] = a + i; s[1] = *w++; s[2] = 1;
        while (s[2] & 1) ;
    }
    *ctl = 0xa0000000u + len;
    return 1;
}
/* the sixth key and up: the NKRO report (EP2), for t16.S */
__attribute__((used)) T16 void t16_nk(uint32_t rc, uint32_t p)
{
    uint8_t *nk = (uint8_t *)0x2000139cu, *e = (uint8_t *)E8; HIDE(nk); HIDE(e);
    nk[0] = 1; if (p) nk[1 + (rc >> 3)] |= (uint8_t)(1u << (rc & 7)); else nk[1 + (rc >> 3)] &= (uint8_t)~(1u << (rc & 7));
    e[0x23] = (uint8_t)!t16_arm(2, (uint32_t *)nk, 16);
}
AI uint32_t t16_wait(void) { return E8[31] == 1 || E8[0x23] == 1; }   /* a report the PC had no room for */
/* may a key of this tick go to the PC from here? Not while the main loop is in the key / report code, or something is not plain */
AI uint32_t t16_st(void) { return !(KEYP | LT->busy | UI->in_scan | (LN->no & 1u) | (HS->qh - HS->qt) >> 3); }
/* s14: the same for a report that is made already and only waited for room at the PC: it needs no place in the queue. With the lights on the main
   loop is away for a whole light frame (3 .. 6 ms) now and then, and a full queue held the last report back until its end */
AI uint32_t t16_free(void) { return !(KEYP | LT->busy | UI->in_scan | (LN->no & 1u)); }
AI void t16_stamp(volatile ln_t *L) { L->n += L->step - L->due; L->step = L->due; }   /* n = the tick we are in */
uint32_t t16_key(uint32_t c, uint32_t x, uint32_t now, void *notes);   /* t16.S: this key goes to the PC. 0: done, 1: not a key for the tick */
/* a change of column c: one key of it goes to the PC now. 0: done, or handed to the main loop; else the ticks until this
   column has to be looked at again (a lock holds it back, or the main loop is busy with a pass). t: us | 1.
   st: 0 = t16_st says no: only hand it over */
static T16 uint32_t t16_do(uint32_t c, uint32_t t, uint32_t st)
{
    static const uint8_t RB[6] = { 14, 15, 19, 23, 21, 20 };   /* B14 B15 B19 D19 A19 A18, as t16_read and LN->held have them */
    uint8_t *raw = (uint8_t *)0x2000136fu + c, *lk = LOCKP + c * 6, *e = (uint8_t *)E8; volatile ln_t *L = LN; HIDE(L); HIDE(e);
    uint32_t v = UI->sh[c], x = (v ^ raw[30]) & 0x3f, k = c * 8, b = 0, owe = (uint8_t)(L->n + L->lost - L->base[c]), w = 255, i;
    for (;; x >>= 1, b++) {
        if (!x) return w;
        if (x & 1) { i = lk[b]; if (i < owe) break; i += 1 - owe; if (i < w) w = i; }
    }
    if (e[2]) {                                          /* a pass is with the main loop */
        if (!st || L->pub != c + 1) return 1;
        e[2] = 0;                                        /* this very change, and it has not begun: done here */
        TDP[0] = 0;
    }
    L->pub = 0;
    if (st) {
        hev_t *q = (hev_t *)&HS->q[HS->qh & 7]; volatile uint32_t *ij = (volatile uint32_t *)0x200046a0u;
        uint32_t p = v >> b & 1, m = 1u << RB[b], f = T16K[k + b];
        if (f & K_INJ) T16K[k + b] = ij[7] == 0x41524d31u ? 1 : (uint16_t)(f &= ~K_INJ);   /* the test key: the PC gets code 1 */
        i = t16_key(c, m, p ? m : 0, q);
        if (f & K_INJ) { T16K[k + b] = (uint16_t)f; q->code = (uint8_t)f; if (!i && !p && !ij[0] && !ij[6]) ij[7] = 0; }
        if (!i) {
            q->press = (uint8_t)p; q->t = now_us(); q->td = t; q->t0 = UI->t_col[c]; UI->t_col[c] = 0;
            UI->sh[c] = raw[0] = raw[15] = (uint8_t)v;   /* t16_key took this key for the only change */
            if (raw[30] == v) L->pm &= ~(1u << c);
            return 0;
        }
    }
    /* the main loop does it: at the end of what it is in, or now. It looks at every column: all of them as they are now (one
       that was handed over while a lock held it and then went back would still have its old state there: a false release) */
    raw = (uint8_t *)0x2000136fu;
    for (i = 15; i--; ) raw[i] = UI->sh[i];
    TDP[0] = t; UI->t_pub = t - 1; L->pub = st ? 0x100 : c + 1;   /* t is odd: never in the future */
    e[2] = 1;
    return 1;
}
/* the rows of column c are a now (it is in LN->held already, or out of it) */
__attribute__((used)) T16 void t16_ev(uint32_t c, uint32_t a)
{
    volatile ln_t *L = LN; HIDE(L);
    uint32_t v = (a >> 14 & 3) | (a >> 19 & 1) << 2 | (a >> 23 & 1) << 3 | (a >> 21 & 1) << 4 | (a >> 20 & 1) << 5, i, t = now_us() | 1u;
    L->evt++;
    t16_stamp(L);
    UI->sh[c] = (uint8_t)v;
    if (v == STABP[c] && !E8[2]) { L->pm &= ~(1u << c); UI->t_col[c] = 0; i = 255; }   /* back before anything was sent: a bounce */
    else {
        L->pm |= 1u << c; if (!UI->t_col[c]) UI->t_col[c] = t;
        i = t16_do(c, t, t16_st());
    }
    /* the slow part was due in this very tick: one tick later. If nothing was sent it goes first then (put; t16.S leaves a change
       alone for that tick): a broken key that flips on every tick kept it away for good, and with it the counting of all the
       locks (tools/u/chatter.py) */
    if (!L->due) { if (i) L->put = 1; L->n--; L->lost++; L->step = L->due = 1; }
    else { if (!i || t16_wait()) i = 1; else if (!L->pm) return; if (i < L->due) L->step = L->due = i; }
}
/* the locks of column c: the ticks that went by are taken off, those that ran out are gone */
static T16 void t16_unlock(uint32_t c)
{
    uint8_t *lk = LOCKP + c * 6; volatile uint8_t *b = &LN->base[c]; uint32_t n = LN->n + LN->lost, i = (uint8_t)(n - *b), a = 0, q; *b = (uint8_t)n;
    volatile uint8_t *m = &UI->lkm[c]; if (!*m) return;
    for (c = 6; c--; ) { q = lk[c]; if (!q) continue; q = q > i ? q - i : 0; lk[c] = (uint8_t)q; a |= q; }
    if (!a) *m = 0;
}
/* the slow part: every 8 ticks (4 with the knob or bulk keys in use), or when a change waits. A small piece each time: one
   column's locks and its careful read, every 64 ticks t16_house instead. Returns what the flash code has to do */
__attribute__((used)) T16 uint32_t t16_slow(void)
{
    volatile ln_t *L = LN; HIDE(L);
    t16_stamp(L); L->put = 0;
    uint32_t n = L->n, r = 0, w = 255, c, m, i, a, t;
    if (L->inj) { L->pm |= 1u << (L->inj - 1); L->inj = 0; }   /* the test key (04 DE F1): the flash side toggled UI->sh */
    if (L->pm && (n & 7 || L->full)) {                   /* (at the 8th tick the small pieces have their turn) */
        t = now_us() | 1u; m = L->pm; c = L->half & 15;  /* one column a tick, in turn: after the last one (low bits of half) */
        m = (m | m << 15) >> c & 0x7fff;
        while (!(m & 15)) { m >>= 4; c += 4; }
        while (!(m & 1)) { m >>= 1; c++; }
        if (m >> 1) w = 1;
        if (c > 14) c -= 15;
        L->half = (uint8_t)((L->half & 0x80) | (c + 1));
        if (UI->sh[c] == STABP[c]) { if (!E8[2]) L->pm &= ~(1u << c); else w = 1; }
        else {
            i = t16_do(c, t, t16_st());
            if (!i) { w = 1; goto out; }                 /* sent, or waiting for room: the next tick looks */
            if (i < w) w = i;
        }
    }
    if (t16_wait()) {
        if (t16_free()) {
            const uint32_t *p = (const uint32_t *)0x200000a0u; HIDE(p); a = p[1];
            uint32_t b[2] = { p[0] >> 8 | a << 24, a >> 8 | p[2] << 24 };   /* 0x200000a1 .. a8 */
            if (E8[31] == 1 && t16_arm(1, b, 8)) E8[31] = 0;
            if (E8[0x23] == 1 && t16_arm(2, (uint32_t *)0x2000139cu, 16)) E8[0x23] = 0;
        }
        if (t16_wait()) w = 1;
    }
    if ((n & 63) == 8) {                                 /* a row that always shows: the quick test is no use either */
        i = L->fa; if ((uint8_t)(i - L->base[15]) > 48u) { L->full = 1; L->miss++; }
        L->base[15] = (uint8_t)i;
    }
    i = L->full ? 4 : !(n & 7) || L->susp;
    if (i) {
        if (L->pm) w = 1;
        if (!(n & 63)) r = 16;                           /* t16_house */
        /* each column every ~137 ticks (long before a lock or its distance can pass 255). A free one is read alone as well: a
           key there that the quick test does not show four ticks running: it does not work here. From now on (LN->full) this
           part finds the new keys, four columns a tick, and the quick test gets no columns; t16_house tries again after 10 s */
        else while (i--) {
            c = L->col; t16_unlock(c);
            if (L->fm >> c & 1 && (a = t16_read(c))) {
                if (!L->full) { if (++L->susp < 4u) break; L->full = 1; L->miss++; }
                L->held[m = L->nh] = a | c; L->held[m + 1] = 0; L->nh = m + 1; L->fm ^= 1u << c;   /* a held column now */
                m = t16_tab[c * 2 + 1]; if (0x00c3u >> c & 1) L->ga ^= m; else L->gc ^= m;
                t16_ev(c, a);
                i = 0;
            }
            L->susp = 0; L->col = c ? c - 1 : 14;
        }
        if (L->full) L->ga = L->gc = 0;
        if (L->full | L->susp) w = 1;
    }
out:
    i = *(volatile uint32_t *)0x40044000 & 0xcu; L->kn = i;
    a = *(volatile uint32_t *)&UI->kraw; m = L->act;     /* kraw, kcnt; kq, kinit, kdn. act: t16_cfg */
    if (i != (a & 0xff) << 2 || a & 0xff00 || *(volatile uint32_t *)&UI->kq & 0xff00ffu || KNF == 1) m |= 1;   /* the knob: knob_tick, knob_irq */
    if (!(n & 3)) r |= m;
    i = m ? 4 - (n & 3) : 8 - (n & 7);
    L->step = L->due = i < w ? i : w;
    return r;
}
/* the main loop, from fx_consume (hot_try, interrupts off): a change the tick handed over while it was in the key code.
   1: done; 0: not here, the flash code does the pass */
__attribute__((used)) uint32_t t16_main(void)
{
    volatile ln_t *L = LN; HIDE(L);
    uint32_t c = L->pub - 1, r = 0;
    if (c < 15 && E8[2] && !(L->no & 1u) && (HS->qh - HS->qt) < 8u) {
        L->base[c]--;                                    /* t16_sync(0) took the others off; this pass counts as one */
        if (!t16_do(c, now_us() | 1u, 1)) { HS->pend26--; r = 1; }   /* fx_consume calls 0x26f6 itself */
    }
    settle();
    return r;
}
