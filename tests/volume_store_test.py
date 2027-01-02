"""Execute the actual two-page plugin bridge/overlay with an in-memory WMF.

No user files are written. WC file operations are mocked, not FAT hardware.
"""
from player_test import Player, ROOT, SYMS


def fresh(wmf, ext):
    p = Player()
    p.remap_file_calls = True
    p.wmf = None if wmf is None else bytearray(wmf)
    p.put('file_ext',ext)
    p.put('radio_mode',int(ext >= 3))
    return p


def main():
    original = (ROOT/'XMPLAY.WMF').read_bytes()
    assert len(original) == 512+16384+1536
    assert original[228:244] == b'XMVOL001'+bytes([8]*4+[247]*4)
    wmf = original
    for ext,level in enumerate((0,20,254,36)):
        p = fresh(wmf,ext)
        page = p.page3
        p.call('volume_init')
        assert p.get('volume_atten') == 8 and not p.get('volume_dirty')
        assert p.page3 == page and p.c.memory[0x6003] == page and p.stream == 0
        p.put('volume_atten',level)
        p.put('volume_dirty',1)
        p.call('volume_finish')
        assert p.wmf_writes == 1 and not p.get('volume_dirty')
        changed = {i for i,(a,b) in enumerate(zip(wmf,p.wmf)) if a!=b}
        assert changed == {236+ext,240+ext}, changed
        assert p.wmf[512:] == original[512:]
        assert p.stream == 0 and p.page3 == page and p.c.memory[0x6003] == page
        wmf = bytes(p.wmf)
        # A brand-new emulator instance models unloading/rebooting WC.
        p = fresh(wmf,ext)
        p.call('volume_init')
        assert p.get('volume_atten') == level
        p.put('volume_dirty',1)
        p.call('volume_finish')
        assert not p.wmf_writes
    p = fresh(wmf,4)  # PLS and M3U share the radio level.
    p.call('volume_init')
    assert p.get('volume_atten') == 36
    for radio in (0,1):
        for exit_function in ('unload_and_exit','leave_playing_and_exit'):
            p = fresh(original,3 if radio else 0)
            p.call('volume_init')
            p.keys = ['down']
            p.call('volume_keys')
            assert p.get('volume_dirty') and p.wmf_writes == 0
            before = list(p.s.commands)
            p.call(exit_function)
            assert p.wmf_writes == 1 and p.exited == 0
            assert p.wmf[239 if radio else 236] == 12
            if exit_function == 'leave_playing_and_exit':
                assert p.s.commands == before  # Saving must not stop audio.
    # Valid user settings include mute, maximum level and values between the
    # normal two-dB keyboard steps. Fresh pages must never use stale BSS.
    for level in range(255):
        configured = bytearray(original)
        configured[236], configured[240] = level, level^255
        p = fresh(configured,0)
        p.call('volume_init')
        assert p.get('volume_atten') == level
    for fault in ('missing','wrong_magic','old_schema','wrong_plugin','bad_complement',
                  'bad_level','read_error','directory','readonly','write_error','verify'):
        p = fresh(wmf,0)
        if fault == 'missing': p.wmf = None
        elif fault == 'wrong_magic': p.wmf[16] ^= 1
        elif fault == 'old_schema': p.wmf[228] ^= 1
        elif fault == 'wrong_plugin': p.wmf[165] ^= 1
        elif fault == 'bad_complement': p.wmf[240] ^= 1
        elif fault == 'bad_level': p.wmf[236:237] = b'\xff'; p.wmf[240] = 0
        elif fault == 'read_error': p.wmf_read_error = 1
        elif fault == 'directory': p.wc_dir_missing = True
        elif fault == 'readonly': p.wmf_readonly = True
        elif fault == 'write_error': p.wmf_write_error = 1
        elif fault == 'verify': p.wmf_verify_corrupt = True
        p.call('volume_init')
        if fault not in ('readonly','write_error','verify'):
            assert p.get('volume_atten') == 8, fault
        before = None if p.wmf is None else bytes(p.wmf)
        p.put('volume_atten',44)
        p.put('volume_dirty',1)
        p.keys = ['esc']
        p.call('volume_finish')
        assert p.stream == 0 and not p.get('volume_dirty'), fault
        if fault not in ('bad_complement','bad_level','verify'):
            assert p.wmf_writes == 0 and (None if p.wmf is None else bytes(p.wmf)) == before, fault
        if fault not in ('bad_complement','bad_level'):
            assert any(b'Volume save error' in d[3] for d in p.draws), fault
    print('PASS volume WMF: four independent levels, reload, mute, header-only writes, '
          'no-op, stream/page restore, corrupt/missing/read-only/I/O failures')


if __name__ == '__main__':
    main()
