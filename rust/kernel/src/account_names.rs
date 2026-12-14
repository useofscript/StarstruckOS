//! Name rules for first-boot setup: user name, display name, computer name.
//!
//! Pure logic used twice: by the setup screens to show errors early, and by
//! the privileged broker, which re-checks every value at `setup.commit`
//! (`docs/security/FIRST_BOOT_SETUP.md` sections 4 and 5.3). The broker's
//! check is the one that counts; every name is untrusted input.
//!
//! - **User name**: the login and home-folder name. Kept to what Linux tools,
//!   archives and Windows file sharing all accept: a lowercase ASCII letter,
//!   then lowercase letters, digits, `_` or `-`, at most 32, not ending in
//!   `-`. System and device names are reserved.
//! - **Display name**: any text the owner likes (a nickname is fine), 1 to
//!   64 characters, at most 256 bytes, with no control or text-direction
//!   characters that could make one name look like another.
//! - **Computer name**: a network host name label, lowercase. It must not
//!   contain the user name, so the machine does not reveal its owner on a
//!   network (the default is `starstruck`).

/// The longest user name, in bytes.
pub const MAX_USER_NAME: usize = 32;
/// The longest display name, in characters.
pub const MAX_DISPLAY_NAME_CHARS: usize = 64;
/// The longest display name, in UTF-8 bytes.
pub const MAX_DISPLAY_NAME_BYTES: usize = 256;
/// The longest computer name, in bytes (one DNS label).
pub const MAX_COMPUTER_NAME: usize = 63;

/// User names that belong to the system or to Windows device names.
const RESERVED_USER_NAMES: [&str; 33] = [
    "root",
    "setup",
    "daemon",
    "bin",
    "sys",
    "sync",
    "nobody",
    "nogroup",
    "admin",
    "administrator",
    "system",
    "guest",
    "sentinel",
    "fyxa",
    "broker",
    "kernel",
    "con",
    "prn",
    "aux",
    "nul",
    "com1",
    "com2",
    "com3",
    "com4",
    "com5",
    "com6",
    "com7",
    "com8",
    "com9",
    "lpt1",
    "lpt2",
    "lpt3",
    "lpt4",
];

/// Why a name was refused.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NameError {
    Empty,
    TooLong,
    /// The first character is not allowed there.
    BadFirstChar,
    /// A character that is not allowed anywhere in this name.
    BadChar,
    /// Ends with `-`.
    BadLastChar,
    /// A system or device name.
    Reserved,
    /// Only spaces.
    Blank,
    /// The computer name contains the user name.
    RevealsOwner,
}

/// Check a user name.
pub fn check_user_name(name: &str) -> Result<(), NameError> {
    let bytes = name.as_bytes();
    let first = *bytes.first().ok_or(NameError::Empty)?;
    if bytes.len() > MAX_USER_NAME {
        return Err(NameError::TooLong);
    }
    if !first.is_ascii_lowercase() {
        return Err(NameError::BadFirstChar);
    }
    if !bytes
        .iter()
        .all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_' || b == b'-')
    {
        return Err(NameError::BadChar);
    }
    if bytes.last() == Some(&b'-') {
        return Err(NameError::BadLastChar);
    }
    if is_reserved(name) {
        return Err(NameError::Reserved);
    }
    Ok(())
}

fn is_reserved(name: &str) -> bool {
    RESERVED_USER_NAMES.contains(&name)
}

/// Characters a display name must not contain: control characters and the
/// Unicode text-direction controls used to disguise text.
fn is_forbidden_in_display_name(c: char) -> bool {
    c.is_control()
        || matches!(
            c,
            '\u{061C}'
                | '\u{200E}'
                | '\u{200F}'
                | '\u{202A}'..='\u{202E}'
                | '\u{2066}'..='\u{2069}'
                | '\u{2028}'
                | '\u{2029}'
                | '\u{FEFF}'
        )
}

/// Check a display name.
pub fn check_display_name(name: &str) -> Result<(), NameError> {
    if name.is_empty() {
        return Err(NameError::Empty);
    }
    if name.len() > MAX_DISPLAY_NAME_BYTES || name.chars().count() > MAX_DISPLAY_NAME_CHARS {
        return Err(NameError::TooLong);
    }
    if name.chars().any(is_forbidden_in_display_name) {
        return Err(NameError::BadChar);
    }
    if name.chars().all(char::is_whitespace) {
        return Err(NameError::Blank);
    }
    Ok(())
}

/// Check a computer name against the owner's user name.
pub fn check_computer_name(name: &str, user_name: &str) -> Result<(), NameError> {
    let bytes = name.as_bytes();
    let first = *bytes.first().ok_or(NameError::Empty)?;
    if bytes.len() > MAX_COMPUTER_NAME {
        return Err(NameError::TooLong);
    }
    if !(first.is_ascii_lowercase() || first.is_ascii_digit()) {
        return Err(NameError::BadFirstChar);
    }
    if !bytes
        .iter()
        .all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
    {
        return Err(NameError::BadChar);
    }
    if bytes.last() == Some(&b'-') {
        return Err(NameError::BadLastChar);
    }
    if !user_name.is_empty() && name.contains(user_name) {
        return Err(NameError::RevealsOwner);
    }
    Ok(())
}

/// A suggested user name, held without allocation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SuggestedName {
    buf: [u8; MAX_USER_NAME],
    len: usize,
}

impl SuggestedName {
    pub fn as_str(&self) -> &str {
        // Only ASCII lowercase letters and digits are ever written.
        core::str::from_utf8(&self.buf[..self.len]).unwrap_or("user")
    }
}

/// Suggest a user name from a display name: the first word's ASCII letters
/// and digits, lowercased, starting with a letter. Falls back to `user`, and
/// adds `1` to a reserved name. The result always passes
/// [`check_user_name`]; the owner can still edit it.
pub fn suggest_user_name(display_name: &str) -> SuggestedName {
    let mut s = SuggestedName {
        buf: [0; MAX_USER_NAME],
        len: 0,
    };
    let first_word = display_name
        .split(|c: char| c.is_whitespace())
        .find(|w| w.chars().any(|c| c.is_ascii_alphabetic()))
        .unwrap_or("");
    for c in first_word.chars() {
        if s.len == MAX_USER_NAME - 1 {
            break; // leave room for a `1` if the name is reserved
        }
        let lower = c.to_ascii_lowercase();
        let keep = lower.is_ascii_lowercase() || (s.len > 0 && lower.is_ascii_digit());
        if keep {
            s.buf[s.len] = lower as u8;
            s.len += 1;
        }
    }
    if s.len == 0 {
        s.buf[..4].copy_from_slice(b"user");
        s.len = 4;
    }
    if is_reserved(s.as_str()) {
        s.buf[s.len] = b'1';
        s.len += 1;
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn good_user_names() {
        for n in [
            "a",
            "script",
            "ronan_a",
            "dev-01",
            "x2",
            "abcdefghijklmnopqrstuvwxyz012345",
        ] {
            assert_eq!(check_user_name(n), Ok(()), "{n}");
        }
    }

    #[test]
    fn bad_user_names() {
        let cases = [
            ("", NameError::Empty),
            ("abcdefghijklmnopqrstuvwxyz0123456", NameError::TooLong),
            ("1abc", NameError::BadFirstChar),
            ("_abc", NameError::BadFirstChar),
            ("-abc", NameError::BadFirstChar),
            ("Script", NameError::BadFirstChar),
            ("scRipt", NameError::BadChar),
            ("a b", NameError::BadChar),
            ("a.b", NameError::BadChar),
            ("a/b", NameError::BadChar),
            ("a$", NameError::BadChar),
            ("café", NameError::BadChar),
            ("abc-", NameError::BadLastChar),
            ("root", NameError::Reserved),
            ("setup", NameError::Reserved),
            ("fyxa", NameError::Reserved),
            ("con", NameError::Reserved),
            ("lpt1", NameError::Reserved),
        ];
        for (n, e) in cases {
            assert_eq!(check_user_name(n), Err(e), "{n:?}");
        }
    }

    #[test]
    fn every_reserved_name_is_otherwise_valid_and_refused() {
        for n in RESERVED_USER_NAMES {
            assert_eq!(check_user_name(n), Err(NameError::Reserved), "{n}");
        }
    }

    #[test]
    fn display_names() {
        for n in [
            "Script",
            "Ronan Allen",
            "ナナ",
            "José 🙂",
            "x",
            "a.b-c_d (e)",
        ] {
            assert_eq!(check_display_name(n), Ok(()), "{n}");
        }
        let long_chars: [char; 65] = ['é'; 65];
        let mut buf = [0u8; 65 * 2];
        let mut len = 0;
        for c in long_chars {
            len += c.encode_utf8(&mut buf[len..]).len();
        }
        let long = core::str::from_utf8(&buf[..len]).unwrap();
        assert_eq!(check_display_name(&long[..64 * 2]), Ok(()));
        assert_eq!(check_display_name(long), Err(NameError::TooLong));
        let cases = [
            ("", NameError::Empty),
            ("   ", NameError::Blank),
            ("a\nb", NameError::BadChar),
            ("a\tb", NameError::BadChar),
            ("a\u{0}b", NameError::BadChar),
            ("evil\u{202E}txt.exe", NameError::BadChar),
            ("a\u{2066}b", NameError::BadChar),
            ("a\u{200F}", NameError::BadChar),
            ("\u{FEFF}a", NameError::BadChar),
        ];
        for (n, e) in cases {
            assert_eq!(check_display_name(n), Err(e), "{n:?}");
        }
    }

    #[test]
    fn display_name_byte_limit() {
        // 64 four-byte characters is 256 bytes: allowed.
        let mut buf = [0u8; 260];
        let mut len = 0;
        for _ in 0..64 {
            len += '😀'.encode_utf8(&mut buf[len..]).len();
        }
        assert_eq!(len, 256);
        assert_eq!(
            check_display_name(core::str::from_utf8(&buf[..len]).unwrap()),
            Ok(())
        );
    }

    #[test]
    fn computer_names() {
        assert_eq!(check_computer_name("starstruck", "script"), Ok(()));
        assert_eq!(check_computer_name("pc-2", "script"), Ok(()));
        assert_eq!(check_computer_name("9lives", "script"), Ok(()));
        let cases = [
            ("", NameError::Empty),
            ("-pc", NameError::BadFirstChar),
            ("Desk", NameError::BadFirstChar),
            ("my_pc", NameError::BadChar),
            ("my.pc", NameError::BadChar),
            ("pc-", NameError::BadLastChar),
            ("script", NameError::RevealsOwner),
            ("scripts-laptop", NameError::RevealsOwner),
        ];
        for (n, e) in cases {
            assert_eq!(check_computer_name(n, "script"), Err(e), "{n:?}");
        }
        let long = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        assert_eq!(long.len(), 64);
        assert_eq!(check_computer_name(&long[..63], "script"), Ok(()));
        assert_eq!(check_computer_name(long, "script"), Err(NameError::TooLong));
    }

    #[test]
    fn suggestions() {
        let cases = [
            ("Script", "script"),
            ("Ronan Allen", "ronan"),
            ("  Ronan  ", "ronan"),
            ("R2-D2", "r2d2"),
            ("2Pac Shakur", "pac"),
            ("José", "jos"),
            ("ナナ", "user"),
            ("", "user"),
            ("   ", "user"),
            ("🙂 Nova", "nova"),
            ("Root", "root1"),
            ("ADMIN", "admin1"),
            ("Fyxa", "fyxa1"),
        ];
        for (display, want) in cases {
            assert_eq!(suggest_user_name(display).as_str(), want, "{display:?}");
        }
    }

    #[test]
    fn suggestions_always_pass_the_check() {
        let long = "Abcdefghijklmnopqrstuvwxyzabcdefghijklmnop";
        let s = suggest_user_name(long);
        assert_eq!(s.as_str().len(), MAX_USER_NAME - 1);
        let inputs = [
            long,
            "Script",
            "ナナ",
            "Root",
            "con",
            "LPT1",
            "a",
            "9",
            "x9y",
            "abcdefghijklmnopqrstuvwxyzabcde",
            "abcdefghijklmnopqrstuvwxyzabcdef",
        ];
        for d in inputs {
            let s = suggest_user_name(d);
            assert_eq!(
                check_user_name(s.as_str()),
                Ok(()),
                "{d:?} -> {:?}",
                s.as_str()
            );
        }
    }
}
