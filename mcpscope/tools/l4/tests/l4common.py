"""Shared test fixtures of L4-V."""
import os

from mcpscope.tools.l1 import fake_loader as F1
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l3 import fake_loader as F3
from mcpscope.tools.l3.tests import common as C3
from mcpscope.tools.l4 import fake_module as FM
from mcpscope.tools.l4 import wifi_link as W

PW = b'test-password-X9q'


def nosleep(dt):
    pass


def wifi(relay, password=PW, policy=True, **kw):
    kw.setdefault('sleep', nosleep)
    host, port = relay.host, relay.port
    link = W.WifiLink(host, port, bytearray(password), timeout=2.0, **kw)
    return W.WifiPolicy(link, sleep=nosleep) if policy else link


def relay3(fake, **kw):
    return FM.WifiRelay(fake, PW, sleep=nosleep, **kw).start()


class Clock:
    """One virtual clock for the PC side: sleep moves now; there is no real waiting in the tests."""

    def __init__(self):
        self.t = 0.0

    def sleep(self, dt):
        self.t += dt

    def __call__(self):
        return self.t
