#!/usr/bin/env python3
"""Print caller tree (via Thumb BL scan) up to depth N. usage: callchain.py image addr [depth]"""
import sys,struct
sys.path.insert(0,__import__('os').path.dirname(__file__))
from blrefs_lib import bl
d=open(sys.argv[1],'rb').read(); root=int(sys.argv[2],16); depth=int(sys.argv[3]) if len(sys.argv)>3 else 6
def fstart(a):
    for b in range(a,max(0,a-0x2000),-2):
        if (struct.unpack_from('<H',d,b)[0]&0xff00)==0xb500: return b
calls={}
for a in range(0,0x19c00,2):
    t=bl(d,a)
    if t is not None: calls.setdefault(t,[]).append(a)
vec={struct.unpack_from('<I',d,i*4)[0]&~1:i for i in range(1,48)}
seen=set()
def walk(f,lvl):
    tag=' [VECTOR %d]'%vec[f] if f in vec else ''
    print('  '*lvl+'%#x%s'%(f,tag))
    if f in seen or lvl>=depth: return
    seen.add(f)
    for site in calls.get(f,[]):
        walk(fstart(site) or 0,lvl+1)
walk(root,0)
