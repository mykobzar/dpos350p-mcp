"""tools/make_stage0_iso.py: PASS only for the published result with the emulation really run; every refusal leaves no file.

The cases that need the official update file look for it at DPOS_STAGE0_STOCK or dpos350p/fw/DPOS350P-FNIRSI-2025619.iso
and are skipped without it (the file is not in the repository). The refusal cases need no FNIRSI file."""
import os
import shutil
import subprocess
import sys

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
TOOL = os.path.join(ROOT, 'tools', 'make_stage0_iso.py')
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import make_stage0_iso as M  # noqa: E402

STOCK = os.environ.get('DPOS_STAGE0_STOCK') or os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
need_stock = pytest.mark.skipif(not os.path.isfile(STOCK), reason='needs your own official update file: ' + STOCK)


def verdict(capsys):
    return capsys.readouterr().out.strip().splitlines()[-1]


def no_unicorn_env(tmp_path):
    """A Python in which `import unicorn` fails, whatever is installed."""
    shim = tmp_path / 'shim' / 'unicorn'
    shim.mkdir(parents=True)
    (shim / '__init__.py').write_text("raise ImportError(\"No module named 'unicorn'\")\n")
    env = dict(os.environ, PYTHONPATH=str(shim.parent), PYTHONDONTWRITEBYTECODE='1')
    env.pop('PYTEST_ADDOPTS', None)
    return env


@need_stock
def test_official_file_gives_the_published_result(tmp_path, capsys):
    out = tmp_path / 'out' / 'result.iso'
    assert M.main([STOCK, str(out)]) == 0
    assert verdict(capsys).startswith('PASS: ')
    assert M.sha256_of(str(out)) == M.PATCHED_SHA256
    assert [p.name for p in out.parent.iterdir()] == ['result.iso']         # no work folder left


@need_stock
def test_emulation_with_another_number_of_tests_is_a_failure(tmp_path, capsys, monkeypatch):
    """A run in which not every expected test ran and passed (skipped, deselected, not collected) is not a proof."""
    monkeypatch.setattr(M, 'EMU_TESTS', M.EMU_TESTS + 1)
    out = tmp_path / 'out' / 'result.iso'
    assert M.main([STOCK, str(out)]) == 1
    assert verdict(capsys).startswith('FAIL: the stage-0 emulation did not pass')
    assert not list(out.parent.iterdir())


def test_wrong_official_file_is_refused(tmp_path, capsys):
    wrong = tmp_path / 'wrong-input'
    wrong.write_bytes(b'DPOS350P' + bytes(948302))
    out = tmp_path / 'out' / 'result.iso'
    assert M.main([str(wrong), str(out)]) == 1
    assert verdict(capsys).startswith('FAIL: the official update file is not the expected file')
    assert not out.parent.exists()


def test_changed_stage0_code_is_refused(tmp_path, capsys, monkeypatch):
    stage0 = tmp_path / 'stage0'
    shutil.copytree(M.STAGE0_DIR, stage0)
    code = bytearray((stage0 / 'loader.bin').read_bytes())
    code[100] ^= 1
    (stage0 / 'loader.bin').write_bytes(code)
    monkeypatch.setattr(M, 'STAGE0_DIR', str(stage0))
    out = tmp_path / 'out' / 'result.iso'
    assert M.main([STOCK, str(out)]) == 1
    assert verdict(capsys).startswith('FAIL: the stage-0 code is not the expected file')
    assert not out.parent.exists()


def test_python_without_unicorn_is_refused(tmp_path):
    out = tmp_path / 'out' / 'result.iso'
    run = subprocess.run([sys.executable, TOOL, STOCK, str(out)], env=no_unicorn_env(tmp_path), cwd=ROOT,
                         capture_output=True, text=True, timeout=120)
    assert run.returncode == 1, run.stdout + run.stderr
    assert run.stdout.strip().splitlines()[-1].startswith('FAIL: this Python')
    assert 'unicorn' in run.stdout and not out.parent.exists()


def test_emulation_test_without_unicorn_fails_instead_of_being_skipped(tmp_path):
    run = subprocess.run([sys.executable, '-m', 'pytest', 'host/tests/test_stage0_emu.py', '-q', '-p', 'no:cacheprovider',
                          '--basetemp', str(tmp_path / 'pytest')], env=no_unicorn_env(tmp_path), cwd=ROOT,
                         capture_output=True, text=True, timeout=120)
    assert run.returncode not in (0, 5), run.stdout                         # 0 = passed, 5 = nothing ran
    assert 'error' in run.stdout and 'skipped' not in run.stdout and 'passed' not in run.stdout


def test_other_file_at_the_output_path_is_left_alone(tmp_path, capsys):
    """Arguments given in the wrong order must not cost the user the official file."""
    precious = tmp_path / 'precious-file'
    precious.write_bytes(b'not a result of this tool')
    assert M.main([STOCK, str(precious)]) == 1
    assert verdict(capsys).startswith('FAIL: the output path already holds another file')
    assert precious.read_bytes() == b'not a result of this tool'
