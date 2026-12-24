import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import svlib  # noqa: E402
import layout  # noqa: E402


def pytest_configure(config):
    layout.pytest_configure(config)
    config.addinivalue_line('markers', 'slow: started first, each in another process')


@pytest.hookimpl(trylast=True)
def pytest_collection_modifyitems(items):
    """The pin gate runs take longest: far apart in the list, so that every one goes to another process at once."""
    slow = [i for i in items if i.get_closest_marker('slow')]
    rest = [i for i in items if not i.get_closest_marker('slow')]
    step = len(items) // (len(slow) or 1)
    for k, i in enumerate(slow):
        rest.insert(k * step, i)
    items[:] = rest


@pytest.fixture(scope='session')
def sv_so(tmp_path_factory):
    src = os.environ.get('SV_SRC', svlib.SRC)
    return svlib.once(tmp_path_factory, 'sv', lambda d: svlib.build(d, src))


@pytest.fixture()
def lib(sv_so, tmp_path):
    L = svlib.start(sv_so, tmp_path / 'sv_run.so')
    yield L
    L.t_dram_close()
