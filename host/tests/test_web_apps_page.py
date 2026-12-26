"""web/apps/index.html, the browser page "Add a program", and tools/mk_app_table.py behind it.

What is checked:
  - the data inside the page is the data tools/mk_app_table.py generates now;
  - the script of the page can make no request at all; its links lead to the project and to the app archives;
  - the repository and the page data hold no part of the FNIRSI firmware: no update file, no PATCH.DAT, no BLOBn.DAT,
    empty signature words in the app programs, and (with the official file at hand) no run of its bytes;
  - the archives of the prebuilt apps are the folders of release/, byte for byte, with the sha256 the page states;
  - for "Factory + MCP10" and "Factory + LCR meter" the Python model and the page itself, run in a headless Chrome,
    give byte for byte the folders the PC generators build (mcpscope/tools/stockpatch/mkfolders.sh, then
    mcpscope/tools/l3/appfolders/build.py), and every wrong input gives no archive.

The cases that need the official update file look for it at DPOS_STAGE0_STOCK or
dpos350p/fw/DPOS350P-FNIRSI-2025619.iso and are skipped without it. The generator cases also need the ARM toolchain
(TC, as in mkfolders.sh), Python with numpy and Pillow, and the patched base patch/build/DPOS350P-MCP-loader-v2.iso.
The browser cases need Chrome or Chromium and use no network.
"""
import base64
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import zipfile

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mk_app_table as T  # noqa: E402
import mk_starter_pack  # noqa: E402
from test_web_patch_page import CHROME, STOCK, Browser, need_stock, put, zip_of  # noqa: E402

PAGE = T.PAGE
TC = os.environ.get('TC') or os.path.expanduser('~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-')
BASE = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2.iso')
VARIANTS = [v['id'] for v in T.VARIANT_APPS]


def page_table():
    html = open(PAGE, encoding='utf-8').read()
    return json.loads(re.search(r'<script type="application/json" id="app-table">\n(.*?)\n</script>', html, re.S).group(1))


def unzip(data):
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        assert all(i.compress_type == zipfile.ZIP_STORED for i in z.infolist())
        return {i.filename: z.read(i) for i in z.infolist()}


# ---------------------------------------------------------------------------------------------------------------------
# Without a browser
# ---------------------------------------------------------------------------------------------------------------------

def test_page_data_is_what_the_generator_gives_now(capsys):
    assert T.main(['--check']) == 0, capsys.readouterr().out


def test_page_can_make_no_request():
    html = open(PAGE, encoding='utf-8').read()
    csp = re.search(r'http-equiv="Content-Security-Policy" content="([^"]+)"', html).group(1)
    rules = dict(r.strip().split(None, 1) for r in csp.split(';'))
    assert rules['default-src'] == "'none'"
    assert rules['script-src'] == "'unsafe-inline'" and rules['style-src'] == "'unsafe-inline'"
    assert set(rules) == {'default-src', 'script-src', 'style-src', 'base-uri', 'form-action'}     # no connect-src
    assert not re.search(r'<(link|img|iframe|object|embed|video|audio|source|form|base)\b', html, re.I)
    assert not re.search(r'<script[^>]*\bsrc\s*=', html, re.I)
    assert not re.search(r'@import|url\s*\(', re.search(r'<style>(.*?)</style>', html, re.S).group(1), re.I)
    assert not re.search(r'\b(fetch\s*\(|XMLHttpRequest|WebSocket|EventSource|sendBeacon|importScripts|Worker)\b', html)
    # Addresses: pages of the project, and in the data the archives next to the published page.
    site = mk_starter_pack.PAGE_URL
    links = set(re.findall(r'<a\s[^>]*href="(https?://[^"]+)"', html))
    assert all(u == site or u.startswith('https://github.com/mykobzar/dpos350p-mcp') for u in links)
    others = set(re.findall(r'https?://[^\s"\'<>);]+', html)) - links
    table = page_table()
    assert others == {a['zip']['url'] for a in table['apps'] if a['kind'] == 'release'} | {a['doc'] for a in table['apps']}
    assert all(u.startswith(site + 'dpos350p-app-') or u.startswith('https://github.com/mykobzar/dpos350p-mcp/blob/main/docs/')
               for u in others)
    for a in table['apps']:                                 # every page the list links to exists
        assert os.path.isfile(os.path.join(ROOT, 'docs', a['doc'].split('/docs/', 1)[1])), a['doc']


def test_page_lists_the_five_programs_and_marks_the_module():
    apps = {a['id']: a for a in page_table()['apps']}
    assert sorted(apps) == ['C1TEST', 'LCR', 'MCP10', 'RADIO', 'SERVICE']
    assert {i for i, a in apps.items() if a['needs_module']} == {'C1TEST', 'RADIO'}
    assert {i for i, a in apps.items() if a['kind'] == 'variant'} == {'LCR', 'MCP10'}
    for i in ('C1TEST', 'RADIO'):                           # the mark follows the folder: an app with its own FPGA design
        assert b'design_default=' in open(os.path.join(ROOT, 'release', i, 'APP.INF'), 'rb').read()
    assert b'design_default=' not in open(os.path.join(ROOT, 'release', 'SERVICE', 'APP.INF'), 'rb').read()


def test_no_firmware_file_in_the_repository_or_in_the_page():
    tracked = subprocess.run(['git', '-C', ROOT, 'ls-files', '-co', '--exclude-standard'], capture_output=True,
                             text=True, check=True).stdout.split('\n')
    bad = [p for p in tracked if re.search(r'(\.iso|(^|/)PATCH\.DAT|(^|/)BLOB\d\.DAT)$', p, re.I)]
    assert bad == []
    table = page_table()
    assert set(table) == {'format', 'input', 'program', 'base_writes', 'variant_writes', 'block', 'zip', 'apps'}
    addrs = T.sig_addresses()
    for a in table['apps']:
        if a['kind'] != 'variant':
            assert set(a) == {'id', 'kind', 'name', 'text', 'version', 'needs_module', 'doc', 'zip'}
            continue
        assert not {f['name'] for f in a['files']} & {'PATCH.DAT', 'BLOB0.DAT', 'APP.INF'}
        program = base64.b64decode(a['program'])
        assert program == open(os.path.join(T.VARIANTS, a['id'] + '.BIN'), 'rb').read()
        assert a['sigs'] == {'at': T.find_sigs(program), 'addresses': addrs}
        for k in range(len(addrs)):                         # the words taken from the firmware are not in the file
            assert program[a['sigs']['at'] + 12 * k + 4:a['sigs']['at'] + 12 * k + 12] == bytes(8)
        assert program[20:24] == bytes(4)


def own_bytes():
    """name -> bytes of everything this change publishes as binary data."""
    out = {n: open(os.path.join(T.VARIANTS, n), 'rb').read() for n in sorted(os.listdir(T.VARIANTS))}
    table = page_table()
    for i, w in enumerate(table['base_writes'] + table['variant_writes']):
        out['write %d' % i] = bytes.fromhex(w['hex'])
    for a in table['apps']:
        if a['kind'] == 'variant':
            out['page ' + a['id'] + ' program'] = base64.b64decode(a['program'])
            out['page ' + a['id'] + ' APP.INF'] = base64.b64decode(a['inf'])
            for f in a['files']:
                out['page %s %s' % (a['id'], f['name'])] = base64.b64decode(f['data'])
    return out


@need_stock
def test_no_run_of_firmware_bytes_in_what_is_published():
    """No 24 bytes in a row of the official update file, apart from runs a file holds by itself: fewer than 8 different
    byte values (padding, tables of one value)."""
    stock = open(STOCK, 'rb').read()
    n = 24
    seen = {stock[i:i + n] for i in range(len(stock) - n + 1)}
    for name, data in own_bytes().items():
        hits = [i for i in range(len(data) - n + 1) if data[i:i + n] in seen and len(set(data[i:i + n])) >= 8]
        assert hits == [], '%s: bytes of the update file at offset %d' % (name, hits[0])


def test_archives_of_the_prebuilt_apps_are_the_release_folders(tmp_path, capsys):
    assert T.main(['--out-dir', str(tmp_path)]) == 0, capsys.readouterr().out
    apps = [a for a in page_table()['apps'] if a['kind'] == 'release']
    assert sorted(os.listdir(tmp_path)) == sorted(a['zip']['name'] for a in apps)
    for a in apps:
        data = (tmp_path / a['zip']['name']).read_bytes()
        assert (len(data), hashlib.sha256(data).hexdigest()) == (a['zip']['bytes'], a['zip']['sha256'])
        assert a['zip']['url'] == mk_starter_pack.PAGE_URL + a['zip']['name']
        files, root, on_disk = unzip(data), os.path.join(ROOT, 'release', a['id']), {}
        for folder, _, names in os.walk(root):
            for name in names:
                rel = os.path.relpath(os.path.join(folder, name), root).replace(os.sep, '/')
                on_disk['apps/%s/%s' % (a['id'], rel)] = open(os.path.join(folder, name), 'rb').read()
        assert files == on_disk
        assert list(files)[-1] == 'apps/%s/APP.INF' % a['id']            # the description is copied last
        assert not any(d.startswith(b'DPOS350P') for d in files.values())


def test_a_changed_release_file_stops_the_generator(tmp_path, monkeypatch):
    sums = dict(mk_starter_pack.read_sums())
    sums['variants/STAGE0.BIN'] = '0' * 64
    monkeypatch.setattr(mk_starter_pack, 'read_sums', lambda path=None: sums)
    with pytest.raises(mk_starter_pack.Refusal):
        T.table()


@pytest.fixture(scope='module')
def generated(tmp_path_factory):
    """{NAME: {file: bytes}}: the folders the PC generators build now from the sources and the official file."""
    if not (os.path.isfile(STOCK) and os.path.isfile(BASE) and os.path.isfile(TC + 'gcc')):
        pytest.skip('needs the official update file, the patched base and the ARM toolchain')
    pytest.importorskip('numpy')
    pytest.importorskip('PIL')
    out = tmp_path_factory.mktemp('variants')
    env = dict(os.environ, PY=sys.executable, TC=TC)
    subprocess.run(['sh', os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch', 'mkfolders.sh'), str(out / 'plain')],
                   env=env, check=True, capture_output=True, timeout=150)
    folders = {}
    for name in VARIANTS:
        subprocess.run([sys.executable, os.path.join(ROOT, 'mcpscope', 'tools', 'l3', 'appfolders', 'build.py'), name,
                        str(out / 'plain' / name), '--out', str(out / 'menu')], check=True, capture_output=True)
        d = out / 'menu' / name
        folders[name] = {p.name: p.read_bytes() for p in d.iterdir()}
    return folders, out / 'plain' / 'work'


@need_stock
@pytest.mark.parametrize('name', VARIANTS)
def test_python_model_gives_the_generator_folder(generated, name):
    folders, _work = generated
    v = next(v for v in T.VARIANT_APPS if v['id'] == name)
    archive, files = T.make_variant(open(STOCK, 'rb').read(), v)
    assert files == folders[name]
    assert unzip(archive) == {'apps/%s/%s' % (name, n): d for n, d in folders[name].items()}
    assert hashlib.sha256(archive).hexdigest() == json.load(open(os.path.join(T.VARIANTS, 'variants.json')))[name]['zip_sha256']


@need_stock
def test_release_variants_are_what_the_build_gives_now(generated):
    """release/variants/ holds the present build: stage 0 of the variants, the app programs without the signature words."""
    _folders, work = generated
    assert (work / 'src' / 'patch' / 'loader' / 'loader_pre.bin').read_bytes() == \
        open(os.path.join(T.VARIANTS, 'STAGE0.BIN'), 'rb').read()
    for name in VARIANTS:
        built = bytearray((work / (name + '.BIN')).read_bytes())
        at = T.find_sigs(built)
        for k in range(len(T.sig_addresses())):
            built[at + 12 * k + 4:at + 12 * k + 12] = bytes(8)
        built[20:24] = bytes(4)
        assert bytes(built) == open(os.path.join(T.VARIANTS, name + '.BIN'), 'rb').read()


# ---------------------------------------------------------------------------------------------------------------------
# In a headless Chrome
# ---------------------------------------------------------------------------------------------------------------------

class AppsBrowser(Browser):
    def open(self, answer=None):
        self.requests, self.finished, self.answer = [], {}, answer
        for name in os.listdir(self.downloads):
            os.remove(os.path.join(self.downloads, name))
        self.call('Page.navigate', url='file://' + PAGE)
        self.until(lambda: self.js('document.readyState === "complete" && document.querySelectorAll("#apps input").length === 5'),
                   'the page')

    def pick(self, app_id):
        self.js('document.getElementById("app-%s").click()' % app_id, gesture=True)

    def link(self):
        return self.js('(function(){var a=document.getElementById("download");'
                       'return {hidden: a.hidden, href: a.getAttribute("href"), text: a.textContent,'
                       ' download: a.getAttribute("download")};})()')

    def download(self):
        self.js('document.getElementById("download").click()', gesture=True)
        done = self.until(lambda: [d for d in self.finished.values() if d.get('state') == 'completed'], 'the download')
        assert len(self.finished) == 1
        with open(os.path.join(self.downloads, done[0]['name']), 'rb') as f:
            return done[0]['name'], f.read()


@pytest.fixture(scope='module')
def browser(tmp_path_factory):
    if not CHROME:
        pytest.skip('needs Chrome or Chromium (set DPOS_CHROME to its path)')
    b = AppsBrowser(tmp_path_factory.mktemp('chrome-profile'), tmp_path_factory.mktemp('downloads'))
    yield b
    b.close()


def test_prebuilt_apps_are_plain_links(browser):
    browser.open()
    table = page_table()
    for a in table['apps']:
        if a['kind'] != 'release':
            continue
        browser.pick(a['id'])
        assert browser.link() == {'hidden': False, 'href': a['zip']['url'], 'text': 'Download ' + a['zip']['name'],
                                  'download': None}
        assert browser.js('document.getElementById("get-variant").hidden') is True
        assert browser.js('document.getElementById("copy-name").textContent') == a['id']
        assert a['zip']['sha256'] in browser.js('document.getElementById("release-note").textContent')
        mark = browser.js('document.querySelector("label[for=app-%s], #app-%s").closest("li").textContent'
                          % (a['id'], a['id']))
        assert ('Needs the ESP module' in mark) == a['needs_module']
    assert browser.http_requests() == []


@need_stock
@pytest.mark.parametrize('name', VARIANTS)
def test_page_gives_exactly_the_generator_folder(browser, generated, name):
    folders, _work = generated
    browser.open()
    browser.pick(name)
    assert browser.link()['hidden'] is True                 # nothing is offered before the file is checked
    state, text = browser.make_from(STOCK)
    assert state == 'ok', text
    app = next(a for a in page_table()['apps'] if a['id'] == name)
    got_name, data = browser.download()
    assert got_name == app['zip']['name']
    assert hashlib.sha256(data).hexdigest() == app['zip']['sha256']
    assert unzip(data) == {'apps/%s/%s' % (name, n): d for n, d in folders[name].items()}
    assert list(unzip(data))[-1] == 'apps/%s/APP.INF' % name
    assert browser.http_requests() == []


@need_stock
def test_official_archive_and_a_change_of_program(browser, tmp_path):
    stock = open(STOCK, 'rb').read()
    archive = zip_of([('readme.txt', b'hello'), ('firmware/renamed.ISO', stock)])
    browser.open()
    browser.pick('LCR')
    state, text = browser.make_from(put(tmp_path, 'any-name.zip', archive))
    assert state == 'ok', text
    assert browser.link()['download'] == 'dpos350p-app-LCR-lcr2.zip'
    browser.pick('MCP10')                                   # the archive made for another program is withdrawn
    link = browser.link()
    assert link['hidden'] is True and link['href'] is None and link['download'] is None
    assert browser.http_requests() == []


def test_every_wrong_input_gives_no_archive(browser, tmp_path):
    cases = {
        'foreign.iso': (b'DPOS350P' + bytes(range(256)) * 400, 'not the official update file'),
        'empty.iso': (b'', 'empty'),
        'no-iso.zip': (zip_of([('readme.txt', b'hello')]), 'holds no update file'),
        'huge.bin': (bytes(17 * 1024 * 1024), 'too large'),
    }
    if os.path.isfile(STOCK):
        one_bit = bytearray(open(STOCK, 'rb').read())
        one_bit[len(one_bit) // 2] ^= 1
        cases['one-bit.iso'] = (bytes(one_bit), 'not the official update file')
    if os.path.isfile(BASE):
        cases['patched.iso'] = (open(BASE, 'rb').read(), 'not the official update file')
    browser.open()
    browser.pick('MCP10')
    for name, (data, words) in cases.items():
        state, text = browser.make_from(put(tmp_path, name, data))
        assert state == 'refused' and words in text, (name, text)
        link = browser.link()
        assert link['hidden'] is True and link['href'] is None, name
    assert browser.http_requests() == []
