"""Frames for the TTD Studio mockup: a ZX screen loading from tape (border stripes, ZX row order)."""
import random
from pathlib import Path
ROOT=Path(__file__).resolve().parents[4]
OUT=Path(__file__).resolve().parent/'img'
from PIL import Image
PAL=[(0,0,0),(0,0,0xD7),(0xD7,0,0),(0xD7,0,0xD7),(0,0xD7,0),(0,0xD7,0xD7),(0xD7,0xD7,0),(0xD7,0xD7,0xD7)]
BR=[(0,0,0),(0,0,0xFF),(0xFF,0,0),(0xFF,0,0xFF),(0,0xFF,0),(0,0xFF,0xFF),(0xFF,0xFF,0),(0xFF,0xFF,0xFF)]
BW=24
def render(d, nbytes, border, stripes=None, seed=0):
    im=Image.new('RGB',(256+2*BW,192+2*BW),PAL[border]); px=im.load()
    if stripes:
        r=random.Random(seed); y=0
        while y<im.height:
            h=r.choice([1,2,2,3,4]); c=PAL[stripes[r.randrange(2)]]
            for yy in range(y,min(y+h,im.height)):
                for x in range(im.width): px[x,yy]=c
            y+=h
    for y in range(192):
        base=((y&0xC0)<<5)|((y&7)<<8)|((y&0x38)<<2)
        for cx in range(32):
            off=base+cx; b=d[off] if off<nbytes else 0
            ao=6144+(y>>3)*32+cx; a=d[ao] if ao<nbytes else 0x38
            p=BR if a&64 else PAL; ink=p[a&7]; pap=p[(a>>3)&7]
            for bit in range(8): px[BW+cx*8+bit,BW+y]=ink if b&(0x80>>bit) else pap
    return im
sol=open(ROOT/'testdata/machines/p2666/software/nedoos/sdcard/nedogame/solkey/solkey.scr','rb').read()
out=[]
# boot: blank white paper (BASIC "Loading")
blank=bytes(6144)+bytes([0x38])*768
out.append(('boot0',render(blank,6912,7)))
for i,frac in enumerate([0.0,0.08,0.22,0.40,0.62,0.85,0.95,1.0]):
    n=int(6912*frac)
    out.append((f'load{i}',render(sol,n,1,stripes=(1,6) if frac<1 else None,seed=i)))
for k,v in out: v.save(OUT/f'{k}.png')
print(len(out))
