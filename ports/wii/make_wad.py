"""Packs the Falcon channel: a WAD whose program (falcon_wii_forwarder.dol) starts sd:/apps/falcon_game/boot.dol.

    python -I ports/wii/make_wad.py [--keys D:/keys.bin] [--certs <cert.sys>] [--out build-wii/falcon.wad]

The Wii's common key, which a WAD is encrypted with, is read from a BootMii keys.bin (the player's own Wii's), and the
certificates from Dolphin's NAND: neither is in the repo. The banner and icon are drawn here. The result is fakesigned,
which Dolphin takes; a real Wii takes it only through an installer that allows fakesigned titles.

    python -I ports/wii/make_wad.py --contents <file>   only what goes in it (no keys needed): u32 count, u32 sizes, then the contents.
                                                        Firecrest Builder carries that and packs it (launcher/src/wad.cpp). It has the title key as the
                                                        ticket holds it, so TITLE and the title key's seed must not change here alone.
"""
import argparse, hashlib, os, struct, subprocess

TITLE = 0x00010001_464C434E  # (00010001 "FLCN")
IOS = 58

def pad(b, n): return b + bytes(-len(b) % n)

def aes(key, iv, data, decrypt=False):  # (openssl, which Git for Windows brings: Python has no AES of its own)
    run = ["openssl", "enc", "-aes-128-cbc", "-nopad", "-K", key.hex(), "-iv", iv.hex()] + (["-d"] if decrypt else [])
    return subprocess.run(run, input=pad(data, 16), capture_output=True, check=True).stdout

# --- the pictures, as large as they are shown (so a picture put in with CustomizeMii keeps its detail): a 5x7 font for the name, a sky, and a strip of grass over dirt ---
FONT = {"F": "11111 10000 11110 10000 10000 10000 10000", "A": "01110 10001 10001 11111 10001 10001 10001",
        "L": "10000 10000 10000 10000 10000 10000 11111", "C": "01110 10001 10000 10000 10000 10001 01110",
        "O": "01110 10001 10001 10001 10001 10001 01110", "N": "10001 11001 10101 10011 10001 10001 10001"}

def picture(w, h, scale):
    px = [[(0, 0, 0)] * w for _ in range(h)]
    ground = h * 3 // 4
    for y in range(h):
        for x in range(w):
            if y < ground: t = y / ground; px[y][x] = (int(90 + 60 * t), int(150 + 60 * t), 255)
            elif y < ground + max(2, h // 24): px[y][x] = (95, 160, 60) if (x * 7 + y * 3) % 5 else (80, 140, 50)
            else: px[y][x] = (130, 90, 60) if (x * 13 + y * 7) % 7 else (110, 75, 50)
    text = "FALCON"
    tw = (len(text) * 6 - 1) * scale
    x0, y0 = (w - tw) // 2, (ground - 7 * scale) // 2
    for i, ch in enumerate(text):
        for r, row in enumerate(FONT[ch].split()):
            for c, on in enumerate(row):
                if on == "1":
                    for dy in range(scale + 1):  # (with a shadow one pixel down and right)
                        for dx in range(scale + 1):
                            sx, sy = x0 + (i * 6 + c) * scale + dx, y0 + r * scale + dy
                            if sx < w and sy < h: px[sy][sx] = (40, 40, 60) if dx == scale or dy == scale else (255, 255, 255)
    return px

def tpl(px):  # one RGB5A3 image, opaque, nearest filtering
    h, w = len(px), len(px[0])
    out = bytearray()
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    r, g, b = px[y][x]
                    out += struct.pack(">H", 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3)
    return struct.pack(">III", 0x0020AF30, 1, 0x0C) + struct.pack(">II", 0x14, 0) + \
        struct.pack(">HHIIIIIIfBBBB", h, w, 5, 0x40, 0, 0, 0, 0, 0.0, 0, 0, 0, 0) + bytes(0x40 - 0x38) + out

# --- the layout: one picture filling the screen, with one material and one texture ---
def section(magic, body): return magic + struct.pack(">I", 8 + len(body)) + body

def brlyt(texture, w, h):
    name = pad(texture.encode() + b"\0", 4)
    txl1 = section(b"txl1", struct.pack(">HHII", 1, 0, 8, 0) + name)
    material = pad(b"Picture", 20) + struct.pack(">4h4h4h", 0, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255) + b"\xff" * 16 + \
        struct.pack(">I", 0x111) + struct.pack(">HBB", 0, 0, 0) + struct.pack(">5f", 0, 0, 0, 1, 1) + bytes([1, 4, 0x1E, 0])
    mat1 = section(b"mat1", struct.pack(">HHI", 1, 0, 16) + material)  # (offsets from the section's start: header, count, this offset)
    def pane(pname, pw, ph): return struct.pack(">BBBB", 1, 4, 255, 0) + pad(pname, 16) + bytes(8) + struct.pack(">8f", 0, 0, 0, 0, 0, 0, 1, 1) + struct.pack(">2f", pw, ph)
    pic1 = section(b"pic1", pane(b"Picture", w, h) + b"\xff" * 16 + struct.pack(">HBB", 0, 1, 0) + struct.pack(">8f", 0, 0, 1, 0, 0, 1, 1, 1))
    parts = [section(b"lyt1", struct.pack(">Bxxxff", 1, 608, 456)), txl1, mat1, section(b"pan1", pane(b"RootPane", 608, 456)),
             section(b"pas1", b""), pic1, section(b"pae1", b""), section(b"grp1", pad(b"RootGroup", 16) + struct.pack(">HH", 0, 0))]
    body = b"".join(parts)
    return b"RLYT" + struct.pack(">HHIHH", 0xFEFF, 8, 16 + len(body), 16, len(parts)) + body

def brlan():  # still: no animation, looping
    pai1 = section(b"pai1", struct.pack(">HBBHHI", 60, 1, 0, 0, 0, 0x14))
    return b"RLAN" + struct.pack(">HHIHH", 0xFEFF, 8, 16 + len(pai1), 16, 1) + pai1

def u8(files):  # {"arc/blyt/x.brlyt": bytes}: Nintendo's U8 archive
    tree = {}
    for path, data in files.items():
        node = tree
        for part in path.split("/")[:-1]: node = node.setdefault(part, {})
        node[path.split("/")[-1]] = data
    nodes, names = [], bytearray(b"\0")
    def walk(node, parent):
        for key in sorted(node):
            index, value = len(nodes), node[key]
            nodes.append([key, value, parent, 0]); names.extend(key.encode() + b"\0")
            if isinstance(value, dict): walk(value, index); nodes[index][3] = len(nodes)
    nodes.append(["", tree, 0, 0]); walk(tree, 0); nodes[0][3] = len(nodes)
    header = len(nodes) * 12 + len(names)
    data_at = (0x20 + header + 0x1F) & ~0x1F
    table, data, name_at = bytearray(), bytearray(), 1
    for i, (key, value, parent, end) in enumerate(nodes):
        at = 0 if i == 0 else name_at
        if i: name_at += len(key) + 1
        if isinstance(value, dict): table += struct.pack(">III", 1 << 24 | at, parent, end)
        else: table += struct.pack(">III", at, data_at + len(data), len(value)); data += pad(value, 0x20)
    return pad(struct.pack(">IIII", 0x55AA382D, 0x20, header, data_at) + bytes(16) + table + names, 0x20) + data

def imd5(data): return b"IMD5" + struct.pack(">I", len(data)) + bytes(8) + hashlib.md5(data).digest() + data

def silence():  # a second of silent stereo DSP-ADPCM: the menu wants a sound
    frames = 32000 // 14 + 1
    info = struct.pack(">BBBBHHIIII", 0, 0, 2, 0, 32000, 0, 0, frames * 14, 0x18, 0) + struct.pack(">II", 0x20, 0x2C) + \
        struct.pack(">III", 0, 0x38, 0) + struct.pack(">III", frames * 8, 0x68, 0) + bytes(48) * 2
    info, data = section(b"INFO", info), section(b"DATA", bytes(frames * 8 * 2))
    return b"BNS " + struct.pack(">IIHHIIII", 0xFEFF0100, 0x20 + len(info) + len(data), 0x20, 2, 0x20, len(info), 0x20 + len(info), len(data)) + info + data

def banner():
    icon = u8({"arc/anim/icon.brlan": brlan(), "arc/blyt/icon.brlyt": brlyt("icon.tpl", 128, 96), "arc/timg/icon.tpl": tpl(picture(128, 96, 2))})
    big = u8({"arc/anim/banner.brlan": brlan(), "arc/blyt/banner.brlyt": brlyt("banner.tpl", 608, 456), "arc/timg/banner.tpl": tpl(picture(608, 456, 12))})
    sound = silence()
    files = u8({"meta/banner.bin": imd5(big), "meta/icon.bin": imd5(icon), "meta/sound.bin": imd5(sound)})
    name = "Firecrest".encode("utf-16-be").ljust(84, b"\0")
    imet = bytes(64) + b"IMET" + struct.pack(">IIIIII", 0x600, 3, len(icon), len(big), len(sound), 0) + name * 10
    imet = imet.ljust(0x600, b"\0")
    imet = imet[:0x5F0] + hashlib.md5(imet).digest()
    return bytes(64) + imet + files

def with_boot_stub(dol):  # a channel starts at 0x3400 with translation off, as Nintendo's do: there, a jump to the program's own start
    dol = bytearray(pad(dol, 0x20))
    entry = struct.unpack(">I", dol[0xE0:0xE4])[0] & 0x3FFFFFFF  # (its physical address: libogc's start code switches modes itself)
    slot = next(i for i in range(7) if struct.unpack(">I", dol[0x90 + 4 * i:0x94 + 4 * i])[0] == 0)  # (a text section not used)
    stub = pad(struct.pack(">4I", 0x3C600000 | entry >> 16, 0x60630000 | entry & 0xFFFF, 0x7C6903A6, 0x4E800420), 0x20)  # lis, ori r3; mtctr; bctr
    for at, value in ((0, len(dol)), (0x48, 0x80003400), (0x90, len(stub))): dol[at + 4 * slot:at + 4 * slot + 4] = struct.pack(">I", value)
    return bytes(dol + stub)

def fakesign(blob, at):  # a zeroed signature, and a spare field turned until the SHA-1 of the signed part starts with 0
    blob = bytearray(blob)
    for n in range(65536):
        blob[at:at + 2] = struct.pack(">H", n)
        if hashlib.sha1(blob[0x140:]).digest()[0] == 0: return bytes(blob)
    raise SystemExit("could not fakesign")

def main():
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap = argparse.ArgumentParser()
    ap.add_argument("--keys", default="D:/keys.bin")
    ap.add_argument("--certs", default=os.path.join(os.environ.get("APPDATA", ""), "Dolphin Emulator", "Wii", "sys", "cert.sys"))
    ap.add_argument("--dol", default=os.path.join(root, "build-wii", "falcon_wii_forwarder.dol"))
    ap.add_argument("--out", default=os.path.join(root, "build-wii", "falcon.wad"))
    ap.add_argument("--contents")
    a = ap.parse_args()
    contents = [banner(), with_boot_stub(open(a.dol, "rb").read())]
    if a.contents:
        open(a.contents, "wb").write(struct.pack(f">{1 + len(contents)}I", len(contents), *map(len, contents)) + b"".join(contents))
        return
    common = open(a.keys, "rb").read()[0x114:0x124]  # (BootMii's keys.bin: the OTP from 0x100, its common key at 0x14)
    certs = open(a.certs, "rb").read()
    title_key = hashlib.sha1(b"falcon channel").digest()[:16]  # (any key will do: it goes in the ticket, encrypted)
    tid = struct.pack(">Q", TITLE)

    ticket = bytearray(0x2A4)
    ticket[0:4] = struct.pack(">I", 0x00010001)
    ticket[0x140:0x140 + 26] = b"Root-CA00000001-XS00000003"
    ticket[0x1BF:0x1CF] = aes(common, tid + bytes(8), title_key)
    ticket[0x1DC:0x1E4] = tid
    ticket[0x1E4:0x1E6] = b"\xff\xff"
    ticket[0x222:0x262] = b"\xff" * 0x40
    ticket = fakesign(ticket, 0x262)

    tmd = bytearray(0x1E4 + 36 * len(contents))
    tmd[0:4] = struct.pack(">I", 0x00010001)
    tmd[0x140:0x140 + 26] = b"Root-CA00000001-CP00000004"
    tmd[0x184:0x18C] = struct.pack(">Q", 0x0000000100000000 | IOS)
    tmd[0x18C:0x194] = tid
    tmd[0x194:0x198] = struct.pack(">I", 1)
    tmd[0x19C:0x19E] = struct.pack(">H", 3)  # (any region)
    tmd[0x1DC:0x1E2] = struct.pack(">HHH", 1, len(contents), 1)  # (version 1; the program, content 1, boots)
    data = bytearray()
    for i, c in enumerate(contents):
        tmd[0x1E4 + 36 * i:0x1E4 + 36 * (i + 1)] = struct.pack(">IHHQ", i, i, 1, len(c)) + hashlib.sha1(c).digest()
        data = pad(data, 0x40) + aes(title_key, struct.pack(">H", i) + bytes(14), c)
    tmd = fakesign(tmd, 0x1E2)

    header = struct.pack(">IHHIIIIII", 0x20, 0x4973, 0, len(certs), 0, len(ticket), len(tmd), len(data), 0)
    wad = pad(header, 0x40) + pad(certs, 0x40) + pad(ticket, 0x40) + pad(tmd, 0x40) + pad(bytes(data), 0x40)
    open(a.out, "wb").write(wad)
    print(f"{a.out}: {len(wad)} bytes, title {TITLE:016x}")

if __name__ == "__main__":
    main()
