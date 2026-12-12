import struct
def bl(d,a):
    h1,h2=struct.unpack_from('<HH',d,a)
    if (h1&0xf800)!=0xf000 or (h2&0xd000)!=0xd000: return None
    s=(h1>>10)&1; j1=(h2>>13)&1; j2=(h2>>11)&1
    i1=1-(j1^s); i2=1-(j2^s)
    off=(s<<24)|(i1<<23)|(i2<<22)|((h1&0x3ff)<<12)|((h2&0x7ff)<<1)
    if s: off-=1<<25
    return a+4+off
