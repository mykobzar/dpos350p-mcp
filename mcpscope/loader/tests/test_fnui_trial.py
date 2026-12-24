"""Style kit in the loader: the copy of the composed strips into the frame buffer never writes outside it."""
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host"))
import fnui_shot  # noqa: E402


def test_send_is_clipped(tmp_path):
    r = subprocess.run([fnui_shot.build(str(tmp_path)), "clip"], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout
