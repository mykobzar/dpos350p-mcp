"""P-9 B1b: FAST series reception on the PC — a file of consecutive blocks and a JSON summary next to it.

The `.dps2` file — DPS2 blocks back to back without padding to 512 (the same form that `dps2usb.c` put_block writes: 32-byte header + data);
on the device it is written by the reception stream `usbnative.NativeUsb.rx_start` (EP1), in the model — by `ep1_to_blocks` below from the EP1 bytes.
`read_series` assembles the series frames from the file in order: description (kind 1), frames (kind 5: 16 bytes of the design header as is + samples),
gaps (kind 3, reason 6), app marks (kind 4: 0x103 FIFO, 0x104 header malformed, 0x105 out of order, 0x106 repeat),
end (kind 2); checks the CRC of each block, consecutive block numbers, first-sample number = frame mark × 16 (two channels × 8) and
consecutive design frame numbers (except those marked by a gap). `summary` — JSON summary. `receive` — reception from the device over USB (not tested
on the device)."""
import json
import struct
import time
import zlib

MAGIC = b'DPS2'
K_DATA, K_DESC, K_END, K_GAP, K_MARK, K_FRAME = range(6)
MARKS = {0x103: 'fifo', 0x104: 'bad_header', 0x105: 'order', 0x106: 'dup'}
SERIES_READ, STREAM_CLOSE, STREAM_RESEND, STREAM_STAT = 0x0242, 0x0021, 0x0022, 0x0023


def parse_header(b):
    sid, kind, codec, bits, seq, first, ns, plen, crc = struct.unpack_from('<BBBBIQIII', b, 4)
    return dict(stream=sid, kind=kind, codec=codec, bits=bits, seq=seq, first=first, n=ns, plen=plen, crc=crc)


def ep1_to_blocks(data):
    """EP1 bytes (each block padded to 512) → [(header, data)] with a valid CRC; bad ones are counted (like dps2usb.c parse)."""
    out, bad, pos = [], 0, 0
    while len(data) - pos >= 32:
        if data[pos:pos + 4] != MAGIC:
            bad += 1
            pos += 512
            continue
        h = parse_header(data[pos:pos + 32])
        step = (32 + h['plen'] + 511) & ~511
        if len(data) - pos < step:
            break
        blk = bytes(data[pos:pos + 32 + h['plen']])
        if zlib.crc32(blk[32:], zlib.crc32(blk[:28])) & 0xFFFFFFFF == h['crc']:
            out.append(blk)
        else:
            bad += 1
        pos += step
    return out, bad


def write_blocks(path, blocks, mode='wb'):
    with open(path, mode) as f:
        for b in blocks:
            f.write(b)


def read_blocks(path):
    """.dps2 file → {block number: (header, data)}; a repeat (re-fetch) with the same CRC — one; invalid CRC — into bad."""
    got, bad = {}, []
    with open(path, 'rb') as f:
        data = f.read()
    pos = 0
    while pos + 32 <= len(data):
        h = parse_header(data[pos:pos + 32])
        if data[pos:pos + 4] != MAGIC or pos + 32 + h['plen'] > len(data):
            bad.append(pos)
            break
        p = data[pos + 32:pos + 32 + h['plen']]
        if zlib.crc32(p, zlib.crc32(data[pos:pos + 28])) & 0xFFFFFFFF != h['crc']:
            bad.append(h['seq'])
        else:
            got.setdefault(h['seq'], (h, p))
        pos += 32 + h['plen']
    return got, bad


def read_series(path):
    """Series frames from the file: dict(desc, end, frames=[dict(index, header, no, ts, first, data, marks, lost_before)], gaps, problems)."""
    got, bad = read_blocks(path)
    problems = ['crc: %s' % bad] if bad else []
    if not got:
        return dict(desc=None, end=None, frames=[], gaps=[], problems=problems + ['no blocks'])
    last = max(got)
    missing = [s for s in range(last + 1) if s not in got]
    if missing:
        problems.append('missing blocks: %s' % missing[:20])
    desc = end = None
    frames, gaps, pend_marks, pend_lost = [], [], [], 0
    for s in range(last + 1):
        if s not in got:
            continue
        h, p = got[s]
        if h['kind'] == K_DESC:
            desc = json.loads(p.decode())
        elif h['kind'] == K_END:
            end = json.loads(p.decode())
        elif h['kind'] == K_GAP:
            why, lost, before, after = struct.unpack_from('<4I', p)
            if why == 6:
                gaps.append(dict(lost=lost, no_before=before, no_after=after, at=len(frames)))
                pend_lost += lost
            else:
                problems.append('block %d unavailable (kind 3 reason %d)' % (s, why))
        elif h['kind'] == K_MARK:
            typ, _, fi, _ = struct.unpack_from('<4I', p)
            pend_marks.append(MARKS.get(typ, hex(typ)))
        elif h['kind'] == K_FRAME:
            hd = p[:16]
            ok = hd[:3] == b'\x46\x23\x13' and _xor(hd[:15]) == hd[15]
            ts = int.from_bytes(hd[6:11], 'little')
            frames.append(dict(header=hd, ok=ok, no=hd[4] | hd[5] << 8, ts40=ts, first=h['first'], data=p[16:],
                               n=h['n'], n_total=h['n'], parts=1, marks=pend_marks, lost_before=pend_lost))
            pend_marks, pend_lost = [], 0
        elif h['kind'] == K_DATA and frames and frames[-1]['parts']:
            # Wi-Fi: a frame longer than a datagram — kind 5 carries the header and the beginning, the rest — kind 0 blocks back to back,
            # whose "first sample number" continues the frame count (first + samples already received); a block does not cross into another frame
            f = frames[-1]
            if h['first'] != f['first'] + f['n_total']:
                problems.append('frame block %d: continuation at sample %d, expected %d' % (s, h['first'],
                                                                                          f['first'] + f['n_total']))
            f['data'] = f['data'] + p
            f['n_total'] += h['n']
            f['parts'] += 1
    if desc:
        k = 8 if desc['series']['channels'] == 2 else 16
        for i, f in enumerate(frames):
            f['index'] = desc['series']['first'] + i
            if f['ok'] and (f['first'] // k) & ((1 << 40) - 1) != f['ts40']:
                problems.append('frame %d: first sample %d != timestamp %d x %d' % (f['index'], f['first'], f['ts40'], k))
            if len(f['data']) != f['n_total'] or f['n_total'] != desc['series']['frame_samples'] * (2 if k == 8 else 1):
                problems.append('frame %d: %d samples' % (f['index'], len(f['data'])))
        if len(frames) != desc['series']['count']:
            problems.append('frames %d != count %d' % (len(frames), desc['series']['count']))
    else:
        problems.append('no description block')
    if end is None:
        problems.append('no end block')
    for a, b in zip(frames, frames[1:]):         # design numbers consecutive (modulo 65 536), except those marked by a gap
        if a['ok'] and b['ok'] and (b['no'] - a['no'] - 1 - b['lost_before']) & 0xFFFF and 'order' not in b['marks'] \
                and 'dup' not in b['marks']:
            problems.append('frame numbers %d -> %d without a gap block' % (a['no'], b['no']))
    return dict(desc=desc, end=end, frames=frames, gaps=gaps, problems=problems, blocks=last + 1, missing=missing)


def _xor(b):
    x = 0
    for c in b:
        x ^= c
    return x


def summary(path, out_json=None, receive=None):
    """JSON summary next to the file: frames, numbers, gaps, marks, end, found mismatches."""
    s = read_series(path)
    fr = s['frames']
    d = dict(file=path, blocks=s.get('blocks', 0), missing_blocks=len(s.get('missing', [])), frames=len(fr),
             first_index=fr[0]['index'] if fr and 'index' in fr[0] else None,
             numbers=[fr[0]['no'], fr[-1]['no']] if fr else None, gaps=s['gaps'],
             marked={m: sum(m in f['marks'] for f in fr) for m in MARKS.values()},
             bad_headers=sum(not f['ok'] for f in fr), series=s['desc']['series'] if s['desc'] else None,
             end=s['end'], problems=s['problems'], ok=not s['problems'])
    if receive is not None:
        d['receive'] = receive
    with open(out_json or path + '.json', 'w') as f:
        json.dump(d, f, ensure_ascii=False, indent=1)
    return d


def read_request(stream_id, first=0, count=0, transport=2):
    """SERIES_READ: u8 stream, u8 transport (1 Wi-Fi, 2 USB), u16 0, u32 first frame, u32 count (0 — all)."""
    return struct.pack('<BBHII', stream_id, transport, 0, first, count)


def receive(link, usb, path, stream_id=1, first=0, count=0, idle_s=10.0, resend_rounds=3, read_cmd=SERIES_READ):
    """From the device over USB: EP1 reception into a file (usb — usbnative.NativeUsb), SERIES_READ over the control channel link, waiting for the
    end block, re-fetch of missing blocks (STREAM_RESEND), summary. Not tested on the device (P-9 B1b)."""
    usb.rx_start(path)
    st = {}
    try:
        link.request(read_cmd, read_request(stream_id, first, count))
        t_last, n_last = time.time(), -1
        while True:
            st = usb.stats()
            if st.get('end_seen'):
                break
            if st.get('blocks') != n_last:
                n_last, t_last = st.get('blocks'), time.time()
            elif time.time() - t_last > idle_s:
                break
            time.sleep(0.05)
        for _ in range(resend_rounds):
            usb.rx_stop()
            got, _ = read_blocks(path)
            last = max(got) if got else 0
            miss = [s for s in range(last + 1) if s not in got]
            usb.rx_start(path + '.resend')
            if not miss:
                break
            pairs = []
            for s in miss:
                if pairs and pairs[-1][0] + pairs[-1][1] == s:
                    pairs[-1][1] += 1
                else:
                    pairs.append([s, 1])
            pairs = pairs[:32]
            link.request(STREAM_RESEND, struct.pack('<BBH', stream_id, len(pairs), 0) +
                         b''.join(struct.pack('<II', a, n) for a, n in pairs))
            time.sleep(1.0)
            usb.rx_stop()
            with open(path + '.resend', 'rb') as f, open(path, 'ab') as o:
                o.write(f.read())
            usb.rx_start(path + '.resend')
    finally:
        usb.rx_stop()
    return summary(path, receive=rx_rate(st))


def rx_rate(st):
    """Reception speed as in the P-9v4 bench (Ts-14): bytes on the line / (t_last − t_first) — the first and last received piece, not the call
    time. st — receiver statistics (usbnative: bytes_in, t_first, t_last)."""
    dt = (st.get('t_last', 0) - st.get('t_first', 0)) or 0
    out = {k: st.get(k) for k in ('blocks', 'bytes_in', 'payload', 'bad_crc', 'seq_gaps', 'end_seen', 't_first', 't_last')
           if k in st}
    out['MBps'] = round(st.get('bytes_in', 0) / dt / 1e6, 3) if dt > 0 else None
    return out


def receive_wifi(link, path, esp_host, pc_ip=None, udp_port=5003, stream_id=1, first=0, count=0, idle_s=3.0,
                 resend_rounds=6, esp_sec=120, esp_setup=None, local_ip=None, read_cmd=SERIES_READ):
    """From the device over Wi-Fi: UDP, one datagram — one block (kind 5, continuation kind 0 — as is). The ESP is configured
    from the PC (POST wtest/start, like stream_cli), SERIES_READ with transport 1 over the control channel link, blocks are assembled by number
    (duplicates and corrupted ones are counted), missing ones — STREAM_RESEND (≤ 32 ranges at a time) until the end block or resend_rounds;
    the back part the device has already overwritten arrives as a kind 3 block with the same number and stays in the file (marking — read_series).
    File — blocks back to back without padding (like dps2usb.c), JSON summary next to it. esp_host None — do not configure the ESP (the fake
    device sends by itself). Not tested on the device (P-10 Z2)."""
    import socket
    from . import proto2 as P2
    from . import stream as S
    got, bad, dups, n_dg = {}, 0, 0, 0
    t_first = t_last = None
    nbytes = 0
    end_seq = None
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 32 << 20)
    sock.bind(('0.0.0.0', udp_port))
    sock.settimeout(0.05)
    port = sock.getsockname()[1]
    started = False
    try:
        if esp_host:
            if esp_setup is None:
                from .stream_cli import esp_setup as esp_setup
            pc_ip = pc_ip or local_ip or S.local_ip_toward(esp_host.split(':')[0])
            esp_setup(esp_host, pc_ip, port, esp_sec)
            started = True

        def pump(until, idle):
            nonlocal bad, dups, n_dg, t_first, t_last, nbytes, end_seq
            t_act = time.monotonic()
            while time.monotonic() < until:
                try:
                    dg = sock.recv(2048)
                except socket.timeout:
                    if time.monotonic() - t_act > idle:
                        return
                    continue
                t = time.monotonic()
                t_act = t
                n_dg += 1
                try:
                    b = P2.parse_block(dg)
                except P2.BlockError:
                    bad += 1
                    continue
                if b.stream_id != stream_id:
                    continue
                if b.block_seq in got:
                    dups += 1
                    if got[b.block_seq][1].kind == P2.KIND_GAP and b.kind != P2.KIND_GAP:
                        got[b.block_seq] = (bytes(dg), b)              # re-fetched block instead of "overwritten"
                    continue
                if t_first is None:
                    t_first = t
                t_last = t
                nbytes += len(dg)
                got[b.block_seq] = (bytes(dg), b)
                if b.kind == P2.KIND_END:
                    end_seq = b.block_seq

        def missing():
            last = end_seq if end_seq is not None else (max(got) if got else -1)
            return [q for q in range(last + 1) if q not in got]

        link.request(read_cmd, read_request(stream_id, first, count, transport=1))
        pump(time.monotonic() + 600, idle_s)
        rounds = 0
        while rounds < resend_rounds and (missing() or end_seq is None):
            miss = missing()
            if not miss:                                    # end did not arrive: ask where the stream is
                try:
                    stt = P2.unpack_stat(link.request(STREAM_STAT, bytes([stream_id])))
                    if stt.get('next_seq', 0) > (max(got) + 1 if got else 0):
                        miss = list(range(max(got) + 1 if got else 0, stt['next_seq']))
                except Exception:                               # noqa: BLE001 — the control channel did not break reception
                    pass
                if not miss:
                    break
            pairs = []
            for q in miss:
                if pairs and pairs[-1][0] + pairs[-1][1] == q:
                    pairs[-1][1] += 1
                else:
                    pairs.append([q, 1])
            link.request(STREAM_RESEND, struct.pack('<BBH', stream_id, len(pairs[:32]), 0) +
                         b''.join(struct.pack('<II', a, n) for a, n in pairs[:32]))
            pump(time.monotonic() + 5.0, 0.5)
            rounds += 1
        try:
            link.request(STREAM_CLOSE, bytes([stream_id]))
        except Exception:                                       # noqa: BLE001 — the stream may have ended by itself
            pass
    finally:
        sock.close()
        if started:
            try:
                from .stream_cli import esp_http
                esp_http(esp_host, '/api/wtest/stop')
            except Exception:                                   # noqa: BLE001
                pass
    write_blocks(path, [got[q][0] for q in sorted(got)])
    dt = (t_last - t_first) if t_first is not None and t_last is not None and t_last > t_first else 0
    rx = dict(blocks=len(got), datagrams=n_dg, bad_crc=bad, duplicates=dups, bytes_in=nbytes, resend_rounds=rounds,
              end_seen=end_seq is not None, missing=len(missing()), t_first=t_first, t_last=t_last,
              MBps=round(nbytes / dt / 1e6, 3) if dt else None)
    return summary(path, receive=rx)
