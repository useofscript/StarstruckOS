# Storage write safety (design)

Status: design. Steps 1 to 5 of the planned pull requests are implemented: flush with the crash-test device, FAT cluster allocation with the volume state (`begin_writes`, `allocate_chain`, `free_chain`, `end_writes` in `storage/fat.rs`), replacing an existing file's contents (`replace_file`), creating a file (`create_file`, with long names written as VFAT entries before the short entry), deleting a file (`delete_file`), creating an empty directory (`create_dir`, its cluster with `.` and `..` written and flushed before the commit sector), and deleting an empty directory (`delete_dir`, same ordering, refused with `NotEmpty` while it still shows entries). At boot in QEMU the kernel now creates `/STARSTRUCK/BOOT.TXT` on the FAT16 partition of the writable scratch image (`starstruck_rust_virtio_blk_file_write`), and `make test-uefi` checks it afterwards with `fsck.fat -n` and `mtype`. The file holds a boot count: `make test-uefi` boots a second time on the same image, the kernel reads count 1 from the first boot and replaces the file with count 2, and the host checks the volume and the file again. It sets the rules that the first filesystem write path must meet before it is merged. The read-only FAT and ext2 readers are described in `storage.md`.

## Goal

Let the kernel create, replace and delete files on a FAT volume so that a crash or power cut at any moment leaves the volume readable, with each file showing either its old contents or its new contents, never a mix and never another file's data.

FAT comes first because it is the first read-only format and because it has no journal, which makes write ordering the only protection. ext2 follows the same rules later (see "ext2" below).

## Assumptions

- A single 512-byte sector write is atomic: after a crash the sector holds either its old or its new bytes. Writes larger than one sector are not atomic and may land partly.
- The device may reorder writes that are not separated by a flush. A flush returns only after every earlier write is durable.
- Only one writer touches a volume at a time. Concurrent mutation is out of scope.
- Development writes go only to disposable QEMU images and host test buffers. No write path may target a host disk.

## Invariants after any crash

1. Every directory entry that a reader can see points to a cluster chain that is valid (in range, no loops, ends with an end-of-chain mark) and long enough for the entry's size.
2. No cluster belongs to two chains (no cross-links).
3. A file being replaced shows either the complete old contents or the complete new contents.
4. A file being created is either absent or complete. A file being deleted is either present and intact or absent.
5. The only damage a crash may leave is leaked clusters: clusters marked in use that no directory entry reaches. A check can find and free them later; leaks never corrupt data a reader can see.
6. All FAT copies agree on every cluster a visible directory entry reaches.

## Block contract change

`BlockDevice` gains `flush()`. Every write path calls it at each ordering point below. A device that cannot flush (and is not known to be write-through) is refused for writes with a clear error, so ordering is never silently lost. The virtio-blk driver negotiates `VIRTIO_BLK_F_FLUSH` and issues a flush request; if the device does not offer it, writes stay limited to the disposable scratch image test.

## Write ordering

Every multi-step change uses shadow writing: new data goes to free clusters, a single directory-entry sector write is the commit point, and old clusters are freed only after that commit is durable.

Replace the contents of an existing file:

1. Pick free clusters for the new data. Write the data into them. Flush.
2. Link the new chain in the FAT: write the entries in the active FAT, then in each mirror. Flush.
3. Commit: rewrite the file's 32-byte directory entry (first cluster, size, modified time) in one sector write. Flush.
4. Free the old chain in every FAT copy. Flush.

A crash before step 3 leaks the new chain and leaves the old file intact. A crash after step 3 leaks the old chain and leaves the new file intact.

Create a file:

1. If the directory has no free slots, allocate one cluster, zero it, flush, link it to the end of the directory chain in every FAT copy, flush.
2. Write the file data and its chain as in steps 1-2 above.
3. Write long-name entries first and the short entry last. The short entry is the commit point. A reader ignores long-name entries that are not followed by a matching short entry (the current reader already checks the checksum), so a crash before the short entry leaves only an orphan long name, which is invisible.
4. If the entries span two sectors, write the sector without the short entry first, flush, then the sector with it.

Delete a file:

1. Commit: mark the short entry deleted (`0xE5`) and then its long-name entries. Flush.
2. Free the chain in every FAT copy. Flush.

## Volume state

- FAT16 and FAT32 keep a "clean shutdown" bit in FAT entry 1. The writer clears it (marks the volume dirty) and flushes before its first change after mounting, and sets it again on a clean unmount.
- A volume mounted while dirty is opened read-only and reported, until a check has run. A crash therefore never leads straight into more writes.
- FAT12 has no such bit. FAT12 writes are allowed only on test images until an in-volume marker is designed.
- The FAT32 FSInfo free-cluster count and next-free hint are only hints. The writer sets them to "unknown" (`0xFFFFFFFF`) before its first change and never trusts them for allocation.

## Bounds

- Free-cluster search is bounded by the volume's cluster count and stops at the first fit.
- One operation writes at most a caller-sized buffer; no write allocates memory based on an on-disk value.
- Every cluster, sector and directory offset is range-checked before it is written, using the same checks as the reader.
- The writer refuses a volume the reader would refuse, and refuses one whose FAT copies disagree.

## Policy and authorization

- Volumes mount read-only by default. Read-write needs an explicit mount policy, and system and recovery volumes stay separate from user-writable data (Phase D in `storage.md`).
- The boot test writes only to the disposable writable scratch image, which already carries a signature the kernel checks before any write.
- The leaked-cluster check reports first. Freeing leaked clusters is a repair: it needs authorization, it is logged, and it keeps a record of the clusters it changed so the repair can be undone. No AI-generated plan runs it directly. One exception, decided Dec 21, 2026: the user data disk (see "User data store"), whose only writer is the store, is recovered automatically at desktop start, because there a dirty volume can only mean a cut-off save, and the recovery never changes what a reader sees (it frees only clusters no entry reaches and copies the FAT in use to its mirrors). The kernel logs what it freed and fixed. Every other volume keeps the rule above.

## Tests

- Crash injection on the host: a recording block device captures every write and flush. For each prefix of the recorded writes, and for each reordering of writes between two flushes, the test rebuilds the image, mounts it with the reader and checks every invariant above, including that the file shows old or new contents.
- Damaged-input tests: the writer refuses volumes with bad chains, disagreeing FAT copies or a dirty bit.
- Tool cross-check on the host: volumes written by the writer pass `fsck.fat -n`, and `mtools` reads the files back.
- QEMU: the kernel writes a file on the writable scratch image at boot; the host checks the result with `fsck.fat -n` and `mtools`, and checks that the read-only image is unchanged.
- Reboot persistence (roadmap exit criterion): a second boot reads the file the first boot wrote.

## ext2

ext2 writes follow the same shape, in ext2 terms: mark new blocks in the block bitmap and group counts (flushed), write data into them, then point the inode at them, then commit by writing the directory entry; free old blocks last. Marking the blocks before or after writing their data is equally safe, because nothing points at them until the commit; a crash in between only leaks blocks, which `e2fsck` gives back. The superblock state field plays the role of the dirty bit. ext2 writes start only after FAT writes pass every test above (they now do).

Done so far (`storage/ext2.rs`, host-tested):

- `begin_writes` and `end_writes`: the superblock state is set to "not clean" and flushed before the first change, and back to "clean" only after every change is flushed. A volume that is not clean or has recorded errors is refused (`NeedsCheck`), as is a device that cannot flush.
- Writes are refused (`Unsupported`) on a volume with a journal (ext3), because writing around the journal is not something this driver should do, and on any read-only-compatible feature other than `sparse_super` and `large_file`, such as group descriptor checksums, which the driver does not keep up to date.
- `allocate_blocks`, `free_blocks`, `allocate_inode` and `free_inode` use the bitmaps and keep each group's free counts (and directory count) and the superblock totals in step. Allocation takes the lowest free items and checks every count it will change against the bitmaps before writing anything, so a damaged count is refused with nothing written. Reserved inodes (below `s_first_ino`) are never handed out. Freeing checks that each item is inside the volume and in use first.
- Crash-injection test: across every crash state, a volume whose superblock says "clean" always has free counts that match its bitmaps.
- Cross-check (local, Dec 14, 2026): on `mkfs.ext2` images with 1 KiB blocks in four groups and with 4 KiB blocks, allocating 3,000 blocks, 20 inodes and freeing them all gives back the image byte for byte; after allocating without freeing, `e2fsck -fn` reports only the allocated blocks and inode as unused (nothing points at them yet) and no wrong free counts. Group 1's backup superblock and tables were skipped correctly.
- `create_file(path, data)`: makes a new regular file (mode `rw-r--r--`, owner root, one link, times 0 because the kernel has no clock yet). Every check comes first: parent exists and is a directory the driver can change, the name is free (case-sensitive; any bytes but `/` and NUL, up to 255), and there are enough free blocks (data, indirect blocks, and a new directory block when needed) and a free inode. Then: data blocks are marked and written, zero-padded to the block end, with indirect blocks zeroed before use (flushed); the inode is written in full (flushed); and the directory entry is the commit (flushed). The commit is one small write inside one sector: the inode number of an entry written earlier, or the shortened record length of the entry whose spare room holds the new one (written and flushed first, so it stays hidden until the commit). When the directory has no room, it first gets a block holding only an unused entry (flushed), then its size and block map grow in one inode sector (flushed), then the commit. A hashed (htree) directory has its index flag cleared before the first entry change, because entries are added linearly; the linear entries stay valid and `e2fsck -D` can rebuild the index. Files of 2 GiB or more need `large_file`; anything too big for the block map or the 32-bit sector count is refused.
- Create crash test: across every crash state, with the entry splitting an existing one and with the directory growing first, the new file is either absent or complete and existing files read unchanged. The other possible damage is leaked blocks, an inode no entry names (which `e2fsck` offers to move to `lost+found`), or an empty extra directory block.
- Create cross-check (local, Dec 14, 2026): on `mkfs.ext2` images with 1 KiB blocks (four groups, 256-byte inodes) and 4 KiB blocks, files of 0 bytes, 12 blocks exactly, 70 KB, and 300 KiB (double indirect with 1 KiB blocks), one in a subfolder and one with a non-ASCII name; 700 files in one folder so it grows past 12 blocks into its indirect block; and 51 files in a hashed folder made by `e2fsck -D`. `e2fsck -fn` found nothing to fix in any of them, and `debugfs` read back every file byte for byte.

- `delete_file(path)`: the commit is one small write to the directory, flushed: the entry before it in the same block takes over its room (its 2-byte record length grows), or, for the first entry of a block, its inode number becomes 0. The removed name is then wiped from the block. A file with other hard links only loses one from its link count. Otherwise its inode is erased (flushed) and only then are its blocks and inode freed (flushed). The data blocks are freed, not overwritten. Before anything is written, the whole block map is walked: every block must be inside the volume, marked in use, and outside the superblock, the group descriptors and their reserved growth blocks, and its group's bitmaps and inode table (the same check Linux's ext2 makes when freeing), and the count must match the inode's own block count. Symbolic links and other special files, immutable or append-only files, and files with an extended attribute block are refused unchanged.
- `replace_file(path, data)`: the new contents get a new inode and new blocks, built as `create_file` builds them, keeping the old file's permissions, owner, times and plain attribute flags. The commit is the 4-byte inode number in the directory entry (flushed). Then the old inode loses this name exactly as in `delete_file`. Room for the whole new file is needed next to the old one, and the old file is checked as for a deletion, before anything is written. A hard-linked file keeps its old contents under its other names, as after a rename over it. The file's number changes, as on FAT.
- Freeing a file's blocks reads its indirect blocks a sector at a time and changes each group's free count once per run of blocks, so a large deletion does not rewrite the same bitmap sector for every block.
- Delete and replace crash tests: across every crash state, a deleted file is whole or gone, and a replaced file has its complete old or complete new contents (with the entry merging into the one before it and with the entry first in its block). Other files read unchanged. The only other damage is leaked blocks or an inode no entry names.
- Delete and replace cross-check (local, Dec 14, 2026): on `mkfs.ext2 -d` images with 1 KiB and 4 KiB blocks, deleting an empty file, a small one, a 300 KiB double-indirect one and one of two hard links; replacing files with bigger (400 KiB), smaller and same-size contents, including a `0600` file owned by user 1000; and deleting and replacing 40 of 60 files in a folder that `e2fsck -D` had indexed, then creating one more there. `e2fsck -fn` found nothing to fix on either image, `debugfs` read back every file byte for byte, the remaining hard link still had its contents with a link count of 1, and the replaced `0600` file kept its mode and owner.

- `create_dir(path)`: the new folder's one block is marked and written with its `.` and `..` entries (zeroed past them), and its inode allocated with its group's directory count raised (flushed). Then its inode is written (mode `rwxr-xr-x`, two links) and the parent's link count rises by one for the new `..` (flushed). The parent's entry, typed as a directory, is the commit point (flushed), placed exactly as for a new file. The parent's count rises before the commit, so a crash leaves it one too high, never too low. A parent with 31,998 subfolders (the ext2 link limit) is full.
- `delete_dir(path)`: refused with `NotEmpty` while any entry but `.` and `..` is in use, and as damaged if `.` or `..` is missing or names the wrong folder or the folder does not have exactly two links. Its block map is walked as for a file. The commit is removing its entry from the parent, exactly as for a file (flushed). Then the parent's link count drops by one, the folder's inode is erased (flushed), and its blocks and inode are freed and its group's directory count lowered (flushed). Immutable or append-only folders and folders with an extended attribute block are refused.
- Folder crash tests: across every crash state of creating a folder (with room in the parent's block and with the parent growing by a block) and of deleting one, the folder is there and empty or gone, other files read unchanged, and the parent's link count is never lower than its subfolders need. The only other damage is a leaked block or inode, or a count one too high.
- Folder cross-check (local, Dec 14, 2026): on `mkfs.ext2 -d` images with 1 KiB and 4 KiB blocks, creating three nested folders with a file inside, deleting a folder that came with the image, creating 30 folders in a folder that `e2fsck -D` had indexed and deleting 10 of them, filling a new folder with 40 long-named files so it spans several blocks, emptying it and deleting it, and swapping one subfolder for another. `e2fsck -fn` found nothing to fix on either image, and `debugfs` showed the expected folders and read the file back byte for byte.

Not done yet: writing to ext2 at boot.

## User data store

The desktop's saved state (files, notes and settings) is one file, `/STARSTRUCK/USERDATA.BIN`, on the FAT16 or FAT32 volume of a disk marked for user data (`storage/user_data.rs`). Every save replaces the whole file with `replace_file`, so the rules above give it one commit point: after a crash the file holds the complete previous save or the complete new one. The first save makes `/STARSTRUCK` (with `create_dir`) if needed and then the file (with `create_file`); a crash there leaves nothing saved or the complete save. Crash tests cover both cases at every crash point. A volume left dirty by a crash keeps its last save readable and refuses further saves (`NeedsCheck`), as "Volume state" requires, until it is recovered.

Recovery (`FatFileSystem::recover`, run on the user data disk by `recover_user_data` at every desktop start) brings such a volume back. By the invariants above, the only damage a cut-off change leaves is leaked clusters and FAT mirrors that lag behind the copy in use. Recovery first walks every folder from the root with the copy in use and marks each cluster a file or folder reaches in a bitmap the caller lends (one bit per cluster); a cross-link, a broken or too-short chain, folders nested deeper than 16, or a recorded I/O error refuse the volume with nothing written. Then, one FAT sector at a time, it frees every cluster in use that is not reached (bad-cluster marks stay), writes the result to each copy that differs, flushes, and only then sets the clean bit and flushes again. It never changes an entry a reader follows, so the saved file reads exactly as before, and a crash during recovery leaves the volume dirty, so it simply runs again. A clean volume with matching copies is left alone. Crash tests: every crash state of a first and of a later save recovers to the old or the new save, with no leak left (a forced second recovery frees nothing) and a working next save; and recovery cut off at every point, from several cut-off saves, still reads the old or new save and recovers. `make test-uefi` damages a saved disk on the host (dirty bit, a leaked cluster, a lagging mirror), and the next boot must repair it, load the same save byte for byte, keep saving on, and leave a volume `fsck.fat -n` finds clean.

## Planned pull requests

1. `flush()` in the block contract, a recording crash-test device, and `VIRTIO_BLK_F_FLUSH` support in the virtio-blk driver.
2. FAT allocation and chain writing with mirror updates, plus the dirty bit and FSInfo handling, with host tests.
3. Replace, create and delete with the ordering above, with crash-injection and `fsck.fat` tests. Replace, create (8.3 and long names), delete, and creating and deleting empty directories are done.
4. Write a file at boot in QEMU on the writable scratch image. Done (QEMU only).
5. Reboot persistence test. Done (QEMU only).
6. ext2: volume state and block and inode allocation. Done (host tests and `e2fsck` cross-check).
7. ext2: create files. Done (host tests, crash test and `e2fsck` cross-check).
8. ext2: replace and delete files. Done (host tests, crash tests and `e2fsck` cross-check).
9. ext2: create and delete empty folders. Done (host tests, crash tests and `e2fsck` cross-check). Next: write a file to ext2 at boot in QEMU on the writable scratch image, as step 4 did for FAT.
