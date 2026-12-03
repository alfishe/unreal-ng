import sys
from PIL import Image
PAL=[(0,0,0),(0,0,0xD7),(0xD7,0,0),(0xD7,0,0xD7),(0,0xD7,0),(0,0xD7,0xD7),(0xD7,0xD7,0),(0xD7,0xD7,0xD7)]
BR=[(0,0,0),(0,0,0xFF),(0xFF,0,0),(0xFF,0,0xFF),(0,0xFF,0),(0,0xFF,0xFF),(0xFF,0xFF,0),(0xFF,0xFF,0xFF)]
def conv(src,dst,border=1,bw=24):
    d=open(src,'rb').read()
    im=Image.new('RGB',(256+2*bw,192+2*bw),PAL[border])
    px=im.load()
    for y in range(192):
        base=((y&0xC0)<<5)|((y&7)<<8)|((y&0x38)<<2)
        for cx in range(32):
            b=d[base+cx]; a=d[6144+(y>>3)*32+cx]
            p=(BR if a&64 else PAL); ink=p[a&7]; pap=p[(a>>3)&7]
            for bit in range(8):
                px[bw+cx*8+bit,bw+y]=ink if b&(0x80>>bit) else pap
    im.save(dst)
for s,dst,border in zip(sys.argv[1::3],sys.argv[2::3],sys.argv[3::3]):
    conv(s,dst,int(border))
