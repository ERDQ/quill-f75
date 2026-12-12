#!/usr/bin/env python3
"""Quill v103: Aurora as user mode 27 (without MORE_MODES). usage: add_aurora.py FX_C UI_C
Edits both files in place, keeps .pre_aurora backups, changes nothing if an anchor is missing."""
import sys, shutil
fx_p, ui_p = sys.argv[1], sys.argv[2]
fx, ui = open(fx_p, encoding='utf-8').read(), open(ui_p, encoding='utf-8').read()
A1 = "    CU(10), CU(11), CU(12), CU(13), CU(14), CU(15),                         /* 21..26 */\n#endif\n"
N1 = ("    CU(10), CU(11), CU(12), CU(13), CU(14), CU(15),                         /* 21..26 */\n"
      "    AURORA,                         /* 27 v103: Aurora (fx_aurora) */\n#endif\n")
A2 = "    if (m < (int)(sizeof MODE_NAME / sizeof *MODE_NAME)) return en ? MODE_NAME_EN[m] : MODE_NAME[m];\n"
N2 = ("    if (m >= FIRST_MODE && m < FIRST_MODE + NACTIVE && ACTIVE[m - FIRST_MODE] == AURORA) return \"Aurora\";  /* v103 */\n" + A2)
if 'v103: Aurora' in fx or '/* v103 */' in ui: sys.exit('already applied, nothing changed')
bad = [n for n, a, s in (('fx.c ACTIVE', A1, fx), ('ui.c mode_name_l', A2, ui)) if s.count(a) != 1]
if bad: sys.exit('anchor not found (exactly once): %s -- nothing changed' % ', '.join(bad))
shutil.copy(fx_p, fx_p + '.pre_aurora'); shutil.copy(ui_p, ui_p + '.pre_aurora')
open(fx_p, 'w', encoding='utf-8').write(fx.replace(A1, N1))
open(ui_p, 'w', encoding='utf-8').write(ui.replace(A2, N2))
print('ok: Aurora = mode 27; backups *.pre_aurora')
