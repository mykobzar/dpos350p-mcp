#!/usr/bin/env python3
"""MCP v2 guide check: every call from the ```call blocks runs on a fake device
(dpos2.mcp2.fake_capture: P1, CAPTURE/MEAS_READ, channels, clock, calibration, events; stream over UDP via the "ESP") the same way
the model makes it (mcp.call_tool). A line with "# refused without …" must end with a clear refusal, the rest with success.
It also checks that the configuration JSON fragment from §5 parses and starts the server (import of main).

  cd host && ../.venv/bin/python ../tools/mcp2_guide_check.py [--doc ../dpos350p/docs/62_mcp_v2_guide.md] [-v]
Exit code 0: all calls as expected."""
import argparse
import asyncio
import json
import os
import re
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
DOC = os.path.join(HERE, '..', 'dpos350p', 'docs', '62_mcp_v2_guide.md')


def calls(text):
    """→ [(tool, arguments, expect_refusal)] from the ```call blocks."""
    out = []
    for block in re.findall(r'```call\n(.*?)```', text, re.S):
        for line in block.splitlines():
            line = line.strip()
            if not line:
                continue
            refuse = '# refused' in line
            code = line.split('#')[0].strip()
            name, _, args = code.partition(' ')
            out.append((name, json.loads(args or '{}'), refuse))
    return out


def config_fragment(text):
    m = re.search(r'```json\n("dpos-scope".*?)```', text, re.S)
    return json.loads('{' + m.group(1) + '}')['dpos-scope'] if m else None


def run(doc=DOC, verbose=False):
    text = open(doc).read()
    todo = calls(text)
    tmp = tempfile.mkdtemp(prefix='mcp2_guide_')
    from dpos2.mcp2.fake_capture import FakeCapture
    d = FakeCapture(0)
    os.environ.update(DPOS_SCOPE_DATA=os.path.join(tmp, 'data'), DPOS2_ESP='127.0.0.1:%d' % d.http_port,
                      DPOS2_UDP_PORT='0', DPOS2_PC_IP='127.0.0.1')
    from dpos2.mcp2 import server
    server.D.drop()
    server.D.spec = 'tcp:127.0.0.1:%d' % d.port
    res = []
    try:
        for name, args, refuse in todo:
            try:
                r = asyncio.run(server.mcp.call_tool(name, args))
                err = r.content[0].text if getattr(r, 'is_error', False) else None
            except Exception as e:                    # ToolError: this is how the model sees a refusal
                err = '%s: %s' % (type(e).__name__, e)
            cap_refusal = err is not None and any(k in err for k in ('E_UNKNOWN_CMD', 'E_UNSUPPORTED', 'unavailable', 'GET_CAPS',
                                                                     'cannot do', 'app on the device has no'))
            ok = cap_refusal if refuse else (err is None)       # a refusal is only "the device cannot do it", not a parameter error
            res.append(dict(call='%s %s' % (name, json.dumps(args, ensure_ascii=False)), expect='refuse' if refuse else 'ok',
                            ok=ok, error=(err or '')[:300]))
            if verbose or not ok:
                print('%s %-70s %s' % ('✓' if ok else '✗', res[-1]['call'][:70], (err or '')[:120]))
    finally:
        server.D.drop()
        d.close()
    frag = config_fragment(text)
    cfg_ok = bool(frag) and frag.get('env', {}).get('DPOS_SCOPE_PORT') and 'dpos2.mcp2.server import main' in frag['args'][1]
    if cfg_ok:
        from dpos2.mcp2.server import main  # noqa: F401  (the import from the fragment works)
    res.append(dict(call='.mcp.json fragment dpos-scope', expect='ok', ok=bool(cfg_ok), error='' if cfg_ok else 'missing/invalid'))
    return res


def main(argv=None):
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--doc', default=DOC)
    a.add_argument('-v', '--verbose', action='store_true')
    a = a.parse_args(argv)
    res = run(a.doc, a.verbose)
    bad = [r for r in res if not r['ok']]
    print(json.dumps(dict(calls=len(res), failed=len(bad), failures=bad), ensure_ascii=False))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
