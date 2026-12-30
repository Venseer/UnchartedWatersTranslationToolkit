"""Writes translation.dat, the file read by the proxy DLL (format described in ddraw.c)."""
import struct


def fnv(data):
    h = 2166136261
    for b in data:
        h = (h ^ b) * 16777619 & 0xFFFFFFFF
    return h


def diff(old, new, gap=8):
    """(offset, bytes) runs where new differs from old; runs closer than `gap` are merged."""
    if len(old) != len(new):
        raise ValueError("images differ in size")
    runs = []
    for i in (i for i in range(len(old)) if old[i] != new[i]):
        if runs and i - runs[-1][1] < gap:
            runs[-1][1] = i + 1
        else:
            runs.append([i, i + 1])
    return [(a, bytes(new[a:b])) for a, b in runs]


def build(pairs, glyphs=(), window=()):
    """pairs: (original image, translated image) per disk; unchanged disks are left out.
    glyphs: (code, base character, blank rows, flags, 16 rows) as made by font.glyph.
    window: (original, translation) of the texts of the game's window."""
    body, n = b"", 0
    for old, new in pairs:
        runs = diff(old, new)
        if not runs:
            continue
        n += 1
        body += struct.pack("<3I", len(old), fnv(old), len(runs))
        body += b"".join(struct.pack("<2I", o, len(b)) + b for o, b in runs)
    body = struct.pack("<I", n) + body + struct.pack("<I", len(glyphs))
    for code, base, clear, flags, rows in glyphs:
        body += bytes((code, ord(base), clear, flags)) + rows
    texts = "".join(f"{a}\0{b}\0" for a, b in window).encode("utf-16-le")
    body += struct.pack("<I", len(texts) // 2) + texts
    return b"UWTLPAT3" + struct.pack("<I", fnv(body)) + body
