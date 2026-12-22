"""Review of L2-G: real loader + ESP module 0.14.2: no frames 11 (NVS), no op 2/3/5; ESP module in FAILED before the probe; flag lost."""
import pytest
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2.tests.test_vs_real_loader import run_ctl, mrig, base_image, untouched, DropLink, EM, I, settle_idle  # noqa: F401


def no_nvs_no_op5(d):
    return all(d.mod(EM.S_OP11 + i) == 0 for i in (1, 2, 3)) and d.mod(EM.S_OP10 + 5) == 0


def test_real_no_nvs_frames(mrig, tmp_path):
    rc, link, text = run_ctl(mrig, tmp_path, 'probe')
    assert rc == 0 and no_nvs_no_op5(mrig) and untouched(mrig)


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_real_drop_no_nvs(mrig, tmp_path, mode):
    d = mrig
    for k in range(1, 12):
        d.mod_reset(b'0.14.2', 900000, 0x12345678)
        d.counts_reset()
        rc, link, text = run_ctl(d, tmp_path / ('k%d' % k), 'probe', link=DropLink(d, (k, mode), False))
        assert rc in (0, 1, 2) and no_nvs_no_op5(d) and untouched(d), (k, text)


def test_real_flag_lost(mrig, tmp_path, monkeypatch):
    orig = P.pack_fw_begin
    monkeypatch.setattr(P, 'pack_fw_begin', lambda ln, crc, fl=0, ver='': orig(ln, crc, 0, ver))
    rc, link, text = run_ctl(mrig, tmp_path, 'probe')
    assert rc == 1, text
    assert P.ESP_FW_DATA not in {c for c, _, _ in link.calls}
    assert mrig.mod(EM.S_K9) == 0 and mrig.mod(EM.S_STATE) == EM.MS_IDLE and untouched(mrig)
