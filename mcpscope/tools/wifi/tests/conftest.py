import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', '..'))
for p in (ROOT, os.path.join(ROOT, 'host')):
    if p not in sys.path:
        sys.path.insert(0, p)


import pytest as _pytest


@_pytest.hookimpl(trylast=True)
def pytest_configure(config):                     # as in tools/l4: loader models — inside --basetemp
    import os as _os
    if _os.environ.get('LDR_BUILD') or not config.option.basetemp:
        return
    f = getattr(config, '_tmp_path_factory', None)
    base = str(f.getbasetemp()) if f is not None else _os.path.abspath(_os.path.expanduser(str(config.option.basetemp)))
    _os.environ['LDR_BUILD'] = _os.path.join(base, 'ldr-build')
