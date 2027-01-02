"""Execute the linked Z80 plugin, with mocked WC and ESP registers.

No network/audio downloads: every URL is example.invalid. Tests the actual
SDCC output, parser, DMA packet bytes and modal UI keyboard transitions.
This is not a hardware/WC font or window-save-buffer test.
"""
import struct
import time
import re
from qemu_stream_test import Board, ROOT, SYMS

# File-local DATA symbols are absent from the public linker map.
DATA_BASE = int(re.search(r'([0-9A-F]{8})\s+s__DATA\b', (ROOT/'obj/out.map').read_text())[1],16)
STATUS_CODE = DATA_BASE + int(re.search(r'_ui_text\s+([0-9A-F]{8})', (ROOT/'obj/out.sym').read_text())[1],16)


class ESP:
    def __init__(self):
        self.regs = bytearray(256)
        self.url = b''
        self.urls = []
        self.commands = []
        self.state = 0
        self.error = 0
        self.fail_command = None
        self.vis = bytes([120] * 16 + [100, 100, 1, 1])
        self.net_state = 2
        self.connect_results = []
        self.credentials = {}
        self.stuck_connect = False
        self.volumes = []
        self.meta_seq = 0
        self.meta_title = b''
        self.meta_length = None
        self.meta_cp866 = False
        self.flags = 8

    def wire(self, data):
        if data[0] == 1:
            start = data[1]
            self.regs[start:start + len(data) - 3] = data[3:]
            if start != 0:
                return
            cmd = data[3]
            self.commands.append(cmd)
            self.regs[1] = 1
            if cmd == self.fail_command:
                self.regs[1] = 0x80  # unsupported command
            elif cmd == 0x11:
                self.regs[2] = self.net_state
            elif cmd in (0x95, 0xa4):
                self.volumes.append((cmd, self.regs[2] if cmd == 0x95 else self.regs[0x0b], self.regs[3]))
            elif cmd in (0x13, 0x14):
                self.credentials[cmd] = bytes(self.regs[3:3+self.regs[2]])
            elif cmd == 0x16:
                ok = self.connect_results.pop(0) if self.connect_results else False
                self.net_state = 2 if ok else 0
                self.regs[1] = 2 if self.stuck_connect else 1 if ok else 0xb0
            elif cmd == 0x18:
                self.url_size = int.from_bytes(self.regs[3:7], 'little')
                self.regs[1] = 3
            elif cmd == 0x96:
                self.state = 0
            elif cmd == 0x98:
                self.urls.append(self.url)
                self.state = 2
                self.meta_title = b''
            elif cmd == 0x97:
                self.regs[0x10:0x3a] = bytes(0x2a)
                self.regs[0x10] = self.state
                self.regs[0x13] = self.flags
                self.regs[0x2a] = self.error
                self.regs[0x30] = self.meta_seq
                self.regs[0x18:0x20] = struct.pack('<II', 44100, 441000)
            elif cmd == 0x99:
                assert self.regs[2] == 0x81  # opt-in CP866 title; old ESP returns raw
                title = self.meta_title
                if self.meta_cp866:
                    title = title.decode('utf-8').encode('cp866', errors='replace')
                title = title[:56]
                self.regs[2] = (len(title) | (0x80 if self.meta_cp866 else 0)) if self.meta_length is None else self.meta_length
                self.regs[3:59] = title.ljust(56, b'\0')
            elif cmd == 0x9b:
                self.regs[0x10:0x24] = self.vis
            elif cmd == 0xa8:
                self.regs[0x28:0x3a] = bytes(18)
                self.regs[0x28] = 0x21
                self.regs[0x2b:0x2d] = bytes([1,13])
                self.regs[0x2d:0x33] = struct.pack('<IH',44100*37,111)
                self.regs[0x36:0x3a] = struct.pack('<I',44100*288)
        elif data[0] == 3:
            self.payload = data[3:]
        elif data[0] == 7:
            assert len(self.payload) % 4 == 0
            assert self.url_size <= len(self.payload) <= 1024
            self.url = self.payload[:self.url_size].split(b'\0')[0]
            self.regs[1] = 1

    def read(self, reg, count):
        return self.regs[reg:reg + count]


class Player(Board):
    def __init__(self, data=b'', pls=False):
        super().__init__(ESP(), data, 4 if pls else 3)
        self.pls = pls
        self.keys = []
        self.draws = []
        self.windows = []
        self.events = []
        self.trace = []
        self.exited = None
        self.stream = 0
        self.ini = b'SSID: TestNetwork\r\npassword: TestPassword\r\n'
        self.ini_disk = 0
        self.stream_calls = []
        self.sd_missing = False
        self.dir_missing = False
        self.ini_read_status = 0
        self.tick = 0
        self.page3 = 7
        self.c.memory[0x6003] = 7
        self.pages = {1: bytearray((i*37+1)&255 for i in range(16384)), 7: bytearray(16384)}
        self.pages[8] = bytearray((ROOT/'obj/volume.bin').read_bytes().ljust(16384,b'\xff'))
        self.wmf = bytearray((ROOT/'XMPLAY.WMF').read_bytes())
        self.wmf_pos = 0
        self.wmf_writes = 0
        self.wmf_readonly = False
        self.wmf_write_error = 0
        self.wmf_read_error = 0
        self.wmf_verify_corrupt = False
        self.wc_dir_missing = False
        self.remap_file_calls = False
        self.original_font = bytes(self.pages[1][8:48])
        self.put('wifi_pending', 0)
        self.put('volume_dirty', 0)
        self.put('radio_mode', 1)
        self.put('volume_available', 1)
        self.put('volume_atten', 8)
        self.put('vis_patched', 0)
        self.stubs = {}
        for name in SYMS:
            if name.startswith('_wc_') and name not in ('_wc_screen_width', '_wc_center'):
                self.stubs[SYMS[name]] = name
        self.stubs[0x6006] = '_wc_raw_api'
        self.c.memory[0x600e] = 25
        self.c.set_memory_block(SYMS['_win_xm'], self.c.memory[SYMS['_win_xm_tpl']:SYMS['_win_xm_tpl']+18])
        for address in self.stubs:
            self.c.set_breakpoint(address)
        self.halts = {0x8003 + int(p, 16) for p in re.findall(
            r'^\s+([0-9A-F]{8}) 76\s+\[.*\bhalt\b',
            (ROOT/'obj/out.lst').read_text(), re.M)}
        for p in self.halts:
            self.c.set_breakpoint(p)
        self.c.set_breakpoint(0x7000)

    def output(self, port, value):
        if port == 0x13af:
            self.pages[self.page3] = bytearray(self.c.memory[0xc000:0x10000])
            self.page3 = value
            self.c.set_memory_block(0xc000, self.pages.setdefault(value, bytearray(16384)))
        else:
            super().output(port, value)

    def input(self, port):
        return self.page3 if port == 0x13af else super().input(port)

    def put(self, name, value, size=1):
        self.c.set_memory_block(SYMS['_' + name], value.to_bytes(size, 'little'))

    def get(self, name):
        return self.c.memory[SYMS['_' + name]]

    def string(self, address):
        return bytes(self.c.memory[address:]).split(b'\0')[0]

    def ret(self, stack=0):
        self.c.pc = int.from_bytes(self.c.memory[self.c.sp:self.c.sp+2], 'little')
        self.c.sp += 2 + stack

    def stub(self, name):
        c = self.c
        self.trace.append((name, c.sp, tuple(self.keys)))
        if self.remap_file_calls and name in ('_wc_stream_bc','_wc_fentry','_wc_tentry','_wc_gfile','_wc_load512'):
            # Filesystem calls are allowed to remap C000. The settings overlay
            # must run at fs_buf, not execute directly in that pageable window.
            self.output(0x13af,9)
            c.memory[0x6003] = 9
        if name == '_wc_raw_api':
            if c.a == 0:  # MNGC_PL; the overlay source is plugin-relative page 1.
                assert c._Z80State__alt_af[1] == 1
                self.output(0x13af,8)
                c.memory[0x6003] = 8
                self.ret()
            elif c.a == 0x31:
                assert self.stream == 0xfd and c.b == 1 and self.wmf_pos == 0
                assert c.hl == SYMS['_fs_buf']+1152
                if not self.wmf_write_error:
                    self.wmf[:512] = bytes(c.memory[c.hl:c.hl+512])
                    self.wmf_pos = 512
                    self.wmf_writes += 1
                c.a = self.wmf_write_error
                self.ret()
            else:
                raise AssertionError(('raw WC API',c.a))
        elif name == '_wc_load512':
            size = c.memory[c.sp+2] * 512
            if self.stream == 0xfd:
                assert size == 512 and c.hl in (SYMS['_fs_buf']+1152,SYMS['_fs_buf']+1664)
                data = bytearray(self.wmf[self.wmf_pos:self.wmf_pos+512])
                if self.wmf_verify_corrupt and self.wmf_writes: data[0] ^= 1
                c.set_memory_block(c.hl,data)
                self.wmf_pos += 512
                c.a = self.wmf_read_error
            elif self.stream == 1:
                assert c.hl == SYMS['_fs_buf'] + 1152 and size in (512,1024)
                c.set_memory_block(c.hl, self.ini[self.ini_disk:self.ini_disk+size].ljust(size,b'\0'))
                self.ini_disk += size
                c.a = self.ini_read_status
            else:
                assert size == 512 and c.hl == SYMS['_fs_buf'] + 640
                c.set_memory_block(c.hl, self.data[self.disk:self.disk+size].ljust(size, b'\0'))
                self.disk += size
            self.ret(1)
        elif name == '_wc_stream_bc':
            self.stream_calls.append((c.a,c.de))
            if c.a == 0xfe: self.stream = 0
            elif c.a in (0,1): self.stream = c.a
            elif c.a == 0xfd: self.stream = c.a
            # MD20 L6011_209 -> CORE32 GLSTCAT only copies the directory
            # cluster. It leaves A=0xFF, NOT a success/failure status.
            c.a = (2 if self.wc_dir_missing else 0) if c.a == 0xfd else 0xff if c.a == 0xff else int(self.sd_missing and c.de == 0)
            self.ret()
        elif name == '_wc_fentry':
            name = self.string(c.hl+1)
            if self.stream == 0xfd:
                assert name == b'XMPLAY.WMF'
                c.a = int(self.wmf is not None)
            else:
                assert self.stream == 1 and name in (b'ZIFI',b'ZIFI.INI')
                c.a = int(not self.dir_missing if name == b'ZIFI' else self.ini is not None)
            self.ret()
        elif name == '_wc_tentry':
            if self.stream == 0xfd:
                e = bytearray(32)
                e[11] = int(self.wmf_readonly)
                c.set_memory_block(c.hl,e)
            else:
                c.set_memory_block(c.hl, bytes(28)+struct.pack('<I',len(self.ini)))
            self.ret()
        elif name in ('_wc_gfile','_wc_gdir'):
            self.ini_disk = 0
            if self.stream == 0xfd: self.wmf_pos = 0
            self.ret()
        elif name == '_wc_rewind_file':
            self.disk = 0
            self.ret()
        elif name == '_wc_gadrw':
            y,x = bytes(c.memory[c.sp+2:c.sp+4])
            c.de = 0xc000 + y*256 + x
            self.ret(2)
        elif name in ('_wc_prsrw', '_wc_prsrw_attr'):
            y, x, length = struct.unpack('<BBH', bytes(c.memory[c.sp+2:c.sp+6]))
            attr = c.memory[c.sp+6] if name.endswith('_attr') else 0x70
            assert 0x8000 <= c.de < c.de + length <= 0xc000
            text = bytes(c.memory[c.de:c.de+length])
            assert b'\0' not in text, (name, text, y, x, length)
            assert 0 < x and x + length <= c.memory[c.hl+4]-1, (text, x, length)
            assert 0 < y < c.memory[c.hl+5]-1, (text, y)
            self.draws.append((c.hl, y, x, text, attr))
            self.ret(5 if name.endswith('_attr') else 4)
        elif name == '_wc_prwow':
            self.windows.append(c.hl)
            self.events.append(('open', c.hl))
            self.ret()
        elif name == '_wc_rresb':
            self.events.append(('close', c.hl))
            self.ret()
        elif name == '_wc_exit':
            self.exited = c.a
            c.pc = 0x7000
        elif name == '_wc_key_wait_release':
            self.ret()
        elif name == '_wc_kbscn':
            c.a = ord(self.keys.pop(0)) if self.keys and self.keys[0] in ('+','=','-') else 0
            self.ret()
        elif name.startswith('_wc_key_'):
            key = name[len('_wc_key_'):]
            c.a = int(bool(self.keys) and self.keys[0] == key)
            if c.a:
                self.keys.pop(0)
            self.ret()
        elif name == '_wc_prm_pl':
            c.a = 1
            self.ret()
        else:
            raise AssertionError(('unmodelled WC call', name, self.trace[-25:], self.s.urls))

    def call(self, name, a=0, de=0, hl=0, stack=b''):
        c = self.c
        c.pc = SYMS['_' + name]
        c.a, c.de, c.hl, c.sp = a, de, hl, 0x7f00
        c.set_memory_block(c.sp, b'\x00\x70' + stack)
        start = time.monotonic()
        while time.monotonic() - start < 15:
            if c.pc == 0x7000:
                return c.a
            c.ticks_to_stop = 20000
            event = c.run()
            self.tick += 1
            c.memory[0x6009:0x600b] = (self.tick & 65535).to_bytes(2, 'little')
            if not event & 2:
                continue
            if c.pc == 0x7000:
                return c.a
            if c.pc in self.stubs:
                self.stub(self.stubs[c.pc])
            elif c.pc in self.halts:
                c.pc += 1  # WC frame interrupt; no hardware in this harness
        raise TimeoutError(f'{name} pc={c.pc:04x} keys={self.keys}')

    def index(self):
        return self.call('pl_index', int(self.pls))

    def title(self, i):
        self.call('pl_get_title', a=i)
        return self.string(self.c.de)

    def url(self, i):
        self.call('pl_get_url', a=i, hl=int(self.pls))
        return self.string(self.c.de) if self.c.de else None


def test_wifi():
    for attempt in range(1, 6):
        p = Player(b'#EXTINF:-1,Preserved\nhttps://example.invalid/sd')
        assert p.index() == 1
        p.s.net_state = 0
        p.s.connect_results = [False]*(attempt-1) + [True]
        assert p.call('wifi_up') == 1
        assert p.s.commands.count(0x16) == attempt
        assert p.s.credentials == {0x13:b'TestNetwork', 0x14:b'TestPassword'}
        assert p.stream_calls == [(0xfe,0xffff),(1,0),(0xff,0xffff),(0,0xffff)]
        assert p.stream == 0 and not p.get('wifi_pending')
        assert bytes(p.c.memory[SYMS['_fs_buf']+640:SYMS['_fs_buf']+2176]) == bytes(1536)
        assert sum(b'Retry pause' in d[3] for d in p.draws) == attempt-1
        assert p.title(0) == b'Preserved' and p.url(0).endswith(b'/sd')
    p = Player()
    assert p.call('wifi_up') == 1 and not p.stream_calls
    p.s.net_state = 0
    p.tick = 65520  # retry timer must work across wraparound
    assert p.call('wifi_up') == 0
    assert p.s.commands.count(0x16) == 5
    statuses = [d[3] for d in p.draws]
    assert sum(b'WiFi failed' in t for t in statuses) == 1
    for attempt in range(1,6):
        assert any(f'WiFi connecting {attempt}/5'.encode() in t for t in statuses)
    assert b'WiFi failed 5/5' in statuses[-1]
    for ini, valid in (
        (b'\xef\xbb\xbf  ssid: Test\r\nPASSWORD:\r\ntime: unused\n', True),
        (b'SSID: '+b's'*32+b'\npassword: '+b'p'*61, True),
        (b'SSID: '+b's'*33+b'\npassword: pass', False),
        (b'SSID: Test\npassword: '+b'p'*62, False),
        (b'SSID: Test\npassword: one\npassword: two', False),
        (b'SSID: Test\nSSID: Other\npassword: pass', False),
        (b'SSID: Test', False), (b'SSID:\npassword: pass', False),
        (b'#'+b'x'*1024, False), (b'', False), (None, False),
    ):
        p = Player()
        p.ini = ini
        assert bool(p.call('wifi_config')) == valid
        assert p.stream == 0
        assert bytes(p.c.memory[SYMS['_fs_buf']+640:SYMS['_fs_buf']+2176]) == bytes(1536)
    p = Player()
    p.sd_missing = True
    assert p.call('wifi_config') == 0 and p.stream == 0
    assert b'SD mount error' in p.draws[-1][3]
    for status in (0,0x0f,1,0xfe):
        p = Player()
        p.ini_read_status = status
        assert bool(p.call('wifi_config')) == (status in (0,0x0f))
        if status not in (0,0x0f):
            assert b'INI read error' in p.draws[-1][3] and not p.s.credentials
    for field, value, message in (
        ('dir_missing',True,b'SD: no /ZIFI'),
        ('ini',None,b'SD: no ZIFI.INI'),
        ('ini',b'',b'INI size invalid'),
        ('ini',b'SSID: Test',b'INI keys invalid'),
    ):
        p = Player()
        setattr(p,field,value)
        assert p.call('wifi_config') == 0
        assert message in p.draws[-1][3]
    p = Player()
    p.s.net_state = 0
    p.keys = ['esc']
    assert p.call('wifi_up') == 0 and 0x16 not in p.s.commands
    p = Player()
    p.s.net_state = 0
    p.s.stuck_connect = True
    assert p.call('wifi_up') == 0 and p.get('wifi_pending')
    before = list(p.s.commands)
    assert p.call('wifi_up') == 0
    p.put('vis_available', 1)
    p.call('spectrum_update')
    assert p.s.commands == before  # never overwrite a still-running ESP command
    p.s.regs[1] = 0xb0
    assert p.call('wifi_idle') == 1 and not p.get('wifi_pending')
    p = Player()
    p.tick = 65520
    before = p.tick
    assert p.call('wifi_backoff') == 1 and p.tick-before >= 50
    halt = next(h for h in p.halts if SYMS['_wifi_backoff'] <= h < SYMS['_wifi_up'])
    assert p.c.memory[halt-1] == 0xfb  # EI before HALT, as in Samba
    p.keys = ['esc']
    before = p.tick
    assert p.call('wifi_backoff') == 0 and p.tick-before < 50
    print('PASS SD-only WiFi config, credentials wipe, 1..5 attempts, timeout and cancellation')

    p = Player(b'https://example.invalid/retry')
    assert p.index() == 1
    p.put('radio_index',0)
    p.call('radio_start')
    for attempt in range(1,6):
        p.s.state, p.s.error = 5, 0xc2
        p.call('radio_update')
        assert len(p.s.urls) == min(attempt+1,5)
        assert bool(p.get('radio_failed')) == (attempt == 5)
        assert any(b'Radio error (0xC2)' in d[3] for d in p.draws) == (attempt == 5)
    print('PASS radio C2 retry limit: exactly five opens before final error')


def layout_frame():
    p = Player()
    p.c.set_memory_block(SYMS['_file_name'], b'another worlds.xm\0')
    p.put('radio_mode',0)
    p.put('last_track_status',0)
    p.put('total_samples',0,4)
    p.call('xm_draw_static_labels')
    p.c.set_memory_block(STATUS_CODE, b'Playing\0')
    p.call('xm_set_status', hl=STATUS_CODE)
    p.call('xm_draw_stats_labels')
    p.call('xm_update_info')
    p.call('spectrum_init')
    p.call('volume_init')
    p.s.vis = bytes([80,96,90,85,75,62,55,65,59,65,50,44,56,61,40,30,92,98,1,1])
    p.call('spectrum_update')
    return p


def test_layout():
    p = layout_frame()
    draws = p.draws
    def at(y,x):
        return next(d[3] for d in reversed(draws) if d[1:3] == (y,x))
    assert at(2,4) == b'File:' and at(2,12) == b'another worlds.xm'
    assert at(3,4) == b'Status:' and at(3,12).startswith(b'Playing')
    assert at(4,4) == b'Pattern:#' and at(4,13) == b'01'
    assert at(4,23) == b'Row:#' and at(4,28) == b'0D'
    assert at(4,42) == b'BPM:' and at(4,46) == b'111'
    assert at(6,4) == b'Time:' and at(6,12) == b'00:37' and at(6,21) == b'04:48'
    assert len(at(8,4)) == 47
    assert bytes(p.c.memory[0xc884:0xc884+47]) == bytes([0x40]*6+[0x07]*41)
    for total in (0,1,46,47,48,338688,12700800,44100*3600,0xffffffff):
        for samples in (0,total//2,total):
            p.c.memory[0xc883] = p.c.memory[0xc8b3] = 0x5a
            p.call('draw_progress_bar', de=samples&65535, hl=samples>>16,
                   stack=struct.pack('<I',total))
            filled = 0 if not total else 47 if samples >= total else samples//(total//47+1)
            assert bytes(p.c.memory[0xc884:0xc8b3]) == bytes([0x40]*filled+[0x07]*(47-filled))
            assert p.c.memory[0xc883] == p.c.memory[0xc8b3] == 0x5a
    assert not any(d[1] == 9 for d in draws)
    assert all(len(at(row,4)) == 47 for row in range(10,14))
    assert len(at(16,7)) == 24 and len(at(16,31)) == 8 and len(at(16,39)) == 3
    assert len(at(16,44)) == 7  # dB ends at the spectrum's right edge
    for row in (21,):
        d = next(d for d in draws if d[1] == row)
        assert abs(d[2] - (56 - d[2] - len(d[3]))) <= 1
    assert not any(d[1] == 20 for d in draws)
    for radio in (0,1):
        p.put('radio_mode',radio)
        before = len(draws)
        p.call('xm_draw_static_labels')
        hints = [d for d in draws[before:] if d[1] >= 20]
        expected = b'PgUp/PgDn:Track Esc:Stop Space:Leave'
        if radio: expected += b' Tab:Stations'
        assert len(hints) == 1 and hints[0][1] == 21
        assert hints[0][3] == expected and len(expected) <= 54
        assert abs(hints[0][2] - (56-hints[0][2]-len(expected))) <= 1
    p.put('radio_mode',0)
    # Guard all three practical screen sizes, with the same WC centering code.
    for height, width in ((25,80),(30,80),(36,90)):
        p.c.memory[0x600e] = height
        assert p.call('wc_screen_width') == width
    for level in (0,29,60,92,119,120,127):
        p.s.vis = bytes([0]*16+[level,level,1,1])
        p.call('spectrum_reset')
        p.call('spectrum_update')
        meter = at(16,7)+at(16,31)+at(16,39)
        assert len(meter) == 35
        if level >= 120: assert meter == bytes([0xdb]*35)
        if level < 30: assert meter == b' '*35
    # Error formatting stays capped at 23 chars; status pads the shared scratch.
    p.c.set_memory_block(SYMS['_fs_buf']+1152, b'Long error label exceeding buffer\0')
    p.c.memory[STATUS_CODE+52] = 0x5a
    p.call('xm_set_status_code', hl=SYMS['_fs_buf']+1152, stack=bytes([0x82]))
    assert p.c.memory[STATUS_CODE+52] == 0x5a
    assert p.draws[-1][3].rstrip() == b'Long error label (0x82)'
    print('PASS full-window grid: labels, values, 47-cell progress/spectrum, wide L/R and centered hints')


def test_volume():
    for radio in (0,1):
        p = Player()
        p.put('radio_mode',radio)
        p.put('xm_handle',7)
        p.put('volume_atten',255)
        p.call('volume_init')
        assert p.get('volume_atten') == 8
        p.call('volume_init')
        assert p.get('volume_atten') == 8
        assert p.draws[-1][1:3] == (19,4)
        assert b'-004dB' in p.draws[-1][3]
        for key, attenuation in (('up',4), ('+',0), ('=',0), ('-',4), ('down',8)):
            p.keys = [key]
            p.call('volume_keys')
            assert not p.keys and p.get('volume_atten') == attenuation
            command, param, tracker_atten = p.s.volumes[-1]
            assert command == (0x95 if radio else 0xa4)
            assert (param if radio else tracker_atten) == attenuation
            if not radio: assert param == 7
        p.put('volume_atten',252)
        for _ in range(2):
            p.keys = ['down']
            p.call('volume_keys')
            assert p.get('volume_atten') == 254
            assert b'Mute' in p.draws[-1][3]
        p.put('wifi_pending',1)
        before = list(p.s.commands)
        p.keys = ['up']
        p.call('volume_keys')
        assert p.get('volume_atten') == 254 and p.s.commands == before
        p.put('wifi_pending',0)
        p.s.fail_command = 0x95 if radio else 0xa4
        p.call('volume_apply')
        assert not p.get('volume_available') and b'ESP update needed' in p.draws[-1][3]
        before = list(p.s.commands)
        p.call('volume_apply')
        assert p.s.commands == before
    print('PASS volume: row 19, +/- and arrows, 2dB steps, clamp/mute, per-context protocol, legacy fallback')


def test_radio_metadata():
    data = b'#EXTINF:-1,Station A\nhttps://example.invalid/a\n#EXTINF:-1,Station B\nhttps://example.invalid/b'
    p = Player(data)
    assert p.index() == 2
    p.put('radio_index', 0)
    p.call('radio_start')

    def title_draws():
        return [d for d in p.draws if d[0] == SYMS['_win_xm'] and d[1] == 8]

    def expect(text):
        d = title_draws()[-1]
        assert d[2:4] == (4, text.ljust(47, b' ')), d
        assert d[2] + len(d[3]) == 51  # Same edges as spectrum/progress.

    expect(b'No track information')
    p.call('radio_update')  # First metadata sequence can be zero.
    assert p.s.commands.count(0x99) == 1
    expect(b'No track information')
    for _ in range(3):
        p.call('radio_update')
    assert p.s.commands.count(0x99) == 1

    samples = [
        (b'Test Artist - Test Track', b'Test Artist - Test Track'),
        (b'Short', b'Short'),
        (b'', b'No track information'),
        (b'A'*100, b'A'*47),
        ('Исполнитель Ёж - Песня ёж'.encode(), 'Исполнитель Ёж - Песня ёж'.encode('cp866')),
        ('Исполнитель - Песня'.encode('cp1251'), 'Исполнитель - Песня'.encode('cp866')),
        (b'Bad\x01\x0eTitle\x7f', b'Bad  Title '),
        (b'Before\0After', b'Before'),
        ('Artist - 😀'.encode(), b'Artist - ?'),
        # The ESP register limit clips inside UTF-8; preserve the whole prefix.
        (('Я'*26 + ' - Я').encode(), ('Я'*26 + ' - ?').encode('cp866')),
        (('Я'*26 + ' - 😀').encode(), ('Я'*26 + ' - ?').encode('cp866')),
    ]
    for raw, visible in samples:
        p.s.meta_seq = (p.s.meta_seq + 1) & 255
        p.s.meta_title = raw
        before = len(title_draws())
        p.call('radio_update')
        assert len(title_draws()) == before + 1
        expect(visible)
        # Spectrum/volume use the same transient UI buffer, not retained text.
        p.call('spectrum_init')
        p.call('spectrum_update')
        p.call('volume_draw')
        p.call('radio_update')
        assert len(title_draws()) == before + 1

    for seq in (255, 0):
        p.s.meta_seq = seq
        p.s.meta_title = f'Sequence {seq}'.encode()
        p.call('radio_update')
        expect(p.s.meta_title)

    # Defensive register-length clamp and no stale tail after switching.
    p.s.meta_seq = 1
    p.s.meta_title = b'B'*56
    p.s.meta_length = 255
    p.call('radio_update')
    expect(b'B'*47)
    p.s.meta_length = None
    p.keys = ['down', 'enter']
    selected = p.call('radio_select')
    assert selected == 1
    p.put('radio_index', selected)
    p.call('radio_start')
    expect(b'No track information')
    assert p.s.urls[-1] == b'https://example.invalid/b'
    assert p.title(0) == b'Station A' and p.title(1) == b'Station B'
    p.s.meta_title = b'New station title'
    p.s.flags = 8 | 16
    count = p.s.commands.count(0x99)
    p.call('radio_update')
    assert p.s.commands.count(0x99) == count  # connecting: no previous session title
    p.s.flags, p.s.state = 8, 1
    p.call('radio_update')
    assert p.s.commands.count(0x99) == count  # buffering: wait for playing
    p.s.state = 2
    p.call('radio_update')
    expect(b'New station title')  # unchanged seq still fetched after restart

    p.call('radio_start')
    p.s.fail_command = 0x99
    p.call('radio_update')
    expect(b'No track information')
    assert p.get('radio_failed') == 0 and p.s.state == 2
    count = p.s.commands.count(0x99)
    p.call('radio_update')
    assert p.s.commands.count(0x99) == count
    assert any(b'Playing radio' in d[3] for d in p.draws)
    p.s.fail_command = None
    p.s.meta_cp866 = True
    for title in ('Я'*60, 'Исполнитель - Длинное название тестовой композиции', 'Ёж ёж', ''):
        p.s.meta_seq = (p.s.meta_seq + 1) & 255
        p.s.meta_title = title.encode()
        p.call('radio_update')
        expect(title.encode('cp866')[:47] if title else b'No track information')
    print('PASS radio metadata: changes, empty/long/Unicode titles, sequence wrap, switch, legacy ESP')


def main():
    test_radio_metadata()
    test_wifi()
    test_layout()
    test_volume()
    wmf=(ROOT/'XMPLAY.WMF').read_bytes()
    assert wmf[16:32] == b'WildCommanderMDL'
    assert wmf[34:40] == bytes([2,0,0,32,1,3])
    assert len(wmf) == 512 + (wmf[37]+wmf[39])*512 and wmf[512] == 0xc3
    assert wmf[64:79] == b'XM XMZS3MM3UPLS'
    data = (b'\xef\xbb\xbf#EXTM3U\r\n#EXTINF:-1,First\r\nhttps://example.invalid/a\r\n'
            b'#EXTINF:0,Second\nhttp://example.invalid/b')
    p = Player(data)
    assert p.index() == 2
    assert [p.title(i) for i in range(2)] == [b'First', b'Second']
    assert [p.url(i) for i in (1,0,1)] == [b'http://example.invalid/b', b'https://example.invalid/a', b'http://example.invalid/b']
    # CR, LF, EOF, BOM, 512-byte sector crossings and >4K playlist.
    for pad in (0, 490, 511, 512, 1000, 8192):
        p = Player(b'\n'*pad + b'#EXTINF:-1,Crossing\r' + b'https://example.invalid/' + b'x'*900)
        assert p.index() == 1
        assert p.url(0) == b'https://example.invalid/' + b'x'*900
    p = Player(b'https://example.invalid/' + b'x'*1100 + b'\nhttps://example.invalid/good')
    assert p.index() == 1
    assert p.url(0).endswith(b'/good')
    assert Player(b'').index() == 0
    assert Player(b'local.mp3\nftp://example.invalid/a\n#comment\n').index() == 0
    p = Player(b'[playlist]\nTitle10=Ten\nFile2=https://example.invalid/two\nTitle2=Two\nFile10=https://example.invalid/ten\nTitle99=Orphan', True)
    assert p.index() == 2
    assert [p.title(i) for i in range(2)] == [b'Two', b'Ten']
    assert p.url(0).endswith(b'/two') and p.url(1).endswith(b'/ten')
    p = Player(b'File0=http://example.invalid/x\nFile65536=http://example.invalid/x\nFile65535=http://example.invalid/ok', True)
    assert p.index() == 1 and p.url(0).endswith(b'/ok')
    for encoding in ('utf-8', 'cp1251'):
        p = Player(('#EXTINF:-1,Радио Ёж ёж\nhttps://example.invalid/\n').encode(encoding))
        assert p.index() == 1 and p.title(0) == 'Радио Ёж ёж'.encode('cp866')
    p = Player(b'#EXTINF:-1,Bad\x01\x0eTitle\nhttp://example.invalid/a')
    assert p.index() == 1 and p.title(0) == b'Bad  Title'
    p = Player(b'\n'.join(f'https://example.invalid/{i}'.encode() for i in range(70)))
    assert p.index() == 64
    print('PASS linked Z80 playlist parsing, Unicode, boundaries and limits')

    p.put('radio_index', 0)
    p.put('radio_active', 0)
    p.keys = ['pgdn', 'down', 'enter']
    assert p.call('radio_select') == 11
    assert p.get('radio_index') == 0  # modal selection is not committed
    assert not p.s.urls
    assert p.events[-1] == ('close', SYMS['_win_stations'])
    popup_draws = [d for d in p.draws if d[0] == SYMS['_win_stations']]
    assert p.c.memory[SYMS['_win_stations']+4:SYMS['_win_stations']+6] == bytes([40,15])
    hint = next(d for d in popup_draws if d[1] == 13)
    assert hint[3] == b'Up/Down PgUp/PgDn Enter:Play Esc:Back'
    assert abs(hint[2] - (40-hint[2]-len(hint[3]))) <= 1
    assert not any(d[1] == 12 for d in popup_draws)  # no second hint row
    p.keys = ['pgdn', 'esc']
    assert p.call('radio_select') == 255
    assert not p.s.urls
    p.keys = ['pgup', 'up', 'enter']
    assert p.call('radio_select') == 0
    print('PASS station popup navigation, cancellation, window restore')

    p.put('radio_index', 63)
    p.call('radio_start')
    assert p.get('radio_failed') == 0
    assert p.s.urls == [b'https://example.invalid/63']
    assert p.get('radio_active') == 63
    p.call('radio_update')
    assert any(b'Playing radio' in d[3] for d in p.draws)
    p.s.state, p.s.error = 5, 0xb5
    p.call('radio_update')
    assert p.get('radio_failed') == 1
    assert any(b'Radio error (0xB5)' in d[3] for d in p.draws)
    p.s.fail_command = 0x98
    p.call('radio_start')
    assert p.get('radio_failed') == 1
    print('PASS radio URL DMA, state, network/unsupported-command errors')

    p = Player(b'https://example.invalid/' + b'x'*(1023-24))
    # The prefix is 24 bytes; the longest accepted line still fits DMA.
    assert len(p.data) == 1023 and p.index() == 1
    p.put('radio_index', 0)
    p.call('radio_start')
    assert p.s.urls == [p.data]

    p.s.fail_command = None
    p.draws.clear()
    p.call('spectrum_init')
    p.call('spectrum_update')
    assert bytes(p.c.memory[SYMS['_vis_level']:SYMS['_vis_level']+16]) == bytes([8]*16)
    bars = [d for d in p.draws if d[2] == 4 and len(d[3]) == 47 and d[4] in (0x7a,0x7e,0x7c,0x74)]
    assert [d[1] for d in bars[-4:]] == [10,11,12,13]
    assert all(d[1] > 9 for d in p.draws)  # progress row 8 and gap row 9 untouched
    assert p.page3 == 7 and bytes(p.pages[1][8:48]) != p.original_font
    p.s.vis = bytes(18) + bytes([1,2])
    p.call('spectrum_update')
    assert p.get('vis_level') == 7
    assert '_spectrum_toggle' not in SYMS and '_wc_key_f2' not in SYMS
    p.s.fail_command = 0x9b
    p.call('spectrum_update')
    assert not p.get('vis_available')
    # Exercise the real exit wrapper, not the UI harness exit shortcut.
    p.c.clear_breakpoint(SYMS['_wc_exit'])
    del p.stubs[SYMS['_wc_exit']]
    p.put('ret_sp', 0x7f00, 2)
    assert p.call('wc_exit', a=3) == 3
    assert p.page3 == 7 and bytes(p.pages[1][8:48]) == p.original_font
    assert not p.get('vis_patched')
    print('PASS always-on spectrum, decay, font restore and legacy ESP fallback')

    for exit_key in ('space', 'esc'):
        p = Player(data)
        p.put('radio_mode', 1)
        p.call('spectrum_init')
        p.keys = ['enter', 'tab', 'down', 'enter', exit_key]
        p.call('radio_main')
        assert p.s.urls == [b'https://example.invalid/a', b'http://example.invalid/b']
        assert p.exited == 0 and not p.keys
        assert p.s.state == (2 if exit_key == 'space' else 0)
    print('PASS full radio loop: choose, reopen list, switch, Space/Esc semantics')

    for pls, data in ((False, b'#EXTINF:-1,Only station\nhttps://example.invalid/only'),
                      (True, b'[playlist]\nFile1=https://example.invalid/only\nTitle1=Only station')):
        p = Player(data, pls)
        p.keys = ['tab', 'tab', 'space']
        p.call('radio_main')
        assert p.s.urls == [b'https://example.invalid/only']
        assert SYMS['_win_stations'] not in p.windows
        assert p.s.state == 2 and p.exited == 0 and not p.keys
    print('PASS single-station M3U/PLS autoplay: no chooser, Tab does not reopen/restart')


if __name__ == '__main__':
    main()
