#!/usr/bin/env python3
"""Make NTFS images with the real NTFS tools, to check the kernel's reader.

The NTFS reader's host tests build their volumes with their own code. This
script makes volumes the way Linux does, with `mkntfs` and `ntfscp` from
ntfs-3g (no root needed), so a test can check the reader against an
independent writer:

    ntfs-test-images.py OUTDIR

For each image NAME it writes OUTDIR/NAME.img and OUTDIR/NAME.txt. The
manifest holds one line per file in the volume's root directory: its size
in bytes, a tab, and its name. Every file's bytes come from its name (see
`contents`), so the test can check them without a copy. The kernel test
`storage::ntfs::tests::reads_images_made_by_mkntfs` reads them when the
STARSTRUCK_NTFS_IMAGES variable names OUTDIR.

The images cover the cluster and sector sizes Windows formats with, and a
directory big enough that its index is a B-tree several levels deep.
"""

import os
import subprocess
import sys
import tempfile

MIB = 1024 * 1024

# Names with spaces, mixed case, accents, Cyrillic, Greek, CJK and a long
# name, with sizes that are empty, resident in the MFT record, exactly one
# cluster, and stored over many clusters.
BASIC_FILES = [
    ("empty", 0),
    ("one.txt", 1),
    ("small resident.txt", 700),
    ("MixedCase.DAT", 4096),
    ("naïve café.bin", 5000),
    ("Привет мир.txt", 70_000),
    ("αβγ.log", 12_345),
    ("日本語のファイル.txt", 3_000),
    ("big.bin", 300_001),
    ("x" * 200 + ".txt", 42),
]

IMAGES = [
    # name, volume size, cluster size, sector size, files
    ("basic", 16 * MIB, 4096, 512, BASIC_FILES),
    ("cluster512", 16 * MIB, 512, 512, BASIC_FILES),
    ("cluster64k", 64 * MIB, 65536, 512, BASIC_FILES),
    ("sector4k", 16 * MIB, 4096, 4096, BASIC_FILES),
    # Enough files that the root index needs several levels of blocks.
    ("many", 32 * MIB, 4096, 512, [(f"file {i:04}.txt", i % 997) for i in range(1500)]),
]


def contents(name, size):
    """The bytes of a test file: a pattern seeded from its UTF-8 name."""
    seed = sum(name.encode()) % 251
    return bytes((seed + i * 7 + (i >> 8)) & 0xFF for i in range(size))


def run(*args):
    result = subprocess.run(args, capture_output=True, text=True, env=ENV)
    if result.returncode != 0:
        sys.exit(f"{args[0]} failed:\n{result.stdout}{result.stderr}")


ENV = dict(os.environ, LC_ALL="C.UTF-8")


def make_image(outdir, scratch, name, volume, cluster, sector, files):
    image = os.path.join(outdir, name + ".img")
    with open(image, "wb") as handle:
        handle.truncate(volume)
    run(
        "mkntfs", "--force", "--quick", "--quiet",
        "--cluster-size", str(cluster),
        "--sector-size", str(sector),
        "--label", name,
        image,
    )
    source = os.path.join(scratch, "data")
    for file_name, size in files:
        with open(source, "wb") as handle:
            handle.write(contents(file_name, size))
        run("ntfscp", "--force", "--quiet", image, source, "/" + file_name)
    with open(os.path.join(outdir, name + ".txt"), "w", encoding="utf-8") as handle:
        for file_name, size in files:
            handle.write(f"{size}\t{file_name}\n")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    with tempfile.TemporaryDirectory() as scratch:
        for name, volume, cluster, sector, files in IMAGES:
            make_image(outdir, scratch, name, volume, cluster, sector, files)
            print(f"{name}: {len(files)} files")


if __name__ == "__main__":
    main()
