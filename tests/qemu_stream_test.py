"""Linked XMPLAY Z80 loader + real ESP firmware in modified QEMU.

WC sector reads and TS DMA/SPI are modelled; neither tracker nor plugin loader
is stubbed. Not a full Unreal/Wild Commander UI or electrical test.
"""
import os
import zlib
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import time
import z80

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parent
sys.path.insert(0, str(WORK/'zifi32--esp32-/tools'))
from test_elf_qemu import Service

SYMS = {n:int(v,16) for v,n in re.findall(r'^\s+([0-9A-F]{8})\s+(_\w+)\s', (ROOT/'obj/out.map').read_text(), re.M)}

def module(sample_size):
    header = (b'Extended Module: '+b'XM stream test'.ljust(20,b'\0')+b'\x1a'+
              b'Codex test'.ljust(20,b'\0')+struct.pack('<H',0x104)+
              struct.pack('<I8H',276,1,0,2,1,1,1,6,125)+bytes(256))
    pattern = bytes([48,1,0,0,0])+bytes(64*2*5-5)
    instrument = bytearray(263)
    struct.pack_into('<I',instrument,0,263)
    struct.pack_into('<H',instrument,27,1)
    struct.pack_into('<I',instrument,29,40)
    sample = bytearray(40)
    struct.pack_into('<I',sample,0,sample_size)
    sample[12]=64; sample[15]=128
    return header+struct.pack('<IBHH',9,0,64,len(pattern))+pattern+instrument+sample+bytes(sample_size)

def s3m_module():
    data=bytearray(128)
    data[:28]=b'S3M regression test'.ljust(28,b'\0')
    data[28]=0x1a; data[29]=0x10
    struct.pack_into('<3H',data,32,1,0,1)
    struct.pack_into('<H',data,42,1)
    data[44:48]=b'SCRM'
    data[48:52]=bytes([64,6,125,48])
    data[64:96]=bytes([0,8])+bytes([255])*30
    data[96]=0
    struct.pack_into('<H',data,97,8)
    return bytes(data)+struct.pack('<H',66)+bytes(64)

class Board:
    def __init__(self, service, data, ext=0):
        self.s=service; self.data=data; self.disk=0; self.commands=[]
        self.c=z80.Z80Machine()
        binary=(ROOT/'obj/out.bin').read_bytes()
        self.c.set_memory_block(0x8000,binary)
        self.c.set_memory_block(SYMS['_filesize'],len(data).to_bytes(4,'little'))
        self.c.memory[SYMS['_file_ext']]=ext
        self.c.memory[0x6002]=2
        self.ctrl=3; self.tx=bytearray(); self.readbuf=None; self.dma={}
        self.c.set_output_callback(self.output); self.c.set_input_callback(self.input)

    def output(self, port, value):
        if port&255==0x77:
            if self.ctrl==0x13 and value!=0x13 and self.tx:
                if self.tx[0]!=2:
                    if self.tx[:2]==b'\x01\x00': self.commands.append(self.tx[3])
                    self.s.wire(bytes(self.tx))
            self.ctrl=value
            if value==0x13: self.tx=bytearray(); self.readbuf=None
        elif port&255==0x57:
            assert self.ctrl==0x13
            self.tx.append(value)
        elif port&255==0xaf:
            self.dma[port>>8]=value
            if port>>8==0x27:
                assert value==0x82 and self.tx==b'\x03\x00\x00'
                address=self.dma[0x1a]|self.dma[0x1b]<<8
                length=(self.dma[0x26]+1)*2*(self.dma[0x28]+1)
                assert self.dma[0x1c]==2 and length<=4096
                self.tx.extend(self.c.memory[address:address+length])

    def input(self, port):
        if port&255==0x57:
            if self.tx and self.tx[0]==2:
                index=len(self.tx)-4
                if index>=0 and self.readbuf is None:
                    # Metadata needs 56 bytes, but the real register bank ends
                    # at 0x3f; a speculative read must not cross that boundary.
                    self.readbuf=self.s.read(self.tx[1],min(56,64-self.tx[1]))
                self.tx.append(0)
                return self.readbuf[index] if index>=0 else 0
            self.tx.append(0); return 0
        return 0

    def run(self):
        c=self.c; stop=0x7000
        c.pc=SYMS['_play_xm']; c.sp=0x7f00
        c.set_memory_block(c.sp,stop.to_bytes(2,'little'))
        c.set_breakpoint(stop); c.set_breakpoint(SYMS['_wc_load512'])
        c.set_breakpoint(SYMS['_wc_rewind_file'])
        start=time.monotonic(); deadline=start+240
        while time.monotonic()<deadline:
            c.ticks_to_stop=20000; event=c.run()
            ticks=int((time.monotonic()-start)*50)&65535
            c.memory[0x6009:0x600b]=ticks.to_bytes(2,'little')
            if event&2 and c.pc==SYMS['_wc_load512']:
                sectors=c.memory[c.sp+2]; size=sectors*512
                chunk=self.data[self.disk:self.disk+size].ljust(size,b'\0')
                c.set_memory_block(c.hl,chunk); self.disk+=size
                c.pc=int.from_bytes(c.memory[c.sp:c.sp+2],'little'); c.sp+=3
            elif event&2 and c.pc==SYMS['_wc_rewind_file']:
                self.disk=0
                c.pc=int.from_bytes(c.memory[c.sp:c.sp+2],'little'); c.sp+=2
            elif event&2 and c.pc==stop:
                return c.a, c.memory[SYMS['_last_esp_status']], c.memory[SYMS['_xm_handle']]
        raise TimeoutError(f'Z80 stuck pc={c.pc:04x}, disk={self.disk}')

def main():
    env=os.environ.copy(); env['PATH']=str(WORK/'toolchains/msys64/ucrt64/bin')+os.pathsep+env['PATH']
    port=19584
    with (ROOT/'obj/qemu-stream.log').open('wb') as log:
        proc=subprocess.Popen([str(WORK/'toolchains/qemu-esp/build-protocol/qemu-system-xtensa.exe'),
            '-M','esp32s3','-m','8M','-global','ssi_psram.is_octal=true',
            '-L',str(WORK/'toolchains/qemu-esp/pc-bios'),'-display','none','-monitor','none',
            '-serial','stdio','-snapshot','-drive',f"file={os.environ.get('QEMU_FLASH',str(WORK/'audius-async-esp-build/qemu-flash.bin'))},if=mtd,format=raw",
            '-chardev',f'socket,id=uspi,host=127.0.0.1,port={port},server=on,wait=off,nodelay=on',
            '-global','driver=esp32s3.spi-hd,property=chardev,value=uspi'],env=env,stdout=log,stderr=log)
        try:
            deadline=time.monotonic()+15
            while True:
                try: sock=socket.create_connection(('127.0.0.1',port),timeout=2); break
                except OSError:
                    if time.monotonic()>deadline: raise
                    time.sleep(.1)
            with sock:
                sock.settimeout(10); s=Service(sock); s.wait(0x7e,90)
                cases=[
                    ('small unaligned',module(513),True,0),
                    ('invalid',b'bad XM'+bytes(600),False,0),
                    ('truncated',module(8192)[:-1],False,0),
                    ('5.2 MiB',module(5452595),True,0),
                    ('reload after large',module(4096),True,0),
                    ('legacy XMZ',struct.pack('<I',len(module(513)))+zlib.compress(module(513)),True,1),
                    ('legacy S3M',s3m_module(),True,2),
                ]
                for arg in sys.argv[1:]:
                    path=Path(arg)
                    cases.append((path.name,path.read_bytes(),True,2 if path.suffix.lower()=='.s3m' else 1 if path.suffix.lower()=='.xmz' else 0))
                for name,data,success,ext in cases:
                    if os.environ.get('XM_CASE') and os.environ['XM_CASE'] not in name: continue
                    b=Board(s,data,ext); result,status,handle=b.run()
                    assert bool(result)==success,(name,result,status,b.disk,b.commands,list(s.read(0,16)))
                    if ext==0: assert 0xa0 not in b.commands and 0xe0 not in b.commands,b.commands
                    elif ext==1: assert 0xae in b.commands and 0xe0 not in b.commands,b.commands
                    else: assert 0xad in b.commands and 0xe0 not in b.commands,b.commands
                    if success:
                        assert status==1,(name,status)
                        s.obj(0xa8,handle); s.wait(1)
                        state=s.read(0x28,2)
                        assert state==b'\x21\x01',(name,state)
                        total=int.from_bytes(s.read(0x36,4),'little')
                        assert total>0,(name,'missing total duration',total)
                        if os.environ.get('TRACKER_VOLUME_TEST'):
                            assert s.read(0x3b,1) == b'\0', (name,'new context must retain legacy gain')
                            # Real plugin volume command, real ISR/queue/GET_INFO.
                            from player_test import Player
                            p = Player()
                            p.s = s
                            p.put('radio_mode',0)
                            p.put('xm_handle',handle)
                            for attenuation in (8,0,40,254,255,8):
                                p.put('volume_atten',attenuation)
                                p.call('volume_apply')
                                assert p.get('volume_available'), (name,'A4 rejected')
                                s.obj(0xa8,handle); s.wait(1)
                                assert s.read(0x3b,1) == bytes([attenuation])
                            # Existing A6 loop parameter register must not collide.
                            s.wire(bytes([1,0x3a,0,1])); s.obj(0xa6,handle); s.wait(1)
                            s.obj(0xa8,handle); s.wait(1)
                            assert s.read(0x3b,1) == b'\x08'
                            s.wire(bytes([1,0x3a,0,0])); s.obj(0xa6,handle); s.wait(1)
                            s.obj(0xa4,255); s.wait(0x88)
                            s.obj(0xa8,handle); s.wait(1)
                            assert s.read(0x3b,1) == b'\x08'
                            print(f'PASS {name}: tracker attenuation, legacy default and A6 isolation',flush=True)
                        if name in ('small unaligned','5.2 MiB','reload after large','legacy XMZ','legacy S3M'):
                            assert total==338688,(name,total,'expected 64 rows * 6 ticks * 882 samples')
                        references={
                            'Voodoo People (Collision Collection Remix).xm':17199000,
                            'breathe04.xm':9581210,
                            'ASPYXOR.S3M':7350000,
                            'WALKAWAY.S3M':7897050,
                        }
                        if name in references:
                            assert total==references[name],(name,total,references[name])
                        before=int.from_bytes(s.read(0x2d,4),'little')
                        time.sleep(.15)
                        s.obj(0xa8,handle); s.wait(1)
                        after=int.from_bytes(s.read(0x2d,4),'little')
                        assert after>before,(name,before,after)
                        assert after<total,(name,'position was not reset after measurement',after,total)
                        # The same ESP snapshot used by XMPLAY's new analyzer;
                        # the generated modules are silent, no remote media.
                        s.command(0x9b); s.wait(1)
                        time.sleep(.08)
                        s.command(0x9b); s.wait(1)
                        vis=s.read(0x10,20)
                        assert vis[18]&1,(name,'missing spectrum snapshot',vis)
                        assert all(v<=127 for v in vis[:18]),(name,vis)
                        stream_cmd=0xae if ext==1 else 0xad if ext==2 else 0xab
                        print(f'PASS {name}: bytes={len(data)} handle={handle} chunks={b.commands.count(stream_cmd)} total={total} ({total/44100:.3f}s)',flush=True)
                    else:
                        assert 0xef in b.commands and status>=0x80
                        print(f'PASS {name}: rejected #{status:02x}, stream aborted',flush=True)
                if os.environ.get('RADIO_PROTOCOL_TEST'):
                    # Exercise the linked radio uploader against the real
                    # firmware, using a reserved non-resolving domain only.
                    # This checks API compatibility, not live radio audio.
                    # QEMU has no real AP: bypass only wifi_up, not URL DMA.
                    from player_test import Player
                    class RadioProtocolPlayer(Player):
                        def stub(self, name):
                            if name == '_wifi_test_connected':
                                self.c.a = 1
                                self.ret()
                            else:
                                super().stub(name)
                    s.command(0xa2); s.wait(1)
                    s.command(0xe4); s.wait(1)
                    p=RadioProtocolPlayer(b'https://example.invalid/xmplayer-test')
                    p.stubs[SYMS['_wifi_up']] = '_wifi_test_connected'
                    p.c.set_breakpoint(SYMS['_wifi_up'])
                    assert p.index()==1
                    p.put('radio_index',0)
                    p.s=s
                    p.call('radio_start')
                    assert p.get('radio_failed')==0, p.get('last_esp_status')
                    s.command(0x97); s.wait(1)
                    state=s.read(0x10,1)[0]
                    assert state in (1,2,5), state
                    s.command(0x96); s.wait(1)
                    s.command(0x97); s.wait(1)
                    assert s.read(0x10,1)==b'\0'
                    print('PASS linked radio URL DMA/start/stop API (no live station)',flush=True)
                if os.environ.get('METADATA_PROTOCOL_TEST'):
                    # Real ISR response to legacy and opt-in requests; no station
                    # or protected audio is fetched. Empty CP866 still has bit 7.
                    for param in (0, 1, 0x80, 0x81):
                        s.command(0x99, bytes([param])); s.wait(1)
                        assert s.read(2,1) == bytes([0x80 if param & 0x80 else 0])
                    from player_test import Player
                    p = Player()
                    p.s = s
                    p.put('radio_meta_seq',256,2)
                    s.command(0x97); s.wait(1)
                    p.call('radio_metadata')
                    assert p.draws[-1][1:4] == (8,4,b'No track information'.ljust(47,b' '))
                    print('PASS real metadata ISR: legacy/CP866 modes and linked Z80 client',flush=True)
        finally:
            proc.terminate()
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()

if __name__=='__main__': main()
