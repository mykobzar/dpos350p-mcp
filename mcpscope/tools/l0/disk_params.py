#!/usr/bin/env python3
"""L0-B: disk parameters (of a real image or a synthetic one) — only the FS structure, names, sizes, sector numbers;
file contents are not printed. The image is read into memory, the file is not changed.

    python3 mcpscope/tools/l0/disk_params.py IMAGE.img        — real image
    python3 mcpscope/tools/l0/disk_params.py --layout LAYOUT  — synthetic (scenarios.make_disk; default scenarios.CLEAN)
"""
import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fsmodel as F  # noqa: E402
import scenarios as SC  # noqa: E402


def entries(raw, base_sec):
    """(8.3 name, attribute, first cluster, length, directory sector) of the live entries (without LFN, deleted, volume label)."""
    for k in range(0, len(raw), 32):
        e = raw[k:k + 32]
        if e[0] == 0:
            return
        if e[0] == 0xe5 or e[11] == 0x0f or e[11] & 0x08:
            continue
        name = e[:8].decode('latin-1').rstrip() + ('.' + e[8:11].decode('latin-1').rstrip() if e[8:11].strip() else '')
        if name in ('.', '..'):
            continue
        yield name, e[11], struct.unpack_from('<H', e, 26)[0], struct.unpack_from('<I', e, 28)[0], base_sec + k // 512


def params(d):
    i = d.info()
    out = dict(i)
    mbr = d.raw(0)
    out['mbr'] = mbr[510:512] == b'\x55\xaa' and mbr[0x1c2] != 0 and i['volbase'] != 0
    out['part_type'] = mbr[0x1c2] if out['mbr'] else None
    out['part_start'], out['part_len'] = struct.unpack_from('<II', mbr, 0x1c6) if out['mbr'] else (0, d.sectors())
    bpb = d.raw(i['volbase'])
    out['bytes_per_sec'] = struct.unpack_from('<H', bpb, 11)[0]
    out['oem'] = bpb[3:11].decode('latin-1')
    fat = d.raw(i['fatbase'], i['fsize'])
    n = i['n_fatent']
    ent = struct.unpack_from('<%dH' % n, fat)
    out['free_clusters'] = sum(1 for c in range(2, n) if ent[c] == 0)
    out['clusters'] = n - 2
    out['cluster_bytes'] = i['csize'] * 512
    root = d.raw(i['dirbase'], i['n_rootdir'] * 32 // 512)
    files = []

    def chain(c):
        cl = []
        while 2 <= c < n and len(cl) < n:
            cl.append(c)
            c = ent[c]
            if c >= 0xfff8:
                break
        return cl

    def walk(raw, base, prefix, root_sec=None):
        for name, attr, c0, size, sec in entries(raw, base):
            cl = chain(c0) if c0 else []
            frag = sum(1 for a, b in zip(cl, cl[1:]) if b != a + 1)
            rec = dict(path=prefix + name, dir=bool(attr & 0x10), size=size, clusters=len(cl), frags=frag,
                       dir_sector=sec, root_sec=(sec - i['dirbase']) if root_sec is None else root_sec,
                       fat_secs=sorted({c * 2 // 512 for c in cl}), first=cl[0] if cl else 0)
            files.append(rec)
            if rec['dir'] and cl:
                sub = b''.join(d.raw(i['database'] + (c - 2) * i['csize'], i['csize']) for c in cl)
                walk(sub, i['database'] + (cl[0] - 2) * i['csize'], rec['path'] + '/', rec['root_sec'])
    walk(root, i['dirbase'], '/')
    out['files'] = files
    return out


def show(p):
    print('MBR: %s, partition type %s, start %d, length %d sect.; OEM %r; bytes per sector %d' % (
        p['mbr'], hex(p['part_type']) if p['part_type'] is not None else '—', p['part_start'], p['part_len'], p['oem'],
        p['bytes_per_sec']))
    print('FS type %d (2 = FAT16); cluster %d sect. = %d B; FAT copies %d of %d sect.; FAT from %d; root from %d, %d entries '
          '(%d sect.); data from %d; clusters %d, free %d (%.1f MB)' % (
              p['fs_type'], p['csize'], p['cluster_bytes'], p['n_fats'], p['fsize'], p['fatbase'], p['dirbase'],
              p['n_rootdir'], p['n_rootdir'] * 32 // 512, p['database'], p['clusters'], p['free_clusters'],
              p['free_clusters'] * p['cluster_bytes'] / 1e6))
    fr = [f for f in p['files'] if f['frags']]
    print('fragmented files/folders: %d of %d' % (len(fr), len(p['files'])))
    print('%-58s %4s %9s %5s %5s %8s %6s %s' % ('path', 'kind', 'length', 'cl.', 'frag.', 'dir.sect', 'root', 'FAT.sect'))
    for f in p['files']:
        print('%-58s %4s %9d %5d %5d %8d %6d %s' % (f['path'][:58], 'D' if f['dir'] else 'F', f['size'], f['clusters'],
                                                     f['frags'], f['dir_sector'], f['root_sec'], f['fat_secs']))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('image', nargs='?')
    ap.add_argument('--layout')
    a = ap.parse_args()
    d = F.Disk()
    if a.image:
        d.load_image(a.image)
        assert d.mount() == 0
    else:
        SC.make_disk(d, a.layout or SC.CLEAN)
    show(params(d))


if __name__ == '__main__':
    main()
