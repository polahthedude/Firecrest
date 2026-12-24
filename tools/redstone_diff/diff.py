"""Runs redstone circuits in the game's own code and in Falcon, and prints the first tick and block where they differ.

    python tools/redstone_diff/diff.py [--soups 60] [--seed 1] [--only NAME] [--falcon-only]

Needs the player's 26.4.1 client from Prism Launcher, a Java 25 JDK, and falcon_world_tests built. No network, no world of the player's: the game's test
server (GameTestServer) makes an empty one under build/cap/rd and drops it. Compared: every block with its properties, and what comparators give.
Not compared: entities, containers' contents, sounds. Nothing here takes part in a build."""
import argparse, collections, glob, json, os, random, shutil, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
WORK = os.path.join(ROOT, 'build', 'cap', 'rd')
DUST = 'redstone_wire[north=side,south=side,east=side,west=side]'  # (a hand puts down a cross)
HORIZONTAL = ['north', 'south', 'west', 'east']
SIX = HORIZONTAL + ['up', 'down']


def handmade():
    """name -> steps; coordinates are relative to the machine's corner, y 0 is the first layer above the stone floor."""
    m = {}
    line = [('set', 1 + i, 0, 1, DUST) for i in range(14)] + [('set', 0, 0, 1, 'lever[face=floor]')]
    m['line'] = line + [('tick', 2), ('pull', 0, 0, 1), ('tick', 3), ('pull', 0, 0, 1), ('tick', 3)]
    # which of two pistons round a dust corner goes first (they push the same cell)
    for a in range(4):
        d = [(0, -1), (1, 0), (0, 1), (-1, 0)][a]
        s = [('set', 7, 0, 7, DUST), ('set', 7 + d[0], 0, 7 + d[1], DUST)]
        for i, (dx, dz) in enumerate([(0, -1), (1, 0), (0, 1), (-1, 0)]):
            if (dx, dz) != d:
                s.append(('set', 7 + dx, 0, 7 + dz, 'piston[facing=up]'))
                s.append(('set', 7 + dx, 1, 7 + dz, 'slime_block'))
        s += [('set', 7 + 2 * d[0], 0, 7 + 2 * d[1], 'lever[face=floor]'), ('tick', 2), ('pull', 7 + 2 * d[0], 0, 7 + 2 * d[1]), ('tick', 8),
              ('pull', 7 + 2 * d[0], 0, 7 + 2 * d[1]), ('tick', 8)]
        m['corner%d' % a] = s
    m['torch-clock'] = [('set', 4, 0, 4, 'stone'), ('set', 5, 1, 4, 'stone'), ('set', 4, 1, 4, DUST), ('set', 5, 0, 4, 'redstone_wall_torch[facing=east]'), ('tick', 60)]
    ring = [('set', 3, 0, 3, 'repeater[facing=west,delay=2]'), ('set', 4, 0, 3, DUST), ('set', 5, 0, 3, DUST), ('set', 5, 0, 4, 'repeater[facing=north,delay=1]'),
            ('set', 5, 0, 5, DUST), ('set', 4, 0, 5, 'repeater[facing=east,delay=3]'), ('set', 3, 0, 5, DUST), ('set', 2, 0, 5, DUST), ('set', 2, 0, 4, DUST),
            ('set', 2, 0, 3, DUST), ('set', 1, 0, 3, 'redstone_block'), ('tick', 3), ('set', 1, 0, 3, 'air'), ('tick', 40)]
    m['repeater-ring'] = ring
    m['comparator-clock'] = [('set', 3, 0, 3, 'comparator[facing=west,mode=subtract]'), ('set', 2, 0, 3, 'redstone_block'), ('set', 4, 0, 3, DUST), ('set', 4, 0, 4, DUST),
                             ('set', 3, 0, 4, DUST), ('tick', 40)]
    m['observer-line'] = [('set', 2 + i, 0, 3, 'observer[facing=west]') for i in range(6)] + [('set', 8, 0, 3, 'redstone_lamp'), ('tick', 4), ('set', 1, 0, 3, 'stone'), ('tick', 24)]
    m['observer-clock'] = [('set', 4, 0, 4, 'observer[facing=west]'), ('set', 3, 0, 4, 'observer[facing=east]'), ('tick', 24)]
    fly = [('set', 4, 2, 6, 'slime_block'), ('set', 5, 2, 6, 'slime_block'), ('set', 6, 2, 6, 'slime_block'), ('set', 4, 2, 7, 'sticky_piston[facing=east]')]
    m['slime-train'] = fly + [('set', 3, 2, 7, 'lever[face=wall,facing=west]'), ('tick', 2), ('pull', 3, 2, 7), ('tick', 6), ('pull', 3, 2, 7), ('tick', 8)]
    m['door'] = [('set', 3, 0, 3, 'oak_door[half=lower]'), ('set', 3, 1, 3, 'oak_door[half=upper]'), ('set', 4, 0, 3, DUST), ('set', 5, 0, 3, 'lever[face=floor]'), ('set', 3, 0, 4, 'redstone_lamp'),
                 ('set', 4, 0, 4, 'oak_trapdoor'), ('set', 4, 0, 2, 'oak_fence_gate'), ('tick', 2), ('pull', 5, 0, 3), ('tick', 5), ('pull', 5, 0, 3), ('tick', 8)]
    tower = []
    for y in range(5):
        x = 4 + y % 2
        tower += [('set', x, y, 4, 'glass' if y % 2 else 'stone'), ('set', x, y + 1, 4, DUST)]
    m['stair'] = tower + [('set', 3, 0, 4, 'redstone_block'), ('tick', 3), ('set', 3, 0, 4, 'air'), ('set', 4, 1, 3, 'redstone_block'), ('tick', 3), ('set', 4, 1, 3, 'air'), ('tick', 3)]
    m['carpet'] = [('set', 2 + i % 9, 0, 2 + i // 9, DUST) for i in range(81)] + [('set', 1, 0, 6, 'lever[face=floor]'), ('tick', 1), ('pull', 1, 0, 6), ('tick', 2), ('pull', 1, 0, 6), ('tick', 2)]
    return m


def soup(rng):
    """A random cell of parts, then changes to it."""
    parts = [
        (12, lambda: DUST), (5, lambda: 'stone'), (2, lambda: 'glass'), (2, lambda: 'slime_block'), (1, lambda: 'honey_block'), (3, lambda: 'redstone_block'), (3, lambda: 'redstone_lamp'),
        (4, lambda: 'repeater[facing=%s,delay=%d]' % (rng.choice(HORIZONTAL), rng.randint(1, 4))),
        (4, lambda: 'comparator[facing=%s,mode=%s]' % (rng.choice(HORIZONTAL), rng.choice(['compare', 'subtract']))),
        (4, lambda: 'observer[facing=%s]' % rng.choice(SIX)), (4, lambda: 'sticky_piston[facing=%s]' % rng.choice(SIX)), (4, lambda: 'piston[facing=%s]' % rng.choice(SIX)),
        (3, lambda: 'redstone_torch'), (3, lambda: 'redstone_wall_torch[facing=%s]' % rng.choice(HORIZONTAL)), (3, lambda: 'lever[face=floor]'), (2, lambda: 'lever[face=wall,facing=%s]' % rng.choice(HORIZONTAL)),
        (1, lambda: 'oak_trapdoor[facing=%s]' % rng.choice(HORIZONTAL)), (1, lambda: 'oak_fence_gate[facing=%s]' % rng.choice(HORIZONTAL)), (1, lambda: 'copper_bulb'), (1, lambda: 'note_block'),
        (1, lambda: 'powered_rail[shape=%s]' % rng.choice(['north_south', 'east_west'])), (1, lambda: 'target'), (1, lambda: 'dispenser[facing=%s]' % rng.choice(SIX)), (1, lambda: 'hopper[facing=down]'),
        (1, lambda: 'composter[level=%d]' % rng.randint(0, 6)), (1, lambda: 'smooth_stone_slab[type=%s]' % rng.choice(['top', 'bottom'])), (1, lambda: 'obsidian'), (3, lambda: 'air'),
        (1, lambda: 'stone_button[face=floor]'), (1, lambda: 'oak_button[face=wall,facing=%s]' % rng.choice(HORIZONTAL)), (1, lambda: 'rail'), (1, lambda: 'activator_rail'), (1, lambda: 'detector_rail'),
        (1, lambda: 'iron_trapdoor[facing=%s]' % rng.choice(HORIZONTAL)), (1, lambda: 'bell'), (1, lambda: 'crafter'), (1, lambda: 'quartz_block'),
    ]
    weights = [w for w, _ in parts]
    pick = lambda: rng.choices(parts, weights)[0][1]()
    size, high = rng.randint(3, 6), rng.randint(1, 3)
    cells = [(5 + i % size, i // size // size, 5 + i // size % size) for i in range(size * size * high)]
    steps, levers = [], []
    for c in cells:
        if rng.random() < 0.75:
            s = pick()
            steps.append(('set', *c, s))
            if s.startswith(('lever', 'stone_button', 'oak_button', 'repeater')):
                levers.append(c)
    steps.append(('tick', 6))
    for _ in range(5):
        if levers and rng.random() < 0.5:
            steps.append(('pull', *rng.choice(levers)))
        else:
            cell = rng.choice(cells)
            steps += [('set', *cell, 'air'), ('set', *cell, pick())]  # (what stood there is broken first)
        steps.append(('tick', rng.choice([1, 2, 3, 8])))
    return steps


def parse(text):
    base, _, out = text.partition('=') if ']' not in text else (text[:text.index(']') + 1], '', text[text.index(']') + 1:].lstrip('='))
    name, _, props = base.partition('[')
    return name, tuple(sorted(props.rstrip(']').split(','))) if props else (), out


def read(path):
    runs = collections.defaultdict(list)
    for l in open(path, encoding='utf-8'):
        w = l.split()
        runs[int(w[0])].append((int(w[1][:-1]), w[1][-1], {c.split(':')[0]: parse(c.split(':', 1)[1]) for c in w[2:]}))
    return runs


def timeline(run):
    """(tick, phase) -> what changed there."""
    return {(t, p): cells for t, p, cells in run}


def oracle(script, out):
    prism = os.path.expandvars('%APPDATA%/PrismLauncher').replace('\\', '/')
    jars = [prism + '/libraries/com/mojang/minecraft/26.4.1/minecraft-26.4.1-client.jar']
    for lib in json.load(open(prism + '/meta/net.minecraft/26.4.1.json'))['libraries']:
        g, a, v, *c = lib['name'].split(':')
        jar = f"{prism}/libraries/{g.replace('.', '/')}/{a}/{v}/{a}-{v}{'-' + c[0] if c else ''}.jar"
        if os.path.exists(jar):
            jars.append(jar)
    jdk = sorted(glob.glob('C:/Program Files/Java/jdk-25*'))[-1] + '/bin/'
    run = os.path.join(WORK, 'run')
    os.makedirs(run, exist_ok=True)
    source = os.path.join(ROOT, 'tools', 'redstone_diff', 'RedstoneOracle.java')
    made = os.path.join(WORK, 'RedstoneOracle.class')
    if not os.path.exists(made) or os.path.getmtime(made) < os.path.getmtime(source):
        subprocess.run([jdk + 'javac', '-cp', ';'.join(jars), '-d', WORK, source], check=True)
    world = 'world%d' % os.getpid()
    with open(out + '.log', 'w') as log:
        done = subprocess.run([jdk + 'java', '-Xmx1500m', '-cp', ';'.join([WORK] + jars), 'RedstoneOracle', script, out, world], cwd=run, stdout=log, stderr=log, timeout=280)
    shutil.rmtree(os.path.join(run, world), ignore_errors=True)
    if done.returncode:
        sys.exit('the game stopped: see ' + out + '.log')


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--soups', type=int, default=60, help='60 at most: the game keeps no larger area running')
    a.add_argument('--seed', type=int, default=1)
    a.add_argument('--only')
    a.add_argument('--falcon-only', action='store_true', help="use the game's answers of the last run with the same circuits")
    a.add_argument('--show', type=int, default=12)
    a = a.parse_args()
    machines = handmade()
    for i in range(a.soups):
        machines['soup-%d-%d' % (a.seed, i)] = soup(random.Random(a.seed * 100003 + i))
    if a.only:
        machines = {k: v for k, v in machines.items() if k == a.only}
    names = list(machines)
    os.makedirs(WORK, exist_ok=True)
    tag = os.path.join(WORK, 's%d-%s' % (a.seed, a.only or a.soups))
    corner = {}
    with open(tag + '.txt', 'w', newline='\n') as f:
        for k, name in enumerate(names):
            # (its place is part of the circuit: the dust's order goes by it; the full index keeps it when --only picks one)
            full = int(name.split('-')[2]) + 100 if name.startswith('soup') else list(handmade()).index(name)
            cx, cz = 3 + 4 * (full % 20), -9 + 4 * (full // 20)
            corner[k] = (cx * 16, 61, cz * 16)
            f.write('machine %d %d\n' % (cx, cz))
            for s in machines[name]:
                f.write('tick %d\n' % s[1] if s[0] == 'tick' else ' '.join([s[0]] + [str(v + o) for v, o in zip(s[1:4], corner[k])] + list(s[4:])) + '\n')
    began = time.time()
    if not a.falcon_only:
        oracle(tag + '.txt', tag + '.game')
    middle = time.time()
    exe = [p for p in glob.glob(ROOT + '/build/**/falcon_world_tests.exe', recursive=True)][0]
    tmp = os.path.join(ROOT, 'build', 'cap', 'tmp')
    subprocess.run([exe], cwd=os.path.join(ROOT, 'build'), env={**os.environ, 'TEMP': tmp, 'TMP': tmp, 'FALCON_REDSTONE_SCRIPT': tag + '.txt', 'FALCON_REDSTONE_OUT': tag + '.falcon'}, check=True, timeout=200)
    game, falcon = read(tag + '.game'), read(tag + '.falcon')
    bad = 0
    for k, name in enumerate(names):
        g, f = timeline(game[k]), timeline(falcon[k])
        gs, fs = {}, {}
        end = sum(s[1] for s in machines[name] if s[0] == 'tick')  # (the others' scripts go on for longer)
        for when in sorted((w for w in set(g) | set(f) if w[0] <= end), key=lambda w: (w[0], w[1] == 'h')):
            was = dict(gs)
            gs.update(g.get(when, {}))
            fs.update(f.get(when, {}))
            wrong = [c for c in set(gs) | set(fs) if gs.get(c, ('air', (), '')) != fs.get(c, ('air', (), '')) and not (gs.get(c) is None and fs.get(c, ('',))[0] == 'stone')]
            if wrong:
                bad += 1
                if bad <= a.show:
                    print('%s: tick %d (%s)' % (name, when[0], 'after a change by hand' if when[1] == 'h' else 'tick'))
                    for c in sorted(wrong)[:5]:
                        at = tuple(int(v) - o for v, o in zip(c.split(','), corner[k]))
                        line = lambda s: s[0] + '[' + ','.join(s[1]) + ']' + ('=' + s[2] if s[2] else '')
                        print('   %s game %s   falcon %s' % (at, line(gs.get(c, ('air', (), ''))), line(fs.get(c, ('air', (), '')))))
                    first = [int(v) for v in sorted(wrong)[0].split(',')]
                    near = [(tuple(int(v) - o for v, o in zip(c.split(','), corner[k])), s) for c, s in sorted(was.items()) if s[0] != 'air' and sum(abs(int(u) - v) for u, v in zip(c.split(','), first)) <= 2]
                    print('   before, near it:', ' '.join('%s:%s' % (','.join(map(str, at)), s[0] + ''.join('.' + p.split('=')[1] for p in s[1] if p.split('=')[0] in ('facing', 'extended', 'powered', 'power', 'lit'))) for at, s in near))
                else:
                    print(name, end=' ')
                break
    print('\n%d of %d circuits differ (game %.0f s, Falcon %.0f s)' % (bad, len(names), middle - began, time.time() - middle))


if __name__ == '__main__':
    main()
