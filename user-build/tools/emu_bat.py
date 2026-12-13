#!/usr/bin/env python3
"""v105h battery keys: runs the image's own stock LED compositor (0xb13a, with the fx_ledloop hook) in Unicorn and
checks what the four right-hand keys (Del, PgUp, PgDn, End) get. No device access.
Usage: emu_bat.py IMAGE.bin FX.elf"""
import struct, subprocess, sys
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_SP

img, elf = sys.argv[1], sys.argv[2]
syms = {}
for line in subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3: syms[p[2]] = int(p[0], 16)

UI, UI_MAGIC = 0x20006000, 0x5549494C
R, G, B, M = 0x20001b3c, 0x20001bba, 0x20001c38, 0x20001cb6          # effect frame (input)
OR, OG, OB = 0x200017ca, 0x200018f0, 0x20001a16                      # compositor output (u16, brightness scaled)
S, BRIGHT_RAW = 0x20000150, 0x20000162
BAT_PCT, CHARGING = 0x200000f5, 0x20000059
BAT = 0x20004600
KEYS = {'End': 98, 'PgDn': 77, 'PgUp': 56, 'Del': 35}
OTHER = [0, 12, 34, 55, 76, 97, 111, 119]                             # Esc, F12, Bksp ... neighbours, Space, Right
RET = 0x3fff0

data = bytearray(open(img, 'rb').read())
mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
mu.mem_map(0, 0x40000)
mu.mem_map(0x20000000, 0x8000)
mu.mem_map(0x40000000, 0x80000)
mu.mem_map(0xe000e000, 0x1000)
cnt = {'n': 0, 'in': 0}
lo, hi = syms['fx_ledloop_c'], syms['fx_ledloop_c'] + 0x200


def on_code(uc, addr, size, data_):
    cnt['n'] += 1


mu.hook_add(UC_HOOK_CODE, on_code)


def w8(a, v): mu.mem_write(a, bytes([v & 0xff]))
def w32(a, v): mu.mem_write(a, struct.pack('<I', v & 0xffffffff))
def r8(a): return mu.mem_read(a, 1)[0]
def r16(a): return struct.unpack('<H', mu.mem_read(a, 2))[0]


def reset(flash_906b=0x00):
    d = bytearray(data); d[0x906b] = flash_906b; d[RET:RET + 2] = b'\xfe\xe7'
    mu.mem_write(0, bytes(d))
    mu.mem_write(0x20000000, b'\0' * 0x8000)
    w32(UI, UI_MAGIC)
    w8(S + 2, 1)                       # lighting mode 1 (one of ours)
    w8(BRIGHT_RAW, 0xff)
    for i in range(126):               # the effect's frame: dim white everywhere
        for a in (R, G, B): w8(a + i, 100)
        w8(M + i, 255)


def frame(ms):
    w32(UI + 4, ms)
    mu.reg_write(UC_ARM_REG_SP, 0x20002d60)
    mu.reg_write(UC_ARM_REG_LR, RET | 1)
    n0 = cnt['n']
    mu.emu_start(0xb13a | 1, RET, count=400000)
    assert mu.reg_read(UC_ARM_REG_PC) == RET, 'compositor did not return'
    return cnt['n'] - n0


def out(i): return (r16(OR + 2 * i), r16(OG + 2 * i), r16(OB + 2 * i))


fails = 0


def check(ok, msg):
    global fails
    print(('ok   ' if ok else 'FAIL ') + msg)
    if not ok: fails += 1


def run(pct, chg, frames, ms0=1000, step=16):
    w8(BAT_PCT, pct); w8(CHARGING, chg)
    t = ms0
    for _ in range(frames):
        frame(t); t += step
    return t


# 1. 80 %, on battery: three keys full green, Del a fifth lit, others untouched, effect frame back afterwards
reset(); base = frame(0)
reset(); run(80, 0, 90)
o = {k: out(v) for k, v in KEYS.items()}
check(all(o[k][1] > 3 * o[k][0] and o[k][1] > o[k][2] for k in ('End', 'PgDn', 'PgUp')), '80 %%: End, PgDn, PgUp green %s' % o)
check(o['End'] == o['PgDn'] == o['PgUp'], '80 %: the three full keys are the same')
check(0 < o['Del'][1] < o['PgUp'][1] * 45 // 100, '80 %%: Del partly lit (%d vs %d)' % (o['Del'][1], o['PgUp'][1]))
ref = out(OTHER[0])
check(all(out(i) == ref for i in OTHER), 'other keys keep the effect (%s)' % (ref,))
check(all(r8(a + v) == 100 for a in (R, G, B) for v in KEYS.values()) and all(r8(M + v) == 255 for v in KEYS.values()),
      'the effect frame (R G B M) of the four keys is back after the compositor')
check(r8(BAT + 14) == 0, 'held flag cleared at the end of the loop')

# 2. fill animation: from boot the gauge fills up in ~1 s, not at once
reset(); run(100, 0, 1)
f1 = struct.unpack('<H', mu.mem_read(BAT + 8, 2))[0]
run(100, 0, 80, ms0=1016)
f2 = struct.unpack('<H', mu.mem_read(BAT + 8, 2))[0]
check(f1 < 200 and f2 == 1024, 'fill animates: %d after one frame, %d after ~1.3 s' % (f1, f2))

# 3. below 15 %: fades to red, not at once
reset(); run(40, 0, 90)                    # settled green at 40 %
w8(BAT_PCT, 12)
t = 2500; frame(t)
a = out(KEYS['End'])
check(a[1] > a[0], 'right after dropping to 12 %% still mostly green %s' % (a,))
for k in range(1, 50): frame(t + 16 * k)  # ~0.8 s
mid = out(KEYS['End'])
check(mid[0] > a[0] and mid[1] < a[1] and mid[1] > 0, 'half way (~0.8 s): in between %s' % (mid,))
for k in range(50, 120): frame(t + 16 * k)
red = out(KEYS['End'])
check(red[0] > 8 * red[1] and red[0] > 8 * red[2], 'after ~1.9 s: red %s' % (red,))
check(out(KEYS['PgDn'])[0] < red[0] // 4 and out(KEYS['Del']) == out(KEYS['PgUp']), '12 %: only End lit, the rest faint')
# hysteresis: 15-16 % stays red, 17 % goes back
w8(BAT_PCT, 16)
for k in range(120, 220): frame(t + 16 * k)
check(out(KEYS['End'])[0] > 8 * out(KEYS['End'])[1], '16 %: stays red (back to green only from 17 %)')
w8(BAT_PCT, 17)
for k in range(220, 340): frame(t + 16 * k)
g = out(KEYS['End'])
check(g[1] > 3 * g[0], '17 %%: green again %s' % (g,))

# 4. low but charging: green, and the key the level is in breathes
reset(); run(10, 1, 120)
vals = []
t = 5000
for k in range(130):
    frame(t + 16 * k); vals.append(out(KEYS['End'])[1])
check(max(vals) - min(vals) > max(vals) // 3, 'charging at 10 %%: End breathes (%d..%d)' % (min(vals), max(vals)))
check(out(KEYS['End'])[1] > out(KEYS['End'])[0], 'charging at 10 %: green, not red')
pg = out(KEYS['PgDn'])
check(pg[1] < min(vals) or pg[1] < 40, 'charging: the empty keys stay faint')

# 5. not shown: lighting off (mode 0), switch off (0xE0), no reading yet (0 %)
reset(); w8(S + 2, 0); run(50, 0, 60)
check(r8(BAT + 14) == 0 and struct.unpack('<I', mu.mem_read(BAT + 0x20, 4))[0] == 0, 'mode 0 (lighting off): no gauge')
reset(0xE0); run(50, 0, 60)
check(out(KEYS['End']) == ref, 'Settings off (0x906b = 0xE0): keys show the effect')
reset(); run(0, 0, 60)
check(out(KEYS['End']) == ref, 'no battery reading yet (0 %): no gauge')

# 6. cost: instructions the gauge adds to one compositor pass (main loop, not the key-scan interrupt)
reset(0xE0); off = frame(100)
reset(); run(60, 0, 5); on = frame(2000)
print('     compositor pass: %d instructions with the gauge off, %d on (+%d)' % (off, on, on - off))
check(on - off < 1500, 'gauge adds under 1500 instructions a frame (~0.1 ms)')

print('%d failure(s)' % fails)
sys.exit(1 if fails else 0)
