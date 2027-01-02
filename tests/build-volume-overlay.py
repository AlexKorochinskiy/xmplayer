"""Build the banked settings overlay against the exact main-page symbols."""
from pathlib import Path
import re
import subprocess

root = Path(__file__).resolve().parents[1]
obj = root/'obj'
symbols = dict((n, int(v,16)) for v,n in re.findall(
    r'^\s+([0-9A-F]{8})\s+_(\w+)\s', (obj/'out.map').read_text(), re.M))
names = ('wc_stream_bc','wc_fentry','wc_gfile','wc_load512','volume_atten','file_ext','fs_buf',
         'volume_dirty','xm_set_status','wait_esc_key','wc_tentry')
(obj/'volume_links.h').write_text(''.join(f'#define LINK_{n} 0x{symbols[n]:04x}\n' for n in names))
base = symbols['fs_buf']
(obj/'volume_crt.s').write_text(f'''
    .module volume_crt
    .globl _settings_io
    .area _HEADER (ABS)
    .org 0x{base:x}
    jp _settings_io
    .area _CODE
''')
subprocess.run(['sdasz80','-o','obj/volume_crt.rel','obj/volume_crt.s'],cwd=root,check=True)
subprocess.run(['sdcc','-Iobj','-mz80','--sdcccall','1','--std-sdcc11','--opt-code-size',
                '--no-std-crt0','obj/volume_crt.rel','--code-loc',hex(base+3),
                '--data-loc',hex(base+1152),'src/volume_store.c','-o','obj/volume.hex'],cwd=root,check=True)
for name, addr, size in re.findall(r'^(_\w+)\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+=',
                                 (obj/'volume.map').read_text(), re.M):
    addr, size = int(addr,16), int(size,16)
    if size and name != '_HEADER0':
        assert base <= addr < addr+size <= base+1152, (name,addr,size)
subprocess.run(['hex2bin','obj/volume.hex'],cwd=root,check=True)
data = (obj/'volume.bin').read_bytes()
assert len(data) <= 1152
(obj/'volume.bin').write_bytes(data.ljust(1536,b'\xff'))
print(f'Volume overlay: {len(data)} bytes, 1152-byte code limit; 3 disk blocks')
