"""web/esp/index.html, the browser page that writes the ESP module firmware over the board's USB.

What is checked:
  - the data inside the page is the data tools/mk_esp_site.py generates now, and the generator refuses files that are
    not the released ones or that would touch the settings area;
  - the page can load nothing from another site;
  - the code of the page itself, run in a headless Chrome with a stand-in for the serial port, writes exactly the
    released files to exactly their places, keeps or erases the settings area as chosen, and writes nothing at all
    for another chip, a small flash memory, a file with a wrong sha256, no port and no Web Serial; a cable pulled
    in the middle is reported and never called a success.

The stand-in port is a model of the chip's side of the serial protocol (SLIP frames, the commands of the ROM loader
and of the flasher stub) with a flash memory behind it. No real port is opened and no network is used: every request
of the page is answered by the test. The browser cases need Chrome or Chromium (path in DPOS_CHROME, or found in
PATH) and are skipped without it.
"""
import hashlib
import json
import os
import re
import shutil
import sys
import time

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mk_esp_site  # noqa: E402
from test_web_patch_page import CHROME, Browser  # noqa: E402

WEB = os.path.join(ROOT, 'web', 'esp')
PAGE = os.path.join(WEB, 'index.html')
SITE = mk_esp_site.PAGE_URL
TABLE = mk_esp_site.table()
FILES = {f['name']: f for f in TABLE['files']}
FLASH = 8 * 1024 * 1024
KEEP = (TABLE['settings']['offset'], TABLE['settings']['size'])
OLD = 0x5A                                  # what the stand-in flash holds before the write
ID_8MB, ID_4MB = 0x1740C8, 0x1640C8         # JEDEC answers: the third byte is the size (0x17: 8 MB, 0x16: 4 MB)
CHIP_C5, CHIP_C6 = 23, 13                   # chip numbers the ROM loader reports
RUN_TIMEOUT_S = 120


def released(name):
    with open(os.path.join(mk_esp_site.ESP, name), 'rb') as f:
        return f.read()


# ---------------------------------------------------------------------------------------------------------------------
# Without a browser
# ---------------------------------------------------------------------------------------------------------------------

def test_page_data_is_what_the_generator_gives_now(capsys):
    assert mk_esp_site.main(['--check']) == 0, capsys.readouterr().out


def test_places_are_the_ones_of_the_release_build():
    """The four places, in the order of writing; none of them inside the settings area."""
    assert [(f['name'], f['offset']) for f in TABLE['files']] == [
        ('bootloader.bin', 0x2000), ('partition-table.bin', 0x8000), ('ota_data_initial.bin', 0xF000),
        ('dposesp.bin', 0x20000)]
    assert KEEP == (0x9000, 0x6000)
    assert TABLE['chip'] == 'ESP32-C5' and TABLE['flash_min_bytes'] == FLASH
    for f in TABLE['files']:
        assert hashlib.sha256(released(f['name'])).hexdigest() == f['sha256']


@pytest.fixture
def copy_of_release(tmp_path, monkeypatch):
    esp = tmp_path / 'release' / 'esp'
    shutil.copytree(mk_esp_site.ESP, esp)
    shutil.copy(mk_esp_site.SUMS, tmp_path / 'release' / 'SHA256SUMS')
    monkeypatch.setattr(mk_esp_site, 'ESP', str(esp))
    monkeypatch.setattr(mk_esp_site, 'SUMS', str(tmp_path / 'release' / 'SHA256SUMS'))
    return esp


def test_generator_refuses_a_file_that_is_not_the_released_one(copy_of_release):
    data = bytearray(released('dposesp.bin'))
    data[len(data) // 2] ^= 1
    (copy_of_release / 'dposesp.bin').write_bytes(data)
    with pytest.raises(mk_esp_site.Refusal, match='SHA256SUMS'):
        mk_esp_site.table()


@pytest.mark.parametrize('key, offset, words', [
    ('otadata', '0xe000', 'settings'),                      # the last piece of the partition "nvs"
    ('bootloader', '0x4000', 'overlap'),                    # would run into the partition table
    ('app', '0x7f0000', 'past 8 MB'),
])
def test_generator_refuses_a_place_that_would_destroy_something(copy_of_release, key, offset, words):
    path = copy_of_release / 'flasher_args.json'
    args = json.loads(path.read_text())
    old = args[key]['offset']
    args[key]['offset'] = offset
    args['flash_files'][offset] = args['flash_files'].pop(old)
    path.write_text(json.dumps(args))
    with pytest.raises(mk_esp_site.Refusal, match=words):
        mk_esp_site.table()


def test_page_can_reach_only_its_own_site():
    html = open(PAGE, encoding='utf-8').read()
    csp = re.search(r'http-equiv="Content-Security-Policy" content="([^"]+)"', html).group(1)
    rules = dict(r.strip().split(None, 1) for r in csp.split(';'))
    assert rules == {'default-src': "'none'", 'script-src': "'self' 'unsafe-inline'", 'style-src': "'unsafe-inline'",
                     'connect-src': "'self'", 'base-uri': "'none'", 'form-action': "'none'"}
    assert not re.search(r'<(link|img|iframe|object|embed|video|audio|source|form|base)\b', html, re.I)
    assert not re.search(r'<script[^>]*\bsrc\s*=', html, re.I)
    assert not re.search(r'@import|url\s*\(', re.search(r'<style>(.*?)</style>', html, re.S).group(1), re.I)
    for call in re.findall(r'\b(XMLHttpRequest|WebSocket|EventSource|sendBeacon|importScripts|Worker)\b', html):
        pytest.fail('the page uses ' + call)
    # Absolute addresses: the pages of the project, and the module's own setup address (a link, never a request).
    for url in set(re.findall(r'https?://[^\s"\'<>);]+', html)):
        assert url.startswith('https://github.com/mykobzar/dpos350p-mcp') or url in (
            TABLE['setup']['address'], 'http://dpos-esp-xxxx.local/'), url
    # The library itself asks for nothing: it has no request of its own and no code made from text.
    lib = open(os.path.join(WEB, 'esptool-js', 'bundle.js'), encoding='utf-8').read()
    assert not re.search(r'\bfetch\s*\(|XMLHttpRequest|WebSocket|\bimport\s*\(|\beval\s*\(|new Function\b', lib)


def test_library_is_the_recorded_one():
    lib = hashlib.sha256(open(os.path.join(WEB, 'esptool-js', 'bundle.js'), 'rb').read()).hexdigest()
    assert TABLE['library']['sha256'] == lib
    assert lib in open(os.path.join(WEB, 'esptool-js', 'SOURCE.md'), encoding='utf-8').read()
    third = open(os.path.join(ROOT, 'THIRD_PARTY.md'), encoding='utf-8').read()
    assert 'esptool-js' in third and TABLE['library']['version'] in third


# ---------------------------------------------------------------------------------------------------------------------
# In a headless Chrome with a stand-in serial port
# ---------------------------------------------------------------------------------------------------------------------

# The chip's side: SLIP frames in, answers out. Commands as in Espressif's "Serial Protocol" description; the status
# bytes are 4 for the ROM loader and 2 for the stub. `cfg` comes from the test.
FAKE_PORT = r"""
(() => {
const cfg = %s;
if (!cfg.serial) {
  Object.defineProperty(Navigator.prototype, 'serial', { get() { return undefined; }, configurable: true });
  return;
}
const S = window.__fake = { requested: [], opened: 0, closed: 0, ops: [], begins: [], md5: [], erasedAll: 0,
                            dataBlocks: 0, lost: false, signals: 0, flash: new Uint8Array(cfg.flashBytes).fill(cfg.old) };
const regs = new Map();
let rc = null, stub = false, cur = null, buf = [], inFrame = false, esc = false, chain = Promise.resolve();
const u32 = (d, i) => (d[i] | d[i + 1] << 8 | d[i + 2] << 16 | d[i + 3] << 24) >>> 0;
function slip(bytes) {
  const out = [0xC0];
  for (const b of bytes) { if (b === 0xC0) out.push(0xDB, 0xDC); else if (b === 0xDB) out.push(0xDB, 0xDD); else out.push(b); }
  out.push(0xC0);
  if (rc && !S.lost) rc.enqueue(new Uint8Array(out));
}
function resp(op, val, data, err) {
  const st = err ? [1, err] : [0, 0], body = [...(data || []), ...st, ...(stub ? [] : [0, 0])];
  slip([1, op, body.length & 255, body.length >> 8, val & 255, val >>> 8 & 255, val >>> 16 & 255, val >>> 24 & 255, ...body]);
}
async function digest(bytes) {
  return [...new Uint8Array(await crypto.subtle.digest('SHA-256', bytes))].map(b => b.toString(16).padStart(2, '0')).join('');
}
async function inflate(chunks) {
  const ds = new DecompressionStream('deflate'), w = ds.writable.getWriter();
  for (const c of chunks) w.write(c);
  w.close();
  return new Uint8Array(await new Response(ds.readable).arrayBuffer());
}
function lose() {
  S.lost = true;
  try { rc.error(new DOMException('The device has been lost.', 'NetworkError')); } catch (e) {}
}
async function handle(f) {
  if (f.length < 8 || f[0] !== 0) return;
  const op = f[1], chk = u32(f, 4), d = f.subarray(8);
  S.ops.push(op);
  switch (op) {
    case 0x08: for (let i = 0; i < 8; i++) resp(op, stub ? 0 : 0x20120707); break;
    case 0x14: { const info = new Uint8Array(20); info[12] = cfg.chipId; resp(op, 0, info); break; }
    case 0x0a: resp(op, regs.get(u32(d, 0)) || 0); break;
    case 0x09: {
      const addr = u32(d, 0), value = u32(d, 4);
      regs.set(addr, value);
      if (addr === 0x60003000 && (value & (1 << 18))) { regs.set(addr, 0); regs.set(0x60003058, cfg.flashId); }
      resp(op, 0); break;
    }
    case 0x05: case 0x07: case 0x0d: resp(op, 0); break;
    case 0x06: resp(op, 0); if (u32(d, 4) !== 0) { stub = true; slip([0x4F, 0x48, 0x41, 0x49]); } break;
    case 0xd0: if (!stub) { resp(op, 0, [], 5); break; } S.flash.fill(0xFF); S.erasedAll++; S.begins.push('erase-all'); resp(op, 0); break;
    case 0x10: {
      cur = { size: u32(d, 0), offset: u32(d, 12), chunks: [] };
      S.begins.push(cur.offset);
      S.flash.fill(0xFF, cur.offset, Math.ceil((cur.offset + cur.size) / 4096) * 4096);
      resp(op, 0); break;
    }
    case 0x11: {
      const data = d.subarray(16, 16 + u32(d, 0));
      let x = 0xEF; for (const b of data) x ^= b;
      if (!cur || x !== (chk & 255)) { resp(op, 0, [], 7); break; }
      cur.chunks.push(data.slice());
      if (cfg.dropAfterData && ++S.dataBlocks >= cfg.dropAfterData) { lose(); break; }
      resp(op, 0); break;
    }
    case 0x12: {
      const plain = await inflate(cur.chunks);
      if (plain.length !== cur.size) { resp(op, 0, [], 9); break; }
      S.flash.set(plain, cur.offset); cur = null;
      resp(op, 0); break;
    }
    case 0x13: {
      const addr = u32(d, 0), size = u32(d, 4), known = cfg.md5[await digest(S.flash.subarray(addr, addr + size))];
      S.md5.push([addr, size, !!known]);
      resp(op, 0, known ? known.match(/../g).map(h => parseInt(h, 16)) : new Array(16).fill(0)); break;
    }
    default: resp(op, 0, [], 5);
  }
}
function feed(chunk) {
  for (const b of chunk) {
    if (b === 0xC0) {
      if (inFrame && buf.length) { const f = new Uint8Array(buf); chain = chain.then(() => handle(f)); }
      buf = []; inFrame = true; esc = false;
    } else if (inFrame) {
      if (esc) { buf.push(b === 0xDC ? 0xC0 : 0xDB); esc = false; }
      else if (b === 0xDB) esc = true;
      else buf.push(b);
    }
  }
}
const port = {
  readable: null, writable: null,
  getInfo() { return { usbVendorId: 0x303a, usbProductId: 0x1001 }; },
  async open() {
    if (S.lost) throw new DOMException('Failed to open serial port.', 'NetworkError');
    S.opened++; stub = false; buf = []; inFrame = false;
    this.readable = new ReadableStream({ start(c) { rc = c; } });
    this.writable = new WritableStream({ write(chunk) {
      if (S.lost) throw new DOMException('The device has been lost.', 'NetworkError');
      feed(chunk);
    } });
  },
  async close() { S.closed++; this.readable = null; this.writable = null; },
  async setSignals() { S.signals++; },
  async getSignals() { return {}; },
  addEventListener() {}, removeEventListener() {},
};
S.summary = async () => {
  const part = async (a, n) => digest(S.flash.subarray(a, a + n));
  const all = (a, n, v) => S.flash.subarray(a, a + n).every(b => b === v);
  const out = { requested: S.requested, opened: S.opened, closed: S.closed, ops: [...new Set(S.ops)], begins: S.begins,
                md5: S.md5, erasedAll: S.erasedAll, dataBlocks: S.dataBlocks, signals: S.signals, files: {},
                keepOld: all(cfg.keep[0], cfg.keep[1], cfg.old), keepBlank: all(cfg.keep[0], cfg.keep[1], 0xFF),
                untouched: S.flash.every(b => b === cfg.old) };
  for (const [name, a, n] of cfg.files) out.files[name] = await part(a, n);
  return JSON.stringify(out);
};
const serial = {
  async requestPort(options) {
    S.requested.push(options || null);
    if (cfg.noPort) throw new DOMException('No port selected by the user.', 'NotFoundError');
    return port;
  },
  async getPorts() { return []; },
  addEventListener() {}, removeEventListener() {},
};
Object.defineProperty(Navigator.prototype, 'serial', { get() { return serial; }, configurable: true });
})();
"""

TYPES = {'.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.md': 'text/markdown', '.bin':
         'application/octet-stream'}


def padded(data):
    return data + b'\xff' * (-len(data) % 4)


class Bench:
    """One run of the page: the site, the stand-in port, the press of the button and what came of it."""

    def __init__(self, browser):
        self.b = browser
        self.script = None

    def run(self, erase=False, press=True, changed=None, missing=(), **cfg):
        b = self.b
        full = {'serial': True, 'chipId': CHIP_C5, 'flashId': ID_8MB, 'flashBytes': FLASH, 'old': OLD,
                'keep': list(KEEP), 'dropAfterData': 0, 'noPort': False,
                'files': [[f['name'], f['offset'], f['size']] for f in TABLE['files']],
                'md5': {hashlib.sha256(padded(released(n))).hexdigest(): hashlib.md5(padded(released(n))).hexdigest()
                        for n in FILES}}
        full.update(cfg)
        if self.script:
            b.call('Page.removeScriptToEvaluateOnNewDocument', identifier=self.script)
        self.script = b.call('Page.addScriptToEvaluateOnNewDocument', source=FAKE_PORT % json.dumps(full))['identifier']

        def answer(request):
            url = request['url']
            if not url.startswith(SITE):
                return None
            rel = url[len(SITE):].split('?')[0] or 'index.html'
            if rel in missing:
                return 404, b'not found', 'text/plain'
            if changed and rel in changed:
                data = changed[rel]
            elif rel.startswith('firmware/'):
                data = released(rel[len('firmware/'):])
            else:
                with open(os.path.join(WEB, rel), 'rb') as f:
                    data = f.read()
            return 200, data, TYPES[os.path.splitext(rel)[1]]

        b.requests, b.finished, b.answer = [], {}, answer
        b.call('Page.navigate', url=SITE)
        b.until(lambda: b.js('document.readyState === "complete" && !!document.getElementById("go")'), 'the page')
        if not press:
            return
        if erase:
            b.js('document.getElementById("mode-erase").click()')
        b.js('document.getElementById("go").click()', gesture=True)
        get = 'document.getElementById("write-status").getAttribute("data-state")'
        deadline = time.monotonic() + RUN_TIMEOUT_S
        while b.js(get) not in ('ok', 'refused') or b.js('document.getElementById("go").disabled'):
            assert time.monotonic() < deadline, 'the page did not finish: ' + self.text()
            try:
                b.read(time.monotonic() + 0.2)
            except AssertionError:
                pass
        return b.js(get), self.text()

    def text(self):
        return self.b.js('document.getElementById("write-status").textContent + " | " + '
                         'document.getElementById("log").textContent.slice(-400)')

    def port(self):
        r = self.b.call('Runtime.evaluate', expression='window.__fake.summary()', awaitPromise=True, returnByValue=True)
        assert 'exceptionDetails' not in r, r
        return json.loads(r['result']['value'])

    def urls(self):
        return [r['url'] for r in self.b.http_requests()]


@pytest.fixture(scope='module')
def bench(tmp_path_factory):
    if not CHROME:
        pytest.skip('needs Chrome or Chromium (set DPOS_CHROME to its path)')
    b = Browser(tmp_path_factory.mktemp('chrome-profile'), tmp_path_factory.mktemp('downloads'))
    yield Bench(b)
    b.close()


WRITES = {0x10, 0x11, 0x12, 0xd0, 0x02, 0x03, 0x04}         # every command that erases or writes flash


@pytest.mark.parametrize('erase', [False, True])
def test_released_files_land_at_their_places(bench, erase):
    state, text = bench.run(erase=erase)
    assert state == 'ok', text
    assert 'firmware %s is written and checked' % TABLE['version'] in text
    p = bench.port()
    for f in TABLE['files']:                                # byte for byte the released files
        assert p['files'][f['name']] == f['sha256'], f['name']
    places = [f['offset'] for f in TABLE['files']]
    assert p['begins'] == (['erase-all'] if erase else []) + places
    assert p['md5'] == [[f['offset'], len(padded(released(f['name']))), True] for f in TABLE['files']]
    assert p['erasedAll'] == (1 if erase else 0)
    assert p['keepBlank' if erase else 'keepOld']           # the settings: erased only when asked for
    assert p['opened'] == 1 and p['closed'] == 1            # the port is given back
    assert p['requested'] == [{'filters': [{'usbVendorId': 0x303a}]}]
    assert all(u.startswith(SITE) for u in bench.urls())    # nothing but this site was asked for anything


@pytest.mark.parametrize('erase', [False, True])
@pytest.mark.parametrize('cfg, words', [
    ({'chipId': CHIP_C6}, 'the chip is ESP32-C6'),
    ({'flashId': ID_4MB}, 'flash memory of this board is 4MB'),
    ({'flashId': 0xFFFFFF}, 'of unknown size'),
])
def test_another_board_gets_nothing_written(bench, erase, cfg, words):
    state, text = bench.run(erase=erase, **cfg)
    assert state == 'refused' and words in text and 'Nothing was written' in text, text
    p = bench.port()
    assert not WRITES & set(p['ops']), p['ops']
    assert p['untouched'] and p['begins'] == [] and p['erasedAll'] == 0
    assert p['closed'] == 1


def one_bit_off(name):
    data = bytearray(released(name))
    data[len(data) // 3] ^= 0x10
    return bytes(data)


@pytest.mark.parametrize('erase', [False, True])
@pytest.mark.parametrize('how', ['app', 'bootloader', 'short', 'library', 'missing'])
def test_a_file_that_is_not_the_published_one_stops_before_the_port(bench, erase, how):
    lib = open(os.path.join(WEB, 'esptool-js', 'bundle.js'), 'rb').read()
    changed, missing = {
        'app': ({'firmware/dposesp.bin': one_bit_off('dposesp.bin')}, ()),
        'bootloader': ({'firmware/bootloader.bin': one_bit_off('bootloader.bin')}, ()),
        'short': ({'firmware/dposesp.bin': released('dposesp.bin')[:-4096]}, ()),
        'library': ({'esptool-js/bundle.js': lib + b'\n// one more line'}, ()),
        'missing': (None, ('firmware/partition-table.bin',)),
    }[how]
    state, text = bench.run(erase=erase, changed=changed, missing=missing)
    assert state == 'refused' and 'Nothing was sent to the board' in text, text
    assert ('could not be downloaded' if how == 'missing' else 'is not the published one') in text
    p = bench.port()
    assert p['opened'] == 0 and p['ops'] == [] and p['signals'] == 0 and p['untouched']


@pytest.mark.parametrize('erase', [False, True])
def test_a_pulled_cable_is_reported_and_is_no_success(bench, erase):
    state, text = bench.run(erase=erase, dropAfterData=3)
    assert state == 'refused' and 'did not finish' in text and 'incomplete firmware' in text, text
    assert 'Done' not in text
    assert bench.b.js('document.getElementById("bar").hidden') is True
    assert bench.port()['dataBlocks'] == 3


def test_no_port_chosen_does_nothing(bench):
    state, text = bench.run(noPort=True)
    assert state == 'refused' and 'No port was chosen' in text, text
    p = bench.port()
    assert p['opened'] == 0 and p['ops'] == []
    assert bench.urls() == [SITE]                           # not even the files were asked for


def test_browser_without_web_serial_is_told_so(bench):
    bench.run(press=False, serial=False)
    js = bench.b.js
    assert js('document.getElementById("browser-status").hidden') is False
    assert js('document.getElementById("go").disabled') is True
    assert 'Chrome, Edge or Opera' in js('document.getElementById("browser-status").textContent')
    assert 'esptool --chip esp32c5 write-flash 0x2000 bootloader.bin 0x8000 partition-table.bin 0xf000 ' \
           'ota_data_initial.bin 0x20000 dposesp.bin' in js('document.getElementById("cmd-write").textContent')
    assert bench.urls() == [SITE]
