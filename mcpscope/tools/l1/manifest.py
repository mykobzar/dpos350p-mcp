"""L1-V: contents of the transition set ("Zap-6"). Only data and parsing of the manifest of the L0 copy.

The checksums of the 10 Zap-6 files and of the r7j loader file are embedded here and checked against `SHA256SUMS` of the L0 copy on the PC
(`patch/build/rollback/20261121-L0-disk/`, not added to git): a mismatch means refusal before any action.
Source of the checksums: `SHA256SUMS` of the same folder (read on 2026-11-26) and the L0 run result.
"""
import hashlib
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
# the L0 copy lives in the main tree (it is not in git), not in the branch working copy
L0_COPY = os.environ.get('L1_L0_COPY') or os.path.expanduser('patch/build/rollback/20261121-L0-disk')

LOADER = '/DPOSMCP.BIN'
LOADER_NEW = '/DPOSMCP.BIN.new'
R7J_SHA256 = '7445f753e7764d0f8f8e44312f9a53d8836e438b56df489ddf3c3ec99f709037'
R7J_VERSION = 0x01000007              # patch/plugin/launcher.c:23 (1.0.7 = r7j)
R7J_BUILD = 'launcher8'               # launcher.c:22
IMAGE_SHA256 = 'ce2fe971356568e7c0f5bcad1e25ca0fb64a38a9ddd7998145dd2f24e7329fa2'
IMAGE_SIZE = 125829120
BATT_MIN = 4                          # safety rules: installing files and updating — >= 40 % (the level is measured in 10 % steps: BATT_MIN = 4 steps)

# Zap-6: exactly these 10 paths (Ch-001 addendum 1: 7 /apps/*.BIN, /fpga/0000C2DA.bin, both /cal/*.cal)
ZAP6 = {
    '/apps/BARE.BIN': 'b2254242bb95b466c324a8a724afb29d1a786c35181896604b885d9a6f406a1e',
    '/apps/DOOM.BIN': '3456dcaf543572f05c8799de4e61f369868c06853f32aba528c3a725145871b8',
    '/apps/DRAW.BIN': '53646c5815d9f9104ad6d7380583a2aaaca1a4747f022cbb2e8c9d47d2105eeb',
    '/apps/LCR.BIN': 'fea0733a6143a577d7e500e61db30b955c2e6c9237bef7b769358d91631fca1a',
    '/apps/MCP.BIN': '0075b622d7c806f7b3d9c4bd7730ed69067805a915415db4ad18a6cf2b535410',
    '/apps/MCP10.BIN': 'b9f2507e3e4759a394276d86b043d0fe122d3113397917f22283f6371112e40c',
    '/apps/PROBE.BIN': '6c237ca088fafae9fbd90282cb814475318d55ab0ab5e02d57978cc34a3387a5',
    '/fpga/0000C2DA.bin': '591f9bca774153ba6535e2a99d5395be4178686a9c6c06e5e67d13d045996774',
    '/cal/FFEEDDCCBBAA99887766554433221100_0000C2DA.cal':
        '51b5b0762ccfd7917d146790278206e94ee58062a0e9e22b7fccf14a390cf269',
    '/cal/00112233445566778899AABBCCDDEEFF_0000C2DA.cal':
        '654110d5970e42b541dfece9d1eed27e537f056dc0939d5f6d451633534715d4',
}
ZAP6_DIRS = ('/apps', '/fpga', '/cal')

# Return (rollback table and step 4): the minimum is four files; "all" is all ten Zap-6 files and the loader.
RETURN_MIN = ['/apps/BARE.BIN', '/fpga/0000C2DA.bin', '/cal/00112233445566778899AABBCCDDEEFF_0000C2DA.cal']
RETURN_ALL = [p for p in ZAP6 if p not in RETURN_MIN]
# files for checking the disk state after the return (not written): all other contents of the L0 copy — per SHA256SUMS


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_sums(copy=None):
    """Parse `SHA256SUMS` of the L0 copy: {path on the device disk: sha256}; `disk.img` goes under the key '<image>'."""
    copy = copy or L0_COPY
    out = {}
    try:
        with open(os.path.join(copy, 'SHA256SUMS')) as f:
            for ln in f:
                s, _, name = ln.rstrip('\n').partition('  ')
                if not name:
                    continue
                out['<image>' if name == 'disk.img' else '/' + name[len('files/'):]] = s
    except OSError as e:
        raise ManifestError('manifest of the L0 copy is not readable: %s' % e) from None
    return out


def source_path(path, copy=None):
    """PC path of the copy file for a path on the device disk."""
    return os.path.join(copy or L0_COPY, 'files', path.lstrip('/'))


class ManifestError(Exception):
    pass


def check_embedded(copy=None):
    """Embedded checksums against the copy's SHA256SUMS and against the copy files themselves. Any mismatch raises ManifestError.
    -> {path: file data} for the 10 Zap-6 paths and the r7j loader."""
    copy = copy or L0_COPY
    sums = read_sums(copy)
    exp = dict(ZAP6)
    exp[LOADER] = R7J_SHA256
    out = {}
    for p, want in exp.items():
        if sums.get(p) != want:
            raise ManifestError('%s: checksum in the manifest %s does not equal the embedded %s' % (p, sums.get(p), want))
        sp = source_path(p, copy)
        try:
            data = open(sp, 'rb').read()
        except OSError as e:
            raise ManifestError('%s: copy file is not readable: %s' % (sp, e)) from None
        if sha256(data) != want:
            raise ManifestError('%s: checksum of the copy file does not equal the manifest (%s)' % (sp, sha256(data)))
        out[p] = data
    return out
