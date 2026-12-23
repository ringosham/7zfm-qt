#!/usr/bin/env python3
"""Writes the game archive fixtures in tests/data/game (committed, so the
tests don't need this script's modules: 'cryptography' for the encrypted
ones). Each format is written as its engine writes it; see the handlers in
src/formats/game. Run: python3 -I tests/make_gamearchives.py tests/data/game

Every archive holds the same small tree (FILES below), so a test extracts it
and compares with that. The Unreal paks (unreal-*.pak) are made from that
tree by repak (https://github.com/trumank/repak), not by this script:
  repak pack --version V11 --compression Zlib tree unreal-v11-zlib.pak
The MagicISO images (magiciso-*.uif) hold an ISO of the tree that xorriso
makes; without xorriso they are left as they are.
The Oodle paks (unreal-*-oodle.pak) are cut from oozextract's test streams:
  OOZEXTRACT=<checkout> python3 -I tests/make_gamearchives.py tests/data/game
"""
import hashlib
import os
import struct
import sys
import zlib

FILES = [
    ("readme.txt", b"7zfm-qt game archive fixture\n"),
    ("data/numbers.bin", bytes(range(256)) * 40),
    ("data/sub/text.txt", ("line %d\n" % 1).encode() * 1 + b"".join(b"line %d\n" % i for i in range(2, 400))),
    ("empty.dat", b""),
]

# the key the encrypted fixtures use (tests type it in)
GODOT_KEY = bytes(range(32))


def write(out, name, data):
    with open(os.path.join(out, name), "wb") as f:
        f.write(data)


def tree(out):
    """the files themselves, to compare extractions with"""
    for name, data in FILES:
        p = os.path.join(out, "tree", name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)


# ---------- Godot .pck (core/io/pck_packer.cpp) ----------

def godot_encrypt(data):
    """FileAccessEncrypted: MD5 of the data, its length, IV, AES-256-CFB of the data padded to 16"""
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms
    try:
        from cryptography.hazmat.decrepit.ciphers.modes import CFB
    except ImportError:
        from cryptography.hazmat.primitives.ciphers.modes import CFB
    iv = bytes(range(100, 116))
    padded = data + b"\0" * (-len(data) % 16)
    enc = Cipher(algorithms.AES(GODOT_KEY), CFB(iv)).encryptor()
    body = enc.update(padded) + enc.finalize()
    return hashlib.md5(data).digest() + struct.pack("<Q", len(data)) + iv + body


def godot_pck(version, encrypt_dir=False, encrypt_files=False, removal=False, res_prefix=True):
    files = list(FILES)
    header = b"GDPC" + struct.pack("<IIII", version, 4 if version > 1 else 3, 3, 0)
    flags = (1 if encrypt_dir else 0) | (2 if version >= 2 else 0)
    fixed = len(header) + (12 if version >= 2 else 0) + (8 if version >= 3 else 0) + 64

    # file data, then (version 3) the directory at the end
    def entries(file_base_rel):
        d = struct.pack("<I", len(files) + (1 if removal else 0))
        offset = 0
        blobs = []
        for name, data in files:
            path = ("res://" if res_prefix else "") + name
            pb = path.encode()
            pb += b"\0" * (-len(pb) % 4)
            blob = godot_encrypt(data) if encrypt_files else data
            d += struct.pack("<I", len(pb)) + pb + struct.pack("<QQ", offset, len(data)) + hashlib.md5(data).digest()
            if version >= 2:
                d += struct.pack("<I", 1 if encrypt_files else 0)
            blobs.append(blob)
            offset += len(blob)
            offset += -offset % 16
            blobs.append(b"\0" * (-len(blob) % 16))
        if removal:
            pb = b"res://gone.txt\0\0"
            d += struct.pack("<I", len(pb)) + pb + struct.pack("<QQ", 0, 0) + b"\0" * 16 + struct.pack("<I", 2)
        return d, b"".join(blobs)

    d, blobs = entries(True)
    if encrypt_dir:
        d = godot_encrypt(d)
    if version >= 3:
        file_base = fixed
        dir_offset = file_base + len(blobs)
        head = header + struct.pack("<IQQ", flags, file_base, dir_offset) + b"\0" * 64
        return head + blobs + d
    if version == 2:
        file_base = fixed + len(d)
        file_base += -file_base % 16
        head = header + struct.pack("<IQ", flags, file_base) + b"\0" * 64 + d
        return head + b"\0" * (file_base - len(head)) + blobs
    # version 1: offsets from the start of the pack
    file_base = fixed + len(d)
    d1 = struct.pack("<I", len(files))
    offset = file_base
    for name, data in files:
        pb = ("res://" + name).encode()
        pb += b"\0" * (-len(pb) % 4)
        d1 += struct.pack("<I", len(pb)) + pb + struct.pack("<QQ", offset, len(data)) + hashlib.md5(data).digest()
        offset += len(data)
    return header + b"\0" * 64 + d1 + b"".join(data for _, data in files)


def godot(out):
    write(out, "godot3.pck", godot_pck(1))
    write(out, "godot4.pck", godot_pck(2))
    write(out, "godot44.pck", godot_pck(3, removal=True, res_prefix=False))
    write(out, "godot4-enc.pck", godot_pck(2, encrypt_dir=True, encrypt_files=True))
    # an exported game: the pack after the executable, then its size and "GDPC"
    pck = godot_pck(2)
    exe = b"MZ" + b"\x90" * 4094
    write(out, "godot4-game.exe", exe + pck + struct.pack("<Q", len(pck)) + b"GDPC")


# ---------- Ren'Py .rpa (launcher/game/archiver.rpy) ----------

def rpa(version, protocol=2, prefix=0, split=False):
    """RPA-3.0 with an XOR key, RPA-2.0, or RPA-1.0 (returns (rpi, rpa))"""
    import pickle
    key = 0x42424242 if version == 3 else 0
    header_len = 34 if version == 3 else (25 if version == 2 else 0)
    data = bytearray(b"Made with Ren'Py." if version > 1 else b"")
    data += b"\0" * (header_len - len(data)) if len(data) < header_len else b""
    index = {}
    for name, content in FILES:
        pre = content[:prefix] if version == 3 else b""
        rest = content[len(pre):]
        entries = []
        chunks = [rest[:len(rest) // 2], rest[len(rest) // 2:]] if split and len(rest) > 1 else [rest]
        for n, chunk in enumerate(chunks):
            off = header_len + len(data) - header_len if False else len(data)
            data += chunk
            if version == 3:
                entries.append((off ^ key, len(chunk) ^ key, pre if n == 0 else b""))
            else:
                entries.append((off, len(chunk)))
        index[name] = entries
    idx = zlib.compress(pickle.dumps(index, protocol))
    if version == 1:
        return idx, bytes(data)
    offset = len(data)
    if version == 3:
        head = b"RPA-3.0 %016x %08x\n" % (offset, key)
    else:
        head = b"RPA-2.0 %016x\n" % offset
    data[0:len(head)] = head
    return bytes(data) + idx


def renpy(out):
    write(out, "renpy3.rpa", rpa(3, protocol=2, prefix=5))
    write(out, "renpy3-p5.rpa", rpa(3, protocol=5, prefix=0, split=True))
    write(out, "renpy2.rpa", rpa(2, protocol=2))
    rpi, data = rpa(1, protocol=2)
    write(out, "renpy1.rpi", rpi)
    write(out, "renpy1.rpa", data)


# ---------- RPG Maker ----------

def rgss_xor(data, key):
    out = bytearray(data)
    for i in range(len(out)):
        out[i] ^= (key >> (8 * (i % 4))) & 0xFF
        if i % 4 == 3:
            key = (key * 7 + 3) & 0xFFFFFFFF
    return bytes(out)


def rgssad_v1():
    """XP / VX: Game.rgssad"""
    key = 0xDEADCAFE
    out = bytearray(b"RGSSAD\0\x01")
    step = lambda k: (k * 7 + 3) & 0xFFFFFFFF
    for name, data in FILES:
        n = name.replace("/", "\\").encode()
        out += struct.pack("<I", len(n) ^ key); key = step(key)
        for c in n:
            out.append(c ^ (key & 0xFF)); key = step(key)
        out += struct.pack("<I", len(data) ^ key); key = step(key)
        out += rgss_xor(data, key)
    return bytes(out)


def rgssad_v3():
    """VX Ace: Game.rgss3a"""
    seed = 0x1234567
    key = (seed * 9 + 3) & 0xFFFFFFFF
    names = [n.replace("/", "\\").encode() for n, _ in FILES]
    table = 12 + sum(16 + len(n) for n in names) + 16
    out = bytearray(b"RGSSAD\0\x03" + struct.pack("<I", seed))
    blobs = b""
    offset = table
    for (name, data), n in zip(FILES, names):
        fkey = (0x5EED0000 + len(blobs)) & 0xFFFFFFFF
        out += struct.pack("<IIII", offset ^ key, len(data) ^ key, fkey ^ key, len(n) ^ key)
        out += bytes(c ^ ((key >> (8 * (i % 4))) & 0xFF) for i, c in enumerate(n))
        blobs += rgss_xor(data, fkey)
        offset += len(data)
    out += struct.pack("<IIII", 0 ^ key, 0, 0, 0)
    assert len(out) == table
    return bytes(out) + blobs


PNG = (b"\x89PNG\r\n\x1a\n" + struct.pack(">I", 13) + b"IHDR" + struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0)
       + struct.pack(">I", zlib.crc32(b"IHDR" + struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0)))
       + struct.pack(">I", 10) + b"IDAT" + zlib.compress(b"\0\0")[:10] + b"\0\0\0\0"
       + struct.pack(">I", 0) + b"IEND" + struct.pack(">I", zlib.crc32(b"IEND")))
OGG = b"OggS\0\x02" + b"\0" * 8 + b"\x01\x02\x03\x04" + b"fake vorbis data" * 8
MV_KEY = bytes.fromhex("d41d8cd98f00b204e9800998ecf8427e")


def rpgmv(data, key=MV_KEY):
    head = b"RPGMV\0\0\0\0\x03\x01\0\0\0\0\0"
    enc = bytes(b ^ key[i] for i, b in enumerate(data[:16]))
    return head + enc + data[16:]


def rpgmaker(out):
    write(out, "Game.rgssad", rgssad_v1())
    write(out, "Game.rgss3a", rgssad_v3())
    mv = os.path.join(out, "mv", "www")
    for d in ("data", "img/pictures", "audio/bgm"):
        os.makedirs(os.path.join(mv, d), exist_ok=True)
    with open(os.path.join(mv, "data", "System.json"), "w") as f:
        f.write('{"gameTitle":"fixture","hasEncryptedImages":true,"encryptionKey":"%s"}' % MV_KEY.hex())
    write(os.path.join(mv, "img", "pictures"), "pic.rpgmvp", rpgmv(PNG))
    write(os.path.join(mv, "audio", "bgm"), "song.rpgmvo", rpgmv(OGG))
    nokey = os.path.join(out, "mv-nokey")
    os.makedirs(nokey, exist_ok=True)
    write(nokey, "pic.png_", rpgmv(PNG))
    write(nokey, "song.ogg_", rpgmv(OGG))
    write(out, "tree-png.png", PNG)
    write(out, "tree-ogg.ogg", OGG)


# ---------- KiriKiri .xp3 ----------

XP3_SIG = b"XP3\r\n \n\x1a\x8b\x67\x01"


def xp3(packed_index=True, cushion=False, hashed_names=False):
    body = bytearray()
    entries = b""
    names = b""
    pos = len(XP3_SIG) + 8 + (17 if cushion else 0)
    for n, (name, data) in enumerate(FILES):
        segs = b""
        # numbers.bin in two segments, one stored and one zlib; the rest zlib
        parts = [data[:1000], data[1000:]] if name.endswith("numbers.bin") else [data]
        for k, part in enumerate(parts):
            compress = not (name.endswith("numbers.bin") and k == 0)
            stored = zlib.compress(part) if compress else part
            segs += struct.pack("<IQQQ", 1 if compress else 0, pos + len(body), len(part), len(stored))
            body += stored
        adler = zlib.adler32(data)
        shown = ("%08x" % adler) if hashed_names else name
        nm = shown.encode("utf-16-le")
        info = struct.pack("<IQQ", 0, len(data), sum(struct.unpack_from("<Q", segs, 20 + 28 * i)[0] for i in range(len(parts))))
        info += struct.pack("<H", len(shown)) + nm
        chunk = (b"info" + struct.pack("<Q", len(info)) + info
                 + b"segm" + struct.pack("<Q", len(segs)) + segs
                 + b"adlr" + struct.pack("<Q", 4) + struct.pack("<I", adler)
                 + b"time" + struct.pack("<Q", 8) + struct.pack("<Q", 133000000000000000 + n))
        entries += b"File" + struct.pack("<Q", len(chunk)) + chunk
        if hashed_names:
            real = name.encode("utf-16-le")
            ch = struct.pack("<IH", adler, len(name)) + real
            names += b"eliF" + struct.pack("<Q", len(ch)) + ch
    index = names + entries
    index_off = pos + len(body)
    if packed_index:
        z = zlib.compress(index)
        idx = b"\x01" + struct.pack("<QQ", len(z), len(index)) + z
    else:
        idx = b"\x00" + struct.pack("<Q", len(index)) + index
    if cushion:
        head = XP3_SIG + struct.pack("<Q", len(XP3_SIG) + 8) + struct.pack("<I5xQ", 0x80, index_off)
        assert len(head) == pos
    else:
        head = XP3_SIG + struct.pack("<Q", index_off)
    return head + bytes(body) + idx


def kirikiri(out):
    write(out, "kirikiri.xp3", xp3())
    write(out, "kirikiri-plain.xp3", xp3(packed_index=False))
    write(out, "kirikiriz.xp3", xp3(cushion=True, hashed_names=True))
    write(out, "kirikiri-game.exe", b"MZ" + b"\x90" * 8190 + xp3())


# ---------- Bethesda .bsa / .ba2 ----------

def lz4_block(data):
    """an LZ4 block of literals only (valid, not compressed)"""
    n = len(data)
    if n < 15:
        return bytes([n << 4]) + data
    out = bytearray([0xF0])
    rest = n - 15
    while rest >= 255:
        out.append(255)
        rest -= 255
    out.append(rest)
    return bytes(out) + data


def lz4_frame(data):
    """an LZ4 frame with uncompressed blocks"""
    out = bytearray(b"\x04\x22\x4d\x18")
    flg, bd = 0x60, 0x40          # version 1, independent blocks; 64 KB blocks
    out += bytes([flg, bd, (xxh32(bytes([flg, bd])) >> 8) & 0xFF])
    for i in range(0, len(data), 65536):
        blk = data[i:i + 65536]
        out += struct.pack("<I", len(blk) | 0x80000000) + blk
    out += b"\0\0\0\0"
    return bytes(out)


def xxh32(data, seed=0):
    P1, P2, P3, P4, P5 = 2654435761, 2246822519, 3266489917, 668265263, 374761393
    M = 0xFFFFFFFF
    rotl = lambda x, r: ((x << r) | (x >> (32 - r))) & M
    n = len(data)
    i = 0
    if n >= 16:
        v = [(seed + P1 + P2) & M, (seed + P2) & M, seed, (seed - P1) & M]
        while i + 16 <= n:
            for k in range(4):
                v[k] = (rotl((v[k] + struct.unpack_from("<I", data, i + 4 * k)[0] * P2) & M, 13) * P1) & M
            i += 16
        h = (rotl(v[0], 1) + rotl(v[1], 7) + rotl(v[2], 12) + rotl(v[3], 18)) & M
    else:
        h = (seed + P5) & M
    h = (h + n) & M
    while i + 4 <= n:
        h = (rotl((h + struct.unpack_from("<I", data, i)[0] * P3) & M, 17) * P4) & M
        i += 4
    while i < n:
        h = (rotl((h + data[i] * P5) & M, 11) * P1) & M
        i += 1
    h ^= h >> 15; h = (h * P2) & M; h ^= h >> 13; h = (h * P3) & M; h ^= h >> 16
    return h


def bsa(version, compress=True, embed=False):
    folders = {}
    for name, data in FILES:
        d, _, f = name.rpartition("/")
        folders.setdefault(d, []).append((f, data))
    flags = 1 | 2 | (4 if compress else 0) | (0x100 if embed else 0)
    rec = 24 if version == 105 else 16
    names = b"".join(f.encode() + b"\0" for d in folders for f, _ in folders[d])
    dirnames_len = sum(len(d) + 1 for d in folders)
    head_len = 36
    blocks_len = sum(1 + len(d.replace("/", "\\")) + 1 + 16 * len(folders[d]) for d in folders)
    data_start = head_len + rec * len(folders) + blocks_len + len(names)
    body = bytearray()
    recs = b""
    blocks = b""
    for d in folders:
        dn = d.replace("/", "\\").encode() + b"\0"
        off = head_len + rec * len(folders) + len(blocks) + dirnames_len  # informational
        if version == 105:
            recs += struct.pack("<QIIQ", 0, len(folders[d]), 0, off)
        else:
            recs += struct.pack("<QII", 0, len(folders[d]), off)
        blocks += bytes([len(dn)]) + dn
        for k, (f, data) in enumerate(folders[d]):
            payload = b""
            if embed:
                full = ((d + "/") if d else "") + f
                full = full.replace("/", "\\").encode()
                payload += bytes([len(full)]) + full
            # the second file of each folder flips the archive's compression
            flip = (k == 1)
            comp = compress != flip
            if comp:
                packed = lz4_frame(data) if version == 105 else zlib.compress(data)
                payload += struct.pack("<I", len(data)) + packed
            else:
                payload += data
            size = len(payload) | (0x40000000 if flip else 0)
            blocks += struct.pack("<QII", 0, size, data_start + len(body))
            body += payload
    head = b"BSA\0" + struct.pack("<IIIIIIII", version, head_len, flags, len(folders),
                                     len(FILES), dirnames_len, len(names), 0)
    out = head + recs + blocks + names
    assert len(out) == data_start, (len(out), data_start)
    return out + bytes(body)


def bsa_morrowind():
    n = len(FILES)
    names = [name.replace("/", "\\").encode() + b"\0" for name, _ in FILES]
    name_offsets = []
    o = 0
    for nm in names:
        name_offsets.append(o)
        o += len(nm)
    hash_offset = n * 8 + n * 4 + o
    recs = b""
    data = b""
    for _, d in FILES:
        recs += struct.pack("<II", len(d), len(data))
        data += d
    return (struct.pack("<III", 0x100, hash_offset, n) + recs
            + b"".join(struct.pack("<I", x) for x in name_offsets) + b"".join(names)
            + b"\0" * (8 * n) + data)


def ba2_gnrl(version):
    n = len(FILES)
    head_len = 24 + (8 if version in (2, 3) else 0) + (4 if version == 3 else 0)
    data_start = head_len + 36 * n
    recs = b""
    body = b""
    for name, data in FILES:
        ext = name.rpartition(".")[2].encode()[:4].ljust(4, b"\0")
        if version == 3:
            packed = lz4_block(data) if data else b""
        else:
            packed = zlib.compress(data) if len(data) > 100 else b""
        stored = packed if packed else data
        recs += struct.pack("<I4sIIQIII", 0, ext, 0, 0, data_start + len(body), len(packed), len(data), 0xBAADF00D)
        body += stored
    names = b"".join(struct.pack("<H", len(nm)) + nm for nm in (name.replace("/", "\\").encode() for name, _ in FILES))
    head = b"BTDX" + struct.pack("<I4sIQ", version, b"GNRL", n, data_start + len(body))
    if version in (2, 3):
        head += struct.pack("<II", 0, 0)
    if version == 3:
        head += struct.pack("<I", 3)
    return head + recs + body + names


def ba2_dx10():
    """one BC1 (DXT1) 8x8 texture with 4 mips, in 2 chunks, and its DDS"""
    mips = [bytes((i * 7 + m) & 0xFF for i in range(max(1, (8 >> m) // 4) ** 2 * 8)) for m in range(4)]
    chunk1 = mips[0]
    chunk2 = b"".join(mips[1:])
    head_len = 24
    rec_len = 24 + 2 * 24
    data_start = head_len + rec_len
    c1 = zlib.compress(chunk1)
    body = c1 + chunk2
    rec = struct.pack("<I4sIBBHHHBBH", 0, b"dds\0", 0, 0, 2, 24, 8, 8, 4, 71, 0)
    rec += struct.pack("<QIIHHI", data_start, len(c1), len(chunk1), 0, 0, 0xBAADF00D)
    rec += struct.pack("<QIIHHI", data_start + len(c1), 0, len(chunk2), 1, 3, 0xBAADF00D)
    name = b"textures\\stone.dds"
    names = struct.pack("<H", len(name)) + name
    head = b"BTDX" + struct.pack("<I4sIQ", 1, b"DX10", 1, data_start + len(body))
    # the DDS the handler must give: DirectXTex's header (depth 1)
    dds = bytearray(4 + 124)
    dds[0:4] = b"DDS "
    struct.pack_into("<IIIIIII", dds, 4, 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000, 8, 8, 32, 1, 4)
    struct.pack_into("<II4s", dds, 4 + 72, 32, 4, b"DXT1")
    struct.pack_into("<I", dds, 4 + 104, 0x1000 | 0x8 | 0x400000)
    return head + rec + body + names, bytes(dds) + chunk1 + chunk2


def dds_header(fmt, w, h, mips, cube, legacy):
    """the DDS header DirectXTex writes: legacy is (pixel format flags, FourCC,
    bits, masks), or None for the DX10 extension"""
    bc = fmt in (71, 83, 98)
    pitch = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fmt == 71 else 16) if bc else w * 4
    d = bytearray(4 + 124 + (20 if legacy is None else 0))
    d[0:4] = b"DDS "
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | (0x80000 if bc else 0x8)
    struct.pack_into("<IIIIIII", d, 4, 124, flags, h, w, pitch, 1, mips)
    if legacy is None:
        struct.pack_into("<II4s", d, 4 + 72, 32, 4, b"DX10")
        struct.pack_into("<IIIII", d, 128, fmt, 3, 4 if cube else 0, 1, 0)
    else:
        struct.pack_into("<II4sIIIII", d, 4 + 72, 32, *legacy)
    struct.pack_into("<II", d, 4 + 104, 0x1000 | (0x400008 if mips > 1 else 0) | (0x8 if cube else 0),
                     0xFE00 if cube else 0)
    return bytes(d)


def ba2_dx10_formats():
    """the header cases: BC5 (legacy BC5U), an RGBA8 cubemap (legacy masks), BC7 (DX10)"""
    tex = [
        ("textures\\normal_n.dds", 83, 8, 8, False, (4, b"BC5U", 0, 0, 0, 0, 0), 64),
        ("textures\\sky.dds", 28, 4, 4, True, (0x41, b"\0\0\0\0", 32, 0xff, 0xff00, 0xff0000, 0xff000000), 6 * 64),
        ("textures\\bc7.dds", 98, 4, 4, False, None, 16),
    ]
    data_start = 24 + len(tex) * (24 + 24)
    recs, body, expected = b"", b"", {}
    for i, (name, fmt, w, h, cube, legacy, size) in enumerate(tex):
        pixels = bytes((k * 13 + fmt) & 0xFF for k in range(size))
        # distinct name hashes (readers that key files by them need that)
        recs += struct.pack("<I4sIBBHHHBBH", 0x1000 + i, b"dds\0", 0x2000, 0, 1, 24, h, w, 1, fmt, 1 if cube else 0)
        recs += struct.pack("<QIIHHI", data_start + len(body), 0, size, 0, 0, 0xBAADF00D)
        body += pixels
        expected[name.split("\\")[-1]] = dds_header(fmt, w, h, 1, cube, legacy) + pixels
    names = b"".join(struct.pack("<H", len(n)) + n.encode() for n, *_ in tex)
    head = b"BTDX" + struct.pack("<I4sIQ", 1, b"DX10", len(tex), data_start + len(body))
    return head + recs + body + names, expected


def bethesda(out):
    write(out, "oblivion.bsa", bsa(103))
    write(out, "skyrim.bsa", bsa(104, embed=True))
    write(out, "skyrim-stored.bsa", bsa(104, compress=False))
    write(out, "skyrimse.bsa", bsa(105))
    write(out, "morrowind.bsa", bsa_morrowind())
    write(out, "fallout4.ba2", ba2_gnrl(1))
    write(out, "starfield.ba2", ba2_gnrl(3))
    ba2, dds = ba2_dx10()
    write(out, "fallout4-textures.ba2", ba2)
    write(out, "tree-stone.dds", dds)
    ba2, textures = ba2_dx10_formats()
    write(out, "fallout4-formats.ba2", ba2)
    for name, data in textures.items():
        write(out, "tree-" + name, data)


# ---------- DxLib archives (WOLF RPG Editor's .wolf; GARbro's DxLib reader) ----------

JP_NAME = "日本語.txt"          # Shift-JIS in the archive
JP_DATA = "WOLF RPG エディター\n".encode("utf-8")
DX_PASSWORD = "wolfpass"


def dx_key(password):
    """the key DxLib makes of a password"""
    rr = lambda b, n: ((b >> n) | (b << (8 - n))) & 0xFF
    rl = lambda b, n: ((b << n) | (b >> (8 - n))) & 0xFF
    if password:
        p = password.encode("cp932")[:12]
        k = bytearray(p[i % len(p)] for i in range(12))
    else:
        k = bytearray([0xAA] * 12)
    k[0] ^= 0xFF; k[1] = rr(k[1], 4); k[2] ^= 0x8A; k[3] = ~rr(k[3], 4) & 0xFF
    k[4] ^= 0xFF; k[5] ^= 0xAC; k[6] ^= 0xFF; k[7] = ~rr(k[7], 3) & 0xFF
    k[8] = rl(k[8], 3); k[9] ^= 0x7F; k[10] = rr(k[10], 4) ^ 0xD6; k[11] ^= 0xCC
    return bytes(k)


def dx_xor(data, key, pos):
    return bytes(b ^ key[(pos + i) % 12] for i, b in enumerate(data))


def dx_pack(data):
    """DxLib's LZ: a control byte; it, unless doubled, starts a copy"""
    counts = [0] * 256
    for b in data:
        counts[b] += 1
    code = counts.index(min(counts))
    out = bytearray()
    heads = {}
    i = 0
    while i < len(data):
        best_len, best_dist = 0, 0
        if i + 4 <= len(data):
            for j in reversed(heads.get(data[i:i + 4], [])[-16:]):
                n = 0
                while i + n < len(data) and n < 8195 and data[j + n] == data[i + n]:
                    n += 1
                if n > best_len:
                    best_len, best_dist = n, i - j
        if best_len >= 4:
            d = best_dist - 1
            size = 0 if d < 0x100 else 1 if d < 0x10000 else 2
            n = best_len - 4
            b = ((n & 0x1F) << 3) | (4 if n >= 32 else 0) | size
            out.append(code)
            out.append(b + 1 if b >= code else b)
            if n >= 32:
                out.append(n >> 5)
            out += d.to_bytes(size + 1, "little")
            step = best_len
        else:
            out += bytes([code, code]) if data[i] == code else data[i:i + 1]
            step = 1
        for k in range(i, min(i + step, len(data) - 3)):
            heads.setdefault(data[k:k + 4], []).append(k)
        i += step
    return struct.pack("<II", len(data), len(out) + 9) + bytes([code]) + bytes(out)


def dx_name(name):
    """a name table entry: length / 4, a hash, the upper-case copy, the name"""
    raw = name.encode("cp932")
    padded = raw + b"\0" * (4 - len(raw) % 4)
    upper = name.upper().encode("cp932")
    upper += b"\0" * (len(padded) - len(upper))
    return struct.pack("<HH", len(padded) // 4, sum(upper) & 0xFFFF) + upper + padded


def dxa(version, password=None, extra=(), pack=True, tail=b""):
    """files: FILES plus extra; a directory table walked from the root"""
    wide = version >= 6
    key = dx_key(password)
    data_start = 0x30 if wide else (0x1C if version >= 4 else 0x18)
    files = [(n, d) for n, d in FILES] + list(extra)
    # the tree: directory -> [(name, data or None for a directory)]
    tree = {"": []}
    for name, data in files:
        parts = name.split("/")
        for k in range(1, len(parts)):
            d = "/".join(parts[:k])
            if d not in tree:
                tree[d] = []
                tree["/".join(parts[:k - 1])].append((parts[k - 1], None))
        tree["/".join(parts[:-1])].append((parts[-1], data))
    names, body = bytearray(), bytearray()
    w = 8 if wide else 4
    entry_size = 0x40 if wide else (0x2C if version >= 2 else 0x28)
    none = (1 << 64) - 1 if wide else 0xFFFFFFFF
    q = "<Q" if wide else "<I"
    dirs = sorted(tree)
    dir_index = {d: i * 4 * w for i, d in enumerate(dirs)}
    # file table: each directory's entries together; a directory's own entry
    # is in its parent's list
    file_pos, entries, own = {}, bytearray(), {}
    for d in dirs:
        file_pos[d] = len(entries)
        for name, data in tree[d]:
            child = (d + "/" + name) if d else name
            noff = len(names)
            names += dx_name(name)
            mtime = 133000000000000000
            e = struct.pack(q, noff) + struct.pack(q, 0x10 if data is None else 0x20)
            e += struct.pack("<QQQ", mtime, mtime, mtime)
            if data is None:
                own[child] = len(entries)
                e += struct.pack(q, dir_index[child]) + struct.pack(q, 0)
                if version >= 2:
                    e += struct.pack(q, 0)
            else:
                stored = pack and len(data) > 64 and version >= 2
                payload = dx_pack(data) if stored else data
                pos = data_start + len(body)
                body += dx_xor(payload, key, len(data) if wide else pos)
                e += struct.pack(q, pos - data_start) + struct.pack(q, len(data))
                if version >= 2:
                    e += struct.pack(q, len(payload) if stored else none)
            entries += e.ljust(entry_size, b"\0")
    dtable = bytearray()
    for d in dirs:
        parent = none if d == "" else dir_index["/".join(d.split("/")[:-1])]
        self_entry = none if d == "" else own[d]
        dtable += b"".join(struct.pack(q, v) for v in (self_entry, parent, len(tree[d]), file_pos[d]))
    index = bytes(names + entries + dtable)
    index_off = data_start + len(body)
    ftab, dtab = len(names), len(names) + len(entries)
    if wide:
        head = struct.pack("<2sHIqqqqI", b"DX", version, len(index), data_start, index_off, ftab, dtab, 932)
        head += b"\0" * (data_start - len(head))
        enc_index = dx_xor(index, key, 0)
    else:
        head = struct.pack("<2sHIIIII", b"DX", version, len(index), data_start, index_off, ftab, dtab)
        head += struct.pack("<I", 932) if version >= 4 else b""
        enc_index = dx_xor(index, key, index_off)
    return dx_xor(head, key, 0) + bytes(body) + enc_index + tail


def dxlib(out):
    jp = [(JP_NAME, JP_DATA)]
    write(out, "dxlib-v6.wolf", dxa(6, password="testkey", extra=jp))
    write(out, "dxlib-v1.dxa", dxa(1, password="testkey", extra=jp, pack=False))
    # an index that doesn't run to the end: the key can't be guessed
    write(out, "dxlib-v4-default.dxa", dxa(4, extra=jp, tail=b"\0" * 4))
    write(out, "dxlib-v2-password.wolf", dxa(2, password=DX_PASSWORD, extra=jp, tail=b"\0" * 4))


# ---------- Unity (AssetStudio's readers) ----------

def ustr(s):
    b = s.encode()
    return struct.pack("<I", len(b)) + b + b"\0" * (-len(b) % 4)


def serialized_file(objects, res_path):
    """a SerializedFile, format 22 (Unity 2021.3): objects are (classID, bytes)"""
    classes = sorted(set(c for c, _ in objects))
    meta = b"2021.3.0f1\0" + struct.pack("<i", 19) + b"\0"           # version, platform, no type trees
    meta += struct.pack("<i", len(classes))
    for c in classes:
        meta += struct.pack("<i", c) + b"\0" + struct.pack("<h", -1) + b"\0" * 16
    meta += struct.pack("<i", len(objects))
    body = b""
    offsets = []
    for c, data in objects:
        body += b"\0" * (-len(body) % 8)
        offsets.append(len(body))
        body += data
    for n, ((c, data), off) in enumerate(zip(objects, offsets)):
        meta += b"\0" * (-(48 + len(meta)) % 4)
        meta += struct.pack("<qqIi", n + 1, off, len(data), classes.index(c))
    meta += struct.pack("<iii", 0, 0, 0) + b"\0"                      # scripts, externals, ref types, user info
    data_offset = 48 + len(meta)
    data_offset += -data_offset % 16
    total = data_offset + len(body)
    head = struct.pack(">IIII", 0, 0, 22, 0) + b"\0\0\0\0" + struct.pack(">IQQQ", len(meta), total, data_offset, 0)
    return head + meta + b"\0" * (data_offset - 48 - len(meta)) + body


def unity_objects(res_path, pixels):
    text = FILES[0][1]
    textasset = ustr("readme") + struct.pack("<I", len(text)) + text + b"\0" * (-len(text) % 4)
    tex = ustr("pixels")
    tex += struct.pack("<iBB", 0, 0, 0) + b"\0\0"                     # fallback format, downscale, alpha optional, align
    tex += struct.pack("<iiiiii", 2, 2, len(pixels), 0, 4, 1)          # w, h, image size, mips stripped, RGBA32, mips
    tex += bytes([0, 0, 0, 0]) + struct.pack("<i", 0)                  # readable, preprocessed, ignore limit, streaming; priority
    tex += struct.pack("<ii", 1, 2) + b"\0" * 24 + struct.pack("<ii", 0, 1)
    tex += struct.pack("<I", 0)                                       # platform blob
    tex += struct.pack("<I", 0) + struct.pack("<QI", 0, len(pixels)) + ustr(res_path)
    return [(49, textasset), (28, tex)]


PIXELS = bytes([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 10, 20, 30, 40])   # RGBA, bottom row first


def unity_tga():
    h = bytearray(18)
    h[2] = 2
    struct.pack_into("<HHBB", h, 12, 2, 2, 32, 8)
    px = bytearray(PIXELS)
    for i in range(0, len(px), 4):
        px[i], px[i + 2] = px[i + 2], px[i]
    return bytes(h) + bytes(px)


def unityfs(lzma_blocks):
    import lzma
    cab = "CAB-0123456789abcdef"
    sf = serialized_file(unity_objects("archive:/%s/%s.resS" % (cab, cab), PIXELS), None)
    res = PIXELS
    data = sf + res
    nodes = [(0, len(sf), 4, cab), (len(sf), len(res), 0, cab + ".resS")]
    blocks = []
    payload = b""
    for i in range(0, len(data), 4096):
        chunk = data[i:i + 4096]
        if lzma_blocks:
            filt = [{"id": lzma.FILTER_LZMA1, "dict_size": 1 << 16, "lc": 3, "lp": 0, "pb": 2}]
            packed = b"\x5d" + struct.pack("<I", 1 << 16) + lzma.compress(chunk, format=lzma.FORMAT_RAW, filters=filt)
            blocks.append((len(chunk), len(packed), 1))
        else:
            packed = lz4_block(chunk)
            blocks.append((len(chunk), len(packed), 2))
        payload += packed
    info = b"\0" * 16 + struct.pack(">i", len(blocks))
    for u, c, f in blocks:
        info += struct.pack(">IIH", u, c, f)
    info += struct.pack(">i", len(nodes))
    for off, size, flags, path in nodes:
        info += struct.pack(">qqI", off, size, flags) + path.encode() + b"\0"
    cinfo = lz4_block(info)
    head = b"UnityFS\0" + struct.pack(">I", 7) + b"5.x.x\0" + b"2021.3.0f1\0"
    size_pos = len(head)
    head += struct.pack(">qIII", 0, len(cinfo), len(info), 0x42)      # LZ4 block info, directory combined
    head += b"\0" * (-len(head) % 16)
    total = len(head) + len(cinfo) + len(payload)
    head = head[:size_pos] + struct.pack(">q", total) + head[size_pos + 8:]
    return head + cinfo + payload


def unity(out):
    write(out, "unity-lz4.unity3d", unityfs(False))
    write(out, "unity-lzma.unity3d", unityfs(True))
    d = os.path.join(out, "unity")
    os.makedirs(d, exist_ok=True)
    write(d, "sharedassets0.assets", serialized_file(unity_objects("sharedassets0.assets.resS", PIXELS), None))
    write(d, "sharedassets0.assets.resS", PIXELS)
    write(out, "tree-pixels.tga", unity_tga())


# ---------- Inno Setup 6.0.0 (u), as innoextract reads it ----------

def inno_block(data):
    """setup-0 block: CRC-32, size, LZMA flag, then 4 KB parts behind CRC-32s"""
    import lzma
    filt = [{"id": lzma.FILTER_LZMA1, "dict_size": 1 << 16, "lc": 3, "lp": 0, "pb": 2}]
    packed = b"\x5d" + struct.pack("<I", 1 << 16) + lzma.compress(data, format=lzma.FORMAT_RAW, filters=filt)
    body = b""
    for i in range(0, len(packed), 4096):
        part = packed[i:i + 4096]
        body += struct.pack("<I", zlib.crc32(part)) + part
    head = struct.pack("<IB", len(body), 1)
    return struct.pack("<I", zlib.crc32(head)) + head + body


def inno_setup():
    u = lambda t: (lambda b: struct.pack("<I", len(b)) + b)(t.encode("utf-16-le"))
    a = lambda t: struct.pack("<I", len(t)) + t
    files = FILES
    h = b""
    h += u("Fixture") + u("Fixture 1.0") + u("fixture") + u("") + u("") + u("") + u("")  # name .. support phone
    h += u("") + u("") + u("1.0")                       # support url, updates url, version
    h += u("{pf}\\Fixture") + u("Fixture")             # default dir, group
    h += u("setup")                                     # base filename
    h += u("{app}") + u("") + u("")                     # uninstall files dir, name, icon
    h += u("") + u("") + u("") + u("")                  # mutex, user name, organisation, serial
    h += u("") + u("") + u("") + u("")                  # readme, contact, comments, modify path
    h += u("yes") + u("yes") + u("") + u("") + u("") + u("")   # uninstall key, uninstallable, close filter, setup mutex, env, assoc
    h += a(b"") + a(b"") + a(b"")                       # license, info before, info after
    h += a(b"")                                         # compiled code
    counts = [1, 0, 0, 0, 0, 0, 0, len(files), len(files), 0, 0, 0, 0, 0, 0, 0]
    h += struct.pack("<16I", *counts)
    h += b"\0" * 20                                     # windows versions
    h += struct.pack("<II", 0, 0)                       # back colours
    h += struct.pack("<BII", 0, 100, 100) + b"\0"       # wizard style, resize; alpha format
    h += b"\0" * 20 + b"\0" * 8                         # password hash, salt
    h += struct.pack("<qI", 0, 1)                       # extra disk space, slices per disk
    h += bytes([0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0]) + struct.pack("<Q", 0)
    # log mode, dir warning, privileges, privilege overrides (5.7+), language dialog, detection,
    # LZMA, architectures x2, dir page, group page; display size
    h += b"\0" * 6                                      # 48 header flags in 6.0.0
    lang = u("default") + u("English") + u("") + u("") + u("") + u("") + a(b"") + a(b"") + a(b"") + a(b"")
    lang += struct.pack("<IIIIIB", 0x409, 8, 12, 12, 8, 0)
    h += lang
    for name, data in files:
        e = u("") + u("{app}\\" + name.replace("/", "\\")) + u("") + u("")
        e += u("") + u("") + u("") + u("") + u("") + u("")   # condition
        e += b"\0" * 20
        e += struct.pack("<IIQh", files.index((name, data)), 0, 0, -1)
        e += b"\0" * 4 + b"\0"                          # 32 file flags, file type
        h += e
    h += struct.pack("<I", 0) + struct.pack("<I", 0)    # wizard images, small images
    # the data: files 0-2 in one LZMA chunk, file 3 in a stored one
    import lzma
    filt = [{"id": lzma.FILTER_LZMA1, "dict_size": 1 << 16, "lc": 3, "lp": 0, "pb": 2}]
    solid = b"".join(d for _, d in files[:3])
    chunk1 = b"zlb\x1a" + b"\x5d" + struct.pack("<I", 1 << 16) + lzma.compress(solid, format=lzma.FORMAT_RAW, filters=filt)
    chunk2 = b"zlb\x1a" + files[3][1]
    data2 = b""
    off = 0
    for n, (name, d) in enumerate(files):
        if n < 3:
            chunk_off, file_off, chunk_size, comp = 0, off, len(chunk1) - 4, 1
            off += len(d)
        else:
            chunk_off, file_off, chunk_size, comp = len(chunk1), 0, len(chunk2) - 4, 0
        data2 += struct.pack("<IIIQQQ", 0, 0, chunk_off, file_off, len(d), chunk_size)
        data2 += hashlib.sha1(d).digest() + struct.pack("<q", 132000000000000000) + struct.pack("<II", 0, 0)
        # flags: VersionInfoValid, NotValid, TimeStampInUTC, IsUninstallerExe, CallInstructionOptimized,
        # Touch, ChunkEncrypted, ChunkCompressed (bit 7), SolidBreak, Sign, SignOnce
        data2 += struct.pack("<H", (1 << 7) if comp else 0)
    setup0 = b"Inno Setup Setup Data (6.0.0) (u)".ljust(64, b"\0") + inno_block(h) + inno_block(data2)
    exe = bytearray(b"MZ" + b"\0" * 0x7E)
    table_off = len(exe)
    header_off = table_off + 64
    data_off = header_off + len(setup0)
    table = bytes([ord("r"), ord("D"), ord("l"), ord("P"), ord("t"), ord("S"), 0xCD, 0xE6, 0xD7, ord("{"), 0x0B, ord("*")])
    table += struct.pack("<IIIIIII", 1, 0, 0, 0, 0, header_off, data_off)
    table += struct.pack("<I", zlib.crc32(table))
    struct.pack_into("<III", exe, 0x30, 0x6F6E6E49, table_off, table_off ^ 0xFFFFFFFF)
    exe += table.ljust(64, b"\0")
    return bytes(exe) + setup0 + chunk1 + chunk2


def inno(out):
    write(out, "inno6-setup.exe", inno_setup())


# ---------- InstallShield cabinet, version 6 (unshield's reading) ----------
# readme.txt is there twice more, as links to it and then to the first link,
# saying volume 2 as InstallShield 6 does: the data is the first one's

def is_obfuscate(data):
    out = bytearray()
    for i, c in enumerate(data):
        b = (c + (i % 0x47)) & 0xFF
        b = ((b << 2) | (b >> 6)) & 0xFF
        out.append(b ^ 0xD5)
    return bytes(out)


def installshield_cab():
    dirs = sorted(set(n.rpartition("/")[0] for n, _ in FILES))
    desc_off = 0x200
    table_rel = 0x300                       # the file table, from the descriptor
    strings = b""
    offsets = []
    def add_string(t):
        nonlocal strings
        off = len(strings)
        strings += t.encode() + b"\0"
        return off
    links = 2
    num_recs = len(FILES) + links
    count = len(dirs) + num_recs
    head_len = count * 4                    # name offsets, then strings, then records
    dir_name_offs = [add_string(d.replace("/", "\\")) for d in dirs]
    file_name_offs = [add_string(n.rpartition("/")[2]) for n, _ in FILES]
    readme = [n for n, _ in FILES].index("readme.txt")
    file_name_offs += [file_name_offs[readme]] * links
    rec_rel = head_len + len(strings)
    data_start = desc_off + table_rel + rec_rel + 0x57 * num_recs
    data = b""
    recs = b""
    for i, (name, content) in enumerate(FILES):
        obfuscated = name.endswith("text.txt")
        if obfuscated:
            stored, flags, pack = is_obfuscate(content), 2, len(content)
        else:
            stored = b""
            for k in range(0, max(len(content), 1), 32768):
                c = zlib.compressobj(9, zlib.DEFLATED, -15)
                block = c.compress(content[k:k + 32768]) + c.flush()
                stored += struct.pack("<H", len(block)) + block
            flags, pack = 4, len(stored)
        off = data_start + len(data)
        data += stored
        d = dirs.index(name.rpartition("/")[0])
        rec = struct.pack("<HQQQ", flags, len(content), pack, off) + hashlib.md5(content).digest() + b"\0" * 16
        rec += struct.pack("<IH", head_len + file_name_offs[i], d) + b"\0" * 12
        # links: previous, next, flags (1: has a previous, 2: has a next)
        rec += struct.pack("<IIBH", 0, len(FILES) if i == readme else 0, 2 if i == readme else 0, 1)
        assert len(rec) == 0x57
        recs += rec
        if i == readme:
            readme_rec = rec
    for k in range(links):
        rec = bytearray(readme_rec)
        prev = readme if k == 0 else len(FILES) + k - 1
        nxt = len(FILES) + k + 1 if k + 1 < links else 0
        struct.pack_into("<IIBH", rec, 76, prev, nxt, 1 | (2 if nxt else 0), 2)
        recs += bytes(rec)
    names = b"".join(struct.pack("<I", head_len + o) for o in dir_name_offs) + b"".join(struct.pack("<I", head_len + o) for o in file_name_offs)
    table = names + strings + recs
    desc = bytearray(0x30 + 0xE + 71 * 8)
    struct.pack_into("<I", desc, 0x0C, table_rel)
    struct.pack_into("<III", desc, 0x14, len(table), len(table), len(dirs))
    struct.pack_into("<II", desc, 0x28, num_recs, rec_rel)
    common = struct.pack("<IIIII", 0x28635349, 0x01006000, 0, desc_off, len(desc))
    volume = struct.pack("<IIII", data_start, 0, 0, num_recs - 1) + b"\0" * 48
    out = bytearray(common + volume)
    out += b"\0" * (desc_off - len(out))
    out += desc
    out += b"\0" * (desc_off + table_rel - len(out))
    out += table
    assert len(out) == data_start
    return bytes(out) + data


def installshield5_old():
    """data1.cab and data2.cab as InstallShield 5 wrote InstallShield 3's
    32-bit edition: version 0x01000004, each file one raw deflate stream
    (unshield -O), text.txt split over the two cabinets"""
    dirs = sorted(set(n.rpartition("/")[0] for n, _ in FILES))
    desc_off = 0x200
    table_rel = 0x300
    rec_size = 0x3A
    strings = b""
    def add_string(t):
        nonlocal strings
        off = len(strings)
        strings += t.encode() + b"\0"
        return off
    count = len(dirs) + len(FILES)
    head_len = count * 4
    dir_name_offs = [add_string(d.replace("/", "\\")) for d in dirs]
    file_name_offs = [add_string(n.rpartition("/")[2]) for n, _ in FILES]
    rec_rel = head_len + len(strings)
    data_start = desc_off + table_rel + rec_rel + rec_size * len(FILES)
    packed = []
    for name, content in FILES:
        c = zlib.compressobj(9, zlib.DEFLATED, -15)
        packed.append(c.compress(content) + c.flush())
    split = [n for n, _ in FILES].index("data/sub/text.txt")
    assert split == len(FILES) - 2
    # data1: the files up to text.txt and its first half; data2: the rest
    first_part = len(packed[split]) // 2
    data1 = b""
    offsets = []
    for i in range(split):
        offsets.append(data_start + len(data1))
        data1 += packed[i]
    offsets.append(data_start + len(data1))
    data1 += packed[split][:first_part]
    data2_start = 0x200
    data2 = packed[split][first_part:]
    offsets.append(data2_start + len(data2))
    data2 += packed[split + 1]
    recs = b""
    for i, (name, content) in enumerate(FILES):
        d = dirs.index(name.rpartition("/")[0])
        rec = struct.pack("<IIHII", head_len + file_name_offs[i], d, 4, len(content), len(packed[i]))
        rec += b"\0" * 0x14 + struct.pack("<I", offsets[i])
        recs += rec.ljust(rec_size, b"\0")
    # up to version 5: the folders' name offsets, then the file records'
    names = b"".join(struct.pack("<I", head_len + o) for o in dir_name_offs)
    names += b"".join(struct.pack("<I", rec_rel + i * rec_size) for i in range(len(FILES)))
    table = names + strings + recs
    desc = bytearray(0x30 + 0xE + 71 * 8)
    struct.pack_into("<I", desc, 0x0C, table_rel)
    struct.pack_into("<III", desc, 0x14, len(table), len(table), len(dirs))
    struct.pack_into("<I", desc, 0x28, len(FILES))
    version = 0x01000004
    t = FILES[split]
    # data_offset, 0, first and last file, then the first's and the last's
    # offset, size and packed size where they are split
    vol1 = struct.pack("<IIIIIIIIII", data_start, 0, 0, split, 0, 0, 0,
                       offsets[split], len(t[1]), first_part)
    out1 = bytearray(struct.pack("<IIIII", 0x28635349, version, 2, desc_off, len(desc)) + vol1)
    out1 += b"\0" * (desc_off - len(out1))
    out1 += desc
    out1 += b"\0" * (desc_off + table_rel - len(out1))
    out1 += table
    assert len(out1) == data_start
    vol2 = struct.pack("<IIIIIIIIII", data2_start, 0, split, len(FILES) - 1, data2_start, len(t[1]),
                       len(packed[split]) - first_part, 0, 0, 0)
    out2 = bytearray(struct.pack("<IIIII", 0x28635349, version, 3, desc_off, 0) + vol2)
    out2 += b"\0" * (data2_start - len(out2))
    return bytes(out1) + data1, bytes(out2) + data2


def installshield(out):
    d = os.path.join(out, "installshield")
    os.makedirs(d, exist_ok=True)
    write(d, "data1.cab", installshield_cab())
    d = os.path.join(out, "installshield5")
    os.makedirs(d, exist_ok=True)
    cab1, cab2 = installshield5_old()
    write(d, "data1.cab", cab1)
    write(d, "data2.cab", cab2)


# ---------- InstallShield setup.exe (src/formats/installer/ISSetup.cpp) ----------
# The files after the launcher, as ISx reads them: "InstallShield" records
# (Developer 7 to 2014) or "ISSetupStream" ones (later), the data XORed with
# a key made from the name, in runs of 1024 bytes (flag 4) or one run (flag
# 2), and zlib-compressed where the record says.

IS_MAGIC = bytes([0x13, 0x35, 0x86, 0x07])


def is_xor(data, seed, run):
    key = bytes(c ^ IS_MAGIC[i % 4] for i, c in enumerate(seed))
    out = bytearray()
    for i, b in enumerate(data):
        k = key[((i % run) if run else i) % len(key)]
        t = (k ^ ~b) & 0xFF
        out.append(((t << 4) | (t >> 4)) & 0xFF)
    return bytes(out)


def issetup(stream, kind):
    """kind: plain, xor (InstallShield records, every coding), or the
    ISSetupStream type (2 or 4)"""
    stub = b"MZ" + b"\0" * 0x3FE
    head = (b"ISSetupStream\0" if stream else b"InstallShield\0") + struct.pack("<HI", len(FILES), kind if stream else 0)
    out = stub + head.ljust(46, b"\0")
    for i, (name, content) in enumerate(FILES):
        win = name.replace("/", "\\")
        flags, packed, compressed = 0, content, 0
        if kind != "plain":
            # each file coded another way
            mode = i % 4
            if mode in (0, 2):
                flags = 6
            elif mode == 1 and not stream:
                flags = 2
            if mode >= 2 or stream:
                packed, compressed = zlib.compress(content, 9), 1
        seed = win.encode() if not stream else win.encode("utf-8")
        if flags & 4:
            packed = is_xor(packed, seed, 1024)
        elif flags & 2:
            packed = is_xor(packed, seed, 0)
        if not stream:
            rec = win.encode().ljust(260, b"\0") + struct.pack("<III", flags, 0, len(packed))
            rec = (rec + b"\0" * 8 + struct.pack("<H", compressed)).ljust(312, b"\0")
        else:
            wname = win.encode("utf-16-le")
            rec = struct.pack("<IIHI", len(wname), flags, 0, len(packed)) + b"\0" * 8 + struct.pack("<H", compressed)
            if kind == 4:
                rec += b"\0" * 24
            rec += wname
        out += rec + packed
    return out + b"signature after the files"


def tiny_pe():
    """a PE file of one 512-byte section, ending at 0x400"""
    h = bytearray(0x200)
    h[0:2] = b"MZ"
    struct.pack_into("<I", h, 0x3C, 0x40)
    h[0x40:0x44] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", h, 0x44, 0x14C, 1, 0, 0, 0, 0xE0, 0x102)
    struct.pack_into("<H", h, 0x58, 0x10B)
    sec = 0x40 + 24 + 0xE0
    h[sec:sec + 8] = b".text\0\0\0"
    struct.pack_into("<IIII", h, sec + 8, 0x200, 0x1000, 0x200, 0x200)
    return bytes(h) + b"\xC3" * 0x200


def issetup_text(nb10):
    """InstallShield 10.5's layout: name, path, version and size as text"""
    out = tiny_pe()
    if nb10:
        out += b"NB10" + b"\0" * 4 + bytes([0x12, 0x34, 0x56, 0x78, 1, 0, 0, 0]) + b"\0" * 4 + b"c:\\build\\setup.pdb" + b"\0" * 8
    for name, content in FILES:
        win = name.replace("/", "\\")
        out += b"%s\0%s\0%s\0%d\0" % (win.rpartition("\\")[2].encode(), win.encode(), b"1.2.3.4", len(content))
        out += content
    return out + b"\0" * 16 + b"a signature after the files"


def issetups(out):
    write(out, "issetup-text.exe", issetup_text(False))
    write(out, "issetup-text-nb10.exe", issetup_text(True))
    write(out, "issetup-plain.exe", issetup(False, "plain"))
    write(out, "issetup-xor.exe", issetup(False, "xor"))
    write(out, "issetup-stream.exe", issetup(True, 2))
    write(out, "issetup-stream4.exe", issetup(True, 4))


# ---------- MagicISO .uif (src/formats/disc/DiscUif.cpp) ----------
# The ISO inside is the tree made by xorriso (SOURCE_DATE_EPOCH fixed); the
# image is cut into runs of 128 sectors as MagicISO 5.5 cuts it, each
# compressed (type 5), stored when that doesn't help (1) or zeros (3).

UIF_PASSWORD = "abcdef"

DES_PC1 = [57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18, 10, 2, 59, 51, 43, 35, 27, 19, 11, 3, 60, 52, 44, 36,
           63, 55, 47, 39, 31, 23, 15, 7, 62, 54, 46, 38, 30, 22, 14, 6, 61, 53, 45, 37, 29, 21, 13, 5, 28, 20, 12, 4]
DES_PC2 = [14, 17, 11, 24, 1, 5, 3, 28, 15, 6, 21, 10, 23, 19, 12, 4, 26, 8, 16, 7, 27, 20, 13, 2,
           41, 52, 31, 37, 47, 55, 30, 40, 51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32]
DES_IP = [58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4, 62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
          57, 49, 41, 33, 25, 17, 9, 1, 59, 51, 43, 35, 27, 19, 11, 3, 61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7]
DES_FP = [DES_IP.index(i) + 1 for i in range(1, 65)]
DES_E = [32, 1, 2, 3, 4, 5, 4, 5, 6, 7, 8, 9, 8, 9, 10, 11, 12, 13, 12, 13, 14, 15, 16, 17,
         16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25, 24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1]
DES_P = [16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10, 2, 8, 24, 14, 32, 27, 3, 9, 19, 13, 30, 6, 22, 11, 4, 25]
DES_S = [
    "e4d12fb83a6c5907 0f74e2d1a6cb9538 41e8d62bfc973a50 fc8249175b3ea06d",
    "f18e6b34972dc05a 3d47f28ec01a69b5 0e7ba4d158c6932f d8a13f42b67c05e9",
    "a09e63f51dc7b428 d709346a285ecbf1 d6498f30b12c5ae7 1ad069874fe3b52c",
    "7de3069a1285bc4f d8b56f03472c1ae9 a690cb7df13e5284 3f06a1d8945bc72e",
    "2c417ab6853fd0e9 eb2c47d150fa3986 421bad78f9c5630e b8c71e2d6f09a453",
    "c1af92680d34e75b af427c9561de0b38 9ef528c3704a1db6 432c95fabe17608d",
    "4b2ef08d3c975a61 d0b7491ae35c2f86 14bdc37eaf680592 6bd814a7950fe23c",
    "d2846fb1a93e50c7 1fd8a374c56b0e92 7b419ce206adf358 21e74a8dfc90356b"]
DES_S = [[int(c, 16) for c in row.replace(" ", "")] for row in DES_S]
DES_SHIFTS = [1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1]


def des_permute(x, table, bits):
    r = 0
    for t in table:
        r = (r << 1) | ((x >> (bits - t)) & 1)
    return r


def des_subkeys(key):
    cd = des_permute(int.from_bytes(key, "big"), DES_PC1, 64)
    c, d = cd >> 28, cd & 0xFFFFFFF
    keys = []
    for s in DES_SHIFTS:
        c = ((c << s) | (c >> (28 - s))) & 0xFFFFFFF
        d = ((d << s) | (d >> (28 - s))) & 0xFFFFFFF
        keys.append(des_permute((c << 28) | d, DES_PC2, 56))
    return keys


def des_block(block, keys):
    b = des_permute(int.from_bytes(block, "big"), DES_IP, 64)
    l, r = b >> 32, b & 0xFFFFFFFF
    for k in keys:
        x = des_permute(r, DES_E, 32) ^ k
        s = 0
        for j in range(8):
            six = (x >> (42 - 6 * j)) & 0x3F
            s = (s << 4) | DES_S[j][((six >> 4) & 2 | six & 1) * 16 + ((six >> 1) & 0xF)]
        l, r = r, l ^ des_permute(s, DES_P, 32)
    return des_permute((r << 32) | l, DES_FP, 64).to_bytes(8, "big")


def uif_key(password):
    """the password as 32 bytes, its four 64-bit words added: the DES key"""
    k = password.encode()[:31].ljust(32, b"\0")
    return (sum(struct.unpack("<4Q", k)) & 0xFFFFFFFFFFFFFFFF).to_bytes(8, "little")


def uif_encrypt(data, keys):
    """DES-ECB over each whole 8 bytes; a shorter tail stays as it is"""
    n = len(data) & ~7
    return b"".join(des_block(data[i:i + 8], keys) for i in range(0, n, 8)) + data[n:]


def uif(iso, version=1, password=None, fixed_key=0):
    import lzma
    keys = None
    if password is not None:
        keys = des_subkeys(uif_key(password))
    elif fixed_key:
        keys = des_subkeys(uif_key("FAngS)snOt32"))   # MagicISO's first built-in key
    sectors = len(iso) // 2048

    def pack(raw):
        if version < 3:
            return zlib.compress(raw, 9)
        alone = lzma.compress(raw, format=lzma.FORMAT_ALONE, preset=6)
        return b"\0" + alone   # no x86 filter, LZMA properties, size, the stream

    data = b""
    table = b""
    num = 0
    for first in range(0, sectors, 128):
        raw = iso[first * 2048:(first + 128) * 2048]
        count = len(raw) // 2048
        if raw.count(0) == len(raw):
            table += struct.pack("<QIIII", 0, 0, first, count, 3)
        else:
            packed, kind = pack(raw), 5
            if len(packed) >= len(raw):
                packed, kind = raw, 1
            if keys:
                packed = uif_encrypt(packed, keys)
            table += struct.pack("<QIIII", len(data), len(packed), first, count, kind)
            data += packed
        num += 1
    ztable = pack(table)
    if keys:
        ztable = uif_encrypt(ztable, keys)
    blhr = b"blhr" + struct.pack("<III", len(ztable) + 8, 1, num) + ztable

    def bbis(pos, k1=0):
        return (b"bbis" + struct.pack("<IHHHHIIIQI", 64, version, 8, 0, 0, sectors, 2048, 0, pos, len(blhr) + 64)
                + hashlib.md5((password or "").encode()).digest() + bytes([k1, 0, 0, 0]) + b"\0" * 4)

    pos = len(data)
    if password is None:
        return data + blhr + bbis(pos, fixed_key)
    # the real header, encrypted, after "bsdr"; the table after that
    return data + b"bsdr" + struct.pack("<I", 64) + uif_encrypt(bbis(pos), keys) + blhr + bbis(pos)


def magiciso(out):
    import shutil
    import subprocess
    import tempfile
    if not shutil.which("xorriso"):
        print("xorriso not found: the .uif fixtures are not written")
        return
    with tempfile.TemporaryDirectory() as tmp:
        iso = os.path.join(tmp, "tree.iso")
        env = dict(os.environ, SOURCE_DATE_EPOCH="1700000000")
        subprocess.run(["xorriso", "-as", "mkisofs", "-quiet", "-J", "-R", "-V", "TREE", "-o", iso,
                        os.path.join(out, "tree")], check=True, env=env)
        with open(iso, "rb") as f:
            image = f.read()
    write(out, "magiciso-v1.uif", uif(image))
    write(out, "magiciso-v1-password.uif", uif(image, password=UIF_PASSWORD))
    write(out, "magiciso-v3-lzma-key.uif", uif(image, version=3, fixed_key=1))


# ---------- Unreal paks with Oodle blocks ----------
# Oodle streams can't be written here (only Epic's library compresses), so
# the blocks are cut from oozextract's test files
# (https://github.com/lvlvllvlvllvlvl/oozextract, testdata/ and verify/):
# set OOZEXTRACT to a checkout. Without it the paks are left as they are.

def oodle_stream(path):
    """an oozextract test file: the output size, then the stream"""
    with open(path, "rb") as f:
        d = f.read()
    if d[4] == 0x8C:
        return struct.unpack_from("<I", d)[0], d[4:]
    return struct.unpack_from("<Q", d)[0], d[8:]


def oodle_first(d):
    """the stream cut to its first chunk (128 KiB codecs) or quantum (16 KiB ones)"""
    be = lambda b: int.from_bytes(b, "big")
    assert d[0] & 0xF == 0xC and not d[0] & 0x40
    if d[1] & 0x7F in (2, 5, 11):
        size = (be(d[2:4]) & 0x3FFF) + 1
        return d[:4 + size], 0x4000
    v = be(d[2:5])
    c = d[5:]
    h = be(c[:3])
    if h & 0x800000:
        n = 3 + (h & 0x7FFFF)
    elif (c[0] >> 4) & 7 == 0:
        n = 2 + (be(c[:2]) & 0xFFF) if c[0] >= 0x80 else 3 + be(c[:3])
    else:
        n = 3 + (be(c[:3]) & 0x3FF) if c[0] >= 0x80 else 5 + (be(c[1:5]) & 0x3FFFF)
    return d[:2] + ((v & ~0x3FFFF) | (n - 1)).to_bytes(3, "big") + c[:n], 0x20000


def fstring(s):
    b = s.encode() + b"\0"
    return struct.pack("<I", len(b)) + b


def pak_record(major, offset, blocks, size, block_size, slot, sha):
    """a file's record: in the index, and in front of its data"""
    packed = sum(len(b) for b in blocks)
    r = struct.pack("<QQQI", offset, packed, size, slot) + sha
    hdr = len(r) + 4 + 16 * len(blocks) + 1 + 4
    r += struct.pack("<I", len(blocks))
    pos = hdr if major >= 5 else offset + hdr   # relative to the record from version 5
    for b in blocks:
        r += struct.pack("<QQ", pos, pos + len(b))
        pos += len(b)
    return r + struct.pack("<BI", 0, block_size)


def unreal_pak(major, files, slot):
    """files: (path, blocks, size, block size, content)"""
    data = b""
    index = fstring("../../../Game/") + struct.pack("<I", len(files))
    for path, blocks, size, block_size, content in files:
        sha = hashlib.sha1(content).digest()
        rec = pak_record(major, len(data), blocks, size, block_size, slot, sha)
        data += rec + b"".join(blocks)
        index += fstring(path) + rec
    footer = b""
    if major >= 7:
        footer += b"\0" * 16                  # the key's GUID
    footer += b"\0"                           # index not encrypted
    footer += struct.pack("<IIQQ", 0x5A6F12E1, major, len(data), len(index)) + hashlib.sha1(index).digest()
    if major >= 8:
        footer += b"".join(n.ljust(32, b"\0") for n in (b"Oodle", b"", b"", b"", b""))
    return data + index + footer


def unreal_oodle(out):
    src = os.environ.get("OOZEXTRACT")
    if not src:
        print("OOZEXTRACT not set: the Oodle paks are not written")
        return
    with open(os.path.join(src, "verify", "xml"), "rb") as f:
        xml = f.read()
    files = []
    for codec in ("kraken", "mermaid", "selkie", "leviathan", "lzna", "bitknit"):
        piece, size = oodle_first(oodle_stream(os.path.join(src, "testdata", "xml." + codec))[1])
        files.append(("Content/" + codec + ".xml", [piece], size, size, xml[:size]))
    for name, ext in (("lzb16-short", "lzb16"), ("lzb16-mixed", "lzb16"), ("kraken-restart", "kraken"),
                      ("single-symbol-huffman", "kraken")):
        size, stream = oodle_stream(os.path.join(src, "testdata", name + "." + ext))
        with open(os.path.join(src, "verify", name), "rb") as f:
            content = f.read()
        files.append(("Content/" + name + ".bin", [stream], size, size, content))
    # two blocks of 128 KiB: Kraken, then LZNA's 16 KiB
    blocks = [files[0][1][0], files[4][1][0]]
    files.append(("Content/blocks.xml", blocks, 0x20000 + 0x4000, 0x20000, xml[:0x20000] + xml[:0x4000]))
    write(out, "unreal-v8b-oodle.pak", unreal_pak(8, files, 1))
    # version 3: flag 4 is Oodle
    write(out, "unreal-v3-oodle.pak", unreal_pak(3, [files[4], files[6]], 4))
    write(out, "unreal-oodle.sha256", "".join(
        "%s  Game/%s\n" % (hashlib.sha256(f[4]).hexdigest(), f[0]) for f in files).encode())


# ---------- Valve .vpk, Quake .pak, Doom and Half-Life .wad ----------

def vpk(version, chunk_size=None):
    """(the directory file, the archives beside it). With a chunk size, the
    files' data is in archives; the first 100 bytes of each are preloaded"""
    tree, data, chunks = b"", b"", []
    exts = {}
    for name, content in FILES:
        folder, _, base = name.rpartition("/")
        stem, _, ext = base.rpartition(".")
        exts.setdefault(ext, {}).setdefault(folder or " ", []).append((stem, content))
    for ext, folders in exts.items():
        tree += ext.encode() + b"\0"
        for folder, files in folders.items():
            tree += folder.encode() + b"\0"
            for stem, content in files:
                pre, rest = (content[:100], content[100:]) if chunk_size else (b"", content)
                index, offset = 0x7FFF, len(data)
                if chunk_size and rest:
                    if not chunks or len(chunks[-1]) + len(rest) > chunk_size:
                        chunks.append(b"")
                    index, offset = len(chunks) - 1, len(chunks[-1])
                    chunks[-1] += rest
                else:
                    data += rest
                tree += stem.encode() + b"\0" + struct.pack(
                    "<IHHIIH", zlib.crc32(content), len(pre), index, offset, len(rest), 0xFFFF) + pre
            tree += b"\0"
        tree += b"\0"
    tree += b"\0"
    head = struct.pack("<III", 0x55AA1234, version, len(tree))
    tail = b""
    if version == 2:
        # the MD5s of the tree, of the (empty) archive MD5s and of the file
        md5s = hashlib.md5(tree).digest() + hashlib.md5(b"").digest()
        head += struct.pack("<IIII", len(data), 0, 48, 0)
        tail = md5s + hashlib.md5(head + tree + data + md5s).digest()
    return head + tree + data + tail, chunks


def quake_pak(magic=b"PACK", name_size=56):
    body, directory = b"", b""
    for name, content in FILES:
        directory += name.encode().ljust(name_size, b"\0") + struct.pack("<II", 12 + len(body), len(content))
        body += content
    return magic + struct.pack("<II", 12 + len(body), len(directory)) + body + directory


def doom_wad(magic, lumps):
    body, directory = b"", b""
    for name, content in lumps:
        directory += struct.pack("<II8s", 12 + len(body), len(content), name.encode())
        body += content
    return magic + struct.pack("<II", len(lumps), 12 + len(body)) + body + directory


def valve_id(out):
    write(out, "valve1.vpk", vpk(1)[0])
    directory, chunks = vpk(2, 8000)
    write(out, "valve2_dir.vpk", directory)
    for i, c in enumerate(chunks):
        write(out, "valve2_%03d.vpk" % i, c)
    write(out, "quake.pak", quake_pak())
    write(out, "sin.pak", quake_pak(b"SPAK", 120))
    write(out, "doom.wad", doom_wad(b"PWAD", [
        ("PLAYPAL", b"palette"),
        ("MAP01", b""), ("THINGS", b"things 1"), ("LINEDEFS", b"lines 1"), ("BEHAVIOR", b""),
        ("MAP02", b""), ("THINGS", b"things 2"), ("LINEDEFS", b"lines 2"),
        ("MAP03", b""), ("TEXTMAP", b"namespace"), ("ZNODES", b"nodes"), ("ENDMAP", b""),
        ("S_START", b""), ("VILE[1", b"sprite"), ("STEP1", b"a sprite"), ("S_END", b""),
        ("F_START", b""), ("F1_START", b""), ("STEP1", b"a flat"), ("F1_END", b""), ("SKY", b"sky"), ("F_END", b""),
        ("DEMO1", b"demo")]))
    lumps = [("WALL", 0x43, b"texture"), ("{FENCE", 0x43, b"see-through"), ("CONCHARS", 0x42, b"font")]
    body, directory = b"", b""
    for name, kind, content in lumps:
        directory += struct.pack("<IIIBBH16s", 12 + len(body), len(content), len(content), kind, 0, 0, name.encode())
        body += content
    write(out, "halflife.wad", b"WAD3" + struct.pack("<II", len(lumps), 12 + len(body)) + body + directory)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "tests/data/game"
    os.makedirs(out, exist_ok=True)
    tree(out)
    godot(out)
    renpy(out)
    rpgmaker(out)
    kirikiri(out)
    bethesda(out)
    unity(out)
    inno(out)
    installshield(out)
    issetups(out)
    magiciso(out)
    unreal_oodle(out)
    dxlib(out)
    valve_id(out)


if __name__ == "__main__":
    main()
