"""MSC sub-channel (EN §11.3, §12, §10) and DAB+ audio (TS 102 563): superframe, RS, AUs, faad2, PAD."""
import os
import ctypes as C
import numpy as np
import dab_std as S

TI_MAP = np.array([0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15])   # EN §12, bit-reversed 4-bit index
FAAD = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'build/faad2/libfaad.so.2'))


def subch_symbols(start, size):
    """Symbols l (within each CIF, 0..17) that carry CUs start..start+size-1 (EN §11.4: 48 CU per symbol)."""
    return list(range(start // 48, (start + size - 1) // 48 + 1))


def needed_symbols(start, size):
    """All OFDM symbols l (2..76) of a frame needed for FIC + this sub-channel (4 CIFs per frame, Mode I)."""
    syms = set(S.FIC_SYMS)
    for c in range(4):
        syms |= {S.MSC_SYM0 + 18 * c + j for j in subch_symbols(start, size)}
    return sorted(syms)


def cif_subch_bits(soft_frame, start, size):
    """Extract sub-channel soft bits of the 4 CIFs of one frame -> array (4, 64*size)."""
    out = np.empty((4, 64 * size), np.float32)
    b = np.arange(64 * start, 64 * (start + size))
    for c in range(4):
        l = S.MSC_SYM0 + 18 * c + b // 3072
        out[c] = np.concatenate([soft_frame[li][lo:hi] for li, lo, hi in _runs(l, b % 3072)])
    return out


def _runs(l, p):
    i = 0
    while i < len(l):
        j = i
        while j + 1 < len(l) and l[j + 1] == l[i]:
            j += 1
        yield l[i], p[i], p[j] + 1
        i = j + 1


def time_deinterleave(cifs):
    """EN §12: bit i of logical frame n is sent in CIF n + PI(i mod 16) (the sender delays it by PI,
    the receiver by 15 - PI; verified on the recording: the other direction gives 13 % pre-Viterbi errors).
    cifs: (Ncif, nbits) -> (Ncif-15, nbits)."""
    n, nb = cifs.shape
    d = TI_MAP[np.arange(nb) % 16]
    idx = np.arange(n - 15)[:, None] + d[None, :]
    return cifs[idx, np.arange(nb)[None, :]]


def msc_decode(lf_soft, profile):
    """Depuncture (EN §11.3.2), Viterbi, energy dispersal. lf_soft: (N, 64*size). Returns bits, pre-Viterbi BER."""
    mask = S.punct_mask(profile)
    mother = np.zeros((lf_soft.shape[0], mask.size), np.float32)
    mother[:, mask] = lf_soft
    dec = S.viterbi(mother)
    pr = S.prbs(dec.shape[1])
    errs = [np.sum(S.conv_encode(d)[mask] != (s < 0)) for d, s in zip(dec, lf_soft)]
    return dec ^ pr, np.array(errs) / lf_soft.shape[1]


# ---------------- DAB+ superframe (TS 102 563 §5, §6) ----------------
def rs_correct(sf, s):
    """RS(120,110) on s interleaved codewords: codeword k = bytes k, k+s, ... (TS §6). Returns (bytes, ncorr, nfail)."""
    sf = bytearray(sf)
    ncorr = nfail = 0
    for k in range(s):
        cw = [sf[k + s * j] for j in range(120)]
        r = S.rs_decode(cw)
        if r < 0:
            nfail += 1
        elif r > 0:
            ncorr += r
            for j in range(120):
                sf[k + s * j] = cw[j]
    return bytes(sf), ncorr, nfail


def parse_superframe(sf, s):
    """TS §5.1: header after the firecode; returns (header dict, list of (AU bytes, crc ok))."""
    h = sf[2]
    hdr = dict(dac_rate=(h >> 6) & 1, sbr=(h >> 5) & 1, chan=(h >> 4) & 1, ps=(h >> 3) & 1, mps=h & 7)
    num = {(0, 1): 2, (1, 1): 3, (0, 0): 4, (1, 0): 6}[(hdr['dac_rate'], hdr['sbr'])]
    starts = [0] * num
    starts[0] = {2: 5, 3: 6, 4: 8, 6: 11}[num]
    bitpos = 24
    for i in range(1, num):
        v = int.from_bytes(sf[bitpos // 8:bitpos // 8 + 2], 'big')
        starts[i] = (v >> (4 - bitpos % 8)) & 0xFFF
        bitpos += 12
    ends = starts[1:] + [110 * s]
    aus = []
    for a, b in zip(starts, ends):
        au = sf[a:b]
        aus.append((au[:-2], 0 < b - a <= 110 * s and S.crc_ok(au)))
    return hdr, aus


def asc_bytes(hdr):
    """AudioSpecificConfig (ISO/IEC 14496-3 §1.6.2.1) for 960-sample AAC with explicit SBR/PS signalling."""
    rate = 48000 if hdr['dac_rate'] else 32000
    core = rate // 2 if hdr['sbr'] else rate
    sfi = {48000: 3, 32000: 5, 24000: 6, 16000: 8}
    ch = 2 if hdr['chan'] else 1
    bits = []
    put = lambda v, n: bits.extend((v >> (n - 1 - i)) & 1 for i in range(n))
    if hdr['sbr']:
        put(29 if hdr['ps'] else 5, 5); put(sfi[core], 4); put(ch, 4); put(sfi[rate], 4); put(2, 5)
    else:
        put(2, 5); put(sfi[core], 4); put(ch, 4)
    put(1, 1); put(0, 1); put(0, 1)          # frameLengthFlag = 1 (960), dependsOnCoreCoder, extensionFlag
    bits += [0] * (-len(bits) % 8)
    return S.bits2bytes(bits)


class FrameInfo(C.Structure):
    _fields_ = [('bytesconsumed', C.c_ulong), ('samples', C.c_ulong), ('channels', C.c_ubyte),
                ('error', C.c_ubyte), ('samplerate', C.c_ulong), ('sbr', C.c_ubyte), ('object_type', C.c_ubyte),
                ('header_type', C.c_ubyte), ('nf', C.c_ubyte), ('ns', C.c_ubyte), ('nb', C.c_ubyte),
                ('nl', C.c_ubyte), ('pos', C.c_ubyte * 64), ('ps', C.c_ubyte)]


class AAC:
    """Thin ctypes wrapper around faad2 (GPL v2+, built from source, see THIRD_PARTY.md)."""
    def __init__(self, asc, lib=FAAD):
        f = self.f = C.CDLL(lib)
        f.NeAACDecOpen.restype = C.c_void_p
        f.NeAACDecInit2.argtypes = [C.c_void_p, C.c_char_p, C.c_ulong, C.POINTER(C.c_ulong), C.POINTER(C.c_ubyte)]
        f.NeAACDecDecode.restype = C.c_void_p
        f.NeAACDecDecode.argtypes = [C.c_void_p, C.POINTER(FrameInfo), C.c_char_p, C.c_ulong]
        f.NeAACDecGetErrorMessage.restype = C.c_char_p
        self.h = f.NeAACDecOpen()
        sr, ch = C.c_ulong(), C.c_ubyte()
        if f.NeAACDecInit2(self.h, asc, len(asc), C.byref(sr), C.byref(ch)) < 0:
            raise RuntimeError('faad2 init failed')
        self.info = FrameInfo()

    def decode(self, au):
        p = self.f.NeAACDecDecode(self.h, C.byref(self.info), bytes(au), len(au))
        i = self.info
        if i.error or not p or not i.samples:
            return None, self.f.NeAACDecGetErrorMessage(i.error).decode()
        pcm = np.ctypeslib.as_array(C.cast(p, C.POINTER(C.c_int16)), (i.samples,)).copy()
        return pcm.reshape(-1, i.channels), (i.samplerate, i.channels, i.sbr, i.ps)


def au_pad(au):
    """PAD in DAB+: carried in a leading data_stream_element (TS §5.4.3, ISO 14496-3 DSE, element id 4).
    Returns PAD bytes (X-PAD in transmitted order + 2 F-PAD bytes) or None."""
    if len(au) < 3 or au[0] >> 5 != 4:
        return None
    cnt, p = au[1], 2
    if cnt == 255:
        cnt += au[2]; p = 3
    return bytes(au[p:p + cnt])


# ---------------- PAD: DLS, DL Plus, MOT (EN §7.4, ETSI TS 102 980, EN 301 234) ----------------
XPAD_LEN = [4, 6, 8, 12, 16, 24, 32, 48]


class PadDecoder:
    def __init__(self):
        self.last_app = None
        self.dg = {}                # app group -> bytearray being assembled
        self.dgli = None
        self.dls_segs = {}; self.dls = []; self.dlplus = []; self.dl_charset = 0
        self.mot = {}               # transport id -> dict(header, body segments)
        self.images = []
        self.stats = dict(dls_crc_ok=0, dls_crc_bad=0, mot_dg_ok=0, mot_dg_bad=0)

    def feed(self, pad):
        if not pad or len(pad) < 2:
            return
        f0, f1 = pad[-2], pad[-1]
        xind, ci = (f0 >> 4) & 3, (f1 >> 1) & 1
        x = pad[:-2][::-1]                       # X-PAD is sent in reverse byte order (EN §7.4.2)
        if xind == 0 or not x:
            return
        subs = []
        if ci:
            j, cis = 0, []
            while j < len(x) and len(cis) < (1 if xind == 1 else 4):
                app = x[j] & 31; ln = 3 if xind == 1 else XPAD_LEN[x[j] >> 5]
                j += 1
                if app == 0:
                    break
                cis.append((app, ln))
            for app, ln in cis:
                subs.append((app, x[j:j + ln])); j += ln
        elif self.last_app is not None:
            subs.append((self.last_app, x))
        for app, data in subs:
            self.subfield(app, bytes(data))

    def subfield(self, app, data):
        cont = {2: 3, 3: 3, 12: 13, 13: 13}
        self.last_app = cont.get(app, app)
        if app == 1:                                           # data group length indicator
            if len(data) >= 4 and S.crc_ok(data[:4]):
                self.dgli = (data[0] & 0x3F) << 8 | data[1]
        elif app in (2, 12):
            self.dg[app] = bytearray(data)
            self._try_dg(app)
        elif app in (3, 13) and (app - 1) in self.dg:
            self.dg[app - 1] += data
            self._try_dg(app - 1)

    def _try_dg(self, app):
        buf = self.dg[app]
        if app == 2:
            if len(buf) < 2:
                return
            if buf[0] & 0x10:                                 # command
                cmd = buf[0] & 15
                need = 4 if cmd == 1 else 2 + (buf[1] & 15) + 1 + 2
            else:
                need = 2 + (buf[0] & 15) + 1 + 2
            if len(buf) >= need:
                self._dls(bytes(buf[:need])); del self.dg[app]
        elif app == 12 and self.dgli and len(buf) >= self.dgli:
            self._mot_dg(bytes(buf[:self.dgli])); del self.dg[app]

    def _dls(self, g):
        if not S.crc_ok(g):
            self.stats['dls_crc_bad'] += 1; return
        self.stats['dls_crc_ok'] += 1
        first, last, cmd = (g[0] >> 6) & 1, (g[0] >> 5) & 1, (g[0] >> 4) & 1
        if cmd:
            if g[0] & 15 == 2:
                self._dlplus(g[2:-2])
            return
        if first:
            self.dls_segs = {}; self.dl_charset = g[1] >> 4 & 15; seg = 0
        else:
            seg = (g[1] >> 4) & 7
        self.dls_segs[seg] = g[2:-2]
        if last and all(i in self.dls_segs for i in range(seg + 1)):
            import dab_fic
            txt = dab_fic.decode_text(b''.join(self.dls_segs[i] for i in range(seg + 1)), self.dl_charset)
            if not self.dls or self.dls[-1] != txt:
                self.dls.append(txt)

    def _dlplus(self, f):
        if not f or f[0] >> 4 != 0:
            return
        nt = (f[0] & 3) + 1
        tags = []
        for i in range(nt):
            t = f[1 + 3 * i:4 + 3 * i]
            if len(t) == 3:
                tags.append((t[0] & 0x7F, t[1] & 0x7F, t[2] & 0x7F))
        self.dlplus.append(tags)

    def _mot_dg(self, g):
        """MSC data group (EN §5.3.3) carrying MOT (EN 301 234 §5)."""
        crcf, segf, uaf, typ = (g[0] >> 6) & 1, (g[0] >> 5) & 1, (g[0] >> 4) & 1, g[0] & 15
        if crcf and not S.crc_ok(g):
            self.stats['mot_dg_bad'] += 1; return
        self.stats['mot_dg_ok'] += 1
        p = 2 + (2 if g[0] & 0x80 else 0)
        last = segno = 0
        if segf:
            last, segno = g[p] >> 7, (g[p] & 0x7F) << 8 | g[p + 1]; p += 2
        tid = None
        if uaf:
            li = g[p] & 15
            if g[p] & 0x10:
                tid = g[p + 1] << 8 | g[p + 2]
            p += 1 + li
        data = g[p:len(g) - (2 if crcf else 0)]
        seg = data[2:2 + ((data[0] & 0x1F) << 8 | data[1])]
        o = self.mot.setdefault(tid, dict(hdr={}, body={}, blast=None))
        if typ == 3:
            o['hdr'][segno] = seg
            if last:
                h = b''.join(o['hdr'].get(i, b'') for i in range(segno + 1))
                o['bodysize'] = int.from_bytes(h[0:4], 'big') >> 4
                o['ctype'] = ((h[5] >> 1) & 63, (h[5] & 1) << 8 | h[6])
                o['name'] = _mot_name(h)
        elif typ == 4:
            o['body'][segno] = seg
            if last:
                o['blast'] = segno
        if o.get('bodysize') and o['blast'] is not None and all(i in o['body'] for i in range(o['blast'] + 1)):
            body = b''.join(o['body'][i] for i in range(o['blast'] + 1))
            if len(body) == o['bodysize'] and not any(im[0] == tid and im[3] == len(body) for im in self.images):
                self.images.append((tid, o.get('name'), o['ctype'], len(body), body))


def _mot_name(h):
    """Find ContentName (param id 0x0C) in the MOT header extension (EN 301 234 §6.2)."""
    p = 7
    while p < len(h):
        pli, pid = h[p] >> 6, h[p] & 63; p += 1
        if pli == 0:
            ln = 0
        elif pli == 1:
            ln = 1
        elif pli == 2:
            ln = 4
        else:
            ln = h[p] & 0x7F
            if h[p] & 0x80:
                ln = (h[p] & 0x7F) << 8 | h[p + 1]; p += 1
            p += 1
        if pid == 0x0C:
            return h[p + 1:p + ln].decode('latin-1', 'replace')
        p += ln
    return None
