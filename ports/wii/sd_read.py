# Reads a file out of Dolphin's SD card image (FAT32) without Dolphin: a run that was stopped never syncs its card back to the folder.
#   python ports/wii/sd_read.py build-wii/dolphin-user/sd.raw falcon/game.txt
# Short (8.3) names only, matched case-insensitively.
import struct, sys

def read(image, path):
    with open(image, 'rb') as f:
        boot = f.read(512)
        bps, spc, reserved, fats = struct.unpack_from('<HBHB', boot, 11)
        fat_size, root = struct.unpack_from('<II', boot, 36)[0], struct.unpack_from('<I', boot, 44)[0]
        cluster_bytes = bps * spc
        data = (reserved + fats * fat_size) * bps
        f.seek(reserved * bps)
        fat = f.read(fat_size * bps)

        def chain(c):
            while 2 <= c < 0x0FFFFFF8:
                f.seek(data + (c - 2) * cluster_bytes)
                yield f.read(cluster_bytes)
                c = struct.unpack_from('<I', fat, c * 4)[0] & 0x0FFFFFFF

        cluster, size = root, None
        for part in path.strip('/').split('/'):
            want = part.upper()
            listing = b''.join(chain(cluster))
            for i in range(0, len(listing), 32):
                e = listing[i:i + 32]
                if e[0] == 0: break
                if e[0] == 0xE5 or e[11] == 0x0F: continue
                name = e[0:8].decode('latin1').rstrip() + ('.' + e[8:11].decode('latin1').rstrip() if e[8:11].strip() else '')
                if name == want:
                    cluster = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]
                    size = struct.unpack_from('<I', e, 28)[0]
                    break
            else:
                raise SystemExit(f'no {part} in {path}')
        return b''.join(chain(cluster))[:size]

if __name__ == '__main__':
    sys.stdout.buffer.write(read(sys.argv[1], sys.argv[2]))
