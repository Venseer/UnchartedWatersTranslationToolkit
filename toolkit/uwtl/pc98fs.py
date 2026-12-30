"""FAT12 file system on a PC-98 1.2MB floppy (1024-byte sectors, one per cluster)."""
import struct
from dataclasses import dataclass

from .d88 import D88

SECTOR = 1024
FAT_LBA, DIR_LBA, DIR_SECTORS = 1, 5, 6
DATA_LBA = DIR_LBA + DIR_SECTORS


@dataclass
class Entry:
    name: str
    cluster: int
    size: int
    dir_offset: int  # of the 32-byte entry, within the directory


class Disk:
    def __init__(self, data):
        self.img = D88(data)
        lbas = {(s.c * 2 + s.h) * 8 + s.r - 1: s for s in self.img.sectors if s.size == SECTOR}
        if sorted(lbas) != list(range(1232)):
            raise ValueError("unexpected disk geometry")
        self.lba = [lbas[i] for i in range(1232)]
        self.fat = b"".join(self.sector(FAT_LBA + i) for i in range(2))
        self.files = {}
        raw = b"".join(self.sector(DIR_LBA + i) for i in range(DIR_SECTORS))
        for off in range(0, len(raw), 32):
            e = raw[off:off + 32]
            if e[0] in (0x00, 0xE5) or e[11] & 0x18:
                continue
            stem, ext = e[:8].decode("cp932").rstrip(), e[8:11].decode("cp932").rstrip()
            name = f"{stem}.{ext}" if ext else stem
            self.files[name] = Entry(name, *struct.unpack_from("<HI", e, 26), off)

    def sector(self, lba):
        return self.img.read(self.lba[lba])

    def next_cluster(self, c):
        v = struct.unpack_from("<H", self.fat, c * 3 // 2)[0]
        return v >> 4 if c & 1 else v & 0xFFF

    def chain(self, name):
        c, out = self.files[name].cluster, []
        while 2 <= c < 0xFF0:
            if c in out:
                raise ValueError(f"{name}: looping cluster chain")
            out.append(c)
            c = self.next_cluster(c)
        return out

    def read(self, name):
        e = self.files[name]
        data = b"".join(self.sector(DATA_LBA + c - 2) for c in self.chain(name))
        if len(data) < e.size:
            raise ValueError(f"{name}: chain shorter than file size")
        return data[:e.size]

    def free(self):
        used = {c for name in self.files for c in self.chain(name)}
        return [c for c in range(2, 1232 - DATA_LBA + 2) if self.next_cluster(c) == 0 and c not in used]

    def _put(self, lba, data):
        s = self.lba[lba]
        self.img.data[s.offset:s.offset + len(data)] = data

    def write(self, name, data):
        """Replace a file's content, taking free clusters if it grew."""
        e, chain = self.files[name], self.chain(name)
        need = -(-len(data) // SECTOR)
        if need > len(chain):
            extra = self.free()[:need - len(chain)]
            if len(chain) + len(extra) < need:
                raise ValueError(f"{name}: disk full, {need - len(chain)} KB more needed, {len(extra)} KB free")
            fat = bytearray(self.fat)
            chain += extra
            for c, nxt in zip(chain, chain[1:] + [0xFFF]):
                v = struct.unpack_from("<H", fat, c * 3 // 2)[0]
                v = v & 0xF | nxt << 4 if c & 1 else v & 0xF000 | nxt
                struct.pack_into("<H", fat, c * 3 // 2, v)
            self.fat = bytes(fat)
            for copy in (0, 2):
                for i in range(2):
                    self._put(FAT_LBA + copy + i, self.fat[i * SECTOR:(i + 1) * SECTOR])
        for i in range(need):
            self._put(DATA_LBA + chain[i] - 2, data[i * SECTOR:(i + 1) * SECTOR])
        if len(data) != e.size:
            e.size = len(data)
            s = self.lba[DIR_LBA + e.dir_offset // SECTOR]
            struct.pack_into("<I", self.img.data, s.offset + e.dir_offset % SECTOR + 28, e.size)
