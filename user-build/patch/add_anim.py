#!/usr/bin/env python3
"""v108: smooth page changes on the screen. Run inside the patch folder after add_lat.py, add_lean.py and add_fbar.py
(v105e), or after add_bat.py too (v105h).

  - a page change (knob right / left, entering or leaving a menu page, clock <-> music / usage, GIF -> our pages)
    slides the new page in. Two styles, Settings > "Geçiş efekti" / "Page slide" steps Yana -> Dikey -> Kapalı:
    * Yana / sideways (default): the new page slides in over the old one, from the right (knob right / entering)
      or the left (knob left / leaving). The panel cannot scroll sideways, so each frame draws the new page again
      and sends only its visible columns: about one plain page draw per frame
    * Dikey / up-down: the LCD controller's own vertical scroll moves both pages; the new page is drawn into memory
      lines that are out of sight at that moment (162 lines, 128 shown), so it costs only a few bytes per frame
  - page pixels go out as 16-bit SPI frames (checked with a loopback test at the first draw, byte path if it fails):
    a plain page draw takes about a fifth less time
  - saved at 0x906c (a fresh image starts on, sideways)
  - tools/anim.py: state, style, speed, a slow demo slide, and "flip" in case the panel scrolls the other way round
  - main loop only, nothing in the key-scan interrupt; at 12/16 kHz scan pages are drawn as before

ui.c comes fresh from the build commands (.pre_aurora copy); anim.c is written by this script.
Stops without writing anything when an anchor is missing (different source version)."""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
MARK = 'v108 anim'


def main():
    os.chdir(HERE)
    src = open('ui.c').read()
    if MARK in src:
        print('add_anim: already applied'); return
    s = src
    def rep(old, new, count=1):
        nonlocal s
        n = s.count(old)
        if n != count:
            sys.exit('add_anim: anchor found %d times (want %d), nothing written:\n%s' % (n, count, old[:200]))
        s = s.replace(old, new)

    # 1. pixel output through spi_out (16-bit frames when the self-test passed)
    rep("static void flush_strip(int rows)\n",
        "static void spi_out(const uint16_t *p, int n); static int an_enabled(void); static int an_vert(void);\n"
        "static int an_hflush(int rows);                   /* v108 anim: anim.c */\nstatic void flush_strip(int rows)\n")
    rep("static void flush_strip(int rows)\n{\n",
        "static void flush_strip(int rows)\n{\n    if (an_hflush(rows)) return;                         /* v108 anim: sideways slide frame */\n")
    rep("            spi_row(SBUF + y * 128 + x, 32);\n", "            spi_out(SBUF + y * 128 + x, 32);   /* v108 anim */\n")
    # 2. anim.c after hx.c
    rep('#include "hx.c"                                   /* v66: clock, Claude usage page, 2.4G tunnel */\n',
        '#include "hx.c"                                   /* v66: clock, Claude usage page, 2.4G tunnel */\n'
        '#include "anim.c"                                 /* v108 anim: page slides (written by add_anim.py) */\n')
    # 3. stock takes the screen: scroll back to 0 first
    rep("UI->active = 0; UI->strips = 0;", "UI->active = 0; UI->strips = 0; an_abort();", count=4)
    # 4. fx_display: start / run a slide
    rep("""    display_body();
    if (UI->active && UI->strips && BLIT_READY == 1 && DISP_BLOCK != 5) {""",
        """    display_body();
    an_after_body();                                     /* v108 anim */
    if (AN->on && UI->active && BLIT_READY == 1 && DISP_BLOCK != 5) an_run();
    else if (UI->active && UI->strips && BLIT_READY == 1 && DISP_BLOCK != 5) {""")
    # 4b. every boot: note a reset that came during a slide (v108b)
    rep('                            LN->go = 0;     /* v105 lean */\n',
        '                            LN->go = 0;     /* v105 lean */\n                            an_boot();      /* v108b anim */\n')
    # 5. 04 DE E5
    rep("    if (pk[4] == 0xD5) { lt_cmd(pk); return; }           /* v104 lat */\n",
        "    if (pk[4] == 0xD5) { lt_cmd(pk); return; }           /* v104 lat */\n"
        "    if (pk[4] == 0xE5) { an_cmd(pk); return; }           /* v108 anim */\n")
    rep("    save_host_rgb();\n", "    save_host_rgb();\n    an_service();                                        /* v108 anim */\n")
    # 6. Settings row "Geçiş efekti" right above "Gecikme testi"
    m = re.search(r'const char \*k\[(\d+)\] = \{', s)
    if not m: sys.exit('add_anim: settings key array not found')
    n = int(m.group(1))
    rep('const char *k[%d] = {' % n, 'const char *k[%d] = {' % (n + 1))
    rep('const char *v[%d] = {' % n, 'const char *v[%d] = {' % (n + 1))
    rep('T("Gecikme testi", "Latency test") };', 'T("Geçiş efekti", "Page slide"), T("Gecikme testi", "Latency test") };')
    i = s.find('const char *v[%d] = {' % (n + 1)); j = s.find('">" };', i)
    if i < 0 or j < 0 or j - i > 900: sys.exit('add_anim: settings value array end not found')
    s = s[:j] + '!an_enabled() ? T("Kapalı", "Off") : an_vert() ? T("Dikey", "Up-down") : T("Yana", "Sideways"), ">" };   /* v108 anim */' + s[j + len('">" };'):]
    m = re.search(r'    if \(UI->dbm == 4\) sel = (\d+);', s)
    if not m: sys.exit('add_anim: latency row select not found')
    ls = int(m.group(1))
    rep(m.group(0), '    if (UI->dbm == 11) sel = %d;                        /* v108 anim: Page slide row */\n'
                    '    if (UI->dbm == 4) sel = %d;' % (ls, ls + 1))
    rep('fbar_enabled() * 99991', 'fbar_enabled() * 99991 + an_enabled() * 4243 + an_vert() * 4271')
    m = re.search(r'        \} else if \(UI->dbm == 4\) \{ +/\* Latency test row selected \*/\n'
                  r'            if \(ev == EV_LEFT\) \{ UI->dbm = (\d+); ev_pop\(\); return; \}', s)
    if not m: sys.exit('add_anim: latency row block not found')
    prev = int(m.group(1))
    rep('            if (ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }\n',
        '            if (ev == EV_RIGHT) { UI->dbm = 11; ev_pop(); return; }\n')
    blk = m.group(0)
    rep(blk, ('        } else if (UI->dbm == 11) {                      /* v108 anim: Page slide row: press steps it */\n'
              '            if (ev == EV_LEFT) { UI->dbm = %d; ev_pop(); return; }\n'
              '            if (ev == EV_PRESS) {                         /* sideways -> up-down -> off -> sideways */\n'
              '                int m = !an_enabled() ? 2 : an_vert(); m = (m + 1) %% 3;\n'
              '                an_save(m != 2, an_flip(), an_speed(), m == 1); ev_pop(); return;\n'
              '            }\n'
              '            if (ev == EV_RIGHT) { UI->dbm = 4; ev_pop(); return; }\n' % prev)
        + blk.replace('UI->dbm = %d;' % prev, 'UI->dbm = 11;'))
    s = s.replace('/* ---------- new screen UI (included from fx.c) ----------',
                  '/* ---------- new screen UI (included from fx.c) ---------- (%s applied) ' % MARK, 1)
    if MARK not in s: sys.exit('add_anim: header anchor not found')
    open('anim.c', 'w').write(ANIM)
    open('ui.c.pre_anim', 'w').write(src)
    open('ui.c', 'w').write(s)
    print('v108c anim applied: page slides (16-bit LCD output optional); Settings > Geçiş efekti; tools/anim.py')


ANIM = r'''/* ---------- v108: smooth page changes on the screen (written by add_anim.py) ----------
   The LCD (ST7735S, 128x128 shown) keeps 162 lines of its own memory; 34 of them are never shown. A page change
   slides the old page out and the new one in with the controller's own vertical scroll (commands 33h / 37h): the
   whole picture moves by changing one register, so a frame costs ~13 SPI bytes, not 32 KB. The new page is drawn
   strip by strip into memory rows that are out of sight at that moment, and the scroll never shows a strip before it
   is drawn. The 34 hidden lines are a background-coloured gap between the two pages. A slide always moves 162
   lines, so it ends with the scroll back at 0: the stock code (GIF, stock screens) never sees a shifted screen.
   Optional (anim.py 8bit off): page pixels go out as 16-bit SPI frames, after a loopback self-test at the first draw;
   if the test fails the old byte path stays. v108b: off by default, since v108 hung on the keyboard at the first page
   change and the 16-bit path is the part the emulator cannot vouch for. A reset during a slide stops slides (RAM
   flag) until "anim.py on"; where it happened is kept for anim.py.
   v108c: on the keyboard a sideways frame (all 16 strips composed again, then sent) took over 60 ms and every slide
   was given up. Now each strip of the new page is composed once and kept run-length coded (a palette of the strip's
   colours, then runs: colour index + length) in free RAM 0x20003000..0x200042ff; the next frames unpack it (~1 ms a
   page) instead of composing it again. A page packs to ~1.5-4 KB. A strip that does not fit, or that the page redraws
   during the slide, is composed as before. Each strip goes out through one LCD window (was one per row).
   Main loop only, nothing in the key-scan interrupt. Not at 12/16 kHz scan (drawn as before there). */
#define AN ((an_t *)0x20004500)                       /* 0x20004500..0x200045ff: free (BAT 0x20004600, LN 0x20004700) */
#define AN_MAGIC 0x414E3131u                       /* v108c: layout grew (strip cache) */
#define SAVED_ANIM (*(const volatile uint8_t *)0x906c)  /* 0xA0 | off | flip << 1 | speed << 2, else defaults */
#define SPI0_CTRL0 (*(volatile uint32_t *)0x4001c000)
#define AN_LINES 162
#define AN_BUDGET 60000u                              /* us: longest a sideways frame may hold the main loop */
#define AN_EV_RIGHT 8                                 /* EV_RIGHT / EV_LEFT (defined further down in ui.c) */
#define AN_EV_LEFT 9
static int hs_active(void); static void scan_now(void);
typedef struct {
    uint32_t magic;
    uint8_t on, dir, sid_prev, ok16;                  /* dir 1: content moves up, 2: down. ok16 0 untested 1 ok 2 no */
    uint8_t gap, demo, no16, sid_cur, res, hz, stage, stop;   /* hz: sideways. stage: where our code is now (0 idle).
                                                      stop: a reset came during a slide, no slides until "anim.py on" */
    int16_t k; uint16_t todo;                         /* k: lines moved (0..162); todo: strips of the new page to draw */
    uint32_t t0, dur;                                 /* us */
    uint32_t n_anim, n_abort, frames, slices, max_slice, work, last_work, last_dur, fail16, lag;
    uint32_t t16[2];                                  /* self-test words read back */
    uint32_t mid_resets;                              /* resets that came while a slide ran or our code was busy */
    uint8_t stage_at_reset, hz_at_reset, ok16_at_reset, on_at_reset;
    uint8_t sub, sub_at_reset, pad2[2];               /* sub: step inside a strip (LCD window, SPI) */
    uint32_t n_slow, slow_until;                      /* sideways slides given up: a frame ran past AN_BUDGET */
    uint16_t c_off[16];                               /* v108c: where each strip of the new page is packed, AC_NONE: not */
    uint16_t c_used, c_peak;                          /* bytes of the pool in use (this slide), most ever */
    uint16_t c_hit, c_miss;                           /* this slide: strips sent from the pack / composed again */
    uint8_t slowtx, redo, pad3[2];                    /* slowtx: an echo byte never came, spi_row from then on (RAM);
                                                         redo: draw the page again the plain way when the slide ends */
    uint32_t n_txfail;
} an_t;
_Static_assert(sizeof(an_t) <= 0x100, "an_t runs into BAT");
#define AC_POOL ((uint8_t *)0x20003000)               /* v108c: free RAM above the stock stack top 0x20002d60 */
#define AC_POOL_SZ 0x1300u                            /* 0x20003000..0x200042ff */
#define AC_PAL ((uint16_t *)0x20004300)               /* 0x20004300..0x200044ff: colours, scratch while packing */
#define AC_NONE 0xffffu
static void ac_reset(void); static void ac_drop(uint32_t m);
#define SID_GIF  0x30
#define SID_NONE 0xff

static int an_cfg_ok(void) { return (SAVED_ANIM & 0xE0) == 0xA0; }
static int an_enabled(void) { return !(an_cfg_ok() && (SAVED_ANIM & 1)); }
static int an_flip(void) { return an_cfg_ok() && (SAVED_ANIM & 2); }
static int an_speed(void) { return an_cfg_ok() ? (SAVED_ANIM >> 2) & 3 : 0; }
static int an_vert(void) { return an_cfg_ok() && (SAVED_ANIM & 0x10); }   /* 0: sideways (default), 1: up / down */
static void an_save(int on, int flip, int speed, int vert)
{
    uint8_t b = (uint8_t)(0xA0 | (on ? 0 : 1) | (flip ? 2 : 0) | ((speed & 3) << 2) | (vert ? 0x10 : 0));
    if (SAVED_ANIM != b) fx_flashw(0x9000, &b, 0x6c, 1);
    UI->dirty = D_ALL;
}
static uint32_t an_dur(void) { static const uint16_t D[4] = { 260, 170, 420, 1600 }; return D[an_speed()] * 1000u; }

static void an_init(void)
{
    if (AN->magic == AN_MAGIC) return;
    uint8_t *p = (uint8_t *)AN;
    for (unsigned i = 0; i < sizeof(an_t); i++) p[i] = 0;
    AN->magic = AN_MAGIC; AN->sid_prev = SID_NONE;
    AN->no16 = 1;                                     /* v108b: byte path unless "anim.py 8bit off" (16-bit never ran on hardware) */
}
/* every boot (lt_boot): AN survives a reset that is not a power loss. A slide or our code still marked busy means the
   reset came from there (watchdog, fault): keep where, and stop slides until they are turned on again */
static void an_boot(void)
{
    if (AN->magic != AN_MAGIC) return;
    if (AN->on || AN->stage) {
        AN->mid_resets++; AN->stage_at_reset = AN->stage; AN->hz_at_reset = AN->hz; AN->ok16_at_reset = AN->ok16;
        AN->on_at_reset = AN->on; AN->sub_at_reset = AN->sub; AN->stop = 1; AN->no16 = 1;
    }
    AN->on = 0; AN->stage = 0; AN->sub = 0; AN->ok16 = 0; AN->gap = 0; AN->demo = 0; AN->sid_prev = SID_NONE;
}

/* ---- LCD commands through the stock helpers (D/C on GPIO3.14, CS GPIO1.8 like lcd_set_window) ---- */
static void lcd_c(int c) { ((void (*)(int))(0x68ec | 1))(c); }
static void lcd_d(int d) { ((void (*)(int))(0x68e4 | 1))(d); }
static void an_scroll(int v)                          /* VSCSAD: first memory line shown */
{
    CS_PORT[0x28 / 4] = 0x100;
    lcd_c(0x37); lcd_d(v >> 8); lcd_d(v & 0xff);
    CS_PORT[0x24 / 4] = 0x100;
}
static void an_scroll_def(void)                       /* VSCRDEF: no fixed areas, all 162 lines scroll */
{
    CS_PORT[0x28 / 4] = 0x100;
    lcd_c(0x33); lcd_d(0); lcd_d(0); lcd_d(0); lcd_d(AN_LINES); lcd_d(0); lcd_d(0);
    CS_PORT[0x24 / 4] = 0x100;
}
static void an_scroll_off(void)
{
    an_scroll(0);
    CS_PORT[0x28 / 4] = 0x100; lcd_c(0x13); CS_PORT[0x24 / 4] = 0x100;   /* NORON: normal display mode again */
}
/* register value for k lines moved. Memory rows run opposite to screen rows (MADCTL MY=1), so "content up by k"
   is SSA = 162 - k. If this panel does it the other way round, tools/anim.py flip swaps it (saved). */
static int an_v(int k)
{
    int up = (AN->dir == 1) ^ an_flip();
    k %= AN_LINES;
    return up ? (AN_LINES - k) % AN_LINES : k;
}

/* ---- 16-bit pixel output ---- */
static int an_wait_idle(void) { for (int i = 0; i < 2000; i++) if (!(SPI0_SR & 0x10)) return 1; return 0; }
static void an_drain(void) { for (int i = 0; i < 16 && !(SPI0_SR & SPI_RXE); i++) (void)SPI0_DR; }
static void an_test16(void)                            /* once, with the LCD not selected: loopback A55A / 0FF0 */
{
    if (AN->ok16 || AN->no16 || BLIT_READY != 1) return;
    AN->ok16 = 2; AN->stage = 1;
    CS_PORT[0x24 / 4] = 0x100;
    if (!an_wait_idle()) { AN->stage = 0; return; }
    an_drain();
    uint32_t c0 = SPI0_CTRL0 & ~0xc0u;
    SPI0_CTRL0 = (c0 & ~0xf00u) | 0xf00u | 2u;          /* 16 bits, loopback */
    int ok = ((SPI0_CTRL0 >> 8) & 15) == 15;
    SPI0_DR = 0xA55A; SPI0_DR = 0x0FF0;
    uint32_t r[2] = { 0, 0 }; int n = 0;
    for (int i = 0; i < 4000 && n < 2; i++) if (!(SPI0_SR & SPI_RXE)) r[n++] = SPI0_DR & 0xffff;
    an_wait_idle(); an_drain();
    SPI0_CTRL0 = c0;                                     /* 8 bits, loopback off */
    AN->t16[0] = r[0]; AN->t16[1] = r[1];
    if (ok && n == 2 && r[0] == 0xA55A && r[1] == 0x0FF0 && ((SPI0_CTRL0 >> 8) & 15) == 7) AN->ok16 = 1;
    AN->stage = 0;
}
static void spi_out(const uint16_t *p, int n)
{
    if (AN->magic != AN_MAGIC || AN->ok16 != 1 || AN->no16) { spi_row(p, n); return; }
    AN->sub = 6;
    if (!an_wait_idle()) { AN->sub = 9; AN->ok16 = 2; AN->fail16++; spi_row(p, n); return; }   /* busy flag stuck: bytes for good */
    an_drain();
    uint32_t c0 = SPI0_CTRL0 & ~0xc0u;
    AN->sub = 7;
    SPI0_CTRL0 = (c0 & ~0xf00u) | 0xf00u;               /* 16-bit frames: high byte first, as the LCD wants */
    int sent = 0, got = 0;
    uint32_t guard = (uint32_t)n * 200u;
    while (got < n) {
        uint32_t s = SPI0_SR;
        if (!(s & SPI_RXE)) { (void)SPI0_DR; got++; }
        else if (sent < n && sent - got < 6 && !(s & SPI_TXF)) SPI0_DR = p[sent++];
        if (!--guard) break;
    }
    AN->sub = 8;
    int idle = an_wait_idle(); an_drain();
    SPI0_CTRL0 = c0;
    if (!idle) { AN->ok16 = 2; AN->fail16++; }         /* v108b: on the keyboard v108 waited out this timeout on every call */
    if (got < n) {                                       /* FIFO not as expected: back to bytes for good */
        AN->ok16 = 2; AN->fail16++;
        if (sent < n) spi_row(p + sent, n - sent);
    }
}

/* ---- which of our screens draw_strip draws now ---- */
static int an_sid(void)
{
    if (is_menu(PAGE)) return PAGE | (PAGE == PG_CONFIG && UI->dbm == 5 ? 0x80 : 0);
    if (klocked()) return 0x40;
    if (PAGE == PG_HOME && mpage_on()) return 0x50 + mpage_num();
    return 0x60 | (PAGE == PG_HOME);
}
static int an_sub(int sid) { return (sid >= PG_EFFECT && sid <= PG_SPEED) || (sid >= PG_CONNECT && sid <= PG_LANG) || sid == (PG_CONFIG | 0x80); }

static void an_abort(void)                            /* before the stock code draws: scroll back at 0 */
{
    if (AN->magic != AN_MAGIC || !AN->on) return;
    AN->on = 0; AN->n_abort++;
    if (AN->gap && !AN->hz && BLIT_READY == 1) an_scroll_off();
}
/* knob right / entering a page: the new page comes from below (up / down) or from the right (sideways) */
static int an_evdir(int sid)
{
    int ev = UI->evlog[(UI->evpos - 1) & 7];
    return ev == AN_EV_LEFT ? 2 : ev == AN_EV_RIGHT ? 1 : an_sub(sid) ? 1 : 2;
}
static void an_start(int dir, int sid)
{
    AN->on = 1; AN->dir = (uint8_t)dir; AN->k = 0; AN->todo = 0xffff; AN->gap = 0; AN->sid_cur = (uint8_t)sid;
    AN->hz = (uint8_t)!an_vert();
    AN->dur = an_dur(); AN->work = 0; AN->lag = 0; AN->n_anim++;
    ac_reset();
    UI->strips = 0;
}
/* called after display_body: start a slide when one of our pages replaces another (or the GIF) */
static void an_after_body(void)
{
    an_init();
    if (!UI->active) { an_abort(); AN->sid_prev = PAGE == PG_HOME && DISP_BLOCK != 5 ? SID_GIF : SID_NONE; return; }
    an_test16();
    int sid = an_sid();
    if (AN->on) {
        if (hs_active() || DISP_BLOCK == 5) { an_abort(); UI->strips = 0xffff; AN->sid_prev = (uint8_t)sid; return; }
        if (AN->hz) {                                 /* sideways: every frame draws the whole new page anyway */
            if (sid != AN->sid_cur) an_start(an_evdir(sid), sid);   /* another page: slide it in over this one */
            else ac_drop(UI->strips);                 /* v108c: redrawn parts are composed again, not unpacked */
            UI->strips = 0; AN->sid_prev = (uint8_t)sid; return;
        }
        if (sid != AN->sid_cur) { AN->sid_cur = (uint8_t)sid; UI->strips = 0xffff; }
        AN->todo |= UI->strips; UI->strips = 0;
        AN->sid_prev = (uint8_t)sid;
        return;
    }
    int full = UI->strips == 0xffff;
    if (AN->demo && full) {
        int d = AN->demo; AN->demo = 0; an_start(d, sid); AN->dur = 1600000u; AN->sid_prev = (uint8_t)sid; return;
    }
    if (full && sid != AN->sid_prev && AN->sid_prev != SID_NONE && an_enabled() && !AN->stop && !hs_active() && BLIT_READY == 1
        && (an_vert() || !AN->slow_until || (int32_t)(UI->ms - AN->slow_until) >= 0)) {
        an_start(an_evdir(sid), sid);
    }
    AN->sid_prev = (uint8_t)sid;
}

/* up (dir 1): screen row y shows memory line y + k. Old row r is gone once k > r; new row r shows from k = r + 35.
   down (dir 2): screen row y shows line y - k. Old row r is gone once r + k > 127; new row r shows from k = 162 - r. */
static int an_free(int i) { return AN->dir == 1 ? AN->k >= 8 * i + 8 : AN->k >= 128 - 8 * i; }
static int an_shows(int i) { return AN->dir == 1 ? 8 * i + 35 : 155 - 8 * i; }
static int an_pick(void)
{
    int best = -1;
    for (int i = 0; i < 16; i++)
        if ((AN->todo & (1 << i)) && an_free(i) && (best < 0 || an_shows(i) < an_shows(best))) best = i;
    return best;
}
static int an_limit(void)
{
    int lim = AN_LINES;
    for (int i = 0; i < 16; i++)
        if (AN->todo & (1 << i)) { int s = an_shows(i); if (s > AN->k && s - 1 < lim) lim = s - 1; }
    return lim;
}
static void an_gap(void)                              /* the 34 hidden lines in the background colour */
{
    /* lines 128..161 counted from the first visible line; raw memory line = (that + row offset) % 162. Written with our
       own window, since the stock helper adds the offset and would pass line 161 + 1 = 162 */
    int xo = *(volatile uint8_t *)0x200001d6, yo = *(volatile uint8_t *)0x200001d7;
    for (int x = 0; x < 128; x++) SBUF[x] = C_BG;
    for (int y = 128; y < AN_LINES; y++) {
        int r = (y + yo) % AN_LINES;
        CS_PORT[0x28 / 4] = 0x100;
        lcd_c(0x2a); lcd_d(0); lcd_d(xo); lcd_d(0); lcd_d(xo + 127);
        lcd_c(0x2b); lcd_d(0); lcd_d(r); lcd_d(0); lcd_d(r);
        lcd_c(0x2c);
        for (int x = 0; x < 128; x += 32) { spi_out(SBUF + x, 32); scan_only(); }
        CS_PORT[0x24 / 4] = 0x100;
    }
}
static int an_ease(uint32_t el, int n)               /* ease-out cubic: fast start, soft stop; 0 .. n */
{
    if (el >= AN->dur) return n;
    uint32_t u = ((AN->dur - el) >> 4) * 1024u / (AN->dur >> 4);   /* 1024 .. 0 */
    uint32_t c = ((u * u) >> 10) * u >> 10;
    return n - (int)(((uint32_t)n * c) >> 10);
}
static int an_pos(uint32_t el) { return an_ease(el, AN_LINES); }
static void an_finish(void)
{
    an_scroll_off();
    AN->on = 0; UI->strips |= AN->todo; AN->todo = 0;
    AN->last_work = AN->work; AN->last_dur = now_us() - AN->t0;
}
/* runs for at most ~8 ms, then the main loop goes on; the slide keeps its timing across calls */
/* sideways (software): the new page slides in over the old one, which stays where it is. The panel can only scroll
   up / down by itself, so each frame draws the whole new page again and sends only its visible columns: s columns
   at the right (dir 1) or left (dir 2) edge. One frame per call (about the cost of one plain page draw). */
/* v108c: page pixels in 8-bit frames at about wire speed. Lockstep with the echo bytes: a byte goes out only after one
   came back, so at most 6 are in flight (RX FIFO 8 deep) and nothing depends on the TX-full flag. spi_row checks
   and counts every byte (~0.65 us a byte on the keyboard, the wire needs 0.33). */
static void an_send(const uint16_t *p, int n)
{
    if (AN->ok16 == 1 && !AN->no16) { spi_out(p, n); return; }   /* anim.py 8bit off */
    if (AN->slowtx) { spi_row(p, n); return; }
    volatile uint32_t *sr = &SPI0_SR, *dr = &SPI0_DR;
    for (int k = 0; k < 16 && !(*sr & SPI_RXE); k++) (void)*dr;   /* stale echo bytes */
    int i = 0, fly = 0, ok = 1;
    for (; i < n && fly < 6; i++) { uint32_t v = p[i]; *dr = v >> 8; *dr = v & 0xff; fly += 2; }
    for (; i < n; i++) {
        uint32_t v = p[i], g = 4000;
        while (*sr & SPI_RXE) if (!--g) { ok = 0; break; }
        if (!ok) break;
        (void)*dr; *dr = v >> 8;
        g = 4000;
        while (*sr & SPI_RXE) if (!--g) { ok = 0; break; }
        if (!ok) break;
        (void)*dr; *dr = v & 0xff;
    }
    if (ok)                                           /* the last bytes' echoes */
        for (; fly > 0; fly--) {
            uint32_t g = 4000;
            while ((*sr & SPI_RXE) && --g) {}
            if (!g) { ok = 0; break; }
            (void)*dr;
        }
    for (uint32_t g = 2000; g && (*sr & 0x10); g--) {}
    for (int k = 0; k < 16 && !(*sr & SPI_RXE); k++) (void)*dr;
    if (!ok) { AN->slowtx = 1; AN->n_txfail++; AN->redo = 1; ac_drop(0xffff); }   /* an echo never came: checked path */
}
/* one run of a colour, 32-bit stores (unpack is ~16k pixels a frame) */
__attribute__((noinline)) static uint16_t *an_fill(uint16_t *d, uint32_t c, int n)
{
    if (((uint32_t)d & 2) && n) { *d++ = (uint16_t)c; n--; }
    uint32_t w = c | c << 16, *q = (uint32_t *)d;
    for (; n >= 8; n -= 8) { q[0] = w; q[1] = w; q[2] = w; q[3] = w; q += 4; }
    for (; n >= 2; n -= 2) *q++ = w;
    d = (uint16_t *)q;
    if (n) *d++ = (uint16_t)c;
    return d;
}
/* v108c: strip pack. Block (even address): u16 run bytes, u8 form (1: byte = index << 4 | length - 1, up to 16
   colours; 2: index, length - 1, up to 256 colours), u8 colours - 1, runs, then the colours (u16, even address). */
static void ac_reset(void) { for (int i = 0; i < 16; i++) AN->c_off[i] = AC_NONE; AN->c_used = 0; AN->c_hit = AN->c_miss = 0; }
static void ac_drop(uint32_t m) { for (int i = 0; i < 16; i++) if (m >> i & 1) AN->c_off[i] = AC_NONE; }
static void ac_pack(int i)                            /* SBUF holds strip i as composed: keep it if it fits */
{
    if ((unsigned)i >= 16 || AN->c_off[i] != AC_NONE) return;
    uint32_t off = (AN->c_used + 1u) & ~1u;
    uint8_t *end = AC_POOL + AC_POOL_SZ;
    uint16_t *pal = AC_PAL;
    for (int form = 1; form <= 2; form++) {
        int maxr = form == 1 ? 16 : 256, maxc = form == 1 ? 16 : 256, n = 0, li = -1, why = 0;
        uint16_t lc = 0;
        uint8_t *o = AC_POOL + off + 4;
        for (int p = 0; p < 128 * STRIP;) {
            uint16_t c = SBUF[p]; int r = 1;
            while (p + r < 128 * STRIP && r < maxr && SBUF[p + r] == c) r++;
            int idx = li;
            if (li < 0 || c != lc) {
                for (idx = 0; idx < n && pal[idx] != c; idx++) {}
                if (idx == n) { if (n == maxc) { why = 1; break; } pal[n++] = c; }
                lc = c; li = idx;
            }
            if (o + form > end) { why = 2; break; }
            if (form == 1) *o++ = (uint8_t)(idx << 4 | (r - 1));
            else { *o++ = (uint8_t)idx; *o++ = (uint8_t)(r - 1); }
            p += r;
        }
        if (why == 1) continue;                       /* more than 16 colours: try the wide form */
        if (why) return;                              /* pool full: this strip is composed every frame */
        uint32_t rl = (uint32_t)(o - (AC_POOL + off + 4));
        uint16_t *pc = (uint16_t *)(((uint32_t)o + 1u) & ~1u);
        if ((uint8_t *)(pc + n) > end) return;
        for (int j = 0; j < n; j++) pc[j] = pal[j];
        uint8_t *b = AC_POOL + off;
        b[0] = (uint8_t)rl; b[1] = (uint8_t)(rl >> 8); b[2] = (uint8_t)form; b[3] = (uint8_t)(n - 1);
        AN->c_used = (uint16_t)((uint8_t *)(pc + n) - AC_POOL);
        if (AN->c_used > AN->c_peak) AN->c_peak = AN->c_used;
        AN->c_off[i] = (uint16_t)off;
        return;
    }
}
static void ac_unpack(int i)                          /* strip i back into SBUF */
{
    const uint8_t *b = AC_POOL + AN->c_off[i];
    uint32_t rl = b[0] | (uint32_t)b[1] << 8; int form = b[2];
    const uint8_t *r = b + 4, *re = r + rl;
    const uint16_t *pal = (const uint16_t *)(((uint32_t)re + 1u) & ~1u);
    uint16_t *d = SBUF, *de = SBUF + 128 * STRIP;
    while (r < re && d < de) {
        int idx, n;
        if (form == 1) { idx = *r >> 4; n = (*r & 15) + 1; r++; } else { idx = r[0]; n = r[1] + 1; r += 2; }
        uint32_t c = pal[idx];
        if (n > de - d) n = (int)(de - d);
        if (n <= 3) while (n--) *d++ = (uint16_t)c;
        else d = an_fill(d, c, n);
    }
    if (d < de) an_fill(d, C_BG, (int)(de - d));
}
static int an_hflush(int rows)                        /* called by flush_strip: 1 = done here */
{
    if (AN->magic != AN_MAGIC || !AN->on || !AN->hz) return 0;
    if (rows == STRIP) ac_pack(sy0 / STRIP);          /* v108c: composed once, unpacked in the next frames */
    int s = AN->k;
    if (s <= 0) return 1;
    int x0 = AN->dir == 1 ? 128 - s : 0, src = AN->dir == 1 ? 0 : 128 - s;
    AN->sub = 2;                                      /* v108c: one window for the strip, rows follow on */
    ((void (*)(int, int, int, int))(0x6906 | 1))(x0, sy0, x0 + s - 1, sy0 + rows - 1);
    CS_PORT[0x28 / 4] = 0x100;
    for (int y = 0; y < rows; y++)                    /* scan_only touches only the keys, never the LCD */
        for (int x = 0; x < s; x += 32) { AN->sub = 3; an_send(SBUF + y * 128 + src + x, s - x < 32 ? s - x : 32); AN->sub = 4; scan_only(); }
    CS_PORT[0x24 / 4] = 0x100;
    AN->sub = 0;
    return 1;
}
static void an_run_h(void)
{
    uint32_t ts = now_us();
    if (!AN->gap) {                                   /* v108c: first compose and pack the new page, ~8 ms a call,
                                                         nothing sent (k 0): the old page stays until it is ready */
        for (int i = 0; i < 16 && AN->todo; i++) {
            if (!(AN->todo >> i & 1)) continue;
            AN->todo &= (uint16_t)~(1u << i);
            AN->stage = (uint8_t)(0x10 + i); UI->strips = (uint16_t)(1 << i); draw_strip(); if (AN->c_miss < 0xffff) AN->c_miss++;
            AN->stage = 0x2f; scan_now();
            if (now_us() - ts > 8000) break;
        }
        AN->stage = 0; UI->strips = 0;
        uint32_t d = now_us() - ts;
        AN->work += d; AN->slices++; if (d > AN->max_slice) AN->max_slice = d;
        if (!AN->todo) { AN->gap = 1; AN->t0 = now_us(); }
        return;
    }
    int tgt = an_ease(ts - AN->t0, 128);
    if (tgt <= AN->k) tgt = AN->k + 1;                /* at least a column a frame */
    if (tgt > 128) tgt = 128;
    AN->k = (int16_t)tgt;
    for (int i = 0; i < 16; i++) {
        AN->stage = (uint8_t)(0x10 + i);
        if (AN->c_off[i] != AC_NONE) {                /* v108c: packed: unpack and send, no compose */
            sy0 = i * STRIP; AN->sub = 1; ac_unpack(i); an_hflush(STRIP); if (AN->c_hit < 0xffff) AN->c_hit++;
        } else { UI->strips = (uint16_t)(1 << i); draw_strip(); if (AN->c_miss < 0xffff) AN->c_miss++; }
        AN->stage = 0x2f; scan_now();
        if (i < 15 && now_us() - ts > AN_BUDGET) {   /* v108b: too slow here (fast key scan takes most of the CPU) */
            AN->on = 0; AN->stage = 0; AN->n_slow++;   /* give up: the plain draw (60 ms steps) finishes the page */
            AN->slow_until = UI->ms + 40000u;          /* and no sideways slides for 20 s */
            UI->strips = 0xffff; AN->slices++; return;
        }
    }
    AN->stage = 0; UI->strips = 0; AN->frames++;
    uint32_t d = now_us() - ts;
    AN->work += d; AN->slices++; if (d > AN->max_slice) AN->max_slice = d;
    if (AN->k >= 128) {
        AN->on = 0; AN->todo = 0; AN->last_work = AN->work; AN->last_dur = now_us() - AN->t0;
        if (AN->redo) { AN->redo = 0; UI->strips = 0xffff; }
    }
}
static void an_run(void)
{
    if (BLIT_READY != 1) return;
    if (AN->hz) { an_run_h(); return; }
    uint32_t ts = now_us();
    AN->stage = 0x30;
    if (!AN->gap) { an_gap(); an_scroll_def(); an_scroll(an_v(0)); AN->gap = 1; AN->t0 = now_us(); AN->work += AN->t0 - ts; }
    for (;;) {
        uint32_t t = now_us();
        int tgt = an_pos(t - AN->t0), lim = an_limit();
        if (tgt > lim) { if ((uint32_t)(tgt - lim) > AN->lag) AN->lag = (uint32_t)(tgt - lim); tgt = lim; }
        if (tgt > AN->k) { AN->k = (int16_t)tgt; an_scroll(an_v(tgt)); AN->frames++; }
        if (AN->k >= AN_LINES) { an_finish(); break; }
        int i = an_pick();
        if (i >= 0) {
            uint32_t tw = now_us();
            AN->todo &= (uint16_t)~(1 << i);
            UI->strips = (uint16_t)(1 << i);
            draw_strip();
            AN->work += now_us() - tw;
        }
        scan_now();
        if (now_us() - ts > 8000) break;
    }
    AN->stage = 0;
    uint32_t d = now_us() - ts;
    AN->slices++; if (d > AN->max_slice) AN->max_slice = d;
}

/* 04 DE E5 <ctl> <arg>: read / set. ctl 1: save on/flip/speed from arg (bit0 off, bit1 flip, bits2-3 speed);
   2: slow demo slide of the current page, arg 1 up / 2 down; 3: 16-bit output off (arg 1) / on (0), RAM only;
   4: zero the counters. Runs in the USB command handler: only flags here, the main loop does the drawing. */
static void an_cmd(volatile uint8_t *pk)
{
    an_init();
    int ctl = pk[5], arg = pk[6];
    if (ctl == 1) { AN->res = (uint8_t)(0x80 | (arg & 31)); if (!(arg & 1)) AN->stop = 0; }
    if (ctl == 2 && (arg == 1 || arg == 2)) { AN->demo = (uint8_t)arg; UI->dirty = D_ALL; }
    if (ctl == 3) AN->no16 = arg ? 1 : 0;
    if (ctl == 4) { AN->n_anim = AN->n_abort = AN->frames = AN->slices = AN->max_slice = AN->lag = 0; }
    pk[4] = 0xE5; pk[5] = pk[6] = pk[7] = 0;            /* a re-run of this packet only reports */
    volatile uint8_t *o = pk + 8;
    for (int i = 0; i < 56; i++) o[i] = 0;
    o[0] = 'A'; o[1] = 'N'; o[2] = 4;                    /* version */
    o[3] = (uint8_t)(an_enabled() | an_flip() << 1 | an_speed() << 2 | an_vert() << 4 | (an_cfg_ok() ? 0x80 : 0));
    o[4] = (uint8_t)(AN->ok16 | (AN->slowtx ? 0x10 : 0)); o[5] = AN->no16; o[6] = AN->on; o[7] = AN->sid_prev;
    uint32_t r[12] = { AN->n_anim, AN->n_abort, AN->frames, AN->slices, AN->max_slice, AN->last_work, AN->last_dur,
                       (AN->fail16 > 255 ? 255u : AN->fail16) | (uint32_t)(AN->c_peak >> 5) << 8 | (uint32_t)(AN->c_miss > 255 ? 255 : AN->c_miss) << 16 | (uint32_t)(AN->c_hit > 255 ? 255 : AN->c_hit) << 24, (AN->lag & 0xffff) | (AN->n_slow > 255 ? 255u : AN->n_slow) << 16 | (uint32_t)AN->sub_at_reset << 24, AN->t16[0] | AN->t16[1] << 16,
                       AN->stage_at_reset | (uint32_t)AN->hz_at_reset << 8 | (uint32_t)AN->ok16_at_reset << 16 | (uint32_t)AN->on_at_reset << 24,
                       (AN->mid_resets & 0xff) | (uint32_t)AN->stop << 8 | (DT->page / 100 > 0xffff ? 0xffffu : DT->page / 100) << 16 };
    for (int i = 0; i < 12; i++) for (int b = 0; b < 4; b++) o[8 + i * 4 + b] = (uint8_t)(r[i] >> (8 * b));
}
static void an_service(void)                          /* main loop: a setting sent over USB is saved here */
{
    if (AN->magic != AN_MAGIC || !(AN->res & 0x80)) return;
    int a = AN->res & 31; AN->res = 0;
    an_save(!(a & 1), (a >> 1) & 1, (a >> 2) & 3, (a >> 4) & 1);
}
'''
if __name__ == '__main__':
    main()
