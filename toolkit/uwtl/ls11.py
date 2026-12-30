"""Koei LS10 / LS11 / LW11 archives.

16-byte header, 256-byte dictionary, then big-endian records (packed size, size, offset)
ended by a zero word. LW11 records are wrapped in a
16-byte file name and a DOS time stamp. A packed block is a bit stream of codes: a run of n-1 ones and a
zero, then n more bits; the code is the sum of both numbers. Codes below 256 stand for
dictionary[code]; code 256+d copies from d bytes back, (next code)+3 bytes.
"""
import struct


class Archive:
    def __init__(self, data):
        self.data = bytes(data)
        self.magic = self.data[:4]
        if self.magic not in (b"LS10", b"LS11", b"LW11"):
            raise ValueError("not an LS11 archive")
        self.head = bytes(data[:16])
        self.dict = bytes(data[16:272])
        self.entries, self.names, self.offset_at, pos = [], [], [], 272
        lw = self.magic == b"LW11"
        while any(data[pos:pos + 4]):
            name = bytes(data[pos:pos + 16]) if lw else b""
            pos += len(name)
            packed, size, off = struct.unpack_from(">3I", data, pos)
            self.offset_at.append(pos + 8)
            pos += 16 if lw else 12
            self.entries.append((size, bytes(data[off:off + packed])))
            self.names.append(name.split(b"\0")[0].decode("ascii"))

    def __len__(self):
        return len(self.entries)

    def read(self, i):
        size, raw = self.entries[i]
        return raw if size == len(raw) else unpack(raw, size, self.dict)


def unpack(raw, size, dic):
    out, pos, end = bytearray(), 0, len(raw) * 8

    def code():
        nonlocal pos
        n = a = 0
        while True:
            if pos >= end:
                raise ValueError("packed data ends early")
            bit = raw[pos >> 3] >> (7 - (pos & 7)) & 1
            pos += 1
            n += 1
            a = a << 1 | bit
            if not bit:
                break
        b = 0
        for _ in range(n):
            b = b << 1 | (raw[pos >> 3] >> (7 - (pos & 7)) & 1)
            pos += 1
        return a + b

    while len(out) < size:
        c = code()
        if c < 256:
            out.append(dic[c])
        else:
            dist = c - 256
            if not 0 < dist <= len(out):
                raise ValueError("bad back reference")
            for _ in range(code() + 3):
                out.append(out[-dist])
    return bytes(out[:size])


WINDOW, LONGEST = 8191, 512     # limits observed in the original archives


def _bits(code):
    n = 1
    while code >= (1 << n + 1) - 2:
        n += 1
    return code - ((1 << n) - 2) | ((1 << n) - 2) << n, 2 * n


def _matches(data):
    """Tokens of a lazy LZ77 parse: ints (literals) or (distance, length)."""
    chains, out, i, n = {}, [], 0, len(data)

    def add(p):
        if p + 3 <= n:
            chains.setdefault(data[p:p + 3], []).append(p)

    def best(p):
        top = (0, 0)
        for q in reversed(chains.get(data[p:p + 3], ())[-64:]):
            if p - q > WINDOW:
                break
            ln, cap = 3, min(LONGEST, n - p)
            while ln < cap and data[q + ln] == data[p + ln]:
                ln += 1
            if ln > top[1]:
                top = (p - q, ln)
        # three far bytes cost more than three literals
        return top if top[1] > 3 or 0 < top[0] < 512 else (0, 0)

    cur = best(0)
    while i < n:
        add(i)
        nxt = best(i + 1)
        if cur[1] and nxt[1] <= cur[1]:
            out.append(cur)
            for p in range(i + 1, i + cur[1]):
                add(p)
            i += cur[1]
            cur = best(i)
        else:
            out.append(data[i])
            i += 1
            cur = nxt
    return out


def _encode(tokens, codes):
    val = nbits = 0
    out = bytearray()
    for t in tokens:
        for c in ((codes[t],) if isinstance(t, int) else (256 + t[0], t[1] - 3)):
            v, n = _bits(c)
            val, nbits = val << n | v, nbits + n
        while nbits >= 8:
            nbits -= 8
            out.append(val >> nbits & 0xFF)
        val &= (1 << nbits) - 1
    if nbits:
        out.append(val << 8 - nbits & 0xFF)
    return bytes(out)


def repack(archive, changes):
    """The archive with entries {index: new content} replaced. Since the dictionary is
    shared, it is rebuilt for the new text and every entry is packed again.
    Each entry stays packed or stored as it was, even when packing makes it larger: the
    game's own LS11 reader unpacks everything and turns stored bytes into garbage."""
    plain = [changes.get(i, archive.read(i)) for i in range(len(archive))]
    stored = [size == len(raw) for size, raw in archive.entries]
    parsed = [None if s else _matches(p) for p, s in zip(plain, stored)]
    count = [0] * 256
    for tokens in parsed:
        for t in tokens or ():
            if isinstance(t, int):
                count[t] += 1
    dic = bytes(sorted(range(256), key=lambda b: (-count[b], b)))
    codes = {b: i for i, b in enumerate(dic)}
    blocks = []
    for p, tokens in zip(plain, parsed):
        raw = p if tokens is None else _encode(tokens, codes)
        if tokens is not None and len(raw) == len(p):
            raw += b"\0"        # equal sizes would mean "stored"
        blocks.append(raw)
    first = min(struct.unpack_from(">I", archive.data, pos)[0] for pos in archive.offset_at)
    out = bytearray(archive.data[:first])
    out[16:272] = dic
    for pos, p, b in zip(archive.offset_at, plain, blocks):
        struct.pack_into(">3I", out, pos - 8, len(b), len(p), len(out))
        out += b
    return bytes(out)
