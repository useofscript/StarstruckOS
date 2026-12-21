#!/usr/bin/env python3
"""Make a user data disk look like a save was cut off part way.

For `make test-uefi` only, on a disposable image. Takes the image and the
first sector of its FAT16 partition. Clears the clean-shutdown bit in every
FAT copy (as the FAT writer does when a save starts) and marks the highest
free cluster as in use in the first FAT copy only, so it is both a leaked
cluster (no file reaches it) and a mirror that lags behind (as a crash
between the two FAT writes would leave). Prints the cluster it marked.
"""

import struct
import sys

FAT16_CLEAN = 0x8000


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: damage-user-data.py IMAGE PARTITION_START_SECTOR")
    path, start = sys.argv[1], int(sys.argv[2])
    with open(path, "r+b") as image:
        image.seek(start * 512)
        boot = image.read(512)
        sector_size, _, reserved, fat_count = struct.unpack_from("<HBHB", boot, 11)
        (fat_size,) = struct.unpack_from("<H", boot, 22)
        (total,) = struct.unpack_from("<H", boot, 19)
        if total == 0:
            (total,) = struct.unpack_from("<I", boot, 32)
        if sector_size != 512 or fat_size == 0 or fat_count < 2:
            sys.exit("not the FAT16 volume this test expects")
        root_entries = struct.unpack_from("<H", boot, 17)[0]
        sectors_per_cluster = boot[13]
        data_start = reserved + fat_count * fat_size + (root_entries * 32 + 511) // 512
        clusters = (total - data_start) // sectors_per_cluster

        def fat_offset(copy, cluster):
            return (start + reserved + copy * fat_size) * 512 + cluster * 2

        def read_entry(copy, cluster):
            image.seek(fat_offset(copy, cluster))
            return struct.unpack("<H", image.read(2))[0]

        def write_entry(copy, cluster, value):
            image.seek(fat_offset(copy, cluster))
            image.write(struct.pack("<H", value))

        for copy in range(fat_count):
            write_entry(copy, 1, read_entry(copy, 1) & ~FAT16_CLEAN)
        for cluster in range(clusters + 1, 1, -1):
            if read_entry(0, cluster) == 0:
                write_entry(0, cluster, 0xFFFF)
                print(cluster)
                return
        sys.exit("no free cluster to mark")


if __name__ == "__main__":
    main()
