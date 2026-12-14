# Storage and Persistent Filesystem Architecture

## Purpose

The desktop currently uses a bounded, kernel-owned RAM filesystem. Its contents are lost on reboot. This document defines the next storage milestone without introducing unsafe disk access or pretending persistence already exists.

## Design constraints

- Keep device I/O behind a small block-device interface. The VFS must not issue port I/O, PCI configuration cycles, or controller commands.
- Use fixed-width sector addressing and explicit device capacity. Reject overflow and every request outside the device's reported bounds.
- Keep kernel allocations bounded. A request must not allocate memory based on an unchecked device-provided length.
- Separate device discovery, block transport, filesystem parsing, and VFS namespace integration.
- Treat removable or untrusted media as untrusted input. Validate every on-disk offset, length, count, and chain before reading or modifying data.
- Never probe or write the host machine's physical disks during development. Storage tests use host-side memory-backed devices and disposable QEMU disk images only.
- Do not make persistent writes part of boot-critical initialization. A missing or damaged data disk must not prevent the desktop from starting.

## Layering

1. **Block device contract** — device capacity in logical sectors, logical sector size, read/write operations, and explicit error results. The initial contract is synchronous and single-request; concurrency and DMA are deferred.
2. **Transport driver** — discovers and initializes a supported virtual block device. The first emulator target should be a documented QEMU virtual device, not a broad collection of legacy controllers.
3. **Partition discovery** — read-only parsing first. Validate the MBR/GPT signature, partition bounds, arithmetic overflow, and supported partition types before exposing a partition as a block-device slice.
4. **Filesystem driver** — begin with a widely interoperable, read-only format implementation and host tests against generated disk images. Add writes only after mount, bounds, and corruption tests are comprehensive.
5. **VFS adapter** — expose mounted files through the existing path interface while preserving the RAM-backed root and built-in recovery paths. Persistent storage must not silently replace the known-good in-memory system namespace.

## Implementation sequence

### Phase A: testable block I/O

- Add a transport-neutral block-device descriptor and bounded read/write API.
- Add a memory-backed test device with configurable sector size and capacity.
- Test zero-length requests, first and last valid sectors, out-of-range requests, arithmetic overflow, null buffers, unsupported sector sizes, and injected I/O failures.
- Keep this phase independent of hardware and do not wire it into the live desktop.

### Phase B: virtual device discovery

- Add bounded PCI configuration-space enumeration and identify only the selected QEMU virtual block-device class.
- Add a minimal transport driver with explicit feature negotiation, queue bounds, request timeouts, and reset/error handling.
- Use QEMU disposable images for integration tests. Do not enable arbitrary DMA until the memory and IOMMU assumptions are documented and validated.

### Phase C: safe volume access

Status: read-only partition discovery is implemented in `rust/kernel/src/storage/partition.rs` and host-tested. It reads only through the block-device contract, uses fixed stack buffers, and accepts 512-byte blocks only. It parses up to four MBR primary partitions (extended partitions and hybrid MBRs are refused) and GPT through the primary header and entry array, with both CRC32 checksums, the usable range, the entry-array bounds (at most 128 entries of 128, 256 or 512 bytes) and partition overlap checked. At most 16 used partitions are accepted. `check_gpt_backup` separately reads the backup GPT header (at the primary header's alternate LBA) and the backup entry array, and checks that both are valid, both arrays match the shared checksum, and the backup names the same disk GUID, usable range and entry-array shape as the primary. It only reports: it never writes and never repairs either copy, and a bad backup does not stop the primary table from being used. Repairing a GPT from its other copy is a destructive operation and waits for a reviewed, authorized recovery path. `PartitionDevice` exposes one validated partition as a read-only block device with partition-relative block numbers. At boot, the kernel scans the read-only QEMU scratch disk with it (`starstruck_rust_virtio_blk_partition_scan`), which reads only and never writes; `make test-uefi` builds that disk's GPT with `sfdisk`, so the parser is checked against an independent tool.

Filesystem formats (decided Dec 14, 2026, with the project owner): FAT is read first, then ext2, both read-only. FAT is what UEFI system partitions and removable media use, so every other OS can make test disks for it. ext2 follows so the kernel also reads a Unix-style layout. Writes to either format stay out of scope until Phase D's crash-consistency work: neither format has a journal, so any write path needs reviewed ordering and recovery first.

Every format implements one read-only interface, `storage::fs::FileSystem`: a root node, resumable directory listings (`read_dir` with a `DirCursor`), offset reads into a caller's buffer, and path lookup with a bounded depth (`MAX_PATH_DEPTH`) that refuses `..`. Names are at most 255 bytes, and nothing in the interface allocates, so new formats can be added behind it without changing callers.

Status: `storage/fat.rs` reads FAT12, FAT16 and FAT32 through that interface. It picks the type from the cluster count, as the FAT specification requires, accepts only 512-byte sectors, and checks the boot sector against the device size: cluster size, reserved and FAT counts, a FAT large enough for every cluster, the FAT32 root cluster and version, and the active FAT when mirroring is off. Every cluster number is range-checked, chain walks are bounded by the cluster count (a looping directory chain is reported as corruption instead of hanging), and a file whose chain ends before its size is refused. Long (VFAT) names are decoded from UTF-16 only when their checksum matches the short entry; otherwise the 8.3 name is used, with non-ASCII bytes shown as `?`. Name lookup ignores ASCII case. Host tests build FAT12/16/32 images by hand, including fragmented files, multi-cluster directories, broken chains and malformed boot sectors, and the reader was also checked locally against `mkfs.fat` and `mtools` images. At boot, `starstruck_rust_virtio_blk_file_read` (with `STARSTRUCK_FS_KIND_FAT`) finds the first FAT partition on a virtio-blk disk and reads the start of one file: `make test-uefi` formats the read-only scratch disk's second GPT partition as FAT12 with `mkfs.vfat`, copies `/STARSTRUCK/HELLO.TXT` onto it with `mtools` (the folder name needs a long name), and checks that the kernel reads the file's marker in QEMU and that the image is unchanged afterwards. Partitions that are not FAT, or use an unsupported variant such as exFAT, are skipped; a damaged FAT volume stops the search with an error instead of being skipped. This is QEMU only; no real disk has been read. Cross-linked clusters (two files sharing one) are not detected; that is a repair-tool check.

Status: `storage/ext2.rs` reads ext2, and ext3 volumes whose journal is clean, through the same interface. It supports 1, 2 and 4 KiB blocks, revision 0 and 1 superblocks, inode sizes from 128 bytes up to the block size, typed and untyped directory entries, `flex_bg`, sizes above 4 GiB (`large_file`), and hashed directories, which it reads linearly. File data is found through the classic block map (direct, single, double and triple indirect), and zero pointers read as holes. Extents, 64-bit block numbers, `meta_bg`, compression, inline data and a journal that needs recovery are refused as unsupported, so ext4 volumes made with default options do not mount. Only regular files and directories are listed; symbolic links, devices, pipes and sockets are skipped, so a path through a symlink is not found. Names are compared exactly, as ext2 stores them. The superblock is checked against the device size, every block and inode number is range-checked, and each directory entry must stay inside its block and its directory and be at least eight bytes, so a listing always ends. Host tests build ext2 images by hand (each block size, every indirection level, holes, damaged superblocks, directories and pointers), and the reader was also checked locally against `mkfs.ext2`, `mkfs.ext3` and `mkfs.ext4` images, including a two-group volume, a 5 MB file and a sparse file past 64 MiB. At boot, the same `starstruck_rust_virtio_blk_file_read` call with `STARSTRUCK_FS_KIND_EXT2` finds the first ext2 partition and reads the start of one file: `make test-uefi` builds a small ext2 volume with `mkfs.ext2 -d` (1 KiB blocks, 256-byte inodes, the `filetype`, `dir_index` and `large_file` features), copies it into the read-only scratch disk's third GPT partition, and checks that the kernel reads `/starstruck/hello.txt` and its marker in QEMU and that the image is unchanged afterwards. As with FAT, other formats and unsupported variants are skipped and a damaged ext2 volume stops the search. This is QEMU only; no real disk has been read. Block and inode bitmaps are not read; checking them against what files use is a repair-tool check.

Status: `storage/exfat.rs` reads exFAT (file system revision 1.x) through the same interface, following Microsoft's exFAT specification. exFAT is what most large USB sticks and SD cards use. It supports 512 to 4096-byte sectors (on a 512-byte block device) and clusters up to 32 MiB. Mounting checks the main boot region's checksum, the boot sector against the device size (volume length, FAT and cluster-heap placement, a FAT large enough for every cluster, the root cluster, the active FAT), and requires the root directory to hold an allocation bitmap of the right size and an up-case table whose checksum matches. Files and directories are read through FAT chains, or as one contiguous run when their stream says `NoFatChain`; every cluster number is range-checked, and every chain is followed only as far as its stored length, so a looping chain cannot hang a read. The root directory's chain is walked at mount and a loop there is corruption. Every directory is at most 256 MiB, a whole number of clusters, and each file's entry set must have a stream extension and name entries in order and a matching set checksum; a set cut off by the end of its directory, an orphaned secondary entry or a deleted entry inside a set is corruption, unknown critical entries are refused as unsupported, and benign ones (volume GUID, vendor extensions) are skipped. Bytes past a file's valid data length read as zeros. Names are UTF-16 and are returned as UTF-8 (unpaired surrogates become `?`); a name longer than 255 bytes in UTF-8 cannot be carried by the interface and is skipped, and names containing `/` or NUL, or equal to `.` or `..`, are corruption. Lookup ignores case through the volume's own up-case table for the first 0x500 code points (Latin, Greek, Cyrillic); other characters must match exactly. The name hash is not checked, and the allocation bitmap's contents are not read; comparing them with what files use is a repair-tool check. The dirty flag is reported (`is_dirty`) but does not stop reading. The backup boot region is not used. Host tests build exFAT images by hand (512-byte and 4 KiB sectors, cluster sizes from 512 bytes to 32 KiB, fragmented and contiguous files and directories, sets that cross cluster boundaries, long and non-ASCII names, data past the valid length, damaged boot sectors, checksums, metadata, chains, streams and entry sets). Those images were checked locally with `fsck.exfat`, which reported them clean, and empty volumes made by `mkfs.exfat` (cluster sizes 512 bytes to 1 MiB, with a label, and with `--pack-bitmap`) were mounted and their up-case tables read. The kernel does not look for exFAT partitions at boot yet, and no QEMU test reads one; that is a follow-up.


- Parse partition tables read-only and expose only validated partition slices.
- Implement read-only filesystem mounting and directory/file reads.
- Add malformed-image, truncated-image, integer-overflow, cyclic-chain, and out-of-volume tests.

### Phase D: controlled persistence

- Add write support with flush semantics, metadata ordering, and crash-consistency tests.
  - Design: `docs/architecture/storage-write-safety.md` sets the write ordering, crash invariants and tests for FAT writes.
  - Status: `BlockDevice::flush` is in the block contract (refused by default with `FlushUnsupported`), the virtio-blk driver negotiates `VIRTIO_BLK_F_FLUSH` and implements it, and the boot test flushes the writable scratch disk in QEMU. `storage/crash.rs` records writes and flushes in host tests and rebuilds every image a crash could leave. `FatFileSystem` can now be opened for changes on FAT16 and FAT32 (`begin_writes`): it refuses FAT12, FAT32 with mirroring off, a device that cannot flush, a volume not marked clean or marked with an I/O error, and FAT copies that differ, all before writing anything. It then sets the FSInfo hints to unknown, marks the volume dirty and flushes. `allocate_chain` links the lowest free clusters into a chain in every FAT copy and `free_chain` frees one after walking it to its end; both flush, and `end_writes` flushes and marks the volume clean. Host tests check every crash point and reordering of an allocation that crosses a FAT sector and a free: the visible file stays intact, and a volume that reads as clean always has matching FAT copies. `replace_file` replaces an existing file's contents: it writes the new data to a new chain and flushes, rewrites the one directory-entry sector that points at it (the commit point) and flushes, then frees the old chain. Host tests check every crash point of a replacement: the file always reads as its old or its new contents and other files are untouched. Creating and deleting files is not implemented yet, and nothing at boot writes files.
- Add an explicit user-data volume and mount policy.
- Keep system files and recovery metadata separate from user-writable data.
- Add atomic replacement or journaling before allowing ordinary application writes.

## Non-goals for the first storage milestone

- No direct access to host physical disks.
- No custom filesystem format.
- No disk writes from the bootloader.
- No swap, encryption, permissions, symlinks, or concurrent filesystem mutation.
- No claim of persistent user files until the full write path and reboot-persistence test pass.

## Acceptance criteria

The first block-I/O phase is complete when host tests prove the block contract's bounds and failure behavior, the kernel build remains freestanding, and existing desktop/VFS tests remain unchanged and green. Hardware support is a later phase and must be validated with disposable QEMU images before any desktop mount is enabled.
