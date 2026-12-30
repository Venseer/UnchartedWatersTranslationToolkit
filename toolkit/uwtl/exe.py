"""Text inside UW1-style DOS programs (Microsoft C, all literals in one data segment).

Movable strings are reached through `mov ax, offset` + push, or through offset tables in
the data segment, so they can be relocated. Everything else is edited in place.
"""
import re
import struct
from dataclasses import dataclass, field

from . import tags

JP = re.compile("[\u3040-\u30ff\u3400-\u9fff\uff01-\uff5e]")
# control bytes never seen in real sentences: such "strings" are data records
ODD = re.compile(r"\{x(?!01|07|1B|5C)")


@dataclass
class Text:
    offset: int           # file offset
    raw: bytes
    text: str
    refs: list = field(default_factory=list)   # file offsets of 16-bit pointers; empty = fixed
    room: int = 0         # bytes available to a fixed text

    def __post_init__(self):
        self.room = max(self.room, len(self.raw))


def find_fixed(data, lo, hi, covered, base=0):
    """Japanese runs edited in place. Name tables pad with zeros and give every name at
    least 13 bytes, so a short name followed by zeros may grow to 12."""
    out, taken = [], set()
    kanji = rb"[\x81-\x84\x88-\x9f\xe0-\xea][\x40-\x7e\x80-\xfc]"
    # names with half-width katakana, 14 bytes at most (only katakana: a dot or long vowel
    # tells them from other data)
    for m in re.finditer(rb"(?:" + kanji + rb"|[\xa1-\xdf-]){5,14}(?=\0)", data[lo:hi]):
        o, end = lo + m.start(), lo + m.end()
        half = re.sub(kanji, b"", m.group())
        if len(half) < 5 or b"\xa5" not in half and b"\xb0" not in half and half == m.group() or covered(o, end):
            continue
        room = 14 if not any(data[end:o + 15]) else end - o
        out.append(Text(o, m.group(), tags.decode(m.group()), room=room))
        taken.update(range(o, end))
    for m in re.finditer(rb"(?:" + kanji + rb"){2,}", data[lo:hi]):
        o, end = lo + m.start(), lo + m.end()
        if covered(o, end) or o in taken:
            continue
        try:
            text = tags.decode(m.group())
        except (UnicodeDecodeError, ValueError):
            continue
        if len(JP.findall(text)) >= 2:
            room = 12 if end - o < 12 and not any(data[end:o + 13]) else end - o
            out.append(Text(o, m.group(), text, room=room))
    return sorted(out, key=lambda t: t.offset)


class Exe:
    def __init__(self, data, records=(0, 0)):
        self.data = bytes(data)
        self.records = records          # offset range of name tables: nothing in it moves
        h = struct.unpack_from("<14H", self.data, 0)
        if self.data[:2] != b"MZ":
            raise ValueError("not a DOS program")
        self.hdr = h[4] * 16
        entry = self.hdr + h[11] * 16 + h[10]
        # MSC startup: mov ah,30h / int 21h / cmp al,2 / jae over the exit / exit / mov di,DGROUP
        code = self.data[entry:entry + 20]
        at = 8 + code[7]
        if code[:7] != b"\xb4\x30\xcd\x21\x3c\x02\x73" or code[at] != 0xBF:
            raise ValueError("unrecognised startup code")
        self.dseg = self.hdr + struct.unpack_from("<H", code, at + 1)[0] * 16
        self.relocs = [self.hdr + s * 16 + o for o, s in struct.iter_unpack(
            "<HH", self.data[h[12]:h[12] + 4 * h[3]])]
        self.dend = min(len(self.data), self.dseg + 0x10000)

    def _cstr(self, off):
        return self.data[off:self.data.index(b"\0", off)]

    def _is_start(self, v):
        """Offset v in the data segment begins a C string of plausible text."""
        o = self.dseg + v
        if v < 0x40 or self.records[0] <= v < self.records[1] or o >= self.dend or self.data[o - 1] != 0 or self.data[o] == 0:
            return False
        try:
            tags.decode(self._cstr(o))
        except (UnicodeDecodeError, ValueError):
            return False
        return True

    def texts(self):
        d, base = self.data, self.dseg
        starts, refs = {}, {}

        def start(v):
            if v not in starts:
                starts[v] = self._is_start(v)
            return starts[v]

        # code: the instruction forms these compilers use to pass a string address
        for i in range(self.hdr, base - 5):
            at = 0
            if 0xB8 <= d[i] <= 0xBB and d[i + 3] in (0x50 + d[i] - 0xB8, 0xEB, 0xE9, 0x90):
                at = i + 1                          # mov reg,imm + push reg / jump / nop
            elif d[i] == 0x8D and d[i + 1] == 0x1E:
                at = i + 2                          # lea bx,[imm]
            elif d[i] == 0xC7 and d[i + 1] == 0x46:
                at = i + 3                          # mov word [bp+x],imm
            if at:
                v = d[at] | d[at + 1] << 8
                if start(v) and (d[i] != 0xC7 or JP.search(tags.decode(self._cstr(base + v)))):
                    refs.setdefault(v, []).append(at)
        # data: runs of two or more offsets
        words = {o: struct.unpack_from("<H", d, o)[0] for o in range(base, self.dend - 1, 2)}
        # far pointers: the relocation list marks their segment halves
        far = {o - 2 for o in self.relocs if o >= base + 2 and
               struct.unpack_from("<H", d, o)[0] * 16 + self.hdr == base}
        for o in far:
            words[o] = struct.unpack_from("<H", d, o)[0]
        ptr = {o for o, v in words.items() if start(v)}
        table = {o for o in ptr if o - 2 in ptr or o + 2 in ptr or o in far}
        # single entries among pointers to blank lines, close to a longer table
        def blank(v):
            return v == 0 or (base + v < self.dend and d[base + v - 1] == d[base + v] == 0)

        for o in ptr - table:
            if all(blank(words.get(n, 0)) or n in ptr for n in (o - 2, o + 2)) and \
                    any(o + 2 * k in table for k in range(-32, 33)):
                table.add(o)
        # Text and tables can imitate each other. Where a string covers table entries, it is
        # a table if entries make up half of it, else those entries are just letters.
        for v in {*refs, *(words[o] for o in table)}:
            raw = self._cstr(base + v)
            inside = {o for o in table - far if v <= o - base < v + len(raw) or v < o + 2 - base <= v + len(raw)}
            if inside and 4 * len(inside) >= len(raw):
                refs.pop(v, None)
                table -= {o for o in table if words[o] == v}
            else:
                table -= inside
        for o in sorted(table):
            refs.setdefault(words[o], []).append(o)
        pointers = {o + k for o in table for k in (0, 1)}

        # Numbers (sizes, message ids, segments) can equal the address of a text. Low addresses
        # are the likely ones: there, a list of consecutive strings outweighs all other places.
        def listed(o, v):
            nxt, prev = v + len(self._cstr(base + v)) + 1, words.get(o - 2, 0)
            return words.get(o + 2) in (nxt, nxt + 1) and o + 2 in table or \
                o - 2 in table and v - prev - len(self._cstr(base + prev)) in (1, 2)

        pinned = set()
        for v, at in refs.items():
            strong = [o for o in at if o >= base and listed(o, v)] if v < 0x1000 else []
            if strong:
                refs[v] = strong
            elif v & 0xFF == 0 or min(at) < base <= max(at):
                pinned.add(v)       # unclear: the text stays where it is, no place is changed

        out, used = [], []
        for v in sorted(refs):
            raw = self._cstr(base + v)
            text = tags.decode(raw)
            if JP.search(text) and not ODD.search(text):
                out.append(Text(base + v, raw, text, room=len(raw)) if v in pinned else
                           Text(base + v, raw, text, sorted(refs[v])))
                used.append((base + v, base + v + len(raw)))
        covered = bytearray(len(d))
        for a, b in used:
            covered[a:b] = b"\1" * (b - a)
        out += find_fixed(d, base, self.dend, lambda a, b: covered[a] or covered[b - 1] or
                          a in pointers or a + 2 in pointers)
        return sorted(out, key=lambda t: t.offset)

    def insert(self, texts, new):
        """Put `new` ({offset: bytes}) into the program.

        Returns (data, spare bytes, bytes missing). Lines that fit stay where they are and
        longer ones move into space freed by other translated lines. If that is not enough,
        every movable string is repacked: equal strings (and equal endings) share one copy
        and alignment padding is used up.
        """
        out = bytearray(self.data)
        for t in texts:
            if not t.refs and t.offset in new:
                out[t.offset:t.offset + t.room] = new[t.offset].ljust(t.room, b"\0")
        mine = [t for t in texts if t.refs and t.offset in new]
        stay = {t.offset: new[t.offset] for t in mine if len(new[t.offset]) <= len(t.raw)}
        first = self._pack(bytearray(out), mine, new, stay)
        if not first[2]:
            return first
        every = [t for t in texts if t.refs]
        return self._pack(out, every, {t.offset: new.get(t.offset, t.raw) for t in every}, {})

    def _pack(self, out, movable, new, stay):
        free = []
        for t in movable:
            end = t.offset + len(t.raw) + 1
            if end & 1 and self.data[end] == 0 and self.data[end + 1] != 0:
                end += 1    # the byte that aligned the next item to an even address
            out[t.offset:end] = bytes(end - t.offset)
            start = t.offset
            if t.offset in stay:
                raw = stay[t.offset]
                out[start:start + len(raw)] = raw
                start += len(raw) + 1
            if start < end:
                free.append([start, end])
        gaps = []
        for a, b in sorted(free):
            if gaps and gaps[-1][1] == a:
                gaps[-1][1] = b
            else:
                gaps.append([a, b])

        wanted = {new[t.offset] for t in movable if t.offset not in stay}
        placed, short = {}, 0
        # Reversed order puts each string right before those it is an ending of.
        order = sorted((r[::-1] for r in wanted), reverse=True)
        host, owners = None, {}
        for r in order:
            if host is not None and host.startswith(r) and self._safe_tail(host[::-1], len(r)):
                owners[r[::-1]] = host[::-1]
            else:
                host = r
        for raw in sorted(wanted - owners.keys(), key=lambda r: (-len(r), r)):
            need = len(raw) + 1
            gap = min((g for g in gaps if g[1] - g[0] >= need), key=lambda g: g[1] - g[0], default=None)
            if gap is None:
                short += need
                continue
            placed[raw] = gap[0]
            out[gap[0]:gap[0] + len(raw)] = raw
            gap[0] += need
        if not short:
            for raw, h in owners.items():
                placed[raw] = placed[h] + len(h) - len(raw)
            for t in movable:
                if t.offset not in stay:
                    for ref in t.refs:
                        struct.pack_into("<H", out, ref, placed[new[t.offset]] - self.dseg)
        return bytes(out), sum(b - a for a, b in gaps), short

    @staticmethod
    def _safe_tail(host, n):
        """The last n bytes of host start on a character boundary."""
        i = 0
        while i < len(host) - n:
            i += 2 if 0x81 <= host[i] <= 0x9F or 0xE0 <= host[i] <= 0xFC else 1
        return i == len(host) - n
