"""For a run from this folder or above it: app/tests/layout.py must act in the first process, before the parallel ones are started."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'app', 'tests'))
from layout import pytest_configure  # noqa: E402,F401  (a hook of pytest)
