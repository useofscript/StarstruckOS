#!/usr/bin/env python3
"""Print the contents of a StarstruckOS user data save (USERDATA.BIN).

The format is described in kernel/x86_64/user_data.h. This reads it
independently of the kernel's C code, so `make test-uefi` can check what the
kernel saved. Prints one line per item ("/path folder" or "/path file: text"),
one line for the settings, one per saved setup-state slot (checked against
rust/kernel/src/setup_state.rs's layout) and one for the account name, and
exits 1 if the save is not valid.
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
        elif tag == 3:
            if length != 65 or section[0] not in (1, 2, 3):
                fail("bad setup section")
            for slot, letter in enumerate("AB"):
                record = section[1 + 32 * slot:33 + 32 * slot]
                if not section[0] & (1 << slot):
                    if any(record):
                        fail("empty setup slot is not zero")
                    continue
                magic, version, size, sequence, state, schema, reserved, check = \
                    struct.unpack("<4sHHQIIII", record)
                if (magic != b"SSSU" or version != 1 or size != 32 or state not in (1, 2, 3)
                        or reserved != 0 or zlib.crc32(record[:28]) != check):
                    fail(f"setup slot {letter} is not a valid record")
                lines.append(f"setup: slot {letter} sequence {sequence} state {state} "
                             f"schema {schema}")
        elif tag == 4:
            user_length, display_length = section[0], section[1]
            if not 1 <= user_length <= 32 or length != 2 + user_length + display_length:
                fail("bad account section")
            names = section[2:]
            if any(b < 0x20 or b == 0x7F for b in names):
                fail("control byte in account name")
            user = names[:user_length].decode("utf-8")
            display = names[user_length:].decode("utf-8")
            lines.append(f"account: user {user}; display {display}")
    for line in lines:
        print(line)


if __name__ == "__main__":
    main()
