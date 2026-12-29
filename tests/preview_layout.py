"""Render actual linked Z80 draw calls, using WC's 8x8 font. Not a hardware screenshot."""
from pathlib import Path
import sys
from PIL import Image
from player_test import layout_frame, Player, SYMS, ROOT

stations = '--stations' in sys.argv
radio = '--radio' in sys.argv
if stations:
    p = Player(b'\n'.join(f'#EXTINF:-1,Station {i+1:02d}\nhttps://example.invalid/{i}'.encode() for i in range(12)))
    assert p.index() == 12
    p.put('radio_index',0)
    p.put('radio_active',255)
    p.keys = ['esc']
    p.call('radio_select')
    width, height, window = 40, 15, SYMS['_win_stations']
    title = b' Stations '
elif radio:
    p = Player(b'#EXTINF:-1,Test Radio\nhttps://example.invalid/radio')
    assert p.index() == 1
    p.c.set_memory_block(SYMS['_file_name'], b'TEST.M3U\0')
    p.put('radio_index', 0)
    p.call('xm_draw_static_labels')
    p.call('spectrum_init')
    p.call('volume_init')
    p.keys = ['space']
    p.call('radio_main')
    p.call('radio_start')
    p.s.meta_cp866 = True
    p.s.meta_title = 'Тестовый исполнитель - Длинное название композиции'.encode()
    p.call('radio_update')
    p.s.vis = bytes([80,96,90,85,75,62,55,65,59,65,50,44,56,61,40,30,92,98,1,1])
    p.call('spectrum_update')
    width, height, window = 56, 23, SYMS['_win_xm']
    title = b' XM Player + Radio v0.2 '
else:
    p = layout_frame()
    width, height, window = 56, 23, SYMS['_win_xm']
    title = b' XM Player + Radio v0.2 '
font = bytearray((ROOT.parent/'zx-evo-master/pentevo/soft/WC/source/FONT32L3.CDB').read_bytes())
if p.get('vis_patched'):
    font[8:48] = p.pages[1][8:48]
cells = [[(32,0x70) for x in range(width)] for y in range(height)]
for x in range(1,width-1):
    cells[0][x] = cells[height-1][x] = (0xcd,0x70)
for y in range(1,height-1):
    cells[y][0] = cells[y][width-1] = (0xba,0x70)
for x,y,c in ((0,0,0xc9),(width-1,0,0xbb),(0,height-1,0xc8),(width-1,height-1,0xbc)):
    cells[y][x] = (c,0x70)
for i,c in enumerate(title): cells[0][(width-len(title))//2+i] = (c,0x70)
for win,y,x,text,attr in p.draws:
    if win != window: continue
    for i,c in enumerate(text): cells[y][x+i] = (c,attr)
if not stations and not radio:
    for i,a in enumerate(p.c.memory[0xc884:0xc884+47]): cells[8][4+i] = (32,a)
palette = [(int(bool(c&2))*v,int(bool(c&4))*v,int(bool(c&1))*v)
           for c in range(16) for v in [255 if c&8 else 205]]
im = Image.new('RGB',(width*8,height*8))
for y,row in enumerate(cells):
    for x,(c,a) in enumerate(row):
        for gy, bits in enumerate(font[c*8:c*8+8]):
            for gx in range(8):
                im.putpixel((x*8+gx,y*8+gy),palette[a&15 if bits&(128>>gx) else a>>4])
out = ROOT/'obj'/('stations-preview.png' if stations else 'radio-preview.png' if radio else 'layout-preview.png')
im.resize((width*8*3,height*8*6),Image.Resampling.NEAREST).save(out)
print(out)
