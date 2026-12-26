# make_icon.py <folder>: draws the game's icon for the 3DS (48 x 48; smdhtool makes the 24 x 24 one from it) in a few versions, all of it from the numbers here
# and Firecrest's own bird (resources/firecrest.ico): no picture of the game is used. icon.png beside this file is the one the build takes.
import os, random, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))


def read_png(b):
    i, d = 8, b''
    while i < len(b):
        n, = struct.unpack('>I', b[i:i + 4])
        k, c = b[i + 4:i + 8], b[i + 8:i + 8 + n]
        i += 12 + n
        if k == b'IHDR': w, h, bits, kind = struct.unpack('>IIBB', c[:10])
        if k == b'IDAT': d += c
    assert bits == 8 and kind == 6
    d, line, out, o = zlib.decompress(d), bytes(4 * w), [], 0
    for _ in range(h):
        f, l = d[o], bytearray(d[o + 1:o + 1 + 4 * w])
        o += 1 + 4 * w
        for x in range(4 * w):
            a, u, q = (l[x - 4] if x > 3 else 0), line[x], (line[x - 4] if x > 3 else 0)
            p = a + u - q
            pa, pb, pc = abs(p - a), abs(p - u), abs(p - q)
            l[x] = (l[x] + (0, a, u, (a + u) // 2, a if pa <= pb and pa <= pc else u if pb <= pc else q)[f]) & 255
        line = bytes(l)
        out.append([tuple(l[x:x + 4]) for x in range(0, 4 * w, 4)])
    return out


def write_png(path, rows):
    raw = b''.join(b'\0' + bytes(v for p in r for v in p[:3]) for r in rows)
    chunk = lambda k, c: struct.pack('>I', len(c)) + k + c + struct.pack('>I', zlib.crc32(k + c))
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', len(rows[0]), len(rows), 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def bird():  # the largest picture in the .ico
    b = open(os.path.join(HERE, '..', '..', 'resources', 'firecrest.ico'), 'rb').read()
    n, = struct.unpack('<H', b[4:6])
    parts = [struct.unpack('<II', b[6 + 16 * i + 8:6 + 16 * i + 16]) for i in range(n)]
    return max((read_png(b[at:at + size]) for size, at in parts if b[at:at + 4] == b'\x89PNG'), key=len)


def mix(a, b, t): return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))
def hexed(s): return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def tile(seed, colours, n=8):
    r = random.Random(seed)
    return [[hexed(r.choice(colours)) for _ in range(n)] for _ in range(n)]


GRASS = tile(5, ['7cbf4b', '6fb042', '88cc55', '64a23b', '79b94a'])
EARTH = [tile(s, ['8a6142', '7a5438', '9a6f4e', '6b4a31', '866045']) for s in (11, 12)]
EDGE = [[random.Random(20 + s * 9 + i).choice((1, 2, 2, 3)) for i in range(8)] for s in range(2)]


def block(cx, top, half, high):
    """A block seen from a corner: the middle of its top edge's back corner is (cx, top); each side is `half` wide and `high` high."""
    def at(x, y):
        u, v = (x - cx) / half, (y - top) / (half / 2)
        a, b = (u + v) / 2, (v - u) / 2
        if 0 <= a < 1 and 0 <= b < 1: return GRASS[int(b * 8)][int(a * 8)]
        for s in (0, 1):
            w = x - cx if s else cx - x
            if not 0 <= w < half: continue
            down = (y - (top + half - w / 2)) / high
            if not 0 <= down < 1: continue
            col, row = int((w / half) * 8), int(down * 8)
            colour = GRASS[row][col] if row < EDGE[s][col] else EARTH[s][row][col]
            return tuple(v * (0.62 if s else 0.8) for v in colour)
        return None
    return at


def sky(x, y): return mix((74, 128, 214), (178, 214, 250), min(1, y / 40))
def slate(x, y): return mix((66, 74, 104), (28, 30, 48), y / 48)
def soil(x, y):
    c = EARTH[0][int(y / 3) % 8][int(x / 3) % 8]
    return tuple(v * 0.42 for v in c)


def hills(x, y):
    import math
    if y > 31 + 3 * math.sin(x / 6.0): return (70, 112, 62)
    if y > 25 + 4 * math.sin(x / 9.0 + 2): return (104, 146, 122)
    return sky(x, y)


def draw(ground, thing=None, logo=None):
    small, fine = [], 4
    pic = bird() if logo else None
    for y in range(48):
        row = []
        for x in range(48):
            total = [0.0] * 3
            for j in range(fine):
                for i in range(fine):
                    px, py = x + (i + 0.5) / fine, y + (j + 0.5) / fine
                    c = ground(px, py)
                    if thing:
                        c = thing(px, py) or (tuple(v * 0.12 for v in c) if any(thing(px + dx, py + dy) for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1))) else c)
                    if logo:
                        lx, ly, size = logo
                        bx, by = int((px - lx) / size * len(pic)), int((py - ly) / size * len(pic))
                        if 0 <= bx < len(pic) and 0 <= by < len(pic): c = mix(c, pic[by][bx], pic[by][bx][3] / 255)
                    for k in range(3): total[k] += c[k]
            c = tuple(v / fine / fine for v in total)
            # LCE's panel round it: a black edge, then a pale raised frame
            ring = min(x, y, 47 - x, 47 - y)
            if ring == 0: c = (0, 0, 0)
            elif ring in (1, 2): c = (255, 255, 255) if min(x, y) == ring else (110, 110, 110) if ring == 1 else (198, 198, 198)
            row.append(tuple(int(max(0, min(255, v)) + 0.5) for v in c))
        small.append(row)
    return small


VERSIONS = {
    'block': lambda: draw(hills, block(24, 7, 16, 18)),
    'block_bird': lambda: draw(hills, block(20, 6, 14, 16), (19, 20, 24)),
    'bird': lambda: draw(slate, None, (5, 5, 38)),
    'bird_soil': lambda: draw(soil, None, (5, 5, 38)),
}

if __name__ == '__main__':
    for name, make in VERSIONS.items():
        write_png(os.path.join(sys.argv[1], f'icon_{name}.png'), make())
