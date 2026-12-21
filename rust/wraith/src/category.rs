//! Malware or unwanted app (PUP)? Decided by the detection name
//! (`docs/security/WRAITH_PROTECTIONS.md` §3): names starting with `PUP.`
//! are potentially unwanted programs, every other name is malware. This
//! needs no field in the definitions format.

/// Name prefix that marks a potentially unwanted program.
pub const UNWANTED_PREFIX: &str = "PUP.";

/// What kind of detection a definition is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Category {
    /// Harmful software: blocked, and moved to quarantine on a sure match.
    Malware,
    /// Adware, toolbars, hidden miners, bundlers: only ever asked about.
    Unwanted,
}

/// The category of a detection name.
pub fn category(detection: &str) -> Category {
    if detection.starts_with(UNWANTED_PREFIX) {
        Category::Unwanted
    } else {
        Category::Malware
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_decide_the_category() {
        assert_eq!(category("PUP.Adware.SearchBar"), Category::Unwanted);
        assert_eq!(category("PUP.Miner.HiddenCoin"), Category::Unwanted);
        assert_eq!(category("Trojan.Downloader.Example"), Category::Malware);
        // Only the exact prefix counts.
        assert_eq!(category("pup.Adware.X"), Category::Malware);
        assert_eq!(category("PUPx.Adware"), Category::Malware);
        assert_eq!(category("Adware.PUP.X"), Category::Malware);
        assert_eq!(category("PUP"), Category::Malware);
        assert_eq!(category(""), Category::Malware);
    }
}
