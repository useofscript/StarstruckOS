#!/usr/bin/env python3
"""Print the contents of Fyxa WRAITH's protected store (WRAITH.BIN).

The format is described in kernel/x86_64/wraith_store.h. This reads it
independently of the kernel's C code, so `make test-uefi` can check what the
kernel saved. Prints one line per list ("list N: hex") and one per section of
another kind ("section T key K: N bytes"), and exits 1 if the store is not
valid.
"""

import struct
import sys
import zlib

LIST_MAX = 4096
LISTS = 4


def fail(message):
    print(f"not a valid WRAITH store: {message}", file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) != 2:
        fail("usage: check-wraith-store.py WRAITH.BIN")
    with open(sys.argv[1], "rb") as handle:
        data = handle.read()
    if len(data) < 16 or data[:4] != b"SSWS":
        fail("bad header")
    version, zero, body_length, crc = struct.unpack_from("<HHII", data, 4)
    if version != 1 or zero != 0 or body_length != len(data) - 16:
        fail("bad version or length")
    body = data[16:]
    if zlib.crc32(body) != crc:
        fail("bad checksum")
    at = 0
    seen = set()
    lines = []
    while at < len(body):
        if len(body) - at < 4:
            fail("cut-off section")
        tag, pad, length = struct.unpack_from("<BBH", body, at)
        at += 4
        section = body[at:at + length]
        at += length
        if tag == 0 or pad != 0 or len(section) != length or length < 4:
            fail("bad section")
        (key,) = struct.unpack_from("<I", section, 0)
        if (tag, key) in seen:
            fail("two sections with one tag and key")
        seen.add((tag, key))
        value = section[4:]
        if tag == 1:
            if key >= LISTS or len(value) > LIST_MAX:
                fail("bad list")
            lines.append(f"list {key}: {value.hex()}")
        else:
            lines.append(f"section {tag} key {key}: {len(value)} bytes")
    for line in lines:
        print(line)


if __name__ == "__main__":
    main()
