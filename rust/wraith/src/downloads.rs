//! Check downloads: what happens when a file from outside arrives
//! (`docs/security/WRAITH_PROTECTIONS.md` §4). A browser download, a copy
//! from a USB drive or a network share is scanned once, at low priority,
//! before anyone opens it.
//!
//! Waits on Storage's "new file from outside" notification (WRAITH.md
//! §10); this is the decision the WRAITH service makes when it comes.

use crate::scan::Finding;
use crate::settings::{Protection, ProtectionSettings};

/// The protections a download check depends on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ArrivalSwitches {
    /// Check downloads: scan files as they arrive.
    pub check_downloads: bool,
    /// Unwanted app blocking: report PUPs too.
    pub unwanted_apps: bool,
}

impl ArrivalSwitches {
    pub const ALL_ON: Self = Self {
        check_downloads: true,
        unwanted_apps: true,
    };

    pub fn from_settings(settings: &ProtectionSettings, now: u64) -> Self {
        Self {
            check_downloads: settings.is_on(Protection::CheckDownloads, now),
            unwanted_apps: settings.is_on(Protection::UnwantedApps, now),
        }
    }
}

/// Whether a newly arrived file should be scanned at all.
pub const fn should_scan_arrival(switches: ArrivalSwitches) -> bool {
    switches.check_downloads
}

/// What the service does with a file that just arrived.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ArrivalDecision<'a> {
    /// Check downloads is off: nothing was scanned. The checks at start
    /// still apply.
    NotScanned,
    /// Nothing found. The first-run question still comes when it starts,
    /// if Check apps and files is on.
    Clean,
    /// Sure malware match: move it to quarantine now, one notification.
    Quarantine { detection: &'a str },
    /// Other malware match: mark the file blocked; the owner is asked from
    /// the notification or when it is opened.
    BlockAndAsk { detection: &'a str },
    /// Unwanted app: mark it; the owner is asked, never removed by itself.
    AskUnwanted { detection: &'a str },
    /// The file could not be read. Nothing is marked; the checks at start
    /// still apply, and fail closed there.
    CouldNotCheck,
}

/// Decides what to do with an arrived file. `finding` is `None` when the
/// file was not scanned or could not be read (`read_failed`). Pass the
/// finding made with `switches.unwanted_apps`
/// ([`crate::scan::ScanReport::finding`]).
pub fn decide_arrival<'a>(
    switches: ArrivalSwitches,
    finding: Option<Finding<'a>>,
    read_failed: bool,
) -> ArrivalDecision<'a> {
    if !switches.check_downloads {
        return ArrivalDecision::NotScanned;
    }
    match finding {
        None if read_failed => ArrivalDecision::CouldNotCheck,
        None => ArrivalDecision::NotScanned,
        Some(Finding::Clean) => ArrivalDecision::Clean,
        Some(Finding::Malware {
            detection,
            sure: true,
        }) => ArrivalDecision::Quarantine { detection },
        Some(Finding::Malware {
            detection,
            sure: false,
        }) => ArrivalDecision::BlockAndAsk { detection },
        Some(Finding::Unwanted { detection }) if switches.unwanted_apps => {
            ArrivalDecision::AskUnwanted { detection }
        }
        Some(Finding::Unwanted { .. }) => ArrivalDecision::Clean,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::settings::OffFor;

    #[test]
    fn findings_map_to_actions() {
        let on = ArrivalSwitches::ALL_ON;
        assert!(should_scan_arrival(on));
        assert_eq!(
            decide_arrival(on, Some(Finding::Clean), false),
            ArrivalDecision::Clean
        );
        assert_eq!(
            decide_arrival(
                on,
                Some(Finding::Malware {
                    detection: "Trojan.Test",
                    sure: true
                }),
                false
            ),
            ArrivalDecision::Quarantine {
                detection: "Trojan.Test"
            }
        );
        assert_eq!(
            decide_arrival(
                on,
                Some(Finding::Malware {
                    detection: "Trojan.Test",
                    sure: false
                }),
                false
            ),
            ArrivalDecision::BlockAndAsk {
                detection: "Trojan.Test"
            }
        );
        assert_eq!(
            decide_arrival(
                on,
                Some(Finding::Unwanted {
                    detection: "PUP.Adware.Test"
                }),
                false
            ),
            ArrivalDecision::AskUnwanted {
                detection: "PUP.Adware.Test"
            }
        );
        assert_eq!(
            decide_arrival(on, None, true),
            ArrivalDecision::CouldNotCheck
        );
    }

    #[test]
    fn check_downloads_off_scans_nothing() {
        let off = ArrivalSwitches {
            check_downloads: false,
            unwanted_apps: true,
        };
        assert!(!should_scan_arrival(off));
        for finding in [
            None,
            Some(Finding::Malware {
                detection: "Trojan.Test",
                sure: true,
            }),
        ] {
            assert_eq!(
                decide_arrival(off, finding, true),
                ArrivalDecision::NotScanned
            );
        }
    }

    #[test]
    fn unwanted_app_blocking_off_lets_unwanted_apps_through() {
        let s = ArrivalSwitches {
            check_downloads: true,
            unwanted_apps: false,
        };
        assert_eq!(
            decide_arrival(
                s,
                Some(Finding::Unwanted {
                    detection: "PUP.Adware.Test"
                }),
                false
            ),
            ArrivalDecision::Clean
        );
    }

    #[test]
    fn switches_follow_the_settings() {
        let mut settings = ProtectionSettings::default();
        assert_eq!(
            ArrivalSwitches::from_settings(&settings, 0),
            ArrivalSwitches::ALL_ON
        );
        let w = settings
            .request_turn_off(Protection::CheckDownloads, OffFor::UntilTurnedOn, 0)
            .unwrap();
        settings.confirm_turn_off(&w, true, 0).unwrap();
        assert_eq!(
            ArrivalSwitches::from_settings(&settings, 0),
            ArrivalSwitches {
                check_downloads: false,
                unwanted_apps: true
            }
        );
    }
}
