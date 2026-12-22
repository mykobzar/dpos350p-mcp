"""L2-C rework 2 (review D-1): the question start (t_req — now of the command in proto_cmd) is later than now of the menu tick (taken before usb_service) by
1…2 ms — the question is not dropped as "no answer" in the first tick; the same for the loader update question (the same ldr_ask.c; in 2.1.2
the defect was in ldr_upd.c upd_tick)."""
import pytest
from conftest import M

NEW = M.make_image(30000, version=0x02000001, build='mcpscope-ldr1b')


@pytest.mark.parametrize('late', [1, 2, 50])
def test_loader_update_question_start_later_than_tick(dev, late):
    for st, _, text, _ in dev.write_file(M.LDR_NEW, NEW):
        assert st == M.OK, text
    dev.now += late
    st, out, text, det = dev.update()
    assert st == M.OK, (text, det)
    dev.now -= late
    dev.d.tick(dev.now, 0, (0, 0))
    s = dev.stat()
    assert s['state'] == M.UPD_WAIT and s['left'] == 60, s
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1                  # we answer the question
