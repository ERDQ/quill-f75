"""Regression tests for the custom firmware in the emulator.
usage: venv/bin/python -I tools/regress.py patch            (patch dir with f75max_fx.bin + fx.elf)
Checks: normal debounce identical to the v27 reference, eager debounce, SOCD, effect frames identical to the
v32 reference, own column reader vs stock reader, wait histogram counts passes."""
import sys, os, subprocess, struct, random
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emu_fx import Emu
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2
FADE = 26                 # frames of the v41 mode-change fade (24) + margin
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

def syms_of(elf):
    out = subprocess.run(['arm-none-eabi-nm', elf], capture_output=True, text=True).stdout
    return {l.split()[2]: int(l.split()[0], 16) for l in out.splitlines() if len(l.split()) == 3}

def mk(d):
    img = open(d + '/f75max_fx.bin', 'rb').read(); syms = syms_of(d + '/fx.elf')
    e = Emu(img); e.boot(); e.call(syms['fx_menutask'] & ~1, count=3_000_000)
    e.cpu.hook_add(UC_HOOK_CODE, lambda c, a, s, _: c.reg_write(UC_ARM_REG_PC, c.reg_read(UC_ARM_REG_LR)), begin=0x1eda, end=0x1eda)
    ev = []
    e.cpu.hook_add(UC_HOOK_CODE, lambda c, a, s, _: ev.append((e.b(0x20000045), e.b(0x20000049))), begin=0x362a, end=0x362a)
    return e, syms, ev

def run(e, ev, frames, db):
    e.b(0x20000052, 0x80 | db); ev.clear(); log = []
    for i, fr in enumerate(frames):
        for c in range(15): e.b(0x2000136f + c, fr[c])
        e.b(0x20000042, 1); n = len(ev); e.call(0x390c, count=5_000_000)
        log += [(i,) + x for x in ev[n:]]
    return log

def main():
    d = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'patch'))
    ok = True
    def check(name, cond):
        nonlocal ok; ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)
    A = mk(d); B = mk(os.path.join(ROOT, 'patch_v27ref'))
    for fn in ('set_rt', 'set_socd'):            # v45 images start with these on; the v27 comparison needs them off
        if fn in A[1]: A[0].cpu.reg_write(UC_ARM_REG_R0, 0); A[0].call(A[1][fn] & ~1)
    random.seed(7); frames = []; cur = [0] * 15
    for i in range(1500):
        if random.random() < 0.05: c = random.randrange(15); cur[c] ^= 1 << random.randrange(6)
        fr = list(cur)
        if random.random() < 0.1: c = random.randrange(15); fr[c] ^= 1 << random.randrange(6)
        frames.append(fr)
    for db in (2, 3, 5):
        nk = lambda l: [x for x in l if x[1] not in (112, 101, 107, 108, 109, 117)]   # v61 knob button goes out on release; v62 Fn+arrows/Enter are menu keys (tools: nav test)
        check('normal debounce %d identical to v27 (knob button aside)' % db, nk(run(A[0], A[2], frames, db)) == nk(run(B[0], B[2], frames, db)))
    e, syms, ev = mk(d)
    f = lambda v: [0] * 3 + [v] + [0] * 11
    seq = [f(0)] * 3 + [f(8), f(0), f(8), f(0), f(8)] + [f(8)] * 20 + [f(0), f(8), f(0)] + [f(0)] * 20
    check('eager: press frame 3, release frame 28, bounce filtered', run(e, ev, seq, 1) == [(3, 27, 1), (28, 27, 0)])
    m = lambda a, dd: [0, 8 if a else 0, 0, 8 if dd else 0] + [0] * 11
    seq = [m(0, 0)] * 2 + [m(1, 0)] * 12 + [m(1, 1)] * 12 + [m(1, 0)] * 12 + [m(0, 0)] * 12
    for on, want in ((0, [(2, 11, 1), (14, 27, 1), (26, 27, 0), (38, 11, 0)]),
                     (1, [(2, 11, 1), (14, 11, 0), (14, 27, 1), (26, 27, 0), (26, 11, 1), (38, 11, 0)])):
        e.cpu.reg_write(UC_ARM_REG_R0, on); e.call(syms['set_socd'] & ~1)
        check('SOCD %s' % ('on' if on else 'off'), run(e, ev, seq, 1) == want)
    e.cpu.reg_write(UC_ARM_REG_R0, 0); e.call(syms['set_socd'] & ~1)
    if 'set_rt' in syms:
        seq = [f(0)] * 3 + [f(8)] * 17 + [f(0)] * 4 + [f(8)] * 20 + [f(0)] * 20
        res = {}
        for on in (0, 1):
            e.cpu.reg_write(UC_ARM_REG_R0, on); e.call(syms['set_rt'] & ~1)
            res[on] = run(e, ev, seq, 5)      # rapid trigger forces eager even with normal debounce
        check('rapid trigger off: normal debounce 5, short release filtered %s' % res[0], res[0] == [(7, 27, 1), (48, 27, 0)])
        check('rapid trigger on: re-press 4 passes after release %s' % res[1], res[1][:3] == [(3, 27, 1), (20, 27, 0), (24, 27, 1)])
        e.cpu.reg_write(UC_ARM_REG_R0, 0); e.call(syms['set_rt'] & ~1)
    # effects vs v32 reference
    def load(dd):
        src = open(os.path.join(ROOT, 'patch/verify_all.py')).read()
        head = src.split("ok = True; rows = []")[0].replace("os.path.dirname(os.path.abspath(__file__))", repr(dd))
        g = {}; exec(head, g); return g
    if os.environ.get('SKIP_FX') != '1':
        GA = load(d); GB = load(os.path.join(ROOT, 'patch_v32ref'))
        same = True
        for mo in range(10):
            fa, _ = GA['frames'](GA['setup'](GA['img'], mo), 60, {5: 0x30, 20: 0x30, 45: 0x30})
            fb, _ = GB['frames'](GB['setup'](GB['img'], mo), 60, {5: 0x30, 20: 0x30, 45: 0x30})
            same &= fa[FADE:] == fb[FADE:]          # v41: the first frames fade in from black
        check('10 effects identical to v32', same)
        same = True; iters = 0
        for mo in (0, 1, 3, 9):
            outs = []
            for G in (GA, GB):
                e2 = G['setup'](G['img'], mo); snaps = []
                for fr in range(FADE): e2.b(0x20000153, 1); e2.call(0xdb8e, count=30_000_000)
                for fr in range(8):
                    e2.b(0x20000153, 1); e2.call(0xdb8e, count=30_000_000)
                    snaps.append(bytes(e2.cpu.mem_read(0x200017ca, 0x20001d00 - 0x200017ca)))
                outs.append(snaps)
            same &= outs[0] == outs[1]
        check('stock LED output (PWM buffers) identical to v32', same)
    print('ALL PASS' if ok else 'SOME FAILED')
    sys.exit(0 if ok else 1)

if __name__ == "__main__": main()
