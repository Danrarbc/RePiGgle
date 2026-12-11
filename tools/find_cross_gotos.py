"""Find gotos in ReXGlue output whose label is not in the same function.

Usage: find_cross_gotos.py <generated/default directory>

Such a goto fails to compile ("use of undeclared label"). It means analysis
gave a function blocks that belong to another one; the usual fix is an `end`
for the first function in the project's *_functions.toml. For each problem
function this prints its address, the stray labels, and the nearest function
entry after its start, which is usually the right `end`.
"""
import os, re, sys

FUNC = re.compile(r'^DEFINE_REX_FUNC\(sub_([0-9A-F]{8})\)')
LABEL = re.compile(r'^loc_([0-9A-F]{8}):')
GOTO = re.compile(r'goto loc_([0-9A-F]{8});')

d = sys.argv[1]
funcs = {}  # addr -> (labels, gotos)
for name in sorted(os.listdir(d)):
    if not name.endswith('.cpp'):
        continue
    cur = None
    for line in open(os.path.join(d, name), encoding='utf-8', errors='replace'):
        m = FUNC.match(line)
        if m:
            cur = funcs.setdefault(int(m.group(1), 16), (set(), set()))
            continue
        if cur is None:
            continue
        m = LABEL.match(line)
        if m:
            cur[0].add(int(m.group(1), 16))
        for g in GOTO.findall(line):
            cur[1].add(int(g, 16))

entries = sorted(funcs)
bad = 0
for a in entries:
    labels, gotos = funcs[a]
    missing = sorted(gotos - labels)
    if not missing:
        continue
    bad += 1
    nxt = next((e for e in entries if e > a), None)
    print(f'0x{a:08X}: {len(missing)} stray label(s) ' + ' '.join(f'0x{m:08X}' for m in missing[:6])
          + (f'  next entry 0x{nxt:08X}' if nxt else ''))
print(f'{bad} function(s) with cross-function gotos', file=sys.stderr)
