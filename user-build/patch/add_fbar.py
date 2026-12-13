#!/usr/bin/env python3
"""v105e: music is always on; Settings > "Müzik" becomes "F tuşu şarkı" (F-key song), the switch for the song
progress on Esc, F1..F12. Run inside the patch folder after add_lat.py and add_lean.py.

  - no music on/off switch any more: the music page in the knob ring and the backlight colour from the host
    always work (mus_enabled() is always 1)
  - the old saved byte (0x9069) now only turns the F-key progress off, with a new off value (0xD2), so the
    F-key song starts on, also on a keyboard that had music switched off (0xD0) before.
  - protocol: same commands, new meaning. 04 E5 reply: byte 10 = 3, byte 11 = 1 (music on), byte 12 = F-key
    song on. Settings report byte 6 and the settings write mask bit 3 (value byte 3) are now the F-key song.
    The host's own flag 2 in 04 E5 sub 0x11 still has to ask for the bar too.

ui.c and hx.c come fresh from the build commands (.pre_aurora / .pre_lat copies); mus.c is not, so the first run
keeps mus.c.pre_fbar and every later run starts from it. Stops without writing anything when an anchor is
missing (different source version)."""
import os, shutil, sys

ED = {}
ED['mus.c'] = [
("""/* v65: Settings > Music on/off, saved at 0x9069 (0xD0 = off, anything else = on, so a fresh image starts on).
   Off: no music page in the knob ring, no F-key bar; 04 E5 still stores the data (shown at once when turned on)
   and its reply tells the host (byte 10 = 2, byte 11 = on) so it leaves the backlight colour alone. */
#define SAVED_MUS (*(const volatile uint8_t *)0x9069)
static int mus_enabled(void) { return SAVED_MUS != 0xD0; }
static void set_mus(int on)
{
    uint8_t b = on ? 0xD1 : 0xD0;
    if (SAVED_MUS != b) fx_flashw(0x9000, &b, 0x69, 1);
    if (!on && mu_ok()) MU->mpage = 0;
    UI->dirty = D_ALL;
}""",
"""/* v105e fbar: music is always on (no switch). The byte at 0x9069 that was Settings > Music (v65) is now
   Settings > F-key song: 0xD2 = no song progress on Esc, F1..F12, anything else = shown (a fresh image starts on).
   0xD2, not the old music-off 0xD0, so a keyboard that had music switched off still shows the F-key song.
   The bar shows when the host asks for it (04 E5 sub 0x11 flag 2) and this switch is on.
   04 E5 reply: byte 10 = 3, byte 11 = 1 (music on: the host may colour the backlight), byte 12 = F-key song. */
#define SAVED_MUS (*(const volatile uint8_t *)0x9069)
static int mus_enabled(void) { return 1; }
static int fbar_enabled(void) { return SAVED_MUS != 0xD2; }
static void set_mus(int on)                       /* v105e: the F-key song switch (name kept for hx.c) */
{
    uint8_t b = on ? 0xD1 : 0xD2;
    if (SAVED_MUS != b) fx_flashw(0x9000, &b, 0x69, 1);
    UI->dirty = D_ALL;
}"""),
("""    pk[8] = 'M'; pk[9] = 'U'; pk[10] = 2; pk[11] = (uint8_t)mus_enabled();""",
 """    pk[8] = 'M'; pk[9] = 'U'; pk[10] = 3; pk[11] = 1; pk[12] = (uint8_t)fbar_enabled();   /* v105e */"""),
("""    if (!music_on() || !(MU->flags & 2) || !MU->dur_s) return;""",
 """    if (!music_on() || !(MU->flags & 2) || !MU->dur_s || !fbar_enabled()) return;   /* v105e: F-key song switch */"""),
]
ED['ui.c'] = [
("""static int mus_enabled(void); static void set_mus(int on);   /* v65, mus.c */""",
 """static int mus_enabled(void); static void set_mus(int on); static int fbar_enabled(void);   /* v65, v105e: mus.c */"""),
("""T("Müzik", "Music"), T("Bağlantı", "Connection"),""",
 """T("F tuşu şarkı", "F-key song"), T("Bağlantı", "Connection"),"""),
("""                          mus_enabled() ? T("Açık", "On") : T("Kapalı", "Off"), cn,""",
 """                          fbar_enabled() ? T("Açık", "On") : T("Kapalı", "Off"), cn,"""),
("""mus_enabled() * 99991""", """fbar_enabled() * 99991"""),
("""            if (ev == EV_PRESS) { set_mus(!mus_enabled()); ev_pop(); return; }""",
 """            if (ev == EV_PRESS) { set_mus(!fbar_enabled()); ev_pop(); return; }   /* v105e: F-key song */"""),
]
ED['hx.c'] = [
("""o[6] = (uint8_t)mus_enabled();""", """o[6] = (uint8_t)fbar_enabled();   /* v105e: F-key song */"""),
]


def main():
    here = sys.argv[1] if len(sys.argv) > 1 else '.'
    mp = os.path.join(here, 'mus.c')
    src = {f: open(os.path.join(here, f)).read() for f in ED}
    if os.path.exists(mp + '.pre_fbar'): src['mus.c'] = open(mp + '.pre_fbar').read()   # start from the original
    if 'fbar_enabled' in src['ui.c'] or 'fbar_enabled' in src['hx.c']:
        sys.exit('ui.c or hx.c already has fbar: copy them back from ui.c.pre_aurora / hx.c.pre_lat first, '
                 'then run add_lat.py, add_lean.py and this again; nothing written')
    if 'fbar_enabled' in src['mus.c']:
        sys.exit('mus.c already has fbar and there is no mus.c.pre_fbar to start from; nothing written')
    out = {}
    for f, eds in ED.items():
        t = src[f]
        for i, (a, b) in enumerate(eds):
            n = t.count(a)
            if n != 1:
                sys.exit('%s: anchor %d found %d times; nothing written (different source version?)' % (f, i + 1, n))
            t = t.replace(a, b)
        out[f] = t
    if not os.path.exists(mp + '.pre_fbar'): shutil.copy2(mp, mp + '.pre_fbar')
    for f, t in out.items():
        open(os.path.join(here, f), 'w').write(t)
        print('patched', f)
    print('v105e fbar applied: music always on, Settings > F tuşu şarkı switches the F-key song')


if __name__ == '__main__':
    main()
