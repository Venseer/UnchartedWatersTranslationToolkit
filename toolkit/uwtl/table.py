"""Message files: a table of big-endian offsets followed by C strings, and fixed records."""
import struct

from . import tags
from .exe import Text


class Table:
    """With `lists`, each offset leads to several strings in a row (the items of a menu)."""

    def __init__(self, data, width, lists=False):
        self.data, self.width = bytes(data), width
        self.fmt = {2: ">H", 4: ">I"}[width]
        n = struct.unpack_from(self.fmt, self.data)[0] // width
        self.offs = [struct.unpack_from(self.fmt, self.data, i * width)[0] for i in range(n)]
        if any(a >= b for a, b in zip(self.offs, self.offs[1:])) or self.offs[0] != n * width:
            raise ValueError("not an offset table")
        self.raw = {}
        for o, nxt in zip(self.offs, self.offs[1:] + [len(self.data)]):
            whole = self.data[o:nxt].rstrip(b"\0")
            if b"\0" in whole and not lists:
                raise ValueError(f"more than one string at {o:#x}")
            self.raw[o] = whole

    def texts(self):
        return [Text(o, raw, tags.decode(raw), [i]) for i, (o, raw) in enumerate(self.raw.items()) if raw]

    def insert(self, texts, new):
        """Same contract as Exe.insert. The size never changes, as the game may rely on it."""
        if not any(new.get(o, raw) != raw for o, raw in self.raw.items()):
            return self.data, 0, 0
        table, out, placed = bytearray(), bytearray(), {}
        head = len(self.offs) * self.width
        for o in self.offs:
            raw = new.get(o, self.raw[o]) + b"\0"
            if raw not in placed:
                placed[raw] = head + len(out)
                out += raw
            table += struct.pack(">I", placed[raw])[-self.width:]
        spare = len(self.data) - head - len(out)
        if spare < 0:
            return self.data, 0, -spare
        return bytes(table + out + bytes(spare)), spare, 0


class Records:
    """Equal slots holding zero-padded text fields, given as (position, size) pairs."""

    def __init__(self, data, stride, fields=None):
        self.data, self.stride = bytes(data), stride
        self.fields = fields or [(0, stride)]

    def texts(self):
        out = []
        for slot in range(0, len(self.data), self.stride):
            for at, size in self.fields:
                raw = self.data[slot + at:slot + at + size].split(b"\0")[0]
                if raw:
                    out.append(Text(slot + at, raw, tags.decode(raw), room=size - 1))
        return out

    def insert(self, texts, new):
        out = bytearray(self.data)
        for t in texts:
            if t.offset in new:
                out[t.offset:t.offset + t.room] = new[t.offset].ljust(t.room, b"\0")
        return bytes(out), 0, 0
