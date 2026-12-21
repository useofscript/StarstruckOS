//! The launch decision: may this program start? (`docs/security/WRAITH.md`
//! section 3.2.)
//!
//! Pure logic over facts the WRAITH service gathers: where the file came
//! from, what the hash list and the pattern matcher said, whether the owner
//! allowed the file, and which protections are on
//! (`docs/security/WRAITH_PROTECTIONS.md`). The process loader acts on the
//! answer; this module never touches a file.
//!
//! Unwanted apps (detections named `PUP.`) are only ever asked about: they
//! are never moved to quarantine without the owner, even on an exact match.
//!
//! Fail closed: when a check that the file's origin needs is missing, a
//! program from outside the system is not started. The base system is the
//! one exception, because it was already checked at boot and refusing it
//! would leave the machine unusable.

use crate::category::{Category, category};
use crate::settings::{Protection, ProtectionSettings};

/// Where the program file came from, as Storage records it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Origin {
    /// The read-only system slot, checked at boot.
    BaseSystem,
    /// Installed through `spm` / the App Store from a signed package.
    SignedPackage,
    /// Made on this machine and never marked as from outside.
    LocalBuild,
    /// Downloaded, or copied from removable media or another machine.
    FromOutside,
}

/// What the hash list said about the file's SHA-256.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HashVerdict<'a> {
    NotChecked,
    Clean,
    Match {
        /// Detection family name.
        detection: &'a str,
        high_confidence: bool,
    },
}

/// What the pattern matcher said about the file's bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PatternVerdict<'a> {
    NotChecked,
    Clean,
    Match { detection: &'a str },
}

/// The owner's allow-list entry for this exact file content (keyed by
/// SHA-256, so a changed file has no entry).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Allowance<'a> {
    /// Not on the allow-list.
    None,
    /// The owner chose "Always allow this file" when it had no detection.
    /// A later detection still blocks it.
    Allowed,
    /// The owner restored or allowed it despite this detection, with the
    /// password. That detection no longer blocks it; any other does.
    AllowedDespite(&'a str),
}

impl Allowance<'_> {
    fn overrides(&self, detection: &str) -> bool {
        matches!(self, Allowance::AllowedDespite(name) if *name == detection)
    }

    fn is_allowed(&self) -> bool {
        !matches!(self, Allowance::None)
    }
}

/// The protections the launch decision depends on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Switches {
    /// Real-time protection: malware checks at start.
    pub real_time: bool,
    /// Unwanted app blocking: PUP checks at start (needs real-time on).
    pub unwanted_apps: bool,
    /// Check apps and files: the first-run question for files from outside.
    pub check_apps: bool,
}

impl Switches {
    /// Everything on, the default.
    pub const ALL_ON: Self = Self {
        real_time: true,
        unwanted_apps: true,
        check_apps: true,
    };

    /// The switches as the owner set them, at monotonic time `now`.
    pub fn from_settings(settings: &ProtectionSettings, now: u64) -> Self {
        Self {
            real_time: settings.is_on(Protection::RealTime, now),
            unwanted_apps: settings.is_on(Protection::UnwantedApps, now),
            check_apps: settings.is_on(Protection::CheckApps, now),
        }
    }
}

/// Everything the decision looks at.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LaunchFacts<'a> {
    pub origin: Origin,
    pub hash: HashVerdict<'a>,
    pub pattern: PatternVerdict<'a>,
    /// A PUP pattern the matcher also found (it keeps looking for malware
    /// after one, see `matcher.rs`).
    pub unwanted_pattern: Option<&'a str>,
    pub allowance: Allowance<'a>,
    pub switches: Switches,
}

/// Why a program was not started without a detection.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NotStartedReason {
    /// A check this origin needs did not run (for example the file could
    /// not be read).
    CheckMissing,
    /// The WRAITH service is not running or did not answer in time.
    ServiceUnavailable,
}

/// What the process loader does.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LaunchDecision<'a> {
    Run,
    /// From outside, nothing found: show the first-run prompt on the
    /// trusted path (Don't run / Run once / Always allow this file).
    AskFirstRun,
    /// Exact, high-confidence hash match: do not start, move the file to
    /// quarantine, tell the owner.
    BlockAndQuarantine {
        detection: &'a str,
    },
    /// Pattern match or a lower-confidence hash match: do not start; ask
    /// the owner whether to quarantine it (the default) or leave it.
    BlockAndAsk {
        detection: &'a str,
    },
    /// An unwanted app (PUP): do not start yet; ask the owner *Remove*
    /// (quarantine, the default) / *Allow this app* (password) / *Don't run*.
    AskUnwanted {
        detection: &'a str,
    },
    /// Not started, and the screen explains why.
    NotStarted(NotStartedReason),
}

/// Which checks each origin needs before it may run.
const fn needs_pattern_scan(origin: Origin) -> bool {
    matches!(origin, Origin::LocalBuild | Origin::FromOutside)
}

/// Decides whether a program may start.
pub fn decide<'a>(facts: &LaunchFacts<'a>) -> LaunchDecision<'a> {
    let switches = facts.switches;
    if switches.real_time {
        let blocks = |detection: &str| !facts.allowance.overrides(detection);
        let mut unwanted = None;

        // Malware first: it wins over any unwanted-app finding.
        if let HashVerdict::Match {
            detection,
            high_confidence,
        } = facts.hash
            && blocks(detection)
        {
            match category(detection) {
                Category::Malware if high_confidence => {
                    return LaunchDecision::BlockAndQuarantine { detection };
                }
                Category::Malware => return LaunchDecision::BlockAndAsk { detection },
                Category::Unwanted => unwanted = Some(detection),
            }
        }
        if let PatternVerdict::Match { detection } = facts.pattern
            && blocks(detection)
        {
            match category(detection) {
                Category::Malware => return LaunchDecision::BlockAndAsk { detection },
                Category::Unwanted => unwanted = unwanted.or(Some(detection)),
            }
        }
        if let Some(detection) = facts.unwanted_pattern
            && blocks(detection)
        {
            unwanted = unwanted.or(Some(detection));
        }
        if switches.unwanted_apps
            && let Some(detection) = unwanted
        {
            return LaunchDecision::AskUnwanted { detection };
        }

        // Missing checks. The base system was checked at boot; anything
        // else fails closed.
        let hash_missing = facts.hash == HashVerdict::NotChecked;
        let pattern_missing =
            needs_pattern_scan(facts.origin) && facts.pattern == PatternVerdict::NotChecked;
        if facts.origin != Origin::BaseSystem && (hash_missing || pattern_missing) {
            return LaunchDecision::NotStarted(NotStartedReason::CheckMissing);
        }
    }

    // The first-run question is a consent step, not a detection, so it does
    // not depend on real-time protection; it has its own setting.
    if switches.check_apps && facts.origin == Origin::FromOutside && !facts.allowance.is_allowed() {
        return LaunchDecision::AskFirstRun;
    }
    LaunchDecision::Run
}

/// What happens when the WRAITH service cannot be reached: trusted origins
/// run, anything else is not started.
pub const fn decide_without_service(origin: Origin) -> LaunchDecision<'static> {
    match origin {
        Origin::BaseSystem | Origin::SignedPackage => LaunchDecision::Run,
        Origin::LocalBuild | Origin::FromOutside => {
            LaunchDecision::NotStarted(NotStartedReason::ServiceUnavailable)
        }
    }
}

/// The owner's answer on the first-run prompt.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FirstRunAnswer {
    DontRun,
    RunOnce,
    AlwaysAllow,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FirstRunOutcome {
    DontRun,
    RunOnce,
    /// Run, and add the file's SHA-256 to the allow-list as
    /// [`Allowance::Allowed`].
    RunAndAllow,
    /// "Always allow" needs the owner's password first; nothing happens
    /// until it is given.
    NeedsPassword,
}

/// Applies the owner's answer. `password_verified` must come from the
/// trusted path, never from the app being started.
pub const fn answer_first_run(answer: FirstRunAnswer, password_verified: bool) -> FirstRunOutcome {
    match answer {
        FirstRunAnswer::DontRun => FirstRunOutcome::DontRun,
        FirstRunAnswer::RunOnce => FirstRunOutcome::RunOnce,
        FirstRunAnswer::AlwaysAllow if password_verified => FirstRunOutcome::RunAndAllow,
        FirstRunAnswer::AlwaysAllow => FirstRunOutcome::NeedsPassword,
    }
}

/// The owner's answer when an unwanted app was found.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnwantedAnswer {
    /// Move it to quarantine (the default button).
    Remove,
    /// Run it and stop asking about this detection for this file.
    AllowThisApp,
    /// Leave it where it is, but do not start it now.
    DontRun,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnwantedOutcome {
    Quarantine,
    /// Run, and add the file to the allow-list as
    /// [`Allowance::AllowedDespite`] that detection.
    RunAndAllowDespite,
    DontRun,
    /// "Allow this app" needs the owner's password first.
    NeedsPassword,
}

/// Applies the owner's answer on the unwanted-app question.
/// `password_verified` must come from the trusted path.
pub const fn answer_unwanted(answer: UnwantedAnswer, password_verified: bool) -> UnwantedOutcome {
    match answer {
        UnwantedAnswer::Remove => UnwantedOutcome::Quarantine,
        UnwantedAnswer::DontRun => UnwantedOutcome::DontRun,
        UnwantedAnswer::AllowThisApp if password_verified => UnwantedOutcome::RunAndAllowDespite,
        UnwantedAnswer::AllowThisApp => UnwantedOutcome::NeedsPassword,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ORIGINS: [Origin; 4] = [
        Origin::BaseSystem,
        Origin::SignedPackage,
        Origin::LocalBuild,
        Origin::FromOutside,
    ];
    fn all_switches() -> impl Iterator<Item = Switches> {
        (0..8u8).map(|bits| Switches {
            real_time: bits & 1 != 0,
            unwanted_apps: bits & 2 != 0,
            check_apps: bits & 4 != 0,
        })
    }

    fn clean(origin: Origin) -> LaunchFacts<'static> {
        LaunchFacts {
            origin,
            hash: HashVerdict::Clean,
            pattern: if needs_pattern_scan(origin) {
                PatternVerdict::Clean
            } else {
                PatternVerdict::NotChecked
            },
            unwanted_pattern: None,
            allowance: Allowance::None,
            switches: Switches::ALL_ON,
        }
    }

    #[test]
    fn clean_files_run_and_outside_files_ask_once() {
        assert_eq!(decide(&clean(Origin::BaseSystem)), LaunchDecision::Run);
        assert_eq!(decide(&clean(Origin::SignedPackage)), LaunchDecision::Run);
        assert_eq!(decide(&clean(Origin::LocalBuild)), LaunchDecision::Run);
        assert_eq!(
            decide(&clean(Origin::FromOutside)),
            LaunchDecision::AskFirstRun
        );
        let allowed = LaunchFacts {
            allowance: Allowance::Allowed,
            ..clean(Origin::FromOutside)
        };
        assert_eq!(decide(&allowed), LaunchDecision::Run);
    }

    #[test]
    fn exact_match_blocks_every_origin_including_signed_and_allowed() {
        for origin in ORIGINS {
            for allowance in [
                Allowance::None,
                Allowance::Allowed,
                Allowance::AllowedDespite("Other"),
            ] {
                let facts = LaunchFacts {
                    hash: HashVerdict::Match {
                        detection: "Test.Trojan",
                        high_confidence: true,
                    },
                    allowance,
                    ..clean(origin)
                };
                assert_eq!(
                    decide(&facts),
                    LaunchDecision::BlockAndQuarantine {
                        detection: "Test.Trojan"
                    },
                    "{origin:?} {allowance:?}"
                );
                let low = LaunchFacts {
                    hash: HashVerdict::Match {
                        detection: "Test.Adware",
                        high_confidence: false,
                    },
                    ..facts
                };
                assert_eq!(
                    decide(&low),
                    LaunchDecision::BlockAndAsk {
                        detection: "Test.Adware"
                    }
                );
            }
        }
    }

    #[test]
    fn pattern_match_blocks_and_asks() {
        for origin in [Origin::LocalBuild, Origin::FromOutside] {
            let facts = LaunchFacts {
                pattern: PatternVerdict::Match {
                    detection: "Test.Pattern",
                },
                ..clean(origin)
            };
            assert_eq!(
                decide(&facts),
                LaunchDecision::BlockAndAsk {
                    detection: "Test.Pattern"
                }
            );
        }
    }

    #[test]
    fn hash_match_wins_over_pattern_match() {
        let facts = LaunchFacts {
            hash: HashVerdict::Match {
                detection: "Test.Hash",
                high_confidence: true,
            },
            pattern: PatternVerdict::Match {
                detection: "Test.Pattern",
            },
            ..clean(Origin::FromOutside)
        };
        assert_eq!(
            decide(&facts),
            LaunchDecision::BlockAndQuarantine {
                detection: "Test.Hash"
            }
        );
    }

    #[test]
    fn owner_override_covers_only_that_detection() {
        let base = LaunchFacts {
            hash: HashVerdict::Match {
                detection: "Test.Trojan",
                high_confidence: true,
            },
            allowance: Allowance::AllowedDespite("Test.Trojan"),
            ..clean(Origin::FromOutside)
        };
        assert_eq!(decide(&base), LaunchDecision::Run);

        // A different detection on the same file still blocks.
        let other_pattern = LaunchFacts {
            pattern: PatternVerdict::Match {
                detection: "Test.Other",
            },
            ..base
        };
        assert_eq!(
            decide(&other_pattern),
            LaunchDecision::BlockAndAsk {
                detection: "Test.Other"
            }
        );
        let other_hash = LaunchFacts {
            hash: HashVerdict::Match {
                detection: "Test.Other",
                high_confidence: true,
            },
            ..base
        };
        assert_eq!(
            decide(&other_hash),
            LaunchDecision::BlockAndQuarantine {
                detection: "Test.Other"
            }
        );
        // Pattern override works the same way.
        let pattern_override = LaunchFacts {
            pattern: PatternVerdict::Match {
                detection: "Test.Pattern",
            },
            allowance: Allowance::AllowedDespite("Test.Pattern"),
            ..clean(Origin::LocalBuild)
        };
        assert_eq!(decide(&pattern_override), LaunchDecision::Run);
    }

    #[test]
    fn missing_checks_fail_closed_except_base_system() {
        let no_hash = |origin| LaunchFacts {
            hash: HashVerdict::NotChecked,
            ..clean(origin)
        };
        assert_eq!(decide(&no_hash(Origin::BaseSystem)), LaunchDecision::Run);
        for origin in [
            Origin::SignedPackage,
            Origin::LocalBuild,
            Origin::FromOutside,
        ] {
            assert_eq!(
                decide(&no_hash(origin)),
                LaunchDecision::NotStarted(NotStartedReason::CheckMissing)
            );
        }
        for origin in [Origin::LocalBuild, Origin::FromOutside] {
            let no_pattern = LaunchFacts {
                pattern: PatternVerdict::NotChecked,
                ..clean(origin)
            };
            assert_eq!(
                decide(&no_pattern),
                LaunchDecision::NotStarted(NotStartedReason::CheckMissing)
            );
            // Being allow-listed does not excuse a missing check.
            let allowed = LaunchFacts {
                allowance: Allowance::Allowed,
                ..no_pattern
            };
            assert_eq!(
                decide(&allowed),
                LaunchDecision::NotStarted(NotStartedReason::CheckMissing)
            );
        }
        // Signed packages and the base system do not need a pattern scan.
        assert_eq!(decide(&clean(Origin::SignedPackage)), LaunchDecision::Run);
    }

    #[test]
    fn real_time_off_skips_detections_but_keeps_the_first_run_prompt() {
        for check_apps in [true, false] {
            let switches = Switches {
                real_time: false,
                unwanted_apps: true,
                check_apps,
            };
            for origin in ORIGINS {
                let facts = LaunchFacts {
                    hash: HashVerdict::Match {
                        detection: "Test.Trojan",
                        high_confidence: true,
                    },
                    pattern: PatternVerdict::NotChecked,
                    unwanted_pattern: Some("PUP.Test"),
                    switches,
                    ..clean(origin)
                };
                let expected = if origin == Origin::FromOutside && check_apps {
                    LaunchDecision::AskFirstRun
                } else {
                    LaunchDecision::Run
                };
                assert_eq!(decide(&facts), expected, "{switches:?} {origin:?}");
            }
        }
    }

    /// Rules that hold for every input.
    fn check_rules(facts: &LaunchFacts<'_>, decision: LaunchDecision<'_>) {
        let s = facts.switches;
        // A program from outside never runs without the question unless the
        // owner allowed it or turned the question off.
        if s.check_apps && facts.origin == Origin::FromOutside && facts.allowance == Allowance::None
        {
            assert_ne!(decision, LaunchDecision::Run, "{facts:?}");
        }
        // Unwanted apps are never quarantined without asking.
        if let LaunchDecision::BlockAndQuarantine { detection }
        | LaunchDecision::BlockAndAsk { detection } = decision
        {
            assert_eq!(category(detection), Category::Malware, "{facts:?}");
        }
        if let LaunchDecision::AskUnwanted { detection } = decision {
            assert_eq!(category(detection), Category::Unwanted);
            assert!(s.real_time && s.unwanted_apps);
        }
        // With real-time protection off, nothing is blocked or held back
        // for a detection or a missing check.
        if !s.real_time {
            assert!(matches!(
                decision,
                LaunchDecision::Run | LaunchDecision::AskFirstRun
            ));
        }
        // With real-time on, a non-overridden malware hash match never runs.
        if s.real_time
            && let HashVerdict::Match { detection, .. } = facts.hash
            && category(detection) == Category::Malware
            && !facts.allowance.overrides(detection)
        {
            assert!(matches!(
                decision,
                LaunchDecision::BlockAndQuarantine { .. } | LaunchDecision::BlockAndAsk { .. }
            ));
        }
    }

    #[test]
    fn every_combination_is_decided_without_panicking() {
        let hashes = [
            HashVerdict::NotChecked,
            HashVerdict::Clean,
            HashVerdict::Match {
                detection: "A",
                high_confidence: true,
            },
            HashVerdict::Match {
                detection: "B",
                high_confidence: false,
            },
            HashVerdict::Match {
                detection: "PUP.E",
                high_confidence: true,
            },
        ];
        let patterns = [
            PatternVerdict::NotChecked,
            PatternVerdict::Clean,
            PatternVerdict::Match { detection: "A" },
            PatternVerdict::Match { detection: "C" },
            PatternVerdict::Match { detection: "PUP.D" },
        ];
        let allowances = [
            Allowance::None,
            Allowance::Allowed,
            Allowance::AllowedDespite("A"),
            Allowance::AllowedDespite("B"),
            Allowance::AllowedDespite("PUP.E"),
        ];
        for origin in ORIGINS {
            for hash in hashes {
                for pattern in patterns {
                    for allowance in allowances {
                        for unwanted_pattern in [None, Some("PUP.F")] {
                            for switches in all_switches() {
                                let facts = LaunchFacts {
                                    origin,
                                    hash,
                                    pattern,
                                    unwanted_pattern,
                                    allowance,
                                    switches,
                                };
                                check_rules(&facts, decide(&facts));
                            }
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn unwanted_apps_are_asked_about_never_quarantined() {
        for origin in ORIGINS {
            let exact = LaunchFacts {
                hash: HashVerdict::Match {
                    detection: "PUP.Adware.SearchBar",
                    high_confidence: true,
                },
                ..clean(origin)
            };
            assert_eq!(
                decide(&exact),
                LaunchDecision::AskUnwanted {
                    detection: "PUP.Adware.SearchBar"
                }
            );
        }
        let by_pattern = LaunchFacts {
            pattern: PatternVerdict::Match {
                detection: "PUP.Miner.HiddenCoin",
            },
            ..clean(Origin::LocalBuild)
        };
        assert_eq!(
            decide(&by_pattern),
            LaunchDecision::AskUnwanted {
                detection: "PUP.Miner.HiddenCoin"
            }
        );
        let also_found = LaunchFacts {
            unwanted_pattern: Some("PUP.Bundler.OfferPack"),
            ..clean(Origin::FromOutside)
        };
        assert_eq!(
            decide(&also_found),
            LaunchDecision::AskUnwanted {
                detection: "PUP.Bundler.OfferPack"
            }
        );
    }

    #[test]
    fn malware_wins_over_an_unwanted_app() {
        let both = LaunchFacts {
            hash: HashVerdict::Match {
                detection: "PUP.Adware.SearchBar",
                high_confidence: true,
            },
            pattern: PatternVerdict::Match {
                detection: "Trojan.Test",
            },
            unwanted_pattern: Some("PUP.Other"),
            ..clean(Origin::FromOutside)
        };
        assert_eq!(
            decide(&both),
            LaunchDecision::BlockAndAsk {
                detection: "Trojan.Test"
            }
        );
        // With unwanted app blocking off, the malware is still caught.
        let off = LaunchFacts {
            switches: Switches {
                unwanted_apps: false,
                ..Switches::ALL_ON
            },
            ..both
        };
        assert_eq!(
            decide(&off),
            LaunchDecision::BlockAndAsk {
                detection: "Trojan.Test"
            }
        );
    }

    #[test]
    fn unwanted_app_blocking_off_ignores_unwanted_apps_only() {
        let switches = Switches {
            unwanted_apps: false,
            ..Switches::ALL_ON
        };
        let pup = |origin| LaunchFacts {
            hash: HashVerdict::Match {
                detection: "PUP.Adware.SearchBar",
                high_confidence: true,
            },
            switches,
            ..clean(origin)
        };
        assert_eq!(decide(&pup(Origin::LocalBuild)), LaunchDecision::Run);
        // The first-run question is separate and still asked.
        assert_eq!(
            decide(&pup(Origin::FromOutside)),
            LaunchDecision::AskFirstRun
        );
    }

    #[test]
    fn allowing_an_unwanted_app_covers_that_detection_and_the_question() {
        let allowed = LaunchFacts {
            hash: HashVerdict::Match {
                detection: "PUP.Adware.SearchBar",
                high_confidence: true,
            },
            allowance: Allowance::AllowedDespite("PUP.Adware.SearchBar"),
            ..clean(Origin::FromOutside)
        };
        assert_eq!(decide(&allowed), LaunchDecision::Run);
        let other = LaunchFacts {
            unwanted_pattern: Some("PUP.Other"),
            ..allowed
        };
        assert_eq!(
            decide(&other),
            LaunchDecision::AskUnwanted {
                detection: "PUP.Other"
            }
        );
    }

    #[test]
    fn check_apps_off_lets_outside_programs_start_without_the_question() {
        let facts = LaunchFacts {
            switches: Switches {
                check_apps: false,
                ..Switches::ALL_ON
            },
            ..clean(Origin::FromOutside)
        };
        assert_eq!(decide(&facts), LaunchDecision::Run);
        // Malware checks still apply.
        let bad = LaunchFacts {
            hash: HashVerdict::Match {
                detection: "Trojan.Test",
                high_confidence: true,
            },
            ..facts
        };
        assert_eq!(
            decide(&bad),
            LaunchDecision::BlockAndQuarantine {
                detection: "Trojan.Test"
            }
        );
    }

    #[test]
    fn switches_follow_the_settings() {
        use crate::settings::OffFor;
        let mut settings = ProtectionSettings::default();
        assert_eq!(Switches::from_settings(&settings, 0), Switches::ALL_ON);
        for (p, how) in [
            (Protection::RealTime, OffFor::OneHour),
            (Protection::UnwantedApps, OffFor::UntilTurnedOn),
            (Protection::CheckApps, OffFor::UntilTurnedOn),
        ] {
            let w = settings.request_turn_off(p, how, 0).unwrap();
            settings.confirm_turn_off(&w, true, 0).unwrap();
        }
        let none = Switches {
            real_time: false,
            unwanted_apps: false,
            check_apps: false,
        };
        assert_eq!(Switches::from_settings(&settings, 10), none);
        // Real-time comes back after the hour.
        assert_eq!(
            Switches::from_settings(&settings, 3_600),
            Switches {
                real_time: true,
                ..none
            }
        );
    }

    #[test]
    fn unwanted_answers() {
        assert_eq!(
            answer_unwanted(UnwantedAnswer::Remove, false),
            UnwantedOutcome::Quarantine
        );
        assert_eq!(
            answer_unwanted(UnwantedAnswer::DontRun, true),
            UnwantedOutcome::DontRun
        );
        assert_eq!(
            answer_unwanted(UnwantedAnswer::AllowThisApp, false),
            UnwantedOutcome::NeedsPassword
        );
        assert_eq!(
            answer_unwanted(UnwantedAnswer::AllowThisApp, true),
            UnwantedOutcome::RunAndAllowDespite
        );
    }

    #[test]
    fn without_the_service() {
        assert_eq!(
            decide_without_service(Origin::BaseSystem),
            LaunchDecision::Run
        );
        assert_eq!(
            decide_without_service(Origin::SignedPackage),
            LaunchDecision::Run
        );
        for origin in [Origin::LocalBuild, Origin::FromOutside] {
            assert_eq!(
                decide_without_service(origin),
                LaunchDecision::NotStarted(NotStartedReason::ServiceUnavailable)
            );
        }
    }

    #[test]
    fn first_run_answers() {
        assert_eq!(
            answer_first_run(FirstRunAnswer::DontRun, true),
            FirstRunOutcome::DontRun
        );
        assert_eq!(
            answer_first_run(FirstRunAnswer::RunOnce, false),
            FirstRunOutcome::RunOnce
        );
        assert_eq!(
            answer_first_run(FirstRunAnswer::AlwaysAllow, false),
            FirstRunOutcome::NeedsPassword
        );
        assert_eq!(
            answer_first_run(FirstRunAnswer::AlwaysAllow, true),
            FirstRunOutcome::RunAndAllow
        );
    }
}
