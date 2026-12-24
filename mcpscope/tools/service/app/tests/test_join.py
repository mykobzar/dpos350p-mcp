"""One restore through everything: fingers on the screen, sv_app.c, calrestore.c, nor_wr.c, bkdisk.c, FatFs, the models of the flash
and the disk.  It shows that the parts fit; their failures are tested apart (test_level4.py, test_calrestore.py)."""
import glob
import os

import pytest

import svlib as S
import test_calrestore as TC
import wrlib as W
from test_calrestore import card, fsm  # noqa: F401  (fixtures)
from test_service import APP, B, key_at

CAL_PAGE, EXIT_PAGE = 4, 6
RESTORE, NEXT, HOLD, BIG = (765, 196), (877, 130), (510, 322), (510, 258)


@pytest.fixture(scope='module', params=[3, 4])
def join_so(request, tmp_path_factory):
    level = request.param

    def make(d):
        (d / 'k').mkdir()
        for f in ('bootinfo.h', 'proto.h'):
            (d / 'k' / f).write_bytes(B.core_file('core/' + f))
        kit = sorted(glob.glob(os.path.join(APP, 'fnui/src/*.c')) + glob.glob(os.path.join(APP, 'fnui/fonts/*.c')))
        return W.build(d, [os.path.join(S.SRC, 'sv_app.c'), os.path.join(S.SRC, 'service_ui.c'), os.path.join(S.HERE, 'host', 'emu_join.c'),
                           '-DFN_LEVEL=3', '-DSV_LEVEL=%d' % level, '-I' + os.path.join(APP, 'fnui/include'), '-I' + os.path.join(APP, 'fnui/fonts'),
                           '-I' + str(d / 'k')] + kit, 'join.so')
    return S.once(tmp_path_factory, 'join%d' % level, make), level


def test_restore_by_touch(join_so, card, fsm, tmp_path):         # noqa: F811
    so, level = join_so
    r = W.Rig(so, tmp_path, card, TC.FLASH)
    L = r.L
    try:
        L.t_esp(0, 1)                                            # no Wi-Fi module
        img, chunk = L.mem_alloc(0x300000, 4096), L.mem_alloc(65536, 64)
        L.j_start.argtypes = [TC.C.c_void_p, TC.C.c_uint32, TC.C.c_void_p, TC.C.c_void_p]
        L.j_start(img, 0x300000, chunk, r.keep[0])

        def run(until, limit=20000):
            for n in range(limit):
                if until():
                    return n
                L.j_step()
                L.t_time(1000)
            raise AssertionError((L.j_state(), L.j_err(), L.j_job()))

        def tap(xy, ms=50):
            L.j_touch(1, *xy)
            t = L.time_us()
            run(lambda: (L.time_us() - t) & 0xFFFFFFFF > ms * 1000)
            L.j_touch(0, *xy)
            L.j_step()
        run(lambda: L.j_job() == 0 and L.time_us() > 100000)
        tap(key_at(level, CAL_PAGE))
        run(L.j_ready)
        assert L.j_files() == 1 and L.j_warn(0) == 1             # the random flash holds no firmware: the warning is on
        tap(RESTORE)
        tap(NEXT)
        assert L.j_state() == CAL_PAGE * 100 + 4                 # CL_ASK
        tap(HOLD, 300)
        assert r.flash() == TC.FLASH and L.j_state() == CAL_PAGE * 100 + 4
        tap(HOLD, 1100)
        run(L.j_writing)
        run(lambda: L.j_state() != CAL_PAGE * 100 + 6)           # CL_WRITE
        assert L.j_state() == CAL_PAGE * 100 + 7, L.j_err()      # CL_DONE
        assert r.flash() == TC.WANT
        TC.outside_same(r.flash())
        bus = S.spi_stats(L)
        assert bus['viol'] == bus['contention'] == bus['too_fast'] == 0
        assert S.opcodes(L) <= {0x02, 0x03, 0x05, 0x06, 0x20, 0x5A, 0x9F}
        tap(BIG)
        assert L.j_acts(1) == 1 and L.j_acts(2) == 0
    finally:
        r.close()
