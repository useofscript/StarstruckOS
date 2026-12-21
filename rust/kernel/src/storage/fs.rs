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

/// Most symbolic links one lookup follows, as in Linux.
pub const MAX_LINKS: usize = 40;

/// Longest path, in bytes, that following a symbolic link can make: the
/// link's target plus the rest of the path being looked up.
pub const MAX_LINK_PATH: usize = 1024;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum NodeKind {
    File,
    Directory,
    /// A symbolic link: a path to another file or directory. Its target
    /// is read with [`FileSystem::read_link`].
    Symlink,
}

/// A file, directory or symbolic link, as the format that produced it
/// identifies it.
///
/// `id` is format specific (a FAT first cluster, for example) and only
/// meaningful to the filesystem it came from.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Node {
    pub kind: NodeKind,
    /// File size in bytes; the target's length for symbolic links; 0 for
    /// directories.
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
    /// A path component is too long or is `..`, or following a symbolic
    /// link made a path longer than [`MAX_LINK_PATH`].
    InvalidPath,
    /// The path has more than [`MAX_PATH_DEPTH`] components, or more than
    /// [`MAX_LINKS`] symbolic links had to be followed (a link loop).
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

    /// Copy the target of symbolic link `link` into `buffer` and return
    /// its length, `link.size`. A buffer shorter than that is refused
    /// with [`FsError::InvalidPath`]. Formats without symbolic links never
    /// return [`NodeKind::Symlink`] nodes and refuse this.
    fn read_link(&mut self, link: &Node, buffer: &mut [u8]) -> Result<usize, FsError> {
        let _ = (link, buffer);
        Err(FsError::Unsupported)
    }

    /// Find the entry called `name` in directory `dir`. [`lookup`] calls
    /// this for each step of a path. By default it reads the directory's
    /// entries until one matches through [`name_matches`]; formats with an
    /// index (a B-tree or a hash) override it to go straight to the name.
    ///
    /// [`lookup`]: Self::lookup
    /// [`name_matches`]: Self::name_matches
    fn find_child(&mut self, dir: &Node, name: &[u8]) -> Result<Node, FsError> {
        find_entry(self, dir, name)
    }

    /// Whether a stored name matches a name being looked up. Exact by
    /// default; formats with case-insensitive names override it.
    fn name_matches(&self, stored: &[u8], wanted: &[u8]) -> bool {
        stored == wanted
    }

    /// Find a node by `/`-separated path from the root. Empty components and
    /// `.` are ignored; `..` is refused. Symbolic links on the way, and at
    /// the end, are followed (see [`lookup_link`](Self::lookup_link)).
    fn lookup(&mut self, path: &[u8]) -> Result<Node, FsError> {
        resolve(self, path, true)
    }

    /// Like [`lookup`](Self::lookup), but a symbolic link at the end of the
    /// path is returned itself rather than followed.
    ///
    /// Links are followed the way Linux follows them, inside this volume:
    /// a relative target starts from the link's own directory and may use
    /// `..` (which stops at the root), and an absolute target starts from
    /// this volume's root, since the volume may not be mounted where it
    /// was on the computer that made the link. At most [`MAX_LINKS`] links
    /// are followed in one lookup.
    fn lookup_link(&mut self, path: &[u8]) -> Result<Node, FsError> {
        resolve(self, path, false)
    }
}

/// Where a lookup's remaining path is: the caller's path, or one of the
/// two buffers that following a link fills.
#[derive(Clone, Copy)]
enum Rest {
    Path,
    Buffer(usize),
}

fn resolve<F: FileSystem + ?Sized>(
    fs: &mut F,
    path: &[u8],
    follow_last: bool,
) -> Result<Node, FsError> {
    let root = fs.root();
    let mut node = root;
    // The directories leading to `node`, for `..` in link targets.
    let mut parents = [root; MAX_PATH_DEPTH];
    let mut depth = 0;
    let mut buffers = [[0u8; MAX_LINK_PATH]; 2];
    let mut rest = Rest::Path;
    let mut position = 0;
    let mut end = path.len();
    let mut links = 0;
    loop {
        let remaining = match rest {
            Rest::Path => &path[position..end],
            Rest::Buffer(i) => &buffers[i][position..end],
        };
        let Some(skip) = remaining.iter().position(|&byte| byte != b'/') else {
            return Ok(node);
        };
        let remaining = &remaining[skip..];
        let part_len = remaining
            .iter()
            .position(|&byte| byte == b'/')
            .unwrap_or(remaining.len());
        position += skip + part_len;
        let more = remaining[part_len..].iter().any(|&byte| byte != b'/');
        let mut part = [0u8; MAX_NAME_LEN];
        if part_len > MAX_NAME_LEN {
            return Err(FsError::InvalidPath);
        }
        part[..part_len].copy_from_slice(&remaining[..part_len]);
        let part = &part[..part_len];
        if part == b"." {
            continue;
        }
        if part == b".." {
            // Only a link's target may climb; the caller's path may not.
            if matches!(rest, Rest::Path) {
                return Err(FsError::InvalidPath);
            }
            if node.kind != NodeKind::Directory {
                return Err(FsError::NotADirectory);
            }
            if depth > 0 {
                depth -= 1;
                node = parents[depth];
            }
            continue;
        }
        if depth == MAX_PATH_DEPTH {
            return Err(FsError::PathTooDeep);
        }
        if node.kind != NodeKind::Directory {
            return Err(FsError::NotADirectory);
        }
        let child = fs.find_child(&node, part)?;
        if child.kind != NodeKind::Symlink || (!more && !follow_last) {
            parents[depth] = node;
            depth += 1;
            node = child;
            continue;
        }

        // Follow the link: its target, then what was left of the path.
        links += 1;
        if links > MAX_LINKS {
            return Err(FsError::PathTooDeep);
        }
        let target_len = usize::try_from(child.size).map_err(|_| FsError::InvalidPath)?;
        if target_len == 0 {
            return Err(FsError::NotFound);
        }
        let next = match rest {
            Rest::Buffer(0) => 1,
            _ => 0,
        };
        let (current, other) = match rest {
            Rest::Path => (path, &mut buffers[0]),
            Rest::Buffer(i) => {
                let [a, b] = &mut buffers;
                if i == 0 { (&a[..], b) } else { (&b[..], a) }
            }
        };
        let left = &current[position..end];
        if target_len + 1 + left.len() > MAX_LINK_PATH {
            return Err(FsError::InvalidPath);
        }
        if fs.read_link(&child, &mut other[..target_len])? != target_len {
            return Err(FsError::Corrupt);
        }
        other[target_len] = b'/';
        other[target_len + 1..target_len + 1 + left.len()].copy_from_slice(left);
        if other[0] == b'/' {
            node = root;
            depth = 0;
        }
        rest = Rest::Buffer(next);
        position = 0;
        end = target_len + 1 + left.len();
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
    extern crate std;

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
                (0, n) => LINKS
                    .get(n as usize - 1)
                    .and_then(|(id, name, _)| DirEntry::new(link(*id), name)),
                (1, 2) => DirEntry::new(link(UP), b"up"),
                _ => None,
            };
            cursor.position += 1;
            Ok(entry)
        }

        fn read(&mut self, _: &Node, _: u64, _: &mut [u8]) -> Result<usize, FsError> {
            Ok(0)
        }

        fn read_link(&mut self, node: &Node, buffer: &mut [u8]) -> Result<usize, FsError> {
            let target = target(node.id);
            if buffer.len() < target.len() {
                return Err(FsError::InvalidPath);
            }
            buffer[..target.len()].copy_from_slice(&target);
            Ok(target.len())
        }
    }

    /// `/a/up`, pointing at `../a/b`.
    const UP: u64 = 20;
    /// Links in the root: id, name and target.
    const LINKS: [(u64, &[u8], &[u8]); 8] = [
        (10, b"abs", b"/a/b"),
        (11, b"dir", b"a"),
        (12, b"loop", b"loop"),
        (13, b"empty", b""),
        (14, b"climb", b"../../a/./b"),
        (15, b"long", b""),
        (16, b"to_up", b"a/up"),
        (17, b"through", b"a/b/c"),
    ];

    fn target(id: u64) -> std::vec::Vec<u8> {
        match id {
            UP => b"../a/b".to_vec(),
            // Two bytes short of filling a whole link path by itself.
            15 => {
                let mut long = b"./".repeat((MAX_LINK_PATH - 4) / 2);
                long.extend_from_slice(b"ab");
                long
            }
            _ => LINKS
                .iter()
                .find(|(link, _, _)| *link == id)
                .unwrap()
                .2
                .to_vec(),
        }
    }

    fn link(id: u64) -> Node {
        Node {
            kind: NodeKind::Symlink,
            size: target(id).len() as u64,
            id,
        }
    }

    #[test]
    fn lookup_follows_symbolic_links() {
        let mut fs = Tree;
        // Absolute targets start at the volume's root.
        assert_eq!(fs.lookup(b"/abs"), Ok(FILE_B));
        // Links in the middle of a path, and at the end, are followed.
        assert_eq!(fs.lookup(b"/dir/b"), Ok(FILE_B));
        assert_eq!(fs.lookup(b"/dir"), Ok(DIR_A));
        assert_eq!(fs.lookup(b"dir/a/dir/b"), Err(FsError::NotFound));
        // Relative targets start in the link's directory and may climb;
        // climbing stops at the root.
        assert_eq!(fs.lookup(b"/a/up"), Ok(FILE_B));
        assert_eq!(fs.lookup(b"/a/a/a/up"), Ok(FILE_B));
        assert_eq!(fs.lookup(b"/climb"), Ok(FILE_B));
        assert_eq!(fs.lookup(b"/to_up"), Ok(FILE_B));
        // A link to a path through a file.
        assert_eq!(fs.lookup(b"/through"), Err(FsError::NotADirectory));
        // The link itself, when asked for.
        assert_eq!(fs.lookup_link(b"/abs"), Ok(link(10)));
        assert_eq!(fs.lookup_link(b"/dir/b"), Ok(FILE_B));
        // The caller's own path still may not climb.
        assert_eq!(fs.lookup(b"/a/../a"), Err(FsError::InvalidPath));
    }

    #[test]
    fn link_loops_and_bad_links_are_refused() {
        let mut fs = Tree;
        assert_eq!(fs.lookup(b"/loop"), Err(FsError::PathTooDeep));
        assert_eq!(fs.lookup(b"/loop/x"), Err(FsError::PathTooDeep));
        assert_eq!(fs.lookup(b"/empty"), Err(FsError::NotFound));
        // The target fits; the target and the rest of the path do not.
        assert_eq!(fs.lookup(b"/long"), Err(FsError::NotFound));
        assert_eq!(fs.lookup(b"/long/bc"), Err(FsError::InvalidPath));
        let mut buffer = [0u8; 3];
        assert_eq!(
            fs.read_link(&link(10), &mut buffer),
            Err(FsError::InvalidPath)
        );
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
