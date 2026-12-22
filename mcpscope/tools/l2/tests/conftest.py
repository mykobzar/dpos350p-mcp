import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', '..'))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)


import pytest as _pytest


@_pytest.hookimpl(trylast=True)                  # after tmpdir: config._tmp_path_factory already exists
def pytest_configure(config):
    """Fix 1 of L2-S (review N-6): the loader models are built inside --basetemp (not in the shared ~/dpos-data/scratch/mcpscope/ldr-build-…),
    unless LDR_BUILD is set explicitly. The --basetemp folder is created at once (pytest cleans it on first access)."""
    import os as _os
    if _os.environ.get('LDR_BUILD') or not config.option.basetemp:
        return
    f = getattr(config, '_tmp_path_factory', None)
    base = str(f.getbasetemp()) if f is not None else _os.path.abspath(_os.path.expanduser(str(config.option.basetemp)))
    _os.environ['LDR_BUILD'] = _os.path.join(base, 'ldr-build')
