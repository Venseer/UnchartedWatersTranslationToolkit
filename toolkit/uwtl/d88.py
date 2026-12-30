"""D88 floppy image parsing: maps logical sectors to byte offsets in the image."""
import struct
from dataclasses import dataclass


@dataclass(frozen=True)
class Sector:
    c: int
    h: int
    r: int
    n: int
    offset: int  # of the data, within the image
    size: int
    status: int


class D88:
    def __init__(self, data):
        self.data = bytearray(data)
        self.name = bytes(self.data[:17]).split(b"\0")[0].decode("cp932", "replace")
        self.media = self.data[0x1B]
        self.size = struct.unpack_from("<I", self.data, 0x1C)[0]
        if self.size > len(self.data):
            raise ValueError("D88 image is truncated")
        table = struct.unpack_from("<I", self.data, 0x20)[0]
        self.sectors = []
        for off in struct.unpack_from(f"<{(table - 0x20) // 4}I", self.data, 0x20):
            if off:
                self._track(off)

    def _track(self, off):
        count = struct.unpack_from("<H", self.data, off + 4)[0]
        for _ in range(count):
            c, h, r, n, _cnt, _dens, _del, status = struct.unpack_from("<4BH3B", self.data, off)
            size = struct.unpack_from("<H", self.data, off + 14)[0]
            if off + 16 + size > self.size:
                raise ValueError(f"sector at {off:#x} runs past the image")
            self.sectors.append(Sector(c, h, r, n, off + 16, size, status))
            off += 16 + size

    def read(self, s):
        return bytes(self.data[s.offset:s.offset + s.size])
