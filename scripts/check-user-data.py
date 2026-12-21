#!/usr/bin/env python3
"""Print the contents of a StarstruckOS user data save (USERDATA.BIN).

The format is described in kernel/x86_64/user_data.h. This reads it
independently of the kernel's C code, so `make test-uefi` can check what the
kernel saved. Prints one line per item ("/path folder" or "/path file: text")
and one line for the settings, and exits 1 if the save is not valid.
"""

import struct
import sys
import zlib


def fail(message):
    print(f"not a valid user data save: {message}", file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) != 2:
        fail("usage: check-user-data.py USERDATA.BIN")
    with open(sys.argv[1], "rb") as handle:
        data = handle.read()
    if len(data) < 16 or data[:4] != b"SSUD":
        fail("bad header")
    version, zero, body_length, crc = struct.unpack_from("<HHII", data, 4)
    if version != 1 or zero != 0 or body_length != len(data) - 16:
        fail("bad version or length")
    body = data[16:]
    if zlib.crc32(body) != crc:
        fail("bad checksum")
    at = 0
    lines = []
    while at < len(body):
        tag, pad, length = struct.unpack_from("<BBH", body, at)
        at += 4
        section = body[at:at + length]
        if pad != 0 or len(section) != length:
            fail("bad section")
        at += length
        if tag == 1:
            (count,) = struct.unpack_from("<H", section, 0)
            pos = 2
            paths = ["" ]
            for index in range(count):
                parent, kind, name_length, size = struct.unpack_from("<HBBH", section, pos)
                pos += 6
                if parent > index or kind not in (1, 2):
                    fail("bad item")
                name = section[pos:pos + name_length].decode("ascii")
                pos += name_length
                content = section[pos:pos + size]
                pos += size
                path = paths[parent] + "/" + name
                paths.append(path)
                if kind == 1:
                    lines.append(f"{path} folder")
                else:
                    lines.append(f"{path} file: {content.decode('ascii', 'replace')}")
            if pos != len(section):
                fail("files section has extra bytes")
        elif tag == 2:
            count = section[0]
            switches = " ".join(str(b) for b in section[1:1 + count])
            lines.append(f"settings: privacy {switches}; history days {section[1 + count]}")
    for line in lines:
        print(line)


if __name__ == "__main__":
    main()
