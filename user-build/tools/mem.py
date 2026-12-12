"""Read 48 bytes of keyboard RAM/flash over USB (04 E8, read-only). usage: python3 -I tools/mem.py ADDR"""
import sys, time, importlib.util, importlib.machinery
ld = importlib.machinery.SourceFileLoader('ar', '/home/erdem/.local/bin/aula-rgb')
spec = importlib.util.spec_from_loader('ar', ld); ar = importlib.util.module_from_spec(spec); ld.exec_module(ar)
def read(w, a):
    for _ in range(40):
        w.set([0x04, 0xE8, 0, 0, a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24 & 255] + [0] * 56); r = w.get()
        if r[1] == 0xE8 and r[3] == 1 and r[4] == 0: return bytes(r[8:56])
        time.sleep(0.005)
if __name__ == '__main__':
    w = ar.Wired(ar.wired_node()); a = int(sys.argv[1], 0); b = read(w, a)
    print(hex(a), ' '.join('%02x' % x for x in b))
