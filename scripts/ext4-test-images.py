#!/usr/bin/env python3
"""Make ext2, ext3 and ext4 images with the real Linux tools, to check the
kernel's ext4 reader.

The reader's host tests build their volumes with their own code. This script
makes volumes the way Linux does, with `mkfs.ext4 -d` (which copies a folder
into a new volume, no root needed), `debugfs` and `e2fsck` from e2fsprogs,
so a test can check the reader against an independent writer:

    ext4-test-images.py OUTDIR

For each image NAME it writes OUTDIR/NAME.img and OUTDIR/NAME.txt. The
manifest's first line says what to expect: `read`, `inline` (the reader may
refuse files and folders kept inside their inode; no image needs it now
that it reads them), or `refuse ERROR` (mounting must fail with that
error). `read replayed`
means the volume needs recovery and the listing is what it holds once its
journal is replayed; the journals are written with debugfs's `jo`, `jw`
and `jc` (journal open, write and close), which add transactions without
replaying them, and e2fsck is run on a copy to check that Linux's replay
gives the same files. Then comes one line
per folder (`dir`, a tab, its path), per symbolic link (`link`, its path,
its target and the path it leads to, or `-` if it leads nowhere, separated
by tabs) and per file (its size in bytes, a tab, its path), with paths
relative to the root. Every file's bytes come from its
name (see `contents`), so the test can check them without a copy. The kernel
test `storage::ext4::tests::reads_images_made_by_mkfs` reads them when the
STARSTRUCK_EXT4_IMAGES variable names OUTDIR.
"""

import os
import shutil
import subprocess
import sys
import tempfile

MIB = 1024 * 1024

BASIC_FILES = [
    ("empty", 0),
    ("one.txt", 1),
    ("tiny.txt", 59),
    ("MixedCase.DAT", 4096),
    ("naïve café.bin", 5000),
    ("Привет мир.txt", 70_000),
    ("日本語のファイル.txt", 3_000),
    ("big.bin", 3_000_001),
    ("x" * 250 + ".txt", 42),
    ("folder/inside.txt", 12_345),
    ("folder/deeper/last.bin", 9_000),
    # Data only in its first and last 4 KiB: holes in between.
    ("sparse.bin", 9 * MIB + 77),
]


JOURNAL_MAGIC = bytes([0xC0, 0x3B, 0x39, 0x98])


# Symbolic links made next to BASIC_FILES: path and target. A target of 60
# bytes or more does not fit in the inode, so it is kept in a data block.
BASIC_LINKS = [
    ("link to folder", "folder"),
    ("folder/link up", "../MixedCase.DAT"),
    ("absolute link", "/folder/deeper/last.bin"),
    ("slow link", "./" * 40 + "folder/inside.txt"),
    ("dangling link", "no such file"),
    ("loop a", "loop b"),
    ("loop b", "loop a"),
]


def link_leads_to(path, target, links, paths):
    """Where following link `path` ends, inside the volume, or None."""
    seen = 0
    while True:
        seen += 1
        if seen > 40:
            return None
        if target.startswith("/"):
            joined = target.lstrip("/")
        else:
            joined = os.path.join(os.path.dirname(path), target)
        resolved = os.path.normpath(joined)
        if resolved in links:
            path, target = resolved, links[resolved]
            continue
        return resolved if resolved in paths else None


def contents(name, size):
    """The bytes of a test file: a pattern seeded from its UTF-8 name."""
    seed = sum(name.encode()) % 251
    data = bytearray((seed + i * 7 + (i >> 8)) & 0xFF for i in range(size))
    if name.startswith("sparse") and size > 2 * 4096:
        data[4096 : size - 4096] = bytes(size - 2 * 4096)
    if name.startswith("journal magic") and size >= 4:
        # Starts like a journal block, so the journal must escape it.
        data[:4] = JOURNAL_MAGIC
    return bytes(data)


def run(*args):
    result = subprocess.run(args, capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(f"{' '.join(args)} failed:\n{result.stdout}{result.stderr}")
    return result.stdout


def write_tree(root, files, links=()):
    """Write `files` and symbolic `links` under `root`; return the folders
    made."""
    folders = set()
    for path, size in files:
        full = os.path.join(root, path)
        parent = os.path.dirname(path)
        while parent:
            folders.add(parent)
            parent = os.path.dirname(parent)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        data = contents(os.path.basename(path), size)
        with open(full, "wb") as out:
            if os.path.basename(path).startswith("sparse") and size > 2 * 4096:
                # Leave a real hole for mkfs to keep.
                out.write(data[:4096])
                out.seek(size - 4096)
                out.write(data[size - 4096 :])
            else:
                out.write(data)
    for path, target in links:
        os.symlink(target, os.path.join(root, path))
    return folders


def make(outdir, name, size, mkfs_args, files, expect="read", after=None, links=None):
    if links is None:
        links = BASIC_LINKS if files is BASIC_FILES else []
    with tempfile.TemporaryDirectory() as tree:
        folders = write_tree(tree, files, links)
        image = os.path.join(outdir, name + ".img")
        if os.path.exists(image):
            os.remove(image)
        with open(image, "wb") as out:
            out.truncate(size)
        run(
            "mkfs.ext4",
            "-q",
            "-F",
            "-E",
            "root_owner=0:0,lazy_itable_init=0",
            *mkfs_args,
            "-d",
            tree,
            image,
        )
        listed = list(files)
        if after:
            listed = after(image, tree, listed)
        # A volume that needs recovery is not checked read-only: e2fsck
        # would report the changes still in its journal.
        if not expect.startswith("refuse") and after is not needs_recovery and "replayed" not in expect:
            run("e2fsck", "-fn", image)
        with open(os.path.join(outdir, name + ".txt"), "w", encoding="utf-8") as manifest:
            manifest.write(expect + "\n")
            for folder in sorted(folders):
                manifest.write(f"dir\t{folder}\n")
            paths = {path for path, _ in listed} | folders
            by_path = dict(links)
            for path, target in links:
                leads = link_leads_to(path, target, by_path, paths) or "-"
                manifest.write(f"link\t{path}\t{target}\t{leads}\n")
            for path, file_size in listed:
                manifest.write(f"{file_size}\t{path}\n")


def debugfs(image, *commands):
    script = "\n".join(commands) + "\n"
    result = subprocess.run(
        ["debugfs", "-w", "-f", "-", image], input=script, capture_output=True, text=True
    )
    if result.returncode != 0 or "rror" in result.stderr:
        sys.exit(f"debugfs failed:\n{result.stdout}{result.stderr}")
    return result.stdout


def fragment(image, tree, listed):
    """Free every other small file, then write a file into the gaps, so its
    extent tree needs index blocks (two levels on 1 KiB blocks)."""
    removed = [path for path, _ in listed if path.startswith("fill ")][::2]
    debugfs(image, *(f'rm "/{path}"' for path in removed))
    size = 450 * 1024 + 123
    source = os.path.join(tree, "frag.bin")
    with open(source, "wb") as out:
        out.write(contents("frag.bin", size))
    debugfs(image, f'write "{source}" frag.bin')
    tree_dump = debugfs(image, "ex frag.bin")
    if " 2/ 2 " not in tree_dump and "2/2" not in tree_dump.replace(" ", ""):
        sys.exit("frag.bin did not get a two-level extent tree:\n" + tree_dump)
    gone = set(removed)
    return [entry for entry in listed if entry[0] not in gone] + [("frag.bin", size)]


def hash_index(image, tree, listed):
    """Build hashed (htree) indexes for every folder."""
    result = subprocess.run(["e2fsck", "-fyD", image], capture_output=True, text=True)
    # 0: nothing changed, 1: errors fixed (here: folders optimized).
    if result.returncode not in (0, 1):
        sys.exit(f"e2fsck -D failed:\n{result.stdout}{result.stderr}")
    if "Hash" not in debugfs(image, 'htree "/many"'):
        sys.exit("the big folder was not hashed")
    return listed


def check_meta_bg(image, tree, listed):
    """Make sure some inodes sit in groups whose descriptors are in a later
    meta block group."""
    stats = debugfs(image, "stats")
    per_group = int(stats.split("Inodes per group:")[1].split()[0])
    inode = int(debugfs(image, 'stat "/d099/f4.txt"').split("Inode:")[1].split()[0])
    if (inode - 1) // per_group < 32:
        sys.exit(f"meta_bg image: last inode {inode} is not past group 32")
    return listed


def needs_recovery(image, tree, listed):
    debugfs(image, "feature needs_recovery")
    return listed


def block_size(image):
    stats = debugfs(image, "stats")
    return int(stats.split("Block size:")[1].split()[0])


def changed_blocks(old_image, new_image, size):
    """Block numbers and new contents of the blocks that differ."""
    found = []
    with open(old_image, "rb") as old, open(new_image, "rb") as new:
        number = 0
        while True:
            a = old.read(size)
            b = new.read(size)
            if not a:
                return found
            if a != b:
                found.append((number, b))
            number += 1


def change_files(image, tree, listed, stage):
    """Change the files on `image` with debugfs, as stage `stage` of a
    volume's life; return the new listing."""
    listed = list(listed)
    commands = []

    def add(path, size):
        source = os.path.join(tree, f"stage{stage}-" + os.path.basename(path))
        with open(source, "wb") as out:
            out.write(contents(os.path.basename(path), size))
        commands.append(f'write "{source}" "/{path}"')
        listed.append((path, size))

    if stage == 1:
        commands.append('rm "/one.txt"')
        listed = [entry for entry in listed if entry[0] != "one.txt"]
        add("folder/added later.txt", 7000)
        add("journal magic.bin", 4096 + 10)
    elif stage == 2:
        commands.append('rm "/tiny.txt"')
        listed = [entry for entry in listed if entry[0] != "tiny.txt"]
        add("second stage.txt", 3000)
    else:
        add("never committed.txt", 500)
    debugfs(image, *commands)
    return listed


def journal(image, transactions, checksums):
    """Write `transactions` into the journal of `image` without replaying
    them. Each is (blocks, revoked block numbers, committed); `blocks` is a
    list of (block number, new contents)."""
    with tempfile.TemporaryDirectory() as scratch:
        commands = ["jo -c" if checksums else "jo"]
        for i, (blocks, revoked, committed) in enumerate(transactions):
            data = os.path.join(scratch, f"t{i}")
            with open(data, "wb") as out:
                for _, block in blocks:
                    out.write(block)
            command = "jw"
            if blocks:
                command += " -b " + ",".join(str(number) for number, _ in blocks)
            if revoked:
                command += " -r " + ",".join(str(number) for number in revoked)
            if not committed:
                command += " -c"
            commands.append(f"{command} {data}")
        commands.append("jc")
        debugfs(image, *commands)
    stats = debugfs(image, "stats")
    if "needs_recovery" not in stats:
        sys.exit(f"{image} does not need recovery after writing its journal")


def replayed_by_e2fsck(image, listed):
    """Replay a copy of `image` with e2fsck and check that it then holds
    exactly the files in `listed`."""
    with tempfile.TemporaryDirectory() as scratch:
        copy = os.path.join(scratch, "copy.img")
        shutil.copyfile(image, copy)
        result = subprocess.run(["e2fsck", "-fy", copy], capture_output=True, text=True)
        if result.returncode not in (0, 1):
            sys.exit(f"e2fsck could not replay {image}:\n{result.stdout}{result.stderr}")
        run("e2fsck", "-fn", copy)
        out = os.path.join(scratch, "out")
        for path, size in listed:
            debugfs(copy, f'dump "/{path}" "{out}"')
            with open(out, "rb") as dumped:
                if dumped.read() != contents(os.path.basename(path), size):
                    sys.exit(f"{image}: after e2fsck, /{path} is not as expected")


def replay(stages, committed, revoke_all=False, checksums=True, damage=False):
    """An `after` hook: change the files in `stages` steps, journal each
    step as one transaction (the first `committed` of them committed), and
    leave the volume as it was before the first step. The listing is what
    the volume holds once the journal is replayed."""

    def hook(image, tree, listed):
        size = block_size(image)
        with tempfile.TemporaryDirectory() as scratch:
            previous = os.path.join(scratch, "stage0.img")
            shutil.copyfile(image, previous)
            transactions = []
            expected = listed
            for stage in range(1, stages + 1):
                current = os.path.join(scratch, f"stage{stage}.img")
                shutil.copyfile(previous, current)
                listed = change_files(current, tree, listed, stage)
                blocks = changed_blocks(previous, current, size)
                is_committed = stage <= committed
                transactions.append((blocks, [], is_committed))
                if is_committed:
                    expected = listed
                previous = current
            if revoke_all:
                revoked = sorted({number for blocks, _, _ in transactions for number, _ in blocks})
                transactions.append(([], revoked, True))
                expected = None
        journal(image, transactions, checksums)
        if expected is None:
            expected = original
        if damage:
            corrupt_first_descriptor(image)
        else:
            replayed_by_e2fsck(image, expected)
        return expected

    original = None

    def keep_original(image, tree, listed):
        nonlocal original
        original = list(listed)
        return hook(image, tree, listed)

    return keep_original


def corrupt_first_descriptor(image):
    """Flip a bit in the first descriptor block of the journal, inside a
    committed transaction, so its checksum fails."""
    dump = debugfs(image, "logdump")
    marker = "(descriptor block) at block "
    if marker not in dump:
        sys.exit("no descriptor block in the journal")
    log_block = int(dump.split(marker)[1].split()[0])
    physical = int(debugfs(image, f"bmap <8> {log_block}").split()[-1])
    size = block_size(image)
    with open(image, "r+b") as disk:
        disk.seek(physical * size + 20)
        byte = disk.read(1)
        disk.seek(physical * size + 20)
        disk.write(bytes([byte[0] ^ 0x10]))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    for tool in ("mkfs.ext4", "debugfs", "e2fsck"):
        if shutil.which(tool) is None:
            sys.exit(f"{tool} is missing; install e2fsprogs")

    # Default ext4: 4 KiB blocks, 64-bit, metadata checksums, flex_bg.
    make(outdir, "ext4-default", 32 * MIB, ["-t", "ext4"], BASIC_FILES)
    make(outdir, "ext4-1k", 32 * MIB, ["-t", "ext4", "-b", "1024"], BASIC_FILES)
    make(outdir, "ext4-64k", 128 * MIB, ["-t", "ext4", "-b", "65536"], BASIC_FILES)
    make(outdir, "ext4-inode128", 32 * MIB, ["-t", "ext4", "-I", "128"], BASIC_FILES)
    # Older checksums: CRC16 on group descriptors only, 32-bit numbers.
    make(
        outdir,
        "ext4-gdtcsum",
        32 * MIB,
        ["-t", "ext4", "-O", "^metadata_csum,^64bit,uninit_bg"],
        BASIC_FILES,
    )
    make(outdir, "ext4-bigalloc", 64 * MIB, ["-t", "ext4", "-O", "bigalloc", "-C", "16384"], BASIC_FILES)
    make(outdir, "ext4-nojournal", 32 * MIB, ["-t", "ext4", "-O", "^has_journal"], BASIC_FILES)
    make(outdir, "ext4-casefold", 32 * MIB, ["-t", "ext4", "-O", "casefold"], BASIC_FILES)
    make(outdir, "ext3", 32 * MIB, ["-t", "ext3"], BASIC_FILES)
    make(outdir, "ext2", 32 * MIB, ["-t", "ext2"], BASIC_FILES)
    make(outdir, "ext2-rev0", 16 * MIB, ["-t", "ext2", "-r", "0"], BASIC_FILES[:9])

    # meta_bg: descriptors spread over the volume. 1 KiB blocks and small
    # groups give 64 groups, sixteen descriptors to a block, so groups past
    # the first sixteen keep their descriptors away from the start. Sixteen
    # inodes per group and 600 files and folders put inodes in those groups.
    spread = [(f"d{i:03}/f{j}.txt", 100 + i + j) for i in range(100) for j in range(5)]
    make(
        outdir,
        "ext4-metabg",
        64 * MIB,
        [
            "-t",
            "ext4",
            "-b",
            "1024",
            "-g",
            "1024",
            "-N",
            "1024",
            "-O",
            "meta_bg,^resize_inode,^flex_bg",
        ],
        spread + BASIC_FILES[:4],
        after=check_meta_bg,
    )

    # A folder big enough for a hashed index several blocks long.
    many = [(f"many/file number {i:05}.txt", i % 300) for i in range(3000)]
    make(
        outdir,
        "ext4-htree",
        64 * MIB,
        ["-t", "ext4", "-b", "1024", "-O", "large_dir"],
        many,
        after=hash_index,
    )

    # A file in many pieces, with a two-level extent tree.
    fill = [(f"fill {i:04}", 1024) for i in range(1200)]
    make(outdir, "ext4-fragmented", 16 * MIB, ["-t", "ext4", "-b", "1024"], fill, after=fragment)

    # Small files, folders and links stored inside their inode; a file of
    # 110 bytes overflows i_block into the inode's `system.data` attribute.
    make(
        outdir,
        "ext4-inline",
        32 * MIB,
        ["-t", "ext4", "-O", "inline_data"],
        BASIC_FILES + [("inline medium.txt", 110), ("folder/inline 90.bin", 90)],
        links=BASIC_LINKS,
    )

    # Marked as needing recovery, but with an empty journal: nothing to
    # replay.
    make(
        outdir,
        "ext4-recovery-empty",
        32 * MIB,
        ["-t", "ext4"],
        BASIC_FILES[:3],
        after=needs_recovery,
    )

    # Journals with changes Linux had committed but not yet written to
    # their places: replayed in memory. Two committed steps and one that
    # never committed, so the reader must stop before the last.
    for name, mkfs_args, checksums in [
        ("ext4-replay", ["-t", "ext4"], True),
        ("ext4-replay-1k", ["-t", "ext4", "-b", "1024"], True),
        ("ext4-replay-nocsum", ["-t", "ext4", "-O", "^metadata_csum,^64bit"], False),
        ("ext3-replay", ["-t", "ext3"], False),
    ]:
        make(
            outdir,
            name,
            32 * MIB,
            mkfs_args,
            BASIC_FILES,
            expect="read replayed",
            after=replay(stages=3, committed=2, checksums=checksums),
        )
    # Every journaled block revoked again: the volume as it was.
    make(
        outdir,
        "ext4-replay-revoked",
        32 * MIB,
        ["-t", "ext4"],
        BASIC_FILES,
        expect="read replayed",
        after=replay(stages=1, committed=1, revoke_all=True),
    )
    # A committed descriptor block that fails its checksum.
    make(
        outdir,
        "ext4-replay-damaged",
        32 * MIB,
        ["-t", "ext4"],
        BASIC_FILES,
        expect="refuse NeedsCheck",
        after=replay(stages=1, committed=1, damage=True),
    )


if __name__ == "__main__":
    main()
