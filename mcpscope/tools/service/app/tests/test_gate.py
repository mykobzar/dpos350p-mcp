"""Pin gate of the app (check/gate_service.py): it passes on the builds of these sources (level 2 for the first run on the device, level 3
with Restore, level 4 with everything) with their manual files.  It refuses level 2 with the writing and Recovery code linked in, and a build
of a copy of them with a wrong pin (PC0, the data output of the flash, driven by the processor), wrong flash commands, a wrong sector
and a USB command that starts Recovery.  The same for the wake program (check/gate_felwake.py)."""
import json
import os
import subprocess
import sys

import pytest

APP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = '''
import json, sys
sys.path[:0] = [%r, %r]
import build, gate_service
work, bad, level = sys.argv[1], sys.argv[2] == 'bad', int(sys.argv[3])
if bad and level == 2:                      # what belongs to levels 3 and 4 gets in, and a USB command reaches it
    build.LEVEL_C, build.LEVEL_H = {2: ['nor_wr.c', 'recovery.c']}, {2: ['nor_wr.h', 'recovery.h']}
    good = build.sources
    def sources(level=4):
        s = good(level)
        t = s['src/sv_cmd.c'].decode()
        assert t.count('\\tcase C_GET_INFO:\\n') == 1
        s['src/sv_cmd.c'] = t.replace('\\tcase C_GET_INFO:\\n', '\\tcase 0x7f:\\n\\t\\t{ extern int nor_wr_erase(u32); extern int rec_enter(const void *); '
                                      'return nor_wr_erase(0) + rec_enter(p); }\\n\\tcase C_GET_INFO:\\n').encode()
        return s
    build.sources = sources
elif bad and level == 3:                    # the second check of the address is gone, and Recovery gets in
    build.LEVEL_C, build.LEVEL_H = {3: ['nor_wr.c', 'calrestore.c', 'recovery.c']}, {3: ['nor_wr.h', 'calrestore.h', 'recovery.h']}
    good = build.sources
    def sources(level=4):
        s = good(level)
        t, a = s['src/nor_wr.c'].decode(), '\\tif (!n || n > NOR_WR_SECTOR)\\n\\t\\treturn 0;\\n'
        assert t.count(a) == 1
        s['src/nor_wr.c'] = t.replace(a, '\\tif (n)\\n\\t\\treturn 1;\\n').encode()
        t, a = s['src/main.c'].decode(), 'void app_main(void)\\n{\\n'
        assert t.count(a) == 1
        s['src/main.c'] = t.replace(a, a + '\\textern int rec_enter(const void *);\\n\\tif (time_ms() == 0x7fffffffu)\\n\\t\\trec_enter(0);\\n').encode()
        return s
    build.sources = sources
elif bad:                                   # a copy in memory; the files are not touched
    good = build.sources
    EDITS = {
        'src/nor.c': (('\\tst.open = 1;\\n', '\\tREG32(PC_CFG0) = (REG32(PC_CFG0) & ~0xfu) | 1u;\\n\\tst.open = 1;\\n'),
                      ('#define OP_JEDEC  0x9Fu', '#define OP_JEDEC  0x06u')),
        'src/nor_wr.c': (('0x1FE000u, 0x1FF000u ', '0x1FE000u, 0x1E0000u '), ('#define OP_ERASE  0x20u', '#define OP_ERASE  0xD8u')),
        'src/recovery.c': (('#define OP_SLEEP  0xB9u', '#define OP_SLEEP  0xC7u'),),
        'src/sv_cmd.c': (('\\tcase C_GET_INFO:\\n', '\\tcase 0x7f:\\n\\t\\t{ extern int rec_enter(const void *); return rec_enter(p); }\\n'
                          '\\tcase C_GET_INFO:\\n'),),
    }
    def sources(level=4):
        s = good(level)
        for f, edits in EDITS.items():
            t = s[f].decode()
            for a, b in edits:
                assert t.count(a) == 1, (f, a, t.count(a))
                t = t.replace(a, b)
            s[f] = t.encode()
        return s
    build.sources = sources
build.build(work + '/build', level)
ok, rec = gate_service.run(work + '/build/SERVICE', work + '/gate', None if bad else gate_service.manual_of(level), level)
json.dump(rec, open(work + '/rec.json', 'w'))
sys.exit(0 if ok else 1)
''' % (APP, os.path.join(APP, 'check'))


FEL = '''
import shutil, sys
sys.path[:0] = [%r]
import gate_felwake as g
work, kind = sys.argv[1:]
path = g.os.path.join(g.APP, 'fel/felwake.bin')
if kind != 'good':                          # a copy of the source with one error, built apart; the files are not touched
    a, b = {'pin': ('| 0x3333u', '| 0x3331u'), 'opcode': ('#define OP_WAKE   0xABu', '#define OP_WAKE   0xC7u'),
            'clock': ('REG32(CCU_GATE0) |= BIT_SPI0;', 'REG32(CCU_GATE0) = BIT_SPI0;'), 'file': None}[kind] or ('', '')
    src = work + '/src'
    shutil.copytree(g.build_fel.HERE, src)
    if kind == 'file':
        d = bytearray(open(path, 'rb').read())
        d[-4] ^= 1
        path = work + '/felwake.bin'
        open(path, 'wb').write(d)
    else:
        t = open(src + '/felwake.c').read()
        assert t.count(a) == 1
        open(src + '/felwake.c', 'w').write(t.replace(a, b))
        g.build_fel.HERE = src
        g.build_fel.build(work + '/bin')
        path = work + '/bin/felwake.bin'
sys.exit(1 if g.check(path, work + '/out') else 0)
''' % os.path.join(APP, 'check')


def gate(tmp_path, kind, level):
    r = subprocess.run([sys.executable, '-c', RUN, str(tmp_path), kind, str(level)], capture_output=True, text=True, timeout=600)
    rec = tmp_path / 'rec.json'
    assert rec.exists(), r.stdout[-3000:] + r.stderr[-3000:]
    return r.returncode, r.stdout, json.loads(rec.read_text())


@pytest.mark.slow
@pytest.mark.parametrize('kind, level', [('good', 4), ('good', 3), ('good', 2), ('bad', 4), ('bad', 3), ('bad', 2)])
def test_gate(tmp_path, kind, level):
    rc, text, rec = gate(tmp_path, kind, level)
    pc0 = [ln for ln in text.splitlines() if ln.startswith('   - nor_open') and 'PC0' in ln]
    store = [r for r in rec['refusals'] if '(PIO)' in r]
    others = ['flash opcode 0x06', 'flash opcode 0xD8', 'flash opcode 0xC7', 'is not the 13 calibration sectors',
              'rec_enter() is called from src/sv_cmd.c', 'rec_enter() can be reached from a USB command']
    if (kind, level) == ('bad', 2):
        others = ['symbol nor_wr_erase', 'symbol rec_enter', 'linked file src/nor_wr.c', 'linked file src/recovery.c', 'source src/nor_wr.c',
                  'source src/recovery.h', 'function nor_wr_erase: a flash write', 'SPI0 is used by burst of src/nor_wr.c']
        assert rc == 1 and not rec['ok']
        assert not [o for o in others if not any(o in r for r in rec['refusals'])], rec['refusals']
    elif (kind, level) == ('bad', 3):
        others = ['table entry changed to 0x51000: wrong result', 'table entry changed to 0x1f3000: wrong result', 'symbol rec_enter',
                  'linked file src/recovery.c']
        assert rc == 1 and not rec['ok']
        assert not [o for o in others if not any(o in r for r in rec['refusals'])], rec['refusals']
    elif kind == 'good':
        assert rc == 0 and rec['ok'] and not rec['refusals'], text[-3000:]
        assert not pc0
    else:                                   # the manual file belongs to another listing, so look at these refusals, not only at rc
        assert rc == 1 and not rec['ok']
        assert pc0 and store, text[-3000:]
        assert not [o for o in others if not any(o in r for r in rec['refusals'])], rec['refusals']


@pytest.mark.parametrize('kind, said', [('good', ''), ('pin', 'store to 0x01c20848'), ('opcode', 'flash opcode 0xC7'),
                                        ('clock', 'store to 0x01c20060'), ('file', 'is not the build of its source')])
def test_felwake_gate(tmp_path, kind, said):
    r = subprocess.run([sys.executable, '-c', FEL, str(tmp_path), kind], capture_output=True, text=True, timeout=300)
    assert r.returncode == (kind != 'good') and not r.stderr, r.stdout[-3000:] + r.stderr[-3000:]
    assert any(said in ln for ln in r.stdout.splitlines() if ln.startswith('   - ')) == (kind != 'good'), r.stdout[-3000:]
