"""P-8 merge B1+B3: the full GET_CAPS of the merged build fits into the answer buffer and is fully parsed by host/dpos2/mcp2/caps.py
(channels CH_SET/CH_GET/SETTINGS_GET and DESIGN_*)."""
import struct

import pytest

from mcpscope.tools.c1.scen import model as M
from host.dpos2.mcp2 import caps as C

FAST_UC = 0xF2FA
ARM = 0x0F50
MAX_RESP = 65536


@pytest.fixture(scope='module')
def exe():
    return M.build(family_build=FAST_UC)


def test_full_caps_fits_and_parses(exe):
    m = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    try:
        m.request(ARM, struct.pack('<I', FAST_UC))
        raw = m.request(0x0010)
        assert 0 < len(raw) < MAX_RESP                      # the whole answer, not truncated
        assert raw[-1:] == b'}'                              # JSON closed
        caps = C.parse_caps(raw)
        for n, code in (('CH_SET', 0x100), ('CH_GET', 0x101), ('SETTINGS_GET', 0x105),
                        ('DESIGN_GET', 0x40), ('DESIGN_LIST', 0x41), ('DESIGN_SWITCH', 0x42)):
            assert C.command(caps, n)['cmd'] == code, n
        assert caps['proto'] == '2.4'                 # P-10 Z1 (Ch-037)
    finally:
        m.close()
