#!/usr/bin/env python3
"""Print the contents of Fyxa WRAITH's protected store (WRAITH.BIN).

The format is described in kernel/x86_64/wraith_store.h. This reads it
independently of the kernel's C code, so `make test-uefi` can check what the
kernel saved. Prints one line per list ("list N: hex"), one per quarantined
file ("item N: /path; S bytes; [from outside; ]record R bytes; contents ...",
the contents unmasked and shown as text), one for the counter, and one per
section of another kind ("section T key K: N bytes"), and exits 1 if the
store is not valid.
"""

import struct
import sys
import zlib

LIST_MAX = 4096
LISTS = 4
RECORD_MAX = 512
CONTENT_MAX = 256
PATH_MAX = 127
# rust/wraith/src/quarantine.rs's MASK.
MASK = bytes([0x5a, 0xc3, 0x96, 0x3c, 0xa5, 0x69, 0xf0, 0x0f,
              0x87, 0x78, 0xe1, 0x1e, 0xd2, 0x2d, 0xb4, 0x4b])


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
    items = []
    counter = None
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
        elif tag == 2:
            if key == 0 or len(value) < 10:
                fail("bad quarantine item")
            flags, path_length, record_length, size, _file_id = struct.unpack_from(
                "<BBHHI", value, 0)
            if (flags & ~1 or not 0 < path_length <= PATH_MAX or record_length > RECORD_MAX
                    or size > CONTENT_MAX
                    or len(value) != 10 + path_length + record_length + size):
                fail("bad quarantine item")
            path = value[10:10 + path_length].decode("ascii")
            if not path.startswith("/"):
                fail("quarantine path is not absolute")
            masked = value[10 + path_length + record_length:]
            contents = bytes(b ^ MASK[i % 16] for i, b in enumerate(masked))
            outside = "from outside; " if flags & 1 else ""
            items.append(key)
            lines.append(f"item {key}: {path}; {size} bytes; {outside}record {record_length} "
                         f"bytes; contents {contents.decode('ascii', 'replace')}")
        elif tag == 3:
            if key != 0 or len(value) != 4:
                fail("bad counter")
            (counter,) = struct.unpack_from("<I", value, 0)
            if counter == 0:
                fail("counter is zero")
            lines.append(f"next item {counter}")
        else:
            lines.append(f"section {tag} key {key}: {len(value)} bytes")
    if items and (counter is None or max(items) >= counter):
        fail("an item number is not below the counter")
    for line in lines:
        print(line)


if __name__ == "__main__":
    main()
