"""Acceptance reference numbers (T-054): printed next to the effective ones, they do not change norms or verdicts.

P4: noise and averaging gain without the fixed ADC lane pattern (phase j mod 8) and the size of the pattern itself.
P2 over USB: share of USB stuffed bits in the record, packets per microframe, device time (device_stat[13]).
Basis — analysis of the P4 noise and P2 USB rate (problem 1, section 2a)."""
import numpy as np

REF_NOTE = 'reference'
PHASES = 8                      # ADC lanes: sample j comes from lane j mod 8
PKT = 512                       # USB high-speed bulk packet, bytes
UFRAME_PER_S = 8000             # microframes per second
DEVICE_STAT_TIME_US = 13        # device_stat field: core time from stream open to the last block, µs
STUFF_NOTE = 'a run of ones breaks at the packet boundary (CRC16 unknown): correction < 0.1 %'


def noise_sigma_hi(x):
    """Like modes.noise_sigma (upper 3/4 of the spectrum), kept separate here so as not to pull in modes."""
    x = np.asarray(x, np.float64)
    x = x - x.mean()
    n = len(x)
    X = np.fft.rfft(x)
    hi = X[len(X) // 4:]
    return float(np.sqrt(np.mean(np.abs(hi) ** 2) / n))


def remove_pattern(x, phases=PHASES):
    """Subtract the median of each of the `phases` phases (fixed lane pattern); the length is cut to a multiple of phases."""
    x = np.asarray(x, np.float64)
    n = len(x) // phases * phases
    x = x[:n].copy()
    for k in range(phases):
        x[k::phases] -= np.median(x[k::phases])
    return x


def pattern_size(x, phases=PHASES):
    """Pattern size, codes: peak-to-peak (max − min) of the phase medians."""
    x = np.asarray(x, np.float64)
    med = [np.median(x[k::phases]) for k in range(phases)]
    return float(max(med) - min(med))


def noise_sigma_diff(x, phases=PHASES):
    """Random noise of one lane: robust (MAD) σ estimate from differences of samples `phases` apart (the same lane,
    the fixed pattern and slow signal cancel, outliers do not matter). Matches the analysis script p4a.py (section 2a)."""
    x = np.asarray(x, np.float64)
    d = x[phases:] - x[:-phases]
    return float(1.4826 * np.median(np.abs(d - np.median(d))) / np.sqrt(2))


def noise_ref(single, mean, added):
    """P4 reference numbers: dict or None. single — one frame (codes), mean — the average; added — number of frames summed.
    ratio — gain from differences 8 samples apart (the main reference measure); ratio_spectrum — the former measure
    after subtracting the phase medians (sensitive to lane outliers 255 and to edges — understates)."""
    single = np.asarray(single, np.float64)[:len(mean)]
    mean = np.asarray(mean, np.float64)
    if len(single) < 256 or len(mean) < 256:
        return None
    s1, sm = noise_sigma_diff(single), noise_sigma_diff(mean)
    q1, qm = noise_sigma_hi(remove_pattern(single)), noise_sigma_hi(remove_pattern(mean))
    return dict(single_codes=round(s1, 4), mean_codes=round(sm, 4),
                ratio=round(s1 / sm, 3) if sm else None, expected_ratio=round(float(np.sqrt(added)), 3),
                ratio_spectrum=round(q1 / qm, 3) if qm else None,
                pattern_codes_single=round(pattern_size(single), 2), pattern_codes_mean=round(pattern_size(mean), 2),
                method='σ from differences 8 samples apart (MAD/√2); pattern — peak-to-peak of the 8 phase medians; %s' % REF_NOTE)


def noise_ref_line(r):
    if not r:
        return 'reference: without lane pattern — no data'
    return ('reference: without lane pattern noise %.3f → %.3f codes, gain %s times (√N = %s; by spectrum %s); lane pattern: frame %.1f, mean %.1f codes'
            % (r['single_codes'], r['mean_codes'], r['ratio'], r['expected_ratio'], r['ratio_spectrum'],
               r['pattern_codes_single'], r['pattern_codes_mean']))


def _stuff_table():
    T = np.zeros((6, 256, 2), np.uint8)
    for s in range(6):
        for b in range(256):
            c, k = s, 0
            for i in range(8):            # USB: bits LSB first, a 0 is inserted after 6 ones
                if b >> i & 1:
                    c += 1
                    if c == 6:
                        k += 1
                        c = 0
                else:
                    c = 0
            T[s, b] = (c, k)
    return T


_T = None


def stuff_fraction(a, pkt=PKT):
    """(share of stuffed bits among record bits, insertions per packet — array). In packets of `pkt` bytes, a tail shorter than a packet is not counted."""
    global _T
    if _T is None:
        _T = _stuff_table()
    a = np.asarray(a).reshape(-1)
    n = a.size // pkt * pkt
    if n == 0:
        return None, np.zeros(0, np.uint32)
    per = []
    step = pkt << 13
    for o in range(0, n, step):
        x = a[o:min(o + step, n)].reshape(-1, pkt)
        st = np.zeros(x.shape[0], np.uint8)
        k = np.zeros(x.shape[0], np.uint32)
        for j in range(pkt):
            r = _T[st, x[:, j]]
            st, k = r[:, 0], k + r[:, 1]
        per.append(k)
    per = np.concatenate(per)
    return float(per.sum()) / (n * 8.0), per


def upload_ref(data, receive=None, device_stat=None):
    """P2 upload reference numbers: data — record bytes (ndarray uint8) or None; receive — json['receive']/upload reply;
    device_stat — list of fields. Packets per microframe = MB/s (PC) / 512 B / 8000."""
    out = dict(note=REF_NOTE)
    if data is not None:
        f, per = stuff_fraction(data)
        out['stuff_fraction'] = None if f is None else round(f, 4)
        out['stuff_per_packet_max'] = int(per.max()) if len(per) else None
    mbps = (receive or {}).get('MBps')
    if mbps:
        out['packets_per_uframe'] = round(mbps * 1e6 / PKT / UFRAME_PER_S, 2)
    if device_stat and len(device_stat) > DEVICE_STAT_TIME_US and device_stat[DEVICE_STAT_TIME_US]:
        out['device_us'] = int(device_stat[DEVICE_STAT_TIME_US])
        b = (receive or {}).get('bytes_in')
        if b:
            out['packets_per_uframe_device'] = round(b / PKT / (out['device_us'] / 1e6) / UFRAME_PER_S, 2)
    return out


def upload_ref_line(r):
    """Line for printing."""
    p = []
    if r.get('stuff_fraction') is not None:
        p.append('USB stuffed bits %.1f %%' % (100 * r['stuff_fraction']))
    if 'packets_per_uframe' in r:
        p.append('packets per microframe %.2f (by PC time)' % r['packets_per_uframe'])
    if 'device_us' in r:
        p.append('device time %d µs' % r['device_us'])
    return 'reference: ' + ', '.join(p) if p else 'reference: no data'
