"""Log on the PC (24 INSTR 2: we do not write to the device disk): background polling of the device and recording to
~/dpos-data/dpos350p/data/logs/<name>/ — samples.csv (numbers and texts: time, source, device, field, value, unit, text),
events.jsonl (analyzer events, each new snapshot once), meta.json; report — report.png / report.html.

Sources are functions without arguments (the MCP server provides them on top of its own connection):
  values()       → [{'address', 'chip', 'values': {field: "230.1 V"}}]          (Dpos.decode_values)
  measurements() → {'CH1': {'vpp': (number, 'V'), …}, …}                       (device auto-measurements)
  events()       → (snapshot_seq, [event, …])                               (Dpos.decode_events + event_fields)
"""
import csv
import datetime
import json
import os
import re
import threading
import time

NUM = re.compile(r'^\s*(-?\d+(?:\.\d+)?)\s*(.*)$')


def parse_value(text, field=''):
    """'230.1 V' → (230.1, 'V', text); '0xF8' → (248, '', text); otherwise (None, '', text). Fields lat / lon: N/S/E/W → sign, 'deg'."""
    t = str(text).strip()
    if re.fullmatch(r'0x[0-9A-Fa-f]+', t):
        return int(t, 16), '', t
    m = NUM.match(t)
    if m and not re.match(r'^\d+[:.]\d+[:.]\d+', t):     # time / date — as text
        v, unit = float(m.group(1)), m.group(2).strip()
        if field in ('lat', 'lon') and unit in ('N', 'S', 'E', 'W'):   # GPS coordinates: south / west — with a minus sign
            return (-v if unit in ('S', 'W') else v), 'deg', t
        return v, unit, t
    return None, '', t


class Logger:
    FIELDS = ['time', 't_s', 'source', 'device', 'field', 'value', 'unit', 'text']

    def __init__(self, out_dir, sources, interval_s=1.0, duration_s=None, clock=time.time, sleep=time.sleep):
        self.dir, self.sources, self.interval = out_dir, dict(sources), max(0.2, float(interval_s))
        self.duration, self.clock, self.sleep = duration_s, clock, sleep
        os.makedirs(out_dir, exist_ok=True)
        self.t0 = None
        self.rows = self.events = self.polls = self.errors = 0
        self.last, self.last_error, self.last_snap = {}, None, None
        self._stop = threading.Event()
        self._thread = None
        self._csv = open(os.path.join(out_dir, 'samples.csv'), 'a', newline='')
        self._w = csv.writer(self._csv)
        if self._csv.tell() == 0:
            self._w.writerow(self.FIELDS)
        self._ev = open(os.path.join(out_dir, 'events.jsonl'), 'a')
        self._meta(started=datetime.datetime.now().isoformat(timespec='seconds'))

    def _meta(self, **kw):
        path = os.path.join(self.dir, 'meta.json')
        m = json.load(open(path)) if os.path.exists(path) else {}
        m.update(sources=sorted(self.sources), interval_s=self.interval, duration_s=self.duration, **kw)
        json.dump(m, open(path, 'w'), ensure_ascii=False, indent=1)

    def _row(self, now, source, device, field, value):
        if isinstance(value, tuple):                     # (number, unit) — auto-measurements: 6 significant digits
            num, unit = float('%.6g' % value[0]), value[1]
            text = '%s %s' % (num, unit)
        else:
            num, unit, text = parse_value(value, field)
        self._w.writerow([datetime.datetime.fromtimestamp(now).isoformat(timespec='milliseconds'), round(now - self.t0, 3),
                          source, device, field, '' if num is None else num, unit, text])
        self.rows += 1
        self.last['%s/%s' % (device, field)] = text

    def step(self):
        """One poll of all sources (an error in one does not affect the others)."""
        now = self.clock()
        if self.t0 is None:
            self.t0 = now
        self.polls += 1
        for name, fn in self.sources.items():
            try:
                data = fn()
            except Exception as e:                       # the device dropped out, the analyzer is off… — keep looping
                self.errors += 1
                self.last_error = '%s: %s' % (name, e)
                continue
            if name == 'values':
                for dv in data:
                    dev = '%s %s' % (dv['chip'], dv['address'])
                    if 'age_s' in dv:                    # age of the values: the device may have gone silent
                        self._row(now, 'values', dev, 'age_s', (dv['age_s'], 's'))
                    for k, v in (dv.get('values') or {}).items():
                        self._row(now, 'values', dev, k, v)
                    for i, r in enumerate(dv.get('display_rows') or []):
                        self._row(now, 'values', dev, 'row%d' % i, r)
            elif name == 'measurements':
                for ch, vals in data.items():
                    for k, v in vals.items():
                        self._row(now, 'measurements', ch, k, v)
            elif name == 'events':
                snap, evs = data
                if snap is not None and snap != self.last_snap:
                    self.last_snap = snap
                    for e in evs:
                        self._ev.write(json.dumps(dict(time=round(now - self.t0, 3), snap=snap, **e), ensure_ascii=False) + '\n')
                        self.events += 1
        self._csv.flush()
        self._ev.flush()

    def _run(self):
        try:
            while not self._stop.is_set():
                t = self.clock()
                self.step()
                if self.duration and self.clock() - self.t0 >= self.duration:
                    break
                self._stop.wait(max(0.0, self.interval - (self.clock() - t)))
        finally:
            self._close()

    def start(self):
        self._thread = threading.Thread(target=self._run, name='dpos-logger', daemon=True)
        self._thread.start()
        return self

    def running(self):
        return self._thread is not None and self._thread.is_alive()

    def stop(self, timeout=5.0):
        self._stop.set()
        if self._thread:
            self._thread.join(timeout)
        self._close()
        return self.status()

    def _close(self):
        if not self._csv.closed:
            self._csv.close()
            self._ev.close()
            self._meta(stopped=datetime.datetime.now().isoformat(timespec='seconds'), rows=self.rows, events=self.events,
                       polls=self.polls, errors=self.errors)

    def status(self):
        return dict(dir=self.dir, running=self.running(), polls=self.polls, rows=self.rows, events=self.events,
                    errors=self.errors, last_error=self.last_error, elapsed_s=round(self.clock() - self.t0, 1) if self.t0 else 0,
                    last=dict(list(self.last.items())[-40:]))


def report(log_dir, max_series=16):
    """Plots of numeric quantities over time + table (min / max / mean / last) → report.png, report.html."""
    import html
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt

    series = {}
    with open(os.path.join(log_dir, 'samples.csv'), newline='') as f:
        for r in csv.DictReader(f):
            if r['value'] == '':
                continue
            series.setdefault((r['device'], r['field'], r['unit']), []).append((float(r['t_s']), float(r['value'])))
    varying = [k for k in sorted(series) if len({y for _, y in series[k]}) > 1]
    flat = [k for k in sorted(series) if k not in varying]
    keys = (varying + flat)[:max_series] if len(varying) < 3 else varying[:max_series]   # flat ones — in the table
    stats = []
    for k in sorted(series):
        v = [y for _, y in series[k]]
        g = lambda x: float('%.6g' % x)
        stats.append(dict(device=k[0], field=k[1], unit=k[2], n=len(v), min=g(min(v)), max=g(max(v)), mean=g(sum(v) / len(v)),
                          last=g(v[-1])))
    png = os.path.join(log_dir, 'report.png')
    if keys:
        fig, axes = plt.subplots(len(keys), 1, figsize=(11, 1.9 * len(keys) + 0.6), sharex=True, squeeze=False)
        for ax, k in zip(axes[:, 0], keys):
            t, y = zip(*series[k])
            ax.plot(t, y, lw=0.9, marker='.' if len(t) < 60 else None, ms=3)
            ax.set_ylabel('%s\n%s%s' % (k[0][:22], k[1], ' [%s]' % k[2] if k[2] else ''), fontsize=7)
            ax.grid(alpha=0.3)
        axes[-1, 0].set_xlabel('time from the start of the log, s' + ('  ·  unchanged (in the table): %d' % len(flat)
                                                                 if len(varying) >= 3 and flat else ''))
        fig.suptitle(os.path.basename(log_dir.rstrip('/')))
        fig.tight_layout()
        fig.savefig(png, dpi=90)
        plt.close(fig)
    rows = ''.join('<tr><td>%s</td><td>%s</td><td>%s</td><td>%d</td><td>%g</td><td>%g</td><td>%g</td><td>%g</td></tr>'
                   % (html.escape(s['device']), html.escape(s['field']), html.escape(s['unit']), s['n'], s['min'], s['max'],
                      s['mean'], s['last']) for s in stats)
    page = ('<!doctype html><meta charset="utf-8"><title>%s</title><h2>%s</h2>%s<table border=1 cellpadding=3>'
            '<tr><th>device</th><th>field</th><th>unit</th><th>n</th><th>min</th><th>max</th><th>mean</th><th>last</th></tr>'
            '%s</table>' % (html.escape(log_dir), html.escape(log_dir), '<img src="report.png">' if keys else '', rows))
    out = os.path.join(log_dir, 'report.html')
    open(out, 'w').write(page)
    return dict(png=png if keys else None, html=out, series=len(series), stats=stats[:40])
