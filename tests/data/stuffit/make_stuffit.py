#!/usr/bin/env python3
# make_stuffit.py: methods.sit and deflate.sitx, for the methods the StuffIt
# samples here don't use. The encoders are minimal; The Unarchiver (unar)
# extracted both archives to the same text.
#   methods.sit: one file per method: 1 RLE, 2 LZW, 3 Huffman, 8 LZMW,
#   14 installer, the text being `seq 1 800`
#   deflate.sitx: the same text, StuffIt X's Deflate (6-bit distance count)
import heapq, os, struct, zlib

def crc16(d):
    c = 0
    for b in d:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c

class BitsLE:
    def __init__(self):
        self.out = bytearray(); self.acc = 0; self.n = 0
    def put(self, v, n):
        for i in range(n):
            self.acc |= ((v >> i) & 1) << self.n; self.n += 1
            if self.n == 8:
                self.out.append(self.acc); self.acc = 0; self.n = 0
    def put_msb(self, v, n):
        for i in reversed(range(n)):
            self.put((v >> i) & 1, 1)
    def p2(self, x):
        w = x + 1
        self.put((1 << (bin(w).count('1') - 1)) - 1, bin(w).count('1') - 1); self.put(0, 1)
        while w:
            self.put(w & 1, 1); w >>= 1
    def align(self):
        if self.n:
            self.out.append(self.acc); self.acc = 0; self.n = 0
    def raw(self, data):
        self.align(); self.out += data

def sit_archive(entries):
    body = b''
    for name, method, packed, data in entries:
        e = bytearray(112)
        e[1] = method; e[2] = len(name); e[3:3 + len(name)] = name.encode()
        e[66:74] = b'TEXTttxt'
        struct.pack_into('>IIIIIIHH', e, 76, 0xB0000000, 0xB0000000, 0, len(data), 0, len(packed), 0, crc16(data))
        struct.pack_into('>H', e, 110, crc16(e[:110]))
        body += bytes(e) + packed
    h = bytearray(22); h[0:4] = b'SIT!'; h[10:14] = b'rLau'; h[14] = 2
    struct.pack_into('>HI', h, 4, len(entries), 22 + len(body))
    return bytes(h) + body

def rle90(d):
    out = bytearray(); i = 0
    while i < len(d):
        b = d[i]; n = 1
        while i + n < len(d) and d[i + n] == b and n < 255:
            n += 1
        if b == 0x90:
            out += b'\x90\x00' + (bytes([0x90, n]) if n > 1 else b'')
        elif n >= 3:
            out += bytes([b, 0x90, n])
        else:
            out += bytes([b]) * n
        i += n
    return bytes(out)

def lzw(d):
    bw = BitsLE(); width = 9; table = {bytes([i]): i for i in range(256)}; nxt = 257; w = b''
    for c in d:
        if w + bytes([c]) in table:
            w += bytes([c]); continue
        bw.put(table[w], width)
        if nxt < 1 << 14:
            table[w + bytes([c])] = nxt; nxt += 1
            if nxt > (1 << width) and width < 14:
                width += 1
        w = bytes([c])
    bw.put(table[w], width); bw.align()
    return bytes(bw.out)

def huffman(d):
    freq = {}
    for b in d:
        freq[b] = freq.get(b, 0) + 1
    heap = [(n, i, b) for i, (b, n) in enumerate(sorted(freq.items()))]
    heapq.heapify(heap); k = len(heap)
    while len(heap) > 1:
        a = heapq.heappop(heap); b = heapq.heappop(heap)
        heapq.heappush(heap, (a[0] + b[0], k, (a[2], b[2]))); k += 1
    bits = []; codes = {}
    def walk(t, code):
        if isinstance(t, int):
            bits.append('1' + format(t, '08b')); codes[t] = code
        else:
            bits.append('0'); walk(t[0], code + '0'); walk(t[1], code + '1')
    walk(heap[0][2], '')
    s = ''.join(bits) + ''.join(codes[b] for b in d)
    s += '0' * (-len(s) % 8)
    return bytes(int(s[i:i + 8], 2) for i in range(0, len(s), 8))

def lzmw(d):
    bw = BitsLE(); trie = {}; phrases = {}
    def add(p, code):
        node = trie
        for b in p:
            last = node.setdefault(b, [None, {}]); node = last[1]
        last[0] = code
    for b in range(256):
        add(bytes([b]), b); phrases[b] = bytes([b])
    num, limit, bits, prev, i = 256, 512, 9, None, 0
    while i < len(d):
        node = trie; j = i; best = None; bestj = i
        while j < len(d) and d[j] in node:
            n = node[d[j]]; j += 1
            if n[0] is not None:
                best, bestj = n[0], j
            node = n[1]
        bw.put(best, bits)
        if prev is not None:
            phrases[num] = phrases[prev] + phrases[best]; add(phrases[num], num); num += 1
            if num == limit:
                limit <<= 1; bits += 1
        prev = best; i = bestj
    bw.align()
    return bytes(bw.out)

def sort14(lens, syms, first, last):
    # StuffIt's quicksort, whose order of equal lengths the codes follow
    def swap(a, b):
        lens[a], lens[b] = lens[b], lens[a]; syms[a], syms[b] = syms[b], syms[a]
    while last - first > 1:
        i, j = first, last
        while True:
            i += 1
            while i < last and lens[first] > lens[i]:
                i += 1
            j -= 1
            while j > first and lens[first] < lens[j]:
                j -= 1
            if j > i:
                swap(i, j)
            else:
                break
        if first != j:
            swap(first, j); i = j + 1
            if last - i <= j - first:
                sort14(lens, syms, i, last); last = j
            else:
                sort14(lens, syms, first, j); first = i
        else:
            first += 1

def huff_lens(freq):
    used = [i for i in range(len(freq)) if freq[i]] or [0]
    if len(used) < 2:
        used.append(1 if used[0] == 0 else 0)
    lens = [0] * len(freq)
    heap = [(freq[i] or 1, i, (i,)) for i in used]
    heapq.heapify(heap); k = len(freq)
    while len(heap) > 1:
        a = heapq.heappop(heap); b = heapq.heappop(heap)
        for s in a[2] + b[2]:
            lens[s] += 1
        heapq.heappush(heap, (a[0] + b[0], k, a[2] + b[2])); k += 1
    assert max(lens) <= 30
    return lens

def codes14(lens):
    l2 = list(lens); syms = list(range(len(lens)))
    sort14(l2, syms, 0, len(lens))
    codes = [None] * len(lens); j = None
    for i in range(len(l2)):
        if l2[i]:
            j = 0 if j is None else (j + 1) << (l2[i] - l2[i - 1])
            codes[syms[i]] = (j, l2[i])
    return codes

def put_tree(bw, lens):
    # 5-bit values: 30 = no code, 31 = repeat, else the length - 1
    bw.put(1, 1); bw.put(3, 2); bw.put(0, 3); bw.put(0, 2)
    i = 0
    while i < len(lens):
        r = 1
        while i + r < len(lens) and lens[i + r] == lens[i] and r < 33:
            r += 1
        bw.put(30 if lens[i] == 0 else lens[i] - 1, 5)
        if r >= 4:
            bw.put(31, 5); bw.put(r - 4, 5); i += r
        else:
            i += 1
    bw.align()

def bases(n, first, skip):
    base, bits, k = [], [], first
    for i in range(n):
        base.append(k); bits.append((i - skip) >> 2 if i >= skip else 0); k += 1 << bits[-1]
    return base, bits

LEN_BASE, LEN_BITS = bases(52, 4, 4)
DIST_BASE, DIST_BITS = bases(75, 1, 3)

def installer(d):
    toks = []; heads = {}; i = 0
    while i < len(d):
        best = bd = 0
        for p in reversed(heads.get(d[i:i + 4], [])[-16:]):
            l = 0
            while i + l < len(d) and l < 2000 and d[p + l] == d[i + l]:
                l += 1
            if l > best:
                best, bd = l, i - p
        n = best if best >= 4 else 1
        toks.append((best, bd) if best >= 4 else d[i])
        for q in range(i, i + n):
            heads.setdefault(d[q:q + 4], []).append(q)
        i += n
    def code(base, bits, v):
        k = max(k for k in range(len(base)) if base[k] <= v)
        return k, v - base[k]
    f1 = [0] * 308; f2 = [0] * 75; enc = []
    for t in toks:
        if isinstance(t, int):
            f1[t] += 1; enc.append((t,))
        else:
            li, le = code(LEN_BASE, LEN_BITS, t[0]); di, de = code(DIST_BASE, DIST_BITS, t[1])
            f1[256 + li] += 1; f2[di] += 1; enc.append((256 + li, le, di, de))
    l1 = huff_lens(f1); l2 = huff_lens(f2); c1 = codes14(l1); c2 = codes14(l2)
    bw = BitsLE()
    bw.put(1, 16); bw.put(0, 32); bw.put(len(d), 32)
    put_tree(bw, l1); put_tree(bw, l2)
    for t in enc:
        bw.put_msb(*c1[t[0]])
        if len(t) > 1:
            bw.put(t[1], LEN_BITS[t[0] - 256]); bw.put_msb(*c2[t[2]]); bw.put(t[3], DIST_BITS[t[2]])
    bw.align()
    return bytes(bw.out)

def sitx_archive(name, packed, data, method):
    def element(typ, attrs, algs):
        bw.put(1, 1); bw.p2(typ)
        for k, v in attrs:
            bw.p2(k + 1); bw.p2(v)
        bw.p2(0)
        for k, v in algs:
            bw.p2(k + 1); bw.p2(v)
        bw.p2(0)
    def chunks(payload):
        bw.align(); bw.p2(len(payload)); bw.raw(payload); bw.p2(0); bw.align()
        bw.p2(4); bw.raw(struct.pack('>I', zlib.crc32(payload if payload is cat else data))); bw.p2(0); bw.align()
    bw = BitsLE(); bw.out += b'StuffIt!'
    element(2, [(0, 1), (1, 0)], []); bw.align()
    c = BitsLE(); c.p2(1); c.p2(len(name)); c.raw(name.encode()); c.align(); c.p2(0); c.align()
    cat = bytes(c.out)
    element(5, [(0, 2), (4, len(cat))], [(1, 0)]); chunks(cat)
    element(3, [(1, 1), (2, 10), (3, 0), (4, len(data))], []); bw.p2(0); bw.align()
    element(1, [(0, 10), (4, len(data))], [(1, 0), (0, method)]); chunks(packed)
    element(0, [], []); bw.align()
    return bytes(bw.out)

def deflate_variant(d):
    # zlib's one dynamic block, its distance count widened to 6 bits
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    raw = c.compress(d) + c.flush()
    bits = [(b >> i) & 1 for b in raw for i in range(8)]
    assert bits[0] == 1 and bits[1:3] == [0, 1]
    bw = BitsLE(); bw.out.append(15)
    for b in bits[:8]:
        bw.put(b, 1)
    bw.put(sum(bits[8 + i] << i for i in range(5)), 6)
    for b in bits[13:]:
        bw.put(b, 1)
    bw.align()
    return bytes(bw.out)

text = ''.join('%d\n' % i for i in range(1, 801)).encode()
here = os.path.dirname(os.path.abspath(__file__))
methods = [('rle', 1, rle90), ('lzw', 2, lzw), ('huffman', 3, huffman), ('lzmw', 8, lzmw), ('installer', 14, installer)]
open(os.path.join(here, 'methods.sit'), 'wb').write(sit_archive([(n, m, f(text), text) for n, m, f in methods]))
open(os.path.join(here, 'deflate.sitx'), 'wb').write(sitx_archive('deflate', deflate_variant(text), text, 3))
