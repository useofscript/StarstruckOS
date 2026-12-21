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

Three images need the ntfs-3g driver mounted through FUSE, which needs root:
the script uses `sudo -n` for them and skips them with a message when sudo
is not allowed. "fragmented" holds a file in hundreds of pieces, too many
for one MFT record, so NTFS keeps its map in several records tied together
by an attribute list. "compressed" holds files in a folder marked for
compression, which ntfs-3g compresses with LZNT1 the way Windows does.
"links" holds Windows symbolic links, a junction and a WSL link.
"""

import contextlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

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
    """The bytes of a test file: a pattern seeded from its UTF-8 name, or
    numbered lines of text (which compress well) when the name starts with
    "text"."""
    if name.startswith("text"):
        lines = []
        total = 0
        line = 0
        while total < size:
            piece = f"{line:05} StarstruckOS reads compressed NTFS files\n".encode()
            lines.append(piece)
            total += len(piece)
            line += 1
        return b"".join(lines)[:size]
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


def can_mount():
    return subprocess.run(["sudo", "-n", "true"], capture_output=True).returncode == 0


@contextlib.contextmanager
def mounted(image, mount, extra=""):
    """Mount `image` at `mount` with ntfs-3g, writable by this user, and
    unmount it (waiting for the driver to finish writing) afterwards."""
    os.makedirs(mount, exist_ok=True)
    # no_detach keeps the driver in the foreground, so waiting for it after
    # unmounting means its last writes have reached the image.
    options = f"uid={os.getuid()},gid={os.getgid()},umask=022,allow_other,no_detach{extra}"
    driver = subprocess.Popen(
        ["sudo", "-n", "ntfs-3g", "-o", options, image, mount],
        env=ENV,
        stdout=subprocess.DEVNULL,
    )
    for _ in range(100):
        if os.path.ismount(mount):
            break
        if driver.poll() is not None:
            sys.exit(f"ntfs-3g failed to mount {image}")
        time.sleep(0.1)
    else:
        sys.exit(f"ntfs-3g did not mount {image}")
    try:
        yield mount
    finally:
        subprocess.run(["sudo", "-n", "umount", mount], check=False)
        driver.wait()


def new_volume(outdir, name, size, cluster=4096):
    image = os.path.join(outdir, name + ".img")
    with open(image, "wb") as handle:
        handle.truncate(size)
    run("mkntfs", "--force", "--quick", "--quiet", "--cluster-size", str(cluster),
        "--label", name, image)
    return image


def write_manifest(outdir, name, files):
    with open(os.path.join(outdir, name + ".txt"), "w", encoding="utf-8") as handle:
        for file_name, size in files:
            handle.write(f"{size}\t{file_name}\n")


def make_fragmented(outdir, scratch):
    """A volume with files in hundreds of one-cluster pieces each.

    Write every other cluster of a file first, leaving holes, then fill
    the holes: the driver puts the later clusters after the earlier ones,
    so the file's clusters alternate between two places on the disk and
    each one is a piece of its own.
    """
    name = "fragmented"
    image = new_volume(outdir, name, 16 * MIB)
    pieces = 700
    big = [("fragmented a.bin", pieces * 4096 - 123), ("fragmented b.bin", pieces * 4096)]
    kept = [("small.txt", 10)] + big
    with mounted(image, os.path.join(scratch, "mnt")) as mount:
        with open(os.path.join(mount, "small.txt"), "wb") as handle:
            handle.write(contents("small.txt", 10))
        for file_name, size in big:
            data = contents(file_name, size)
            handle = os.open(os.path.join(mount, file_name), os.O_WRONLY | os.O_CREAT, 0o644)
            try:
                for first in (0, 1):
                    for piece in range(first, pieces, 2):
                        os.pwrite(handle, data[piece * 4096:(piece + 1) * 4096], piece * 4096)
                    os.fsync(handle)
            finally:
                os.close(handle)
    for file_name, _ in big:
        info = subprocess.run(
            ["ntfsinfo", "--force", "--file", "/" + file_name, image],
            capture_output=True, text=True, env=ENV,
        )
        if "$ATTRIBUTE_LIST" not in info.stdout:
            sys.exit(f"{name}: {file_name} has no attribute list:\n{info.stdout}{info.stderr}")
    write_manifest(outdir, name, kept)
    print(f"{name}: {len(kept)} files, two of them in {pieces} pieces each")


# Text that compresses, bytes that do not (stored whole), sizes that end
# inside a chunk and inside a compression unit, a file too small to leave
# the MFT record, and an empty one.
COMPRESSED_FILES = [
    ("text small.txt", 300),
    ("text one chunk.txt", 4096),
    ("text medium.txt", 70_001),
    ("text large.txt", 1_000_000),
    ("pattern.bin", 200_000),
    ("empty", 0),
]


def make_compressed(outdir, scratch):
    """A volume whose root is marked for compression, so ntfs-3g stores
    every new file in it LZNT1-compressed."""
    name = "compressed"
    image = new_volume(outdir, name, 16 * MIB)
    with mounted(image, os.path.join(scratch, "mnt"), ",compression") as mount:
        # Mark the root folder compressed (FILE_ATTRIBUTE_COMPRESSED).
        attrib = struct.unpack(">I", os.getxattr(mount, "system.ntfs_attrib_be"))[0]
        os.setxattr(mount, "system.ntfs_attrib_be", struct.pack(">I", attrib | 0x800))
        for file_name, size in COMPRESSED_FILES:
            with open(os.path.join(mount, file_name), "wb") as handle:
                handle.write(contents(file_name, size))
        for file_name, size in COMPRESSED_FILES:
            if file_name.startswith("text") and size > 8192:
                used = os.stat(os.path.join(mount, file_name)).st_blocks * 512
                if used >= size:
                    sys.exit(f"{name}: ntfs-3g did not compress {file_name}")
    write_manifest(outdir, name, COMPRESSED_FILES)
    print(f"{name}: {len(COMPRESSED_FILES)} files")


def reparse_value(tag, data):
    return struct.pack("<IHH", tag, len(data), 0) + data


def windows_link(target, relative=None):
    """A symbolic link's reparse data (`relative` given) or a junction's
    (`relative` None) to the Windows path `target`."""
    name = target.encode("utf-16-le")
    fields = struct.pack("<HHHH", 0, len(name), len(name), len(name))
    if relative is None:
        return reparse_value(0xA0000003, fields + name + name)
    flags = struct.pack("<I", 1 if relative else 0)
    return reparse_value(0xA000000C, fields + flags + name + name)


def wsl_link(target):
    return reparse_value(0xA000001D, struct.pack("<I", 2) + target.encode())


def make_links(outdir, scratch):
    """A volume with Windows symbolic links and junctions, written by
    ntfs-3g from raw reparse data (`system.ntfs_reparse_data`), the way
    Windows stores them. The manifest lists each link as
    "link<TAB>name<TAB>path it leads to"."""
    name = "links"
    image = new_volume(outdir, name, 8 * MIB)
    files = [("readme.txt", 5000)]
    links = [
        ("relative link", windows_link("docs\\readme.txt", relative=True), False,
         "docs/readme.txt"),
        ("absolute link", windows_link("\\??\\C:\\docs\\sub\\deep.txt", relative=False),
         False, "docs/sub/deep.txt"),
        ("junction", windows_link("\\??\\D:\\docs"), True, "docs"),
        ("wsl link", wsl_link("docs/sub/deep.txt"), False, "docs/sub/deep.txt"),
    ]
    with mounted(image, os.path.join(scratch, "mnt")) as mount:
        for file_name, size in files:
            with open(os.path.join(mount, file_name), "wb") as handle:
                handle.write(contents(file_name, size))
        os.makedirs(os.path.join(mount, "docs", "sub"))
        with open(os.path.join(mount, "docs", "readme.txt"), "wb") as handle:
            handle.write(contents("readme.txt", 5000))
        with open(os.path.join(mount, "docs", "sub", "deep.txt"), "wb") as handle:
            handle.write(contents("deep.txt", 70_000))
        for link_name, value, is_dir, _ in links:
            path = os.path.join(mount, link_name)
            if is_dir:
                os.mkdir(path)
            else:
                open(path, "wb").close()
            os.setxattr(path, "system.ntfs_reparse_data", value)
    write_manifest(outdir, name, files)
    with open(os.path.join(outdir, name + ".txt"), "a", encoding="utf-8") as handle:
        for link_name, _, _, leads in links:
            handle.write(f"link\t{link_name}\t{leads}\n")
    print(f"{name}: {len(links)} links")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    with tempfile.TemporaryDirectory() as scratch:
        for name, volume, cluster, sector, files in IMAGES:
            make_image(outdir, scratch, name, volume, cluster, sector, files)
            print(f"{name}: {len(files)} files")
        if can_mount():
            make_fragmented(outdir, scratch)
            make_compressed(outdir, scratch)
            make_links(outdir, scratch)
        else:
            print("fragmented, compressed, links: skipped, need sudo to mount with ntfs-3g")
        shutil.rmtree(os.path.join(scratch, "mnt"), ignore_errors=True)


if __name__ == "__main__":
    main()
