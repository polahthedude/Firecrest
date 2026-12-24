# Writes files into Dolphin's SD card image (FAT32) from the PC, so Dolphin can boot from the image without its folder sync: the sync
# rebuilds the whole 2 GB image from the folder at every boot (~50 s) and writes it back at every stop.
#   python ports/wii/sd_put.py <image> put <path on the card> <file on the PC>   (replaces it, or makes it in a folder that exists)
#   python ports/wii/sd_put.py <image> get <path on the card>                     (to stdout)
#   python ports/wii/sd_put.py <image> del <path on the card>
#   python ports/wii/sd_put.py <image> sync <folder on the PC> [--seed <path on the card>]... [--skip <path on the card>]...
#       what Dolphin's sync did at a boot, only what changed: every file of the folder that is missing on the card or differs is written,
#       new folders made. Nothing on the card is deleted. Under a --seed path only missing files are written (what the game itself
#       changes: worlds, options, caches); a --skip path is left out.
# Long names are matched case-insensitively. The free-space count in FSInfo is marked unknown rather than kept.
import os, struct, sys

END = 0x0FFFFFFF


class Fat32:
    def __init__(self, path):
        self.f = open(path, 'r+b')
        boot = self.f.read(512)
        if boot[82:87] != b'FAT32':
            raise SystemExit(f'{path}: not a FAT32 image (no partition table expected)')
        self.bps, self.spc, self.reserved, self.fats = struct.unpack_from('<HBHB', boot, 11)
        self.fat_size = struct.unpack_from('<I', boot, 36)[0]
        self.root = struct.unpack_from('<I', boot, 44)[0]
        self.fsinfo = struct.unpack_from('<H', boot, 48)[0]
        self.cluster_bytes = self.bps * self.spc
        self.data = (self.reserved + self.fats * self.fat_size) * self.bps
        self.f.seek(self.reserved * self.bps)
        self.fat = bytearray(self.f.read(self.fat_size * self.bps))
        self.clusters = (self.f.seek(0, 2) - self.data) // self.cluster_bytes + 2
        self.next_free = 2

    def entry(self, c):
        return struct.unpack_from('<I', self.fat, c * 4)[0] & 0x0FFFFFFF

    def set_entry(self, c, v):
        struct.pack_into('<I', self.fat, c * 4, (struct.unpack_from('<I', self.fat, c * 4)[0] & 0xF0000000) | v)

    def chain(self, c):
        out = []
        while 2 <= c < 0x0FFFFFF8:
            out.append(c)
            c = self.entry(c)
        return out

    def read_cluster(self, c):
        self.f.seek(self.data + (c - 2) * self.cluster_bytes)
        return self.f.read(self.cluster_bytes)

    def write_cluster(self, c, b):
        self.f.seek(self.data + (c - 2) * self.cluster_bytes)
        self.f.write(b.ljust(self.cluster_bytes, b'\0'))

    def allocate(self, n):
        got = []
        c = self.next_free
        while len(got) < n:
            if c >= self.clusters or c * 4 >= len(self.fat):
                raise SystemExit('the card image is full')
            if self.entry(c) == 0:
                got.append(c)
            c += 1
        self.next_free = c
        for a, b in zip(got, got[1:] + [END]):
            self.set_entry(a, b)
        return got

    def free(self, c):
        for x in self.chain(c):
            self.set_entry(x, 0)
        self.next_free = 2

    # The directory entries of a folder: (cluster list, byte offset of each 32-byte slot, long name or short name, the slot's bytes).
    def listing(self, cluster):
        chain = self.chain(cluster)
        raw = b''.join(self.read_cluster(c) for c in chain)
        long_parts, out = [], []
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                long_parts = []
                continue
            if e[11] == 0x0F:
                part = (e[1:11] + e[14:26] + e[28:32]).decode('utf-16-le', 'ignore')
                long_parts.insert(0, part.split('\0')[0].replace('￿', ''))
                continue
            short = e[0:8].decode('latin1').rstrip() + ('.' + e[8:11].decode('latin1').rstrip() if e[8:11].strip() else '')
            name = ''.join(long_parts) or short
            out.append((i, name, short, e, len(long_parts)))
            long_parts = []
        return chain, raw, out

    def slot_position(self, chain, offset):
        return self.data + (chain[offset // self.cluster_bytes] - 2) * self.cluster_bytes + offset % self.cluster_bytes

    def find(self, path):  # -> (folder cluster, slot offset, entry) of the last part; the entry is None when only the folder exists
        cluster = self.root
        parts = path.strip('/').split('/')
        for k, part in enumerate(parts):
            chain, raw, items = self.listing(cluster)
            hit = next((it for it in items if part.upper() in (it[1].upper(), it[2].upper())), None)
            if hit is None:
                if k == len(parts) - 1:
                    return cluster, None, None
                raise SystemExit(f'no folder {part} in {path}')
            if k == len(parts) - 1:
                return cluster, hit, chain
            e = hit[3]
            cluster = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]

    def get(self, path):
        _, hit, _ = self.find(path)
        if hit is None:
            raise SystemExit(f'no {path}')
        e = hit[3]
        first = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]
        return b''.join(self.read_cluster(c) for c in self.chain(first))[:struct.unpack_from('<I', e, 28)[0]]

    def put(self, path, data):
        folder, hit, chain = self.find(path)
        n = (len(data) + self.cluster_bytes - 1) // self.cluster_bytes
        if hit is not None:
            e = bytearray(hit[3])
            old = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]
            if old:
                self.free(old)
            pos = self.slot_position(chain, hit[0])
        else:
            pos, e = self.new_entry(folder, path.strip('/').split('/')[-1], 0x20)
        got = self.allocate(n) if n else []
        for i, c in enumerate(got):
            self.write_cluster(c, data[i * self.cluster_bytes:(i + 1) * self.cluster_bytes])
        first = got[0] if got else 0
        struct.pack_into('<HH', e, 20, first >> 16, 0)
        struct.pack_into('<H', e, 26, first & 0xFFFF)
        struct.pack_into('<I', e, 28, len(data))
        self.f.seek(pos)
        self.f.write(e)

    def delete(self, path):
        _, hit, chain = self.find(path)
        if hit is None:
            return
        offset, _, _, e, longs = hit
        first = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]
        if first:
            self.free(first)
        for k in range(longs + 1):  # (the short entry and the long-name slots before it)
            self.f.seek(self.slot_position(chain, offset - 32 * k))
            self.f.write(b'\xE5')

    # Makes the directory entry of a new file or folder (its long-name slots written here): where its short entry goes, and that entry.
    def new_entry(self, folder, name, attributes):
        chain, raw, items = self.listing(folder)
        base, dot, ext = name.rpartition('.') if '.' in name.strip('.') else (name, '', '')
        legal = lambda t: all(c.isascii() and (c.isalnum() or c in "_-~!#$%&'()@^`{}") for c in t)
        fits = 1 <= len(base) <= 8 and len(ext) <= 3 and legal(base) and legal(ext) and base in (base.lower(), base.upper()) and ext in (ext.lower(), ext.upper())
        taken = {it[2].upper() for it in items}
        e = bytearray(32)
        if fits:
            short = (base.upper(), ext.upper())
            e[12] = (0x08 if base != base.upper() else 0) | (0x10 if ext != ext.upper() else 0)  # (shown lower-case, as written)
            slots = []
        else:
            clean = lambda t: ''.join(c if legal(c) else '_' for c in t.upper() if c not in ' .')
            n = 1
            while True:
                tail = f'~{n}'
                short = (clean(base)[:8 - len(tail)] + tail, clean(ext)[:3])
                if short[0] + ('.' + short[1] if short[1] else '') not in taken:
                    break
                n += 1
        e[0:11] = (short[0].ljust(8) + short[1].ljust(3)).encode('ascii')
        e[11] = attributes
        struct.pack_into('<H', e, 24, 0x21)  # (a date there has to be: 1980-01-01)
        struct.pack_into('<H', e, 16, 0x21)
        if not fits:
            total = 0
            for c in e[0:11]:
                total = ((total & 1) << 7 | total >> 1) + c & 0xFF
            units = name.encode('utf-16-le')
            count = (len(units) // 2 + 12) // 13
            if len(units) // 2 % 13:
                units += b'\0\0'
            units = units.ljust(count * 26, b'\xff')
            slots = []
            for k in range(count, 0, -1):
                part = units[(k - 1) * 26:k * 26]
                slots.append(bytes([k | (0x40 if k == count else 0)]) + part[0:10] + bytes([0x0F, 0, total]) + part[10:22] + b'\0\0' + part[22:26])
        # The first run of free slots long enough; a full folder gets another cluster.
        need, run, at = len(slots) + 1, 0, None
        for i in range(0, len(raw), 32):
            run = run + 1 if raw[i] in (0, 0xE5) else 0
            if run == need:
                at = i - 32 * (need - 1)
                break
        if at is None:
            at = len(raw) - 32 * run
            grown = self.allocate((32 * (need - run) + self.cluster_bytes - 1) // self.cluster_bytes)
            self.set_entry(chain[-1], grown[0])
            for c in grown:
                self.write_cluster(c, b'')
            chain += grown
        for k, slot in enumerate(slots):
            self.f.seek(self.slot_position(chain, at + 32 * k))
            self.f.write(slot)
        return self.slot_position(chain, at + 32 * len(slots)), e

    @staticmethod
    def first_cluster(e):
        return struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]

    def make_folder(self, parent, name):
        pos, e = self.new_entry(parent, name, 0x10)
        c = self.allocate(1)[0]
        struct.pack_into('<H', e, 20, c >> 16)
        struct.pack_into('<H', e, 26, c & 0xFFFF)
        self.f.seek(pos)
        self.f.write(e)
        dots = b''
        for dot, to in ((b'.', c), (b'..', 0 if parent == self.root else parent)):
            d = bytearray(dot.ljust(11) + b'\x10' + bytes(20))
            struct.pack_into('<H', d, 20, to >> 16)
            struct.pack_into('<H', d, 26, to & 0xFFFF)
            struct.pack_into('<H', d, 24, 0x21)
            dots += d
        self.write_cluster(c, dots)
        return c

    # The PC's folder onto the card's: (files written, files looked at).
    def sync(self, folder, seeds, skips, cluster=None, where=''):
        cluster = self.root if cluster is None else cluster
        under = lambda path, roots: any(path.lower() == r or path.lower().startswith(r + '/') for r in roots)
        items = {name.lower(): e for _, name, _, e, _ in self.listing(cluster)[2]}
        wrote, seen = [], 0
        for entry in sorted(os.scandir(folder), key=lambda d: d.name):
            path = f'{where}/{entry.name}'.strip('/')
            if under(path, skips):
                continue
            e = items.get(entry.name.lower())
            if entry.is_dir():
                if e is not None and not e[11] & 0x10:
                    raise SystemExit(f'{path} is a file on the card and a folder on the PC')
                inside = self.first_cluster(e) if e is not None else self.make_folder(cluster, entry.name)
                more, n = self.sync(entry.path, seeds, skips, inside, path)
                wrote += more
                seen += n
                continue
            seen += 1
            if e is not None and under(path, seeds):
                continue
            with open(entry.path, 'rb') as src:
                data = src.read()
            size = struct.unpack_from('<I', e, 28)[0] if e is not None else -1
            if size == len(data) and (size == 0 or self.read_chain(self.first_cluster(e), size) == data):
                continue
            self.put(path, data)
            wrote.append(path)
        return wrote, seen

    def read_chain(self, c, size):  # (runs of clusters in one read: a file is mostly in one piece)
        chain, out, i = self.chain(c), [], 0
        while i < len(chain):
            j = i + 1
            while j < len(chain) and chain[j] == chain[j - 1] + 1:
                j += 1
            self.f.seek(self.data + (chain[i] - 2) * self.cluster_bytes)
            out.append(self.f.read((j - i) * self.cluster_bytes))
            i = j
        return b''.join(out)[:size]

    def close(self):
        for k in range(self.fats):
            self.f.seek((self.reserved + k * self.fat_size) * self.bps)
            self.f.write(self.fat)
        self.f.seek(self.fsinfo * self.bps + 488)
        self.f.write(struct.pack('<II', 0xFFFFFFFF, 0xFFFFFFFF))  # (free count and next free: unknown, worked out again by the reader)
        self.f.close()


if __name__ == '__main__':
    image, verb, where = sys.argv[1], sys.argv[2], sys.argv[3]
    card = Fat32(image)
    try:
        if verb == 'get':
            sys.stdout.buffer.write(card.get(where))
        elif verb == 'put':
            with open(sys.argv[4], 'rb') as src:
                card.put(where, src.read())
        elif verb == 'del':
            card.delete(where)
        elif verb == 'sync':
            roots = {'--seed': [], '--skip': []}
            for flag, path in zip(sys.argv[4::2], sys.argv[5::2]):
                roots[flag].append(path.strip('/').lower())
            wrote, seen = card.sync(where, roots['--seed'], roots['--skip'])
            for path in wrote[:20]:
                print(f'  {path}')
            if len(wrote) > 20:
                print(f'  ... and {len(wrote) - 20} more')
            print(f'SD card: {len(wrote)} of {seen} files written')
        else:
            raise SystemExit(f'unknown {verb}')
    finally:
        card.close()
