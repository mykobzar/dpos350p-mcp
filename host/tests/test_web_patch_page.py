"""web/index.html, the browser page that makes the patched update file.

What is checked:
  - the patch data inside the page is the data tools/mk_patch_table.py generates now;
  - the page can load nothing from the network, and the only request it can make is the download of the official
    archive; the one link that is not a page of the project is the starter pack, at its published address;
  - the code of the page itself, run in a headless Chrome, gives byte for byte the file tools/mkpatch.py gives, and
    gives no file at all for every wrong input and every failed download.

The browser cases need Chrome or Chromium (path in DPOS_CHROME, or found in PATH) and are skipped without it. They use
no network: the download of the archive is answered by the test. The cases that need the official update file look
for it at DPOS_STAGE0_STOCK or dpos350p/fw/DPOS350P-FNIRSI-2025619.iso and are skipped without it (the file is not in
the repository; archives are built on the fly).
"""
import base64
import contextlib
import fcntl
import hashlib
import io
import json
import os
import re
import select
import shutil
import subprocess
import sys
import time
import zipfile

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import make_stage0_iso  # noqa: E402
import mk_patch_table  # noqa: E402
import mk_starter_pack  # noqa: E402
import mkpatch  # noqa: E402

PAGE = os.path.join(ROOT, 'web', 'index.html')
PAGE_URL = 'file://' + PAGE
ARCHIVE_URL = mk_patch_table.ARCHIVE_URL
STOCK = os.environ.get('DPOS_STAGE0_STOCK') or os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
need_stock = pytest.mark.skipif(not os.path.isfile(STOCK), reason='needs your own official update file: ' + STOCK)
CHROME = os.environ.get('DPOS_CHROME') or next(
    (p for p in map(shutil.which, ('google-chrome', 'chromium', 'chromium-browser', 'chrome')) if p), None)
STEP_TIMEOUT_S = 30


# ---------------------------------------------------------------------------------------------------------------------
# Without a browser
# ---------------------------------------------------------------------------------------------------------------------

def test_page_data_is_what_the_generator_gives_now(capsys):
    assert mk_patch_table.main(['--check']) == 0, capsys.readouterr().out


def test_page_can_reach_only_the_official_archive():
    """Nothing is loaded from elsewhere; the one address the script may contact is the archive; the rest are links."""
    html = open(PAGE, encoding='utf-8').read()
    host = re.match(r'https://[^/]+', ARCHIVE_URL).group(0)
    csp = re.search(r'http-equiv="Content-Security-Policy" content="([^"]+)"', html).group(1)
    rules = dict(r.strip().split(None, 1) for r in csp.split(';'))
    assert rules['default-src'] == "'none'"
    assert rules['connect-src'] == host                     # one host, https only
    assert rules['script-src'] == "'unsafe-inline'" and rules['style-src'] == "'unsafe-inline'"
    assert set(rules) == {'default-src', 'script-src', 'style-src', 'connect-src', 'base-uri', 'form-action'}

    # Every element that would load something is absent; scripts and styles are inline.
    assert not re.search(r'<(link|img|iframe|object|embed|video|audio|source|form|base)\b', html, re.I)
    assert not re.search(r'<script[^>]*\bsrc\s*=', html, re.I)
    assert not re.search(r'@import|url\s*\(', re.search(r'<style>(.*?)</style>', html, re.S).group(1), re.I)
    for call in re.findall(r'\b(XMLHttpRequest|WebSocket|EventSource|sendBeacon|importScripts|Worker)\b', html):
        pytest.fail('the page uses ' + call)
    assert len(re.findall(r'\bfetch\s*\(', html)) == 1      # the archive download, checked in the browser cases

    # Addresses in the text: the archive (in the generated data), plain links to the project's pages, and one link
    # to the starter pack next to the published page. The link is absolute, so a saved copy of the page leads there too.
    links = set(re.findall(r'<a\s[^>]*href="(https?://[^"]+)"', html))
    assert mk_starter_pack.URL in links
    apps_page = mk_starter_pack.PAGE_URL + 'apps/'              # the page "Add a program", next to this one
    assert apps_page in links
    assert all(u.startswith('https://github.com/mykobzar/dpos350p-mcp') for u in links - {mk_starter_pack.URL, apps_page})
    assert len(re.findall(r'<a\s', html)) == len(re.findall(r'<a\s[^>]*(href="https://|id="make-download")', html))
    assert re.search(r'<a [^>]*href="%s"[^>]*>Download %s</a>' % (re.escape(mk_starter_pack.URL),
                                                                 re.escape(mk_starter_pack.NAME)), html)
    others = set(re.findall(r'https?://[^\s"\'<>);]+', html)) - links
    assert others == {ARCHIVE_URL, host}


# ---------------------------------------------------------------------------------------------------------------------
# In a headless Chrome, driven through the DevTools pipe (no extra package needed)
# ---------------------------------------------------------------------------------------------------------------------

class Browser:
    """One headless Chrome with one tab. Every http(s) request of the tab is answered by `self.answer`."""

    def __init__(self, profile, downloads):
        to_r, to_w = os.pipe()          # commands to Chrome (it reads them on fd 3)
        from_r, from_w = os.pipe()      # answers and events from Chrome (it writes them on fd 4)

        def child_fds():
            a = fcntl.fcntl(to_r, fcntl.F_DUPFD, 10)
            b = fcntl.fcntl(from_w, fcntl.F_DUPFD, 10)
            os.dup2(a, 3)
            os.dup2(b, 4)

        self.proc = subprocess.Popen(
            [CHROME, '--headless=new', '--remote-debugging-pipe', '--user-data-dir=' + str(profile), '--no-first-run',
             '--no-default-browser-check', '--disable-gpu', '--disable-background-networking', '--disable-sync',
             '--disable-component-update', '--disable-default-apps', '--disable-extensions', 'about:blank'],
            preexec_fn=child_fds, pass_fds=(3, 4), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.close(to_r)
        os.close(from_w)
        self.w, self.r, self.buf, self.next_id = to_w, from_r, b'', 0
        self.downloads = str(downloads)
        self.requests, self.finished, self.answer, self.session = [], {}, None, None
        self.call('Browser.setDownloadBehavior', browser=True, behavior='allow', downloadPath=self.downloads,
                  eventsEnabled=True)
        target = self.call('Target.createTarget', browser=True, url='about:blank')['targetId']
        self.session = self.call('Target.attachToTarget', browser=True, targetId=target, flatten=True)['sessionId']
        for domain in ('Page', 'Network', 'Runtime'):
            self.call(domain + '.enable')
        self.call('Fetch.enable', patterns=[{'urlPattern': 'http://*'}, {'urlPattern': 'https://*'}])

    def close(self):
        with contextlib.suppress(Exception):
            self.send('Browser.close', browser=True)
        try:
            self.proc.wait(10)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        os.close(self.w)
        os.close(self.r)

    def send(self, method, browser=False, **params):
        self.next_id += 1
        msg = {'id': self.next_id, 'method': method, 'params': params}
        if not browser and self.session:
            msg['sessionId'] = self.session
        os.write(self.w, json.dumps(msg).encode() + b'\0')
        return self.next_id

    def read(self, deadline):
        """The next message from Chrome, with the tab's requests recorded and answered on the way."""
        while b'\0' not in self.buf:
            assert time.monotonic() < deadline, 'Chrome did not answer in time'
            if select.select([self.r], [], [], 0.2)[0]:
                chunk = os.read(self.r, 1 << 20)
                assert chunk, 'Chrome went away'
                self.buf += chunk
        raw, self.buf = self.buf.split(b'\0', 1)
        msg = json.loads(raw)
        method, p = msg.get('method'), msg.get('params', {})
        if method == 'Network.requestWillBeSent' and not p['request']['url'].startswith(('data:', 'blob:', 'about:')):
            self.requests.append(p['request'])
        elif method == 'Fetch.requestPaused':
            reply = self.answer(p['request']) if self.answer else None
            if reply is None:                                               # nothing may leave the test
                self.send('Fetch.failRequest', requestId=p['requestId'], errorReason='BlockedByClient')
            elif isinstance(reply, str):                                    # a network failure of that kind
                self.send('Fetch.failRequest', requestId=p['requestId'], errorReason=reply)
            else:
                status, body = reply[:2]                                    # an optional third item: the type
                self.send('Fetch.fulfillRequest', requestId=p['requestId'], responseCode=status,
                          responseHeaders=[{'name': 'Access-Control-Allow-Origin', 'value': '*'},
                                           {'name': 'Content-Type',
                                            'value': reply[2] if len(reply) > 2 else 'application/zip'}],
                          body=base64.b64encode(body).decode())
        elif method == 'Browser.downloadWillBegin':
            self.finished[p['guid']] = {'name': p['suggestedFilename'], 'state': 'inProgress'}
        elif method == 'Browser.downloadProgress':
            self.finished.setdefault(p['guid'], {})['state'] = p['state']
        return msg

    def call(self, method, browser=False, **params):
        want, deadline = self.send(method, browser=browser, **params), time.monotonic() + STEP_TIMEOUT_S
        while True:
            msg = self.read(deadline)
            if msg.get('id') == want:
                assert 'error' not in msg, (method, msg['error'])
                return msg.get('result', {})

    def until(self, done, what):
        deadline = time.monotonic() + STEP_TIMEOUT_S
        while True:
            got = done()
            if got:
                return got
            try:
                self.read(time.monotonic() + 0.1)
            except AssertionError:
                assert time.monotonic() < deadline, 'timed out waiting for ' + what

    def js(self, expression, gesture=False):
        r = self.call('Runtime.evaluate', expression=expression, returnByValue=True, userGesture=gesture)
        assert 'exceptionDetails' not in r, r
        return r['result'].get('value')

    # ---- the page
    def open(self, answer=None):
        self.requests, self.finished, self.answer = [], {}, answer
        for name in os.listdir(self.downloads):
            os.remove(os.path.join(self.downloads, name))
        self.call('Page.navigate', url=PAGE_URL)
        self.until(lambda: self.js('document.readyState === "complete" && !!document.getElementById("make-get")'),
                   'the page')

    def state(self, box):
        """(state, text) of a status box once the page is done with the file."""
        get = 'document.getElementById("%s").getAttribute("data-state")' % box
        state = self.until(lambda: (lambda s: s if s not in ('working', 'idle') else None)(self.js(get)), box)
        return state, self.js('document.getElementById("%s").textContent' % box)

    def choose(self, input_id, path):
        self.js('document.getElementById("%s").setAttribute("data-state", "idle")' % input_id.replace('file', 'status'))
        root = self.call('DOM.getDocument')['root']['nodeId']
        node = self.call('DOM.querySelector', nodeId=root, selector='#' + input_id)['nodeId']
        self.call('DOM.setFileInputFiles', nodeId=node, files=[str(path)])

    def make_from(self, path):
        self.choose('make-file', path)
        return self.state('make-status')

    def press_get(self):
        self.js('document.getElementById("make-status").setAttribute("data-state", "idle")')
        self.js('document.getElementById("make-get").click()', gesture=True)
        return self.state('make-status')

    def offered(self):
        """True if the page offers a download."""
        return self.js('(function(){var a=document.getElementById("make-download");'
                       'return !a.hidden || a.hasAttribute("href") || a.hasAttribute("download");})()')

    def download(self):
        """Press the download button; return (file name, bytes)."""
        assert self.js('(function(){var a=document.getElementById("make-download");'
                       'return !a.hidden && a.href.indexOf("blob:") === 0;})()')
        self.js('document.getElementById("make-download").click()', gesture=True)
        done = self.until(lambda: [d for d in self.finished.values() if d.get('state') == 'completed'], 'the download')
        assert len(self.finished) == 1
        name = done[0]['name']
        with open(os.path.join(self.downloads, name), 'rb') as f:
            return name, f.read()

    def http_requests(self):
        return [r for r in self.requests if r['url'].startswith('http')]


@pytest.fixture(scope='module')
def browser(tmp_path_factory):
    if not CHROME:
        pytest.skip('needs Chrome or Chromium (set DPOS_CHROME to its path)')
    b = Browser(tmp_path_factory.mktemp('chrome-profile'), tmp_path_factory.mktemp('downloads'))
    yield b
    b.close()


@pytest.fixture(scope='module')
def stock():
    return open(STOCK, 'rb').read()


@pytest.fixture(scope='module')
def patched(tmp_path_factory):
    """The reference: what tools/mkpatch.py makes of the official file."""
    out = tmp_path_factory.mktemp('mkpatch') / 'reference.iso'
    with contextlib.redirect_stdout(io.StringIO()):
        mkpatch.main(STOCK, mk_patch_table.LOADER, str(out))
    data = out.read_bytes()
    assert hashlib.sha256(data).hexdigest() == make_stage0_iso.PATCHED_SHA256
    return data


def zip_of(files, method=zipfile.ZIP_DEFLATED):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', method) as z:
        for name, data in files:
            z.writestr(name, data)
    return buf.getvalue()


def put(tmp_path, name, data):
    path = tmp_path / name
    path.write_bytes(data)
    return path


OTHER_ISO = b'DPOS350P' + bytes(range(256)) * 400          # looks like an update file, is not the official one


@need_stock
def test_official_file_gives_exactly_the_mkpatch_result(browser, patched):
    browser.open()
    state, text = browser.make_from(STOCK)
    assert state == 'ok', text
    assert make_stage0_iso.PATCHED_SHA256 in text
    name, data = browser.download()
    assert name == 'DPOS350P-MCP.iso'
    assert data == patched
    assert browser.http_requests() == []                    # a chosen file causes no request at all


@need_stock
@pytest.mark.parametrize('method', [zipfile.ZIP_DEFLATED, zipfile.ZIP_STORED])
def test_official_archive_from_disk_gives_the_same_result(browser, patched, stock, tmp_path, method):
    """The update file is found by its content: other names, other files around it, another packing."""
    archive = zip_of([('readme.txt', b'hello'), ('old/DPOS350P-other.iso', OTHER_ISO),
                      ('firmware/renamed.ISO', stock)], method)
    browser.open()
    state, text = browser.make_from(put(tmp_path, 'any-name.zip', archive))
    assert state == 'ok', text
    assert browser.download() == ('DPOS350P-MCP.iso', patched)
    assert browser.http_requests() == []


def refused_inputs(stock, patched):
    """name -> (bytes, words the refusal must contain)"""
    cases = {
        'foreign.iso': (OTHER_ISO, 'not the official update file'),
        'empty.iso': (b'', 'empty'),
        'loader.bin': (open(mk_patch_table.LOADER, 'rb').read(), 'release/stage0/loader.bin'),
        'no-iso.zip': (zip_of([('readme.txt', b'hello')]), 'holds no update file'),
        'other-iso.zip': (zip_of([('DPOS350P-FNIRSI-2025619.iso', OTHER_ISO)]), 'another version'),
        'cut.zip': (zip_of([('a.iso', OTHER_ISO)])[:-30], 'damaged or incomplete'),
        'broken-data.zip': (broken_zip(), 'cannot be unpacked'),
        'lying-size.zip': (lying_zip(), 'cannot be unpacked'),
        'huge.bin': (bytes(17 * 1024 * 1024), 'too large'),
    }
    if stock is not None:
        one_bit = bytearray(stock)
        one_bit[len(stock) // 2] ^= 1
        cases.update({
            'cut-short.iso': (stock[:-1], 'not the official update file'),
            'one-byte-changed.iso': (bytes(one_bit), 'not the official update file'),
            'already-patched.iso': (patched, 'already the patched update file'),
            'patched-in-archive.zip': (zip_of([('DPOS350P-MCP.iso', patched)]), 'another version'),
            'one-byte-changed.zip': (zip_of([('DPOS350P-FNIRSI-2025619.iso', bytes(one_bit))]), 'another version'),
        })
    return cases


def broken_zip():
    """A deflate stream that is damaged in the middle."""
    data = bytearray(zip_of([('a.iso', os.urandom(4000) + OTHER_ISO)]))
    start = 30 + len('a.iso')
    data[start + 2000:start + 2400] = bytes(400)
    return bytes(data)


def lying_zip():
    """The list of files states a smaller size than the data unpacks to: unpacking must stop, not grow."""
    data = bytearray(zip_of([('a.iso', OTHER_ISO)]))
    cd = data.rfind(b'PK\x01\x02')
    data[cd + 24:cd + 28] = (1000).to_bytes(4, 'little')
    return bytes(data)


def test_every_wrong_input_is_refused_and_gives_no_file(browser, tmp_path, request):
    have_stock = os.path.isfile(STOCK)
    cases = refused_inputs(request.getfixturevalue('stock') if have_stock else None,
                           request.getfixturevalue('patched') if have_stock else None)
    browser.open()
    if have_stock:                                          # a refusal must also withdraw an earlier good result
        assert browser.make_from(STOCK)[0] == 'ok' and browser.offered()
    for name, (data, words) in cases.items():
        state, text = browser.make_from(put(tmp_path, name, data))
        assert state == 'refused', (name, text)
        assert 'No file is given out' in text and words in text, (name, text)
        assert not browser.offered(), name
    assert browser.finished == {} and os.listdir(browser.downloads) == []
    assert browser.http_requests() == []


@need_stock
def test_button_downloads_the_archive_with_one_plain_request(browser, patched, stock):
    archive = zip_of([('DPOS350P-FNIRSI-2025619.iso', stock), ('note.txt', b'x')])
    browser.open(answer=lambda request: (200, archive) if request['url'] == ARCHIVE_URL else None)
    assert browser.http_requests() == []                    # nothing before the button is pressed
    state, text = browser.press_get()
    assert state == 'ok', text
    assert browser.download() == ('DPOS350P-MCP.iso', patched)
    sent = browser.http_requests()
    assert [(r['method'], r['url']) for r in sent] == [('GET', ARCHIVE_URL)]
    headers = {k.lower(): v for k, v in sent[0]['headers'].items()}
    assert not [k for k in ('cookie', 'referer', 'authorization') if headers.get(k)], headers
    assert 'postData' not in sent[0]


def test_every_failed_download_is_refused_and_gives_no_file(browser):
    cases = {
        'not found': ((404, b'not found'), 'answered 404'),
        'no network': ('InternetDisconnected', 'could not be downloaded'),
        'connection broke': ('ConnectionReset', 'could not be downloaded'),
        'archive without the update file': ((200, zip_of([('readme.txt', b'hello')])), 'holds no update file'),
        'archive with another update file': ((200, zip_of([('DPOS350P-FNIRSI-2025619.iso', OTHER_ISO)])),
                                             'another version'),
        'damaged archive': ((200, zip_of([('a.iso', OTHER_ISO)])[:-30]), 'damaged or incomplete'),
        'not an archive': ((200, b'<html>moved</html>'), 'not a zip archive'),
        'too large': ((200, zip_of([('a.iso', OTHER_ISO)]) + bytes(9 * 1024 * 1024)), 'more than'),
    }
    for name, (reply, words) in cases.items():
        browser.open(answer=lambda request, reply=reply: reply if request['url'] == ARCHIVE_URL else None)
        state, text = browser.press_get()
        assert state == 'refused', (name, text)
        assert 'No file is given out' in text and words in text, (name, text)
        assert 'download DPOS350P_Firmware_file.zip yourself' in text, (name, text)      # the way on is shown
        assert not browser.offered(), name
        assert [r['url'] for r in browser.http_requests()] == [ARCHIVE_URL], name
        assert browser.finished == {} and os.listdir(browser.downloads) == []


def test_check_a_file_names_known_files_only(browser, tmp_path):
    browser.open()
    browser.choose('check-file', os.path.join(ROOT, 'release', 'loader', 'DPOSMCP.BIN'))
    state, text = browser.state('check-status')
    assert state == 'ok' and 'This is release/loader/DPOSMCP.BIN.' in text
    assert hashlib.sha256(open(os.path.join(ROOT, 'release', 'loader', 'DPOSMCP.BIN'), 'rb').read()).hexdigest() in text

    changed = bytearray(open(os.path.join(ROOT, 'release', 'loader', 'DPOSMCP.BIN'), 'rb').read())
    changed[-1] ^= 0x80
    browser.choose('check-file', put(tmp_path, 'DPOSMCP.BIN', bytes(changed)))
    state, text = browser.state('check-status')
    assert state == 'refused' and 'Not one of the known files.' in text
    assert hashlib.sha256(changed).hexdigest() in text      # the page's own sha256 agrees with hashlib on any file

    pack, _ = mk_starter_pack.build()
    browser.choose('check-file', put(tmp_path, mk_starter_pack.NAME, pack))
    state, text = browser.state('check-status')
    assert state == 'ok' and 'This is the starter pack ' + mk_starter_pack.NAME in text
    assert browser.js('document.getElementById("starter-sha").textContent') == hashlib.sha256(pack).hexdigest()
    browser.choose('check-file', put(tmp_path, 'cut.zip', pack[:-1]))
    state, text = browser.state('check-status')
    assert state == 'refused' and 'Not one of the known files.' in text

    if os.path.isfile(STOCK):
        browser.choose('check-file', STOCK)
        state, text = browser.state('check-status')
        assert state == 'ok' and 'the official FNIRSI update file' in text
    assert browser.http_requests() == [] and not browser.offered()
