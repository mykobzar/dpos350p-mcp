"""R4-g. Maximum stack depth over the gcc call graph (-fcallgraph-info=su): the "heaviest" path from the root.
   python3 -I stack_graph.py DIR_WITH_CI ROOT   (there are no indirect calls or recursion on the faad2 path — this is checked: a cycle → error)"""
import glob, re, sys
from functools import lru_cache
d, root = sys.argv[1], sys.argv[2]
size, edges = {}, {}
def key(t):  # "file.c:name" (static) or "name"
    return t.split(':')[-1]
for fn in glob.glob(d + '/*.ci'):
    for line in open(fn):
        m = re.match(r'node: \{ title: "([^"]+)" label: "[^"]*\\n(\d+) bytes', line)
        if m:
            size[key(m.group(1))] = int(m.group(2))
        m = re.match(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"', line)
        if m:
            edges.setdefault(key(m.group(1)), set()).add(key(m.group(2)))
stack = set()
@lru_cache(None)
def deep(f):
    if f in stack:
        raise SystemExit('recursion: ' + f)
    stack.add(f)
    best = (0, [])
    for g in edges.get(f, ()):
        b = deep(g)
        if b[0] > best[0]:
            best = b
    stack.discard(f)
    return (size.get(f, 0) + best[0], [f] + best[1])
tot, path = deep(root)
print(f'{root}: {tot} B along the path:')
for f in path:
    print(f'  {size.get(f, 0):6d}  {f}')
