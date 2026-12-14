#!/usr/bin/env python3
"""Add one directory and one file to a freshly made exFAT volume.

`make test-uefi` formats the exFAT partition of the read-only scratch disk
with `mkfs.exfat` (exfatprogs), which has no way to put files on the new
volume, and mounting needs root. This script writes the directory entries
itself, following Microsoft's exFAT specification, so the image can be built
by any user. `fsck.exfat -n` then checks the result independently of the
kernel's reader.

    exfat-add-file.py IMAGE OFFSET DIRECTORY FILENAME DATAFILE

OFFSET is the byte offset of the volume inside IMAGE. DIRECTORY is created
in the root directory and FILENAME (holding the bytes of DATAFILE) inside
it. Names must be printable ASCII. The directory is stored as one
contiguous run (NoFatChain) and the file as a FAT chain, so both kinds of
stream are on the disk. Only a volume that is still empty apart from what
mkfs.exfat put there is supported: the new clusters are taken from the
start of the free space.
"""

import struct
import sys

ENTRY_SIZE = 32
ENTRY_BITMAP = 0x81
ENTRY_UPCASE = 0x82
ENTRY_FILE = 0x85
ENTRY_STREAM = 0xC0
ENTRY_NAME = 0xC1
ATTR_DIRECTORY = 0x10
ATTR_ARCHIVE = 0x20
FLAG_ALLOCATION_POSSIBLE = 0x01
FLAG_NO_FAT_CHAIN = 0x02
FAT_END = 0xFFFFFFFF
# 2026-01-01 00:00:00 as an exFAT timestamp (year since 1980 in bits 25-31).
TIMESTAMP = ((2026 - 1980) << 25) | (1 << 21) | (1 << 16)


def fail(message):
    sys.exit(f"exfat-add-file: {message}")


class Volume:
    def __init__(self, image, offset):
        self.image = image
        self.offset = offset
        boot = self.read(0, 512)
        if boot[3:11] != b"EXFAT   ":
            fail("not an exFAT volume")
        self.sector_shift = boot[108]
        self.cluster_shift = self.sector_shift + boot[109]
        if boot[110] != 1:
            fail("only volumes with one FAT are supported")
        (self.fat_offset,) = struct.unpack_from("<I", boot, 80)
        (self.heap_offset,) = struct.unpack_from("<I", boot, 88)
        (self.cluster_count,) = struct.unpack_from("<I", boot, 92)
        (self.root_cluster,) = struct.unpack_from("<I", boot, 96)
        self.cluster_bytes = 1 << self.cluster_shift
        self.root = self.chain(self.root_cluster)
        self.bitmap_cluster = None
        self.upcase = None
        for slot in range(self.slot_count(self.root)):
            entry = self.entry(self.root, slot)
            if entry[0] == ENTRY_BITMAP:
                (self.bitmap_cluster,) = struct.unpack_from("<I", entry, 20)
                (self.bitmap_length,) = struct.unpack_from("<Q", entry, 24)
            elif entry[0] == ENTRY_UPCASE:
                (first,) = struct.unpack_from("<I", entry, 20)
                (length,) = struct.unpack_from("<Q", entry, 24)
                self.upcase = self.load_upcase(first, length)
        if self.bitmap_cluster is None or self.upcase is None:
            fail("root directory has no allocation bitmap or up-case table")

    def read(self, position, length):
        self.image.seek(self.offset + position)
        data = self.image.read(length)
        if len(data) != length:
            fail("volume runs past the end of the image")
        return data

    def write(self, position, data):
        self.image.seek(self.offset + position)
        self.image.write(data)

    def fat_position(self, cluster):
        return (self.fat_offset << self.sector_shift) + cluster * 4

    def fat(self, cluster):
        return struct.unpack("<I", self.read(self.fat_position(cluster), 4))[0]

    def set_fat(self, cluster, value):
        self.write(self.fat_position(cluster), struct.pack("<I", value))

    def cluster_position(self, cluster):
        if not 2 <= cluster < self.cluster_count + 2:
            fail(f"cluster {cluster} is out of range")
        return (self.heap_offset << self.sector_shift) + (cluster - 2) * self.cluster_bytes

    def chain(self, first):
        clusters = [first]
        while True:
            following = self.fat(clusters[-1])
            if following == FAT_END:
                return clusters
            if following in clusters or len(clusters) > self.cluster_count:
                fail("FAT chain loops")
            clusters.append(following)

    def read_stream(self, first, length):
        data = b"".join(
            self.read(self.cluster_position(c), self.cluster_bytes) for c in self.chain(first)
        )
        return data[:length]

    def load_upcase(self, first, length):
        units = struct.unpack(f"<{length // 2}H", self.read_stream(first, length))
        table = {}
        code = 0
        index = 0
        while index < len(units):
            if units[index] == 0xFFFF and index + 1 < len(units):
                code += units[index + 1]
                index += 2
            else:
                table[code] = units[index]
                code += 1
                index += 1
        return table

    def up(self, unit):
        return self.upcase.get(unit, unit)

    def slot_count(self, clusters):
        return len(clusters) * self.cluster_bytes // ENTRY_SIZE

    def slot_position(self, clusters, slot):
        per_cluster = self.cluster_bytes // ENTRY_SIZE
        return self.cluster_position(clusters[slot // per_cluster]) + (
            slot % per_cluster
        ) * ENTRY_SIZE

    def entry(self, clusters, slot):
        return self.read(self.slot_position(clusters, slot), ENTRY_SIZE)

    def allocate(self, count):
        """Take `count` consecutive free clusters and mark them used."""
        bitmap_position = self.cluster_position(self.bitmap_cluster)
        bitmap = bytearray(self.read(bitmap_position, self.bitmap_length))
        used = [bitmap[i // 8] >> (i % 8) & 1 for i in range(self.cluster_count)]
        run = 0
        for index, bit in enumerate(used):
            run = 0 if bit else run + 1
            if run == count:
                start = index - count + 1
                break
        else:
            fail("volume is full")
        for index in range(start, start + count):
            bitmap[index // 8] |= 1 << (index % 8)
        self.write(bitmap_position, bytes(bitmap))
        clusters = [start + 2 + i for i in range(count)]
        for cluster in clusters:
            self.write(self.cluster_position(cluster), bytes(self.cluster_bytes))
        return clusters

    def add_set(self, directory, name, attributes, first, length, contiguous):
        units = [ord(c) for c in name]
        if not units or len(units) > 255 or any(not 0x20 <= u < 0x7F for u in units):
            fail(f"name {name!r} must be 1 to 255 printable ASCII characters")
        name_entries = (len(units) + 14) // 15
        file_entry = bytearray(ENTRY_SIZE)
        file_entry[0] = ENTRY_FILE
        file_entry[1] = 1 + name_entries
        struct.pack_into("<H", file_entry, 4, attributes)
        struct.pack_into("<III", file_entry, 8, TIMESTAMP, TIMESTAMP, TIMESTAMP)
        stream = bytearray(ENTRY_SIZE)
        stream[0] = ENTRY_STREAM
        stream[1] = FLAG_ALLOCATION_POSSIBLE | (FLAG_NO_FAT_CHAIN if contiguous else 0)
        stream[3] = len(units)
        name_hash = 0
        for unit in units:
            unit = self.up(unit)
            for byte in (unit & 0xFF, unit >> 8):
                name_hash = (((name_hash >> 1) | (name_hash << 15)) + byte) & 0xFFFF
        struct.pack_into("<H", stream, 4, name_hash)
        struct.pack_into("<Q", stream, 8, length)
        struct.pack_into("<I", stream, 20, first)
        struct.pack_into("<Q", stream, 24, length)
        entries = [file_entry, stream]
        for part in range(0, len(units), 15):
            entry = bytearray(ENTRY_SIZE)
            entry[0] = ENTRY_NAME
            for index, unit in enumerate(units[part : part + 15]):
                struct.pack_into("<H", entry, 2 + index * 2, unit)
            entries.append(entry)
        checksum = 0
        for index, byte in enumerate(b"".join(entries)):
            if index not in (2, 3):
                checksum = (((checksum >> 1) | (checksum << 15)) + byte) & 0xFFFF
        struct.pack_into("<H", file_entry, 2, checksum)

        # The set goes at the end-of-directory marker, which must leave room.
        for slot in range(self.slot_count(directory)):
            if self.entry(directory, slot)[0] == 0x00:
                break
        else:
            fail("directory is full")
        if slot + len(entries) > self.slot_count(directory):
            fail("directory is full")
        for number, entry in enumerate(entries):
            self.write(self.slot_position(directory, slot + number), bytes(entry))


def main():
    if len(sys.argv) != 6:
        fail("usage: exfat-add-file.py IMAGE OFFSET DIRECTORY FILENAME DATAFILE")
    image_path, offset, directory, filename, data_path = sys.argv[1:]
    with open(data_path, "rb") as source:
        data = source.read()
    if not data:
        fail("the file must not be empty")
    with open(image_path, "r+b") as image:
        volume = Volume(image, int(offset))
        new_dir = volume.allocate(1)
        volume.add_set(
            volume.root, directory, ATTR_DIRECTORY, new_dir[0], volume.cluster_bytes, True
        )
        count = -(-len(data) // volume.cluster_bytes)
        clusters = volume.allocate(count)
        for cluster, following in zip(clusters, clusters[1:] + [FAT_END]):
            volume.set_fat(cluster, following)
        for index, cluster in enumerate(clusters):
            chunk = data[index * volume.cluster_bytes : (index + 1) * volume.cluster_bytes]
            volume.write(volume.cluster_position(cluster), chunk)
        volume.add_set(new_dir, filename, ATTR_ARCHIVE, clusters[0], len(data), False)


if __name__ == "__main__":
    main()
