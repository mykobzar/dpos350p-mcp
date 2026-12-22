"""F1-S return 3 (S-2 of the F1 app review): number of collected pytest tests per file versus the number of declared cases
(test_* functions × lengths of literal parametrize lists). A difference with literal lists means lost cases.
    python3 count_cases.py FOLDER"""
import ast, sys, subprocess, collections, os
root = sys.argv[1]
files = []
for d, _, fs in os.walk(root):
    files += [os.path.join(d, f) for f in fs if f.startswith('test_') and f.endswith('.py')]
def declared(path):
    t = ast.parse(open(path, encoding='utf-8').read())
    tot, unk = 0, []
    for n in t.body:
        if isinstance(n, ast.FunctionDef) and n.name.startswith('test'):
            k = 1
            for dec in n.decorator_list:
                if isinstance(dec, ast.Call) and getattr(dec.func, 'attr', '') == 'parametrize':
                    arg = dec.args[1]
                    if isinstance(arg, (ast.List, ast.Tuple)):
                        k *= len(arg.elts)
                    else:
                        unk.append(n.name); k = None; break
            if k is None: continue
            tot += k
    return tot, unk
for f in sorted(files):
    out = subprocess.run([sys.executable, '-m', 'pytest', '-q', '--co', f, '--basetemp', os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/F1/int-pytest'), '-p', 'no:cacheprovider'], capture_output=True, text=True).stdout
    got = sum(1 for l in out.splitlines() if '::' in l)
    dec, unk = declared(f)
    flag = '' if got == dec else '  <-- DIFFERENCE'
    print('%-70s collected %4d declared %4d%s%s' % (os.path.relpath(f, root), got, dec, flag, ('  (indirect parameters: %s)' % unk) if unk else ''))
