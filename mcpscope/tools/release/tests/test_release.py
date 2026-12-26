"""T8 A6 (model M8): the secret scan finds a planted invented value in every form, refuses unusable input and never
prints a value; the release build refuses a difference between the two builds and every untracked input.

The build tests use a stand-in ESP-IDF (a shell `idf.py`), not the real one: they test the gate, not the compiler.
All passwords here are invented.
"""
import base64
import gzip
import io
import json
import os
import subprocess
import sys
import zipfile

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import build_release as br          # noqa: E402
import scan_secrets as ss           # noqa: E402

INVENTED = b'Zx9!inv+ented/Pw'      # 16 bytes, invented for this test
OTHER = b'never-in-any-file-77'
NOISE = bytes(range(256)) * 8


def run_scan(tmp_path, capsys, blob, values=(INVENTED, OTHER), name='image.bin'):
    f = tmp_path / name
    f.write_bytes(blob)
    vals = tmp_path / 'private.txt'
    vals.write_bytes(b'\n'.join(values) + b'\n')
    rc = ss.main(['--partial', '--values-file', str(vals), '--file', str(f)])
    cap = capsys.readouterr()
    return rc, cap.out + cap.err


def plant_cases():
    v = INVENTED
    hx = v.hex()
    cases = {
        'ascii': v,
        'utf-16le': v.decode().encode('utf-16-le'),
        'utf-16be': v.decode().encode('utf-16-be'),
        'hex lower': hx.encode(),
        'hex upper': hx.upper().encode(),
        'hex spaced': ' '.join(hx[i:i + 2] for i in range(0, len(hx), 2)).encode(),
        'hex c array': ', '.join('0x' + hx[i:i + 2].upper() for i in range(0, len(hx), 2)).encode(),
        'basic auth': b'Authorization: Basic ' + base64.b64encode(b'admin:' + v),
        'basic auth url-safe': base64.urlsafe_b64encode(b'admin:' + v),
    }
    # the value inside a longer base64 text: every alignment of the start and of the end
    for pre in (b'', b'x', b'xy'):
        for post in (b'', b'q', b'qr'):
            cases['base64 inside +%d/-%d' % (len(pre), len(post))] = base64.b64encode(b'{"p":"' + pre + v + post + b'"}')
    return cases


@pytest.mark.parametrize('form', sorted(plant_cases()))
def test_planted_value_is_found_in_every_form(tmp_path, capsys, form):
    rc, text = run_scan(tmp_path, capsys, NOISE + plant_cases()[form] + NOISE)
    assert rc == 1
    assert 'value 1: hit' in text and 'value 2: no hit' in text
    for secret in (INVENTED, OTHER):
        assert secret.decode() not in text


def test_clean_image_gives_no_hit_and_truncated_value_is_not_a_hit(tmp_path, capsys):
    rc, text = run_scan(tmp_path, capsys, NOISE + INVENTED[:-1] + NOISE + base64.b64encode(INVENTED[1:]))
    assert rc == 0
    assert 'value 1: no hit' in text and 'value 2: no hit' in text


@pytest.mark.parametrize('values', [(b'short7!',), (INVENTED, b''), ()])
def test_short_empty_or_missing_value_is_a_refusal(tmp_path, capsys, values):
    rc, text = run_scan(tmp_path, capsys, NOISE, values=values)
    assert rc == 2 and 'REFUSED' in text
    assert 'no hit' not in text
    assert 'short7!' not in text


def test_header_values_and_refusals(tmp_path, capsys):
    h = tmp_path / 'secrets.h'
    h.write_bytes(b'#pragma once\n#define SECRET_AP_PASS    "Inv-AP-\\"q\\\\-4711"\n#define SECRET_ADMIN_USER "admin"\n'
                  b'#define SECRET_ADMIN_PASS "Inv-Admin-0815"  // note\n')
    img = tmp_path / 'i.bin'
    img.write_bytes(NOISE + b'Inv-AP-"q\\-4711' + NOISE)
    assert ss.main(['--partial', '--header', str(h), '--file', str(img)]) == 1
    out = capsys.readouterr().out
    assert 'value 1: hit' in out and 'value 2: no hit' in out and 'Inv-' not in out
    assert ss.main(['--partial', '--header', str(h), '--define', 'SECRET_HOME_PASS', '--file', str(img)]) == 2
    h.write_bytes(b'#define SECRET_AP_PASS "Inv-AP-\\x41-4711"\n#define SECRET_ADMIN_PASS "Inv-Admin-0815"\n')
    assert ss.main(['--partial', '--header', str(h), '--file', str(img)]) == 2
    assert 'Inv-' not in capsys.readouterr().err


def make_build_dir(d, planted=b''):
    (d / 'bootloader').mkdir(parents=True)
    for rel in ss.BUILD_FILES:
        (d / rel).write_bytes(NOISE)
    (d / 'dposesp.map').write_bytes(NOISE + planted)
    return d


def test_full_gate_needs_every_file_and_searches_the_release_directory(tmp_path, capsys):
    vals = tmp_path / 'private.txt'
    vals.write_bytes(INVENTED + b'\n')
    build = make_build_dir(tmp_path / 'build')
    rel = tmp_path / 'rel'
    rel.mkdir()
    rec = rel / 'release.json'
    rec.write_text('{"secret_scan": null}')
    args = ['--values-file', str(vals), '--build-dir', str(build), '--release-dir', str(rel), '--record', str(rec)]
    assert ss.main(['--values-file', str(vals), '--build-dir', str(build)]) == 2          # no release directory
    assert ss.main(args) == 0
    assert json.loads(rec.read_text())['secret_scan']['hits'] == 0
    # packed inside the release directory: zip and gzip are opened
    z = io.BytesIO()
    with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as zf:
        zf.writestr('notes.txt', NOISE + INVENTED)
    (rel / 'pack.zip').write_bytes(z.getvalue())
    assert ss.main(args) == 1
    (rel / 'pack.zip').unlink()
    (rel / 'dump.gz').write_bytes(gzip.compress(INVENTED.decode().encode('utf-16-le')))
    assert ss.main(args) == 1
    (rel / 'dump.gz').unlink()
    (rel / ('copy of ' + INVENTED.decode().replace('/', '_'))).write_bytes(b'x')           # a file name is not a hiding place
    slashless = tmp_path / 'p2.txt'
    slashless.write_bytes(INVENTED.replace(b'/', b'_') + b'\n')
    assert ss.main(['--values-file', str(slashless)] + args[2:]) == 1
    for f in rel.iterdir():
        if f.name.startswith('copy of'):
            f.unlink()
    (build / 'dposesp.map').write_bytes(NOISE + INVENTED.hex().encode())                    # the map file counts
    assert ss.main(args) == 1
    (build / 'bootloader' / 'bootloader.bin').unlink()                                      # a missing file is a refusal
    assert ss.main(args) == 2
    assert INVENTED.decode() not in ''.join(capsys.readouterr())


# ---------------------------------------------------------------- release build with a stand-in ESP-IDF

IDF_PY = r'''#!/bin/bash
# stand-in for idf.py: writes the four files, the ELF and the map from the source and the command line
B=build_c5; mkdir -p $B/bootloader $B/partition_table managed_components
ver=$(sed -n 's/.*PROJECT_VER "\([^"]*\)".*/\1/p' CMakeLists.txt)
python3 - "$ver" "$*" "$FAKE_MODE" <<'EOF'
import struct, sys, os
ver, cmd, mode = sys.argv[1:4]
src = open('main/main.c', 'rb').read()
app = bytearray(80); struct.pack_into('<I', app, 32, 0xABCD5432); app[48:48 + len(ver)] = ver.encode()
app += src + cmd.encode()
if mode == 'path':
    app += os.getcwd().encode()            # a build path that leaks into the image
open('build_c5/dposesp.bin', 'wb').write(app)
open('build_c5/dposesp.elf', 'wb').write(b'ELF' + src)
open('build_c5/dposesp.map', 'wb').write(b'map' + src)
open('build_c5/bootloader/bootloader.bin', 'wb').write(b'boot')
open('build_c5/partition_table/partition-table.bin', 'wb').write(b'part')
open('build_c5/ota_data_initial.bin', 'wb').write(b'ota')
open('sdkconfig.c5', 'w').write('x')
if mode == 'lock':
    open('dependencies.lock', 'a').write('# rewritten\n')
if mode == 'stray':
    open('main/generated.h', 'w').write('x')
if mode == 'env':
    open('env.txt', 'w').write(os.environ.get('LEAK_ME', 'clean'))
EOF
'''
LOCK = ('dependencies:\n  espressif/mdns:\n    component_hash: ' + 'ab' * 32 +
        '\n    source:\n      type: service\n    version: 1.15.1\n  idf:\n    version: 5.5.6\n')


@pytest.fixture
def stand(tmp_path):
    idf = tmp_path / 'idf'
    (idf / 'bin').mkdir(parents=True)
    (idf / 'version.txt').write_text(br.PINNED_IDF + '\n')
    (idf / 'export.sh').write_text('export PATH="%s/bin:$PATH"\nexport FAKE_MODE="$(cat %s/mode.state 2>/dev/null)"\n' % (idf, idf))
    (idf / 'bin' / 'idf.py').write_text(IDF_PY)
    (idf / 'bin' / 'riscv32-esp-elf-gcc').write_text('#!/bin/sh\necho "riscv32-esp-elf-gcc (stand-in) 14.2.0"\n')
    for f in (idf / 'bin').iterdir():
        f.chmod(0o755)
    repo = tmp_path / 'repo'
    esp = repo / 'mcpscope' / 'esp'
    (esp / 'main').mkdir(parents=True)
    (esp / 'CMakeLists.txt').write_text('set(PROJECT_VER "9.9.9")\n')
    (esp / 'main' / 'main.c').write_text('int app_main(void) { return 0; }\n')
    (esp / 'dependencies.lock').write_text(LOCK)

    def git(*a):
        subprocess.run(['git', '-C', str(repo), '-c', 'user.name=t', '-c', 'user.email=t@example.invalid'] + list(a),
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def commit():
        git('add', '-A')
        git('commit', '-q', '-m', 'c', '--allow-empty')

    subprocess.run(['git', 'init', '-q', str(repo)], check=True)
    commit()

    def build(n, mode='', extra=()):
        (idf / 'mode.state').write_text(mode)
        out = tmp_path / ('out%d' % n)
        rc = br.main(['--repo', str(repo), '--commit', 'HEAD', '--work', str(tmp_path / ('work%d' % n)),
                      '--out', str(out), '--idf', str(idf)] + list(extra))
        return rc, out

    class S:
        pass
    s = S()
    s.idf, s.repo, s.esp, s.commit, s.build, s.tmp = idf, repo, esp, commit, build, tmp_path
    return s


def test_equal_builds_write_the_record(stand, capsys):
    rc, out = stand.build(1)
    assert rc == 0
    rec = json.loads((out / 'release.json').read_text())
    assert sorted(rec['files']) == ['bootloader.bin', 'dposesp.bin', 'ota_data_initial.bin', 'partition-table.bin']
    assert rec['version'] == '9.9.9' and rec['esp_idf']['version'] == br.PINNED_IDF and rec['rehearsal'] is False
    assert rec['components']['mdns_component_hash'] == 'ab' * 32 and rec['build_command'] == br.BUILD_CMD
    assert len(rec['commit']) == 40 and rec['tools']['compiler'].startswith('riscv32-esp-elf-gcc')
    sums = dict(reversed(ln.split('  ')) for ln in (out / 'SHA256SUMS').read_text().splitlines())
    for name, facts in rec['files'].items():
        assert sums[name] == facts['sha256'] == br.sha256_file(str(out / name))


def test_a_difference_between_the_two_builds_blocks_the_release(stand, capsys):
    rc, out = stand.build(1, mode='path')
    assert rc == 1
    assert not out.exists() or not list(out.iterdir())
    assert 'dposesp.bin' in capsys.readouterr().err


@pytest.mark.parametrize('mode', ['lock', 'stray'])
def test_a_build_that_touches_the_source_is_refused(stand, mode):
    rc, out = stand.build(1, mode=mode)
    assert rc == 2 and not out.exists()


def test_the_working_copy_and_the_callers_environment_do_not_reach_the_build(stand, monkeypatch):
    (stand.esp / 'main' / 'main.c').write_text('int app_main(void) { return 1; } /* not committed */\n')
    (stand.esp / 'main' / 'untracked.h').write_text('x')
    monkeypatch.setenv('LEAK_ME', 'leaked')
    rc, out = stand.build(1, mode='env')
    assert rc == 2                                  # env.txt is a stray file: refused, and it shows the environment
    a = stand.tmp / 'work1' / 'a' / 'mcpscope' / 'esp'
    assert (a / 'env.txt').read_text() == 'clean'
    assert not (a / 'main' / 'untracked.h').exists()
    assert 'not committed' not in (a / 'main' / 'main.c').read_text()


def test_secrets_in_the_tree_are_refused(stand):
    (stand.esp / 'main' / 'secrets.h').write_text('#define X 1\n')
    stand.commit()
    assert stand.build(1)[0] == 2
    (stand.esp / 'main' / 'secrets.h').unlink()
    (stand.esp / 'main' / 'main.c').write_text('const char *p = SECRET_ADMIN_PASS;\n')
    stand.commit()
    assert stand.build(2)[0] == 2
    (stand.esp / 'main' / 'main.c').write_text('#include "secrets.h"\n')
    stand.commit()
    assert stand.build(3)[0] == 2
    rc, out = stand.build(4, extra=['--rehearsal'])      # a rehearsal says so and releases nothing
    assert rc == 0
    assert sorted(p.name for p in out.iterdir()) == ['REHEARSAL-release.json']
    rec = json.loads((out / 'REHEARSAL-release.json').read_text())
    assert rec['rehearsal'] is True and rec['rehearsal_waived']


def test_missing_lock_and_other_idf_version_are_refused(stand):
    (stand.idf / 'version.txt').write_text('v5.5.5\n')
    assert stand.build(1)[0] == 2
    (stand.idf / 'version.txt').write_text(br.PINNED_IDF + '\n')
    (stand.esp / 'dependencies.lock').unlink()
    stand.commit()
    assert stand.build(2)[0] == 2
    assert stand.build(3, extra=['--rehearsal'])[0] == 2    # a rehearsal does not waive the lock


def test_changed_idf_git_tree_is_refused(stand):
    idf = str(stand.idf)
    (stand.idf / 'version.txt').unlink()
    (stand.idf / 'comp.c').write_text('int a;\n')
    g = ['git', '-C', idf, '-c', 'user.name=t', '-c', 'user.email=t@example.invalid']
    subprocess.run(['git', 'init', '-q', idf], check=True)
    subprocess.run(g + ['add', '-A'], check=True)
    subprocess.run(g + ['commit', '-q', '-m', 'c'], check=True)
    subprocess.run(g + ['tag', '-a', br.PINNED_IDF, '-m', 't'], check=True)
    (stand.idf / 'stray.log').write_text('x')               # a log is recorded, not refused
    rc, out = stand.build(1)
    assert rc == 0
    rec = json.loads((out / 'release.json').read_text())
    assert 'stray.log' in rec['esp_idf']['untracked_files_not_build_inputs']
    assert rec['esp_idf']['version_source'] == 'git describe'
    (stand.idf / 'extra.h').write_text('x')                 # an untracked header is an input
    assert stand.build(2)[0] == 2
    (stand.idf / 'extra.h').unlink()
    (stand.idf / 'comp.c').write_text('int b;\n')           # a changed tracked file, version text still the same
    assert stand.build(3)[0] == 2
