#!/usr/bin/env python3
"""Make ext2, ext3 and ext4 images with the real Linux tools, to check the
kernel's ext4 reader.

The reader's host tests build their volumes with their own code. This script
makes volumes the way Linux does, with `mkfs.ext4 -d` (which copies a folder
into a new volume, no root needed), `debugfs` and `e2fsck` from e2fsprogs,
so a test can check the reader against an independent writer:

    ext4-test-images.py OUTDIR

For each image NAME it writes OUTDIR/NAME.img and OUTDIR/NAME.txt. The
manifest's first line says what to expect: `read`, `inline` (some small
files and folders are stored inside their inode, which the reader refuses),
or `refuse ERROR` (mounting must fail with that error). Then comes one line
per folder (`dir`, a tab, its path) and per file (its size in bytes, a tab,
its path), with paths relative to the root. Every file's bytes come from its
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


def contents(name, size):
    """The bytes of a test file: a pattern seeded from its UTF-8 name."""
    seed = sum(name.encode()) % 251
    data = bytearray((seed + i * 7 + (i >> 8)) & 0xFF for i in range(size))
    if name.startswith("sparse") and size > 2 * 4096:
        data[4096 : size - 4096] = bytes(size - 2 * 4096)
    return bytes(data)


def run(*args):
    result = subprocess.run(args, capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(f"{' '.join(args)} failed:\n{result.stdout}{result.stderr}")
    return result.stdout


def write_tree(root, files):
    """Write `files` under `root`; return the folders made."""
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
    return folders


def make(outdir, name, size, mkfs_args, files, expect="read", after=None):
    with tempfile.TemporaryDirectory() as tree:
        folders = write_tree(tree, files)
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
        if not expect.startswith("refuse"):
            run("e2fsck", "-fn", image)
        with open(os.path.join(outdir, name + ".txt"), "w", encoding="utf-8") as manifest:
            manifest.write(expect + "\n")
            for folder in sorted(folders):
                manifest.write(f"dir\t{folder}\n")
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

    # Small files and folders stored inside their inode.
    make(outdir, "ext4-inline", 32 * MIB, ["-t", "ext4", "-O", "inline_data"], BASIC_FILES, expect="inline")

    # A journal that still has to be replayed.
    make(
        outdir,
        "ext4-recovery",
        32 * MIB,
        ["-t", "ext4"],
        BASIC_FILES[:3],
        expect="refuse NeedsCheck",
        after=needs_recovery,
    )


if __name__ == "__main__":
    main()
