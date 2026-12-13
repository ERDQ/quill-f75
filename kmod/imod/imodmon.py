"""Read two usbmon captures (IMOD as is, then IMOD 0) and show how often the controller's interrupt moderation
held a completion back. usbmon stamps each completion when the kernel handles it, in microseconds.

With moderation (40 us), completions that came in while the controller was holding its interrupt are handled
together: their gaps are ~0-4 us, and no gap falls between ~5 and ~39 us. Without it those gaps show up.
The share of completions in such a batch is the share that waited (up to 40 us, ~20 us on average).

    python3 imodmon.py capture_with_imod.txt capture_imod0.txt"""
import collections, sys


def load(path):
    ev = []
    for line in open(path, errors='ignore'):
        f = line.split()
        if len(f) > 4 and f[2] == 'C' and f[3][:2] in ('Ii', 'Bi'):
            try: ev.append((int(f[1]), f[3]))
            except ValueError: pass
    return ev


for path in sys.argv[1:]:
    ev = load(path)
    if len(ev) < 2:
        print('%s: too few completions (%d); move the mouse and type while it records' % (path, len(ev))); continue
    dur = (ev[-1][0] - ev[0][0]) / 1e6 or 1
    per = collections.Counter(a for _, a in ev)
    gaps = [b[0] - a[0] for a, b in zip(ev, ev[1:])]
    batched = sum(1 for g in gaps if g < 5); mid = sum(1 for g in gaps if 5 <= g < 40)
    print('\n%s: %d completions in %.2f s' % (path, len(ev), dur))
    for a, n in per.most_common(6): print('  %-14s %7.0f /s' % (a, n / dur))
    print('  gap 0-4 us (same interrupt): %5.1f %%   5-39 us: %5.1f %%   40+ us: %5.1f %%' %
          (100 * batched / len(gaps), 100 * mid / len(gaps), 100 * (len(gaps) - batched - mid) / len(gaps)))
