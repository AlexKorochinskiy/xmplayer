"""Render actual linked Z80 draw calls, using WC's 8x8 font. Not a hardware screenshot."""
from pathlib import Path
from PIL import Image
from player_test import layout_frame, ROOT

p = layout_frame()
font = bytearray((ROOT.parent/'zx-evo-master/pentevo/soft/WC/source/FONT32L3.CDB').read_bytes())
font[8:48] = p.pages[1][8:48]
cells = [[(32,0x70) for x in range(56)] for y in range(23)]
for x in range(1,55):
    cells[0][x] = cells[22][x] = (0xcd,0x70)
for y in range(1,22):
    cells[y][0] = cells[y][55] = (0xba,0x70)
for x,y,c in ((0,0,0xc9),(55,0,0xbb),(0,22,0xc8),(55,22,0xbc)):
    cells[y][x] = (c,0x70)
title = b' XM Player + Radio v0.2 '
for i,c in enumerate(title): cells[0][(56-len(title))//2+i] = (c,0x70)
for win,y,x,text,attr in p.draws:
    for i,c in enumerate(text): cells[y][x+i] = (c,attr)
for i,a in enumerate(p.c.memory[0xc884:0xc884+47]): cells[8][4+i] = (32,a)
palette = [(int(bool(c&2))*v,int(bool(c&4))*v,int(bool(c&1))*v)
           for c in range(16) for v in [255 if c&8 else 205]]
im = Image.new('RGB',(56*8,23*8))
for y,row in enumerate(cells):
    for x,(c,a) in enumerate(row):
        for gy, bits in enumerate(font[c*8:c*8+8]):
            for gx in range(8):
                im.putpixel((x*8+gx,y*8+gy),palette[a&15 if bits&(128>>gx) else a>>4])
out = ROOT/'obj/layout-preview.png'
im.resize((56*8*3,23*8*6),Image.Resampling.NEAREST).save(out)
print(out)
