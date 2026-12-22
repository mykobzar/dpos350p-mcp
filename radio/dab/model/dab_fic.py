"""FIC: depuncture, Viterbi, energy dispersal, FIB CRC (EN §11.2, §10, §5.2) and FIG parsing (EN §5.2, §6, §8)."""
import datetime
import numpy as np
import dab_std as S

PRBS768 = S.prbs(768)

# EBU Latin (EN 300 401 annex C / ETSI TS 101 756 table 1): only the non-ASCII code points we need
EBU = {0x80: 'á', 0x81: 'à', 0x82: 'é', 0x83: 'è', 0x84: 'í', 0x85: 'ì', 0x86: 'ó', 0x87: 'ò', 0x88: 'ú',
       0x89: 'ù', 0x8A: 'Ñ', 0x8B: 'Ç', 0x8C: 'Ş', 0x8D: 'ß', 0x8E: '¡', 0x8F: 'Ĳ', 0x90: 'â', 0x91: 'ä',
       0x92: 'ê', 0x93: 'ë', 0x94: 'î', 0x95: 'ï', 0x96: 'ô', 0x97: 'ö', 0x98: 'û', 0x99: 'ü', 0x9A: 'ñ',
       0x9B: 'ç', 0x9C: 'ş', 0xC1: 'Á', 0xC2: 'À', 0xC3: 'É', 0xC4: 'È', 0xD1: 'Â', 0xD2: 'Ä',
       0xD3: 'Ê', 0xD4: 'Ë', 0xD6: 'Ô', 0xD7: 'Ö', 0xD8: 'Û', 0xD9: 'Ü'}


def decode_text(b, charset=0):
    if charset == 15:
        return bytes(b).decode('utf-8', 'replace')
    if charset == 4:
        return bytes(b).decode('latin-1')
    return ''.join(EBU.get(c, chr(c) if 0x20 <= c < 0x7F else '?') for c in b)


def fic_decode(soft9216):
    """One frame of FIC soft bits (symbols 2..4) -> list of 12 (FIB bytes, crc_ok), plus pre-Viterbi errors."""
    blocks = np.asarray(soft9216).reshape(4, 2304)
    mother = np.zeros((4, S.FIC_MASK.size), np.float32)
    mother[:, S.FIC_MASK] = blocks
    dec = S.viterbi(mother)
    fibs, perr = [], 0
    for b in range(4):
        reenc = S.conv_encode(dec[b])[S.FIC_MASK]
        perr += int(np.sum(reenc != (blocks[b] < 0)))
        bits = dec[b] ^ PRBS768
        for i in range(3):
            fib = S.bits2bytes(bits[256 * i:256 * (i + 1)])
            fibs.append((fib, S.crc_ok(fib)))
    return fibs, perr


class Ensemble:
    def __init__(self):
        self.eid = None; self.label = None; self.subch = {}; self.services = {}; self.labels = {}
        self.pty = {}; self.time = None; self.lto = None; self.ecc = None; self.cif_count = None
        self.figs = {}

    def parse_fib(self, fib):
        i = 0
        while i < 30:
            h = fib[i]
            if h == 0xFF:
                break
            typ, ln = h >> 5, h & 31
            body = fib[i + 1:i + 1 + ln]
            i += 1 + ln
            if typ == 0 and ln:
                self.fig0(body)
            elif typ == 1 and ln:
                self.fig1(body)

    def fig0(self, b):
        cn, oe, pd, ext = b[0] >> 7, (b[0] >> 6) & 1, (b[0] >> 5) & 1, b[0] & 31
        self.figs[f'0/{ext}'] = self.figs.get(f'0/{ext}', 0) + 1
        d = b[1:]
        if oe:
            return
        if ext == 0 and len(d) >= 4:                          # EN §6.4 ensemble information
            self.eid = d[0] << 8 | d[1]
            self.cif_count = ((d[2] & 31) * 250 + d[3])
        elif ext == 1:                                         # EN §6.2.1 sub-channel organization
            j = 0
            while j + 3 <= len(d):
                sid, sa = d[j] >> 2, (d[j] & 3) << 8 | d[j + 1]
                if d[j + 2] & 0x80 == 0:                       # short form: UEP table index
                    self.subch[sid] = dict(start=sa, uep=d[j + 2] & 63); j += 3
                else:
                    if j + 4 > len(d):
                        break
                    opt, lvl = (d[j + 2] >> 4) & 7, (d[j + 2] >> 2) & 3
                    size = (d[j + 2] & 3) << 8 | d[j + 3]
                    prof, rate = S.eep_profile(opt, lvl, size)
                    self.subch[sid] = dict(start=sa, size=size, opt=opt, level=lvl, rate=rate,
                                           prot=f"EEP {lvl + 1}-{'AB'[opt]}")
                    j += 4
        elif ext == 2:                                         # EN §6.3.1 basic service and component def.
            j = 0
            while j < len(d):
                n = 4 if pd else 2
                if j + n + 1 > len(d):
                    break
                sid = int.from_bytes(bytes(d[j:j + n]), 'big'); j += n
                ncomp = d[j] & 15; j += 1
                comps = []
                for _ in range(ncomp):
                    if j + 2 > len(d):
                        break
                    tm = d[j] >> 6
                    comps.append(dict(tmid=tm, ty=d[j] & 63, subch=d[j + 1] >> 2, ps=(d[j + 1] >> 1) & 1))
                    j += 2
                self.services[sid] = comps
        elif ext == 9 and len(d) >= 2:                         # EN §8.1.3.2 country, LTO
            lto = d[0] & 63
            self.lto = (-1 if lto & 32 else 1) * (lto & 31) * 0.5
            self.ecc = d[1]
        elif ext == 10 and len(d) >= 4:                        # EN §8.1.3.1 date and time
            mjd = (d[0] & 0x7F) << 10 | d[1] << 2 | d[2] >> 6
            utc_flag = (d[2] >> 3) & 1
            hh = (d[2] & 7) << 2 | d[3] >> 6
            mm = d[3] & 63
            ss = ms = 0
            if utc_flag and len(d) >= 6:
                ss, ms = d[4] >> 2, (d[4] & 3) << 8 | d[5]
            date = datetime.date(1858, 11, 17) + datetime.timedelta(days=mjd)
            self.time = datetime.datetime(date.year, date.month, date.day, hh, mm, ss, ms * 1000)
        elif ext == 17:                                        # EN §8.1.5 programme type
            j = 0
            while j + 4 <= len(d):
                sid = d[j] << 8 | d[j + 1]
                self.pty[sid] = d[j + 3] & 31
                j += 4

    def fig1(self, b):
        cs, oe, ext = b[0] >> 4, (b[0] >> 3) & 1, b[0] & 7
        self.figs[f'1/{ext}'] = self.figs.get(f'1/{ext}', 0) + 1
        if oe or len(b) < 19:
            return
        ident = b[1] << 8 | b[2]
        txt = decode_text(b[3:19], cs)
        if ext == 0:                                           # EN §8.1.13 ensemble label
            self.label = (ident, txt)
        elif ext == 1:                                         # service label (16-bit SId)
            self.labels[ident] = txt


PTY_NAMES = ['None', 'News', 'Current Affairs', 'Information', 'Sport', 'Education', 'Drama', 'Culture',
             'Science', 'Varied', 'Pop Music', 'Rock Music', 'Easy Listening', 'Light Classical',
             'Serious Classical', 'Other Music', 'Weather', 'Finance', "Children's", 'Social Affairs',
             'Religion', 'Phone In', 'Travel', 'Leisure', 'Jazz', 'Country', 'National Music',
             'Oldies', 'Folk', 'Documentary']
