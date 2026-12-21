//! Read-only filesystem interface shared by the on-disk format readers.
//!
//! Each format (FAT, exFAT, ext2, ext4 and NTFS today) implements [`FileSystem`] on top of a
//! [`BlockDevice`](super::BlockDevice). The interface is allocation-free:
//! directory entries carry a fixed-size name buffer, listings resume from a
//! [`DirCursor`], and file reads copy into a caller-owned slice. Nothing here
//! writes to a device.

use super::block::BlockError;

/// Longest entry name, in bytes, that a [`DirEntry`] holds.
pub const MAX_NAME_LEN: usize = 255;

/// Most path components [`FileSystem::lookup`] follows.
pub const MAX_PATH_DEPTH: usize = 32;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum NodeKind {
    File,
    Directory,
}

/// A file or directory, as the format that produced it identifies it.
///
/// `id` is format specific (a FAT first cluster, for example) and only
/// meaningful to the filesystem it came from.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Node {
    pub kind: NodeKind,
    /// File size in bytes; 0 for directories.
    pub size: u64,
    pub id: u64,
}

/// One directory entry: a node and its name.
///
/// Names are UTF-8 where the format stores Unicode names. Bytes a format
/// cannot represent are replaced with `?`.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct DirEntry {
    node: Node,
    name: [u8; MAX_NAME_LEN],
    name_len: u8,
}

impl DirEntry {
    /// `None` when `name` is empty or longer than [`MAX_NAME_LEN`].
    pub fn new(node: Node, name: &[u8]) -> Option<Self> {
        if name.is_empty() || name.len() > MAX_NAME_LEN {
            return None;
        }
        let mut entry = Self {
            node,
            name: [0; MAX_NAME_LEN],
            name_len: name.len() as u8,
        };
        entry.name[..name.len()].copy_from_slice(name);
        Some(entry)
    }

    pub const fn node(&self) -> Node {
        self.node
    }

    pub fn name(&self) -> &[u8] {
        &self.name[..self.name_len as usize]
    }
}

/// Where a directory listing continues. Start from `DirCursor::default()`.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct DirCursor {
    /// Format-defined position, such as an entry slot.
    pub(crate) position: u64,
    /// Format-defined shortcut to `position`, such as the current cluster.
    pub(crate) hint: u64,
}

/// Why a filesystem operation failed.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum FsError {
    /// Reading from the device failed.
    Io(BlockError),
    /// The device does not hold this format.
    NotThisFormat,
    /// The format is recognised but uses a feature this reader does not
    /// support.
    Unsupported,
    /// On-disk structures are inconsistent or point outside the volume.
    Corrupt,
    NotFound,
    NotADirectory,
    NotAFile,
    /// A path component is too long or is `..`.
    InvalidPath,
    /// The path has more than [`MAX_PATH_DEPTH`] components.
    PathTooDeep,
    /// A change was attempted on a volume that is not open for writes.
    ReadOnly,
    /// The volume was not unmounted cleanly, reports an I/O error, or its
    /// copies of a structure disagree; it stays read-only until checked.
    NeedsCheck,
    /// Not enough free space for the change.
    NoSpace,
    /// Something with that name already exists.
    AlreadyExists,
    /// A directory that still holds entries cannot be removed.
    NotEmpty,
}

impl From<BlockError> for FsError {
    fn from(error: BlockError) -> Self {
        Self::Io(error)
    }
}

/// A mounted, read-only filesystem.
pub trait FileSystem {
    /// The root directory.
    fn root(&self) -> Node;

    /// The next entry of `dir` after `cursor`, advancing `cursor`, or `None`
    /// at the end. `.` and `..` are never returned.
    fn read_dir(&mut self, dir: &Node, cursor: &mut DirCursor)
    -> Result<Option<DirEntry>, FsError>;

    /// Copy bytes of `file` starting at `offset` into `buffer`. Returns how
    /// many were copied: fewer than `buffer.len()` only at the end of the
    /// file, and 0 at or past it.
    fn read(&mut self, file: &Node, offset: u64, buffer: &mut [u8]) -> Result<usize, FsError>;

    /// Whether a stored name matches a name being looked up. Exact by
    /// default; formats with case-insensitive names override it.
    fn name_matches(&self, stored: &[u8], wanted: &[u8]) -> bool {
        stored == wanted
    }

    /// Find a node by `/`-separated path from the root. Empty components and
    /// `.` are ignored; `..` is refused.
    fn lookup(&mut self, path: &[u8]) -> Result<Node, FsError> {
        let mut node = self.root();
        let mut depth = 0;
        for part in path.split(|&byte| byte == b'/') {
            if part.is_empty() || part == b"." {
                continue;
            }
            if part == b".." || part.len() > MAX_NAME_LEN {
                return Err(FsError::InvalidPath);
            }
            depth += 1;
            if depth > MAX_PATH_DEPTH {
                return Err(FsError::PathTooDeep);
            }
            if node.kind != NodeKind::Directory {
                return Err(FsError::NotADirectory);
            }
            node = find_entry(self, &node, part)?;
        }
        Ok(node)
    }
}

/// Split a path into its parent directory and last component.
pub(crate) fn split_path(path: &[u8]) -> Result<(&[u8], &[u8]), FsError> {
    let end = path
        .iter()
        .rposition(|&byte| byte != b'/')
        .map_or(0, |i| i + 1);
    let trimmed = &path[..end];
    let (parent, name) = match trimmed.iter().rposition(|&byte| byte == b'/') {
        Some(slash) => (&trimmed[..slash], &trimmed[slash + 1..]),
        None => (&trimmed[..0], trimmed),
    };
    if name.is_empty() || name == b"." || name == b".." || name.len() > MAX_NAME_LEN {
        return Err(FsError::InvalidPath);
    }
    Ok((parent, name))
}

fn find_entry<F: FileSystem + ?Sized>(
    fs: &mut F,
    dir: &Node,
    name: &[u8],
) -> Result<Node, FsError> {
    let mut cursor = DirCursor::default();
    while let Some(entry) = fs.read_dir(dir, &mut cursor)? {
        if fs.name_matches(entry.name(), name) {
            return Ok(entry.node());
        }
    }
    Err(FsError::NotFound)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A fixed tree: /a (dir) containing /a/b (3-byte file) and itself as a.
    struct Tree;

    const DIR_A: Node = Node {
        kind: NodeKind::Directory,
        size: 0,
        id: 1,
    };
    const FILE_B: Node = Node {
        kind: NodeKind::File,
        size: 3,
        id: 2,
    };

    impl FileSystem for Tree {
        fn root(&self) -> Node {
            Node {
                kind: NodeKind::Directory,
                size: 0,
                id: 0,
            }
        }

        fn read_dir(
            &mut self,
            dir: &Node,
            cursor: &mut DirCursor,
        ) -> Result<Option<DirEntry>, FsError> {
            let entry = match (dir.id, cursor.position) {
                (0, 0) => DirEntry::new(DIR_A, b"a"),
                (1, 0) => DirEntry::new(FILE_B, b"b"),
                // /a/a is /a again, so paths can be made arbitrarily deep.
                (1, 1) => DirEntry::new(DIR_A, b"a"),
                _ => None,
            };
            cursor.position += 1;
            Ok(entry)
        }

        fn read(&mut self, _: &Node, _: u64, _: &mut [u8]) -> Result<usize, FsError> {
            Ok(0)
        }
    }

    #[test]
    fn dir_entries_hold_bounded_names() {
        let entry = DirEntry::new(FILE_B, b"name").unwrap();
        assert_eq!(entry.name(), b"name");
        assert_eq!(entry.node(), FILE_B);
        assert!(DirEntry::new(FILE_B, b"").is_none());
        assert!(DirEntry::new(FILE_B, &[b'x'; MAX_NAME_LEN]).is_some());
        assert!(DirEntry::new(FILE_B, &[b'x'; MAX_NAME_LEN + 1]).is_none());
    }

    #[test]
    fn lookup_follows_paths() {
        let mut fs = Tree;
        assert_eq!(fs.lookup(b"/a/b"), Ok(FILE_B));
        assert_eq!(fs.lookup(b"a//./b/"), Ok(FILE_B));
        assert_eq!(fs.lookup(b"/").unwrap().id, 0);
        assert_eq!(fs.lookup(b"/a/c"), Err(FsError::NotFound));
        assert_eq!(fs.lookup(b"/a/b/c"), Err(FsError::NotADirectory));
        assert_eq!(fs.lookup(b"/a/../a"), Err(FsError::InvalidPath));
        assert_eq!(fs.lookup(b"/A"), Err(FsError::NotFound));
    }

    #[test]
    fn lookup_bounds_depth_and_name_length() {
        let mut fs = Tree;
        let mut deep = [0u8; 2 * (MAX_PATH_DEPTH + 1)];
        for pair in deep.as_chunks_mut::<2>().0 {
            pair.copy_from_slice(b"/a");
        }
        assert_eq!(fs.lookup(&deep), Err(FsError::PathTooDeep));
        let mut long = [b'x'; MAX_NAME_LEN + 2];
        long[0] = b'/';
        assert_eq!(fs.lookup(&long), Err(FsError::InvalidPath));
    }
}
