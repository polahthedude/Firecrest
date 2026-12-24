# Scores the trees of a --compare-reference run made with FALCON_CMP_TREES=1 and FALCON_TREE_TRACE=1 (build/cap/<name>.txt):
# for every tree Falcon placed, whether the game has a log at its base; and the first tree of each chunk's run.
# usage: python tree_origins.py <name> [chunks to print] [center cx] [center cz]
import os, re, sys, collections
lines = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'cap', '%s.txt' % (sys.argv[1] if len(sys.argv) > 1 else 'cmp_trace'))).read().splitlines()
printed = set()
game = {}
cur = None
for i, l in enumerate(lines):
    m = re.match(r'\[trees\] chunk (-?\d+),(-?\d+)', l)
    if m:
        cur = (int(m[1]), int(m[2])); printed.add(cur)
    elif cur and l.strip().startswith('game  :'):
        for e in l.split(':', 1)[1].split():
            xyz, name = e.rstrip('*').split(':')
            x, y, z = map(int, xyz.split(','))
            game[(x, z)] = (y, name)
trees = collections.defaultdict(list)
for l in lines:
    m = re.match(r'\[tree\] (-?\d+),(-?\d+) (\S+) (-?\d+),(-?\d+),(-?\d+) (\d)', l)
    if m:
        trees[(int(m[1]), int(m[2]))].append((m[3], int(m[4]), int(m[5]), int(m[6]), m[7] == '1'))
stats = collections.Counter()
firstbad = collections.Counter()
show = int(sys.argv[2]) if len(sys.argv) > 2 else 3
CX = int(sys.argv[3]) if len(sys.argv) > 3 else 0
CZ = int(sys.argv[4]) if len(sys.argv) > 4 else 0
shown = 0
for ch, ts in sorted(trees.items()):
    seen_bad = False
    out = []
    for name, x, y, z, ok in ts:
        c = (x >> 4, z >> 4)
        if not (CX - 6 <= c[0] < CX + 6 and CZ - 6 <= c[1] < CZ + 6):
            out.append('   %-40s %d,%d,%d placed=%d (outside)' % (name, x, y, z, ok)); continue
        if c not in printed:
            verdict = 'match'
        else:
            g = game.get((x, z))
            verdict = 'match' if (g and g[0] == y) == ok else ('game has %s' % (g,) if g else 'game none')
            if not ok and g and g[0] == y: verdict = 'MISSED'
        if ok and verdict != 'match' or verdict == 'MISSED':
            stats['bad'] += 1
            if not seen_bad: firstbad[name] += 1
            seen_bad = True
        elif ok:
            stats['good'] += 1
        out.append('   %-40s %d,%d,%d placed=%d %s' % (name, x, y, z, ok, verdict))
    if seen_bad and shown < show:
        shown += 1
        print('run', ch); print('\n'.join(out))
print(stats, firstbad.most_common(10))
first = collections.defaultdict(lambda: [0, 0])
for ch, ts in trees.items():
    for name, x, y, z, ok in ts:
        c = (x >> 4, z >> 4)
        if not ok or not (CX - 6 <= c[0] < CX + 6 and CZ - 6 <= c[1] < CZ + 6): continue
        g = game.get((x, z))
        good = c not in printed or (g is not None and g[0] == y)
        first[name][0 if good else 1] += 1
        break
print('first tree per run (match, wrong):', dict(first))
