"""Loader 2.5.0: `start` of a stock-patch folder (APP_LIST flag 0x10). The variant start ends the loader:
the link is lost — the tool reports that as the expected outcome, not as "the app did not answer"; a refusal seen in GET_STATUS
is still a refusal; a design kind is refused before anything is sent."""
import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import applist as AL
from mcpscope.tools.wifi import cmds as K

from .fakes import Rig, W1Loader

VARIANT = AL.Item('Factory 2025619', '/apps/STOCK', 0, 0, True, 'Clean factory firmware from RAM.', '2025619', (), '',
                  AL.F_STOCK_PATCH)


class VariantLoader(W1Loader):
    """APP_LIST has one stock-patch folder; after an accepted APP_START the loader is gone (every request: link lost)."""

    def __init__(self, refuse=None, **kw):
        super().__init__(**kw)
        self.refuse, self.gone = refuse, False

    def request(self, cmd, payload=b'', timeout=None):
        if self.gone:
            raise L.LinkLost('loader gone (variant started)')
        if cmd == AL.APP_LIST:
            return AL.pack([AL.Item('Standard', '', 0, flags=1), VARIANT])
        if cmd == 0x0511 and payload == b'STOCK\0':
            self.started_cmds.append(payload)
            if self.refuse:
                self.status_detail, self.status_text = self.refuse
            else:
                self.gone = True
            return b''
        return super().request(cmd, payload, timeout)


@pytest.fixture
def rig():
    made = []

    def mk(**kw):
        r = Rig(**kw)
        made.append(r)
        return r
    yield mk
    for r in made:
        r.close()


def test_variant_start_link_lost_is_expected(rig):
    r = rig(loader=VariantLoader())
    assert r.run(['start', 'STOCK']) == K.OK
    assert K.VARIANT_GONE in r.text() and 'did not answer' not in r.text()


def test_variant_start_refusal_is_reported(rig):
    r = rig(loader=VariantLoader(refuse=(18, 'installed program is not the base this variant was built for')))
    assert r.run(['start', 'STOCK']) == K.REFUSED
    assert 'AL_SP_BASE' in r.text()


def test_variant_with_design_kind_sends_nothing(rig):
    ld = VariantLoader()
    r = rig(loader=ld)
    assert r.run(['start', 'STOCK', '--design', 'FAST']) == K.REFUSED
    assert ld.started_cmds == [] and 'no FPGA designs' in r.text()
