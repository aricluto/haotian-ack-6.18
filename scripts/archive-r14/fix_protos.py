#!/usr/bin/env python3
"""Auto-insert missing prototypes for 7.3 kernel port.

Usage: fix_protos.py <build-log>
Parses "-Wmissing-prototypes" errors, finds the definition in the source file and
inserts a prototype right after the file's last #include line.
"""
import re, sys, os, collections

ROOT = '/home/aric/h17/gki-7.3/kernel-7.3/'
MARK = '/* 7.3: auto prototypes (-Wmissing-prototypes) */'

log = open(sys.argv[1], errors='ignore').read()
todo = collections.defaultdict(list)
for m in re.finditer(r"([^\s:]+):\d+:\d+: error: no previous prototype for function '(\w+)'", log):
    f, n = m.group(1), m.group(2)
    if f.startswith('/home/aric/h17/gki-7.3/kernel-7.3/'):
        f = f[len('/home/aric/h17/gki-7.3/kernel-7.3/'):]
    if n not in todo[f]:
        todo[f].append(n)

changed = 0
for f, names in todo.items():
    path = os.path.join(ROOT, f)
    if not os.path.exists(path):
        print('missing file', f); continue
    s = open(path).read()
    protos = []
    for n in names:
        if re.search(r'^[^\n;]*\b' + n + r'\s*\([^;{}]*\)\s*;', s.split(MARK)[0] + s.split(MARK)[-1] if MARK in s else s, re.M):
            pass
        m = None
        for cand in re.finditer(r'^([A-Za-z_][\w \t\*]*?)\b' + n + r'\s*\(([^;{}]*?)\)\s*\n?\{', s, re.M):
            head = cand.group(1)
            if '/*' in head or '*/' in head or '*' == head.strip() or head.strip().startswith('*'):
                continue
            m = cand
            break
        if not m:
            print('  !! def not found:', f, n); continue
        ret = ' '.join(m.group(1).split())
        if 'static' in ret.split():
            continue
        args = ' '.join(m.group(2).split())
        p = f'{ret} {n}({args});'
        if p in s:
            continue
        protos.append(p)
    if not protos:
        continue
    if MARK in s:
        s = s.replace(MARK, MARK + '\n' + '\n'.join(protos), 1)
    else:
        lines = s.split('\n')
        last = 0
        for i, l in enumerate(lines[:200]):
            if l.startswith('#include'):
                last = i
        lines.insert(last + 1, '\n' + MARK + '\n' + '\n'.join(protos))
        s = '\n'.join(lines)
    open(path, 'w').write(s)
    changed += len(protos)
    print('patched', f, len(protos), 'prototypes')
print('total', changed)
