//! The launch decision: may this program start? (`docs/security/WRAITH.md`
//! section 3.2.)
//!
//! Pure logic over facts the WRAITH service gathers: where the file came
//! from, what the hash list and the pattern matcher said, whether the owner
//! allowed the file, and whether protection is on. The process loader acts
//! on the answer; this module never touches a file.
//!
//! Fail closed: when a check that the file's origin needs is missing, a
//! program from outside the system is not started. The base system is the
//! one exception, because it was already checked at boot and refusing it
//! would leave the machine unusable.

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

/// Whether WRAITH's detections are applied right now (WRAITH.md section 7).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Protection {
    On,
    /// Paused by the owner with the password; comes back on its own.
    Paused,
    /// Launch checks turned off by the owner with the password.
    Off,
}

/// Everything the decision looks at.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LaunchFacts<'a> {
    pub origin: Origin,
    pub hash: HashVerdict<'a>,
    pub pattern: PatternVerdict<'a>,
    pub allowance: Allowance<'a>,
    pub protection: Protection,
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
    /// Not started, and the screen explains why.
    NotStarted(NotStartedReason),
}

/// Which checks each origin needs before it may run.
const fn needs_pattern_scan(origin: Origin) -> bool {
    matches!(origin, Origin::LocalBuild | Origin::FromOutside)
}

/// Decides whether a program may start.
pub fn decide<'a>(facts: &LaunchFacts<'a>) -> LaunchDecision<'a> {
    if facts.protection == Protection::On {
        if let HashVerdict::Match {
            detection,
            high_confidence,
        } = facts.hash
            && !facts.allowance.overrides(detection)
        {
            return if high_confidence {
                LaunchDecision::BlockAndQuarantine { detection }
            } else {
                LaunchDecision::BlockAndAsk { detection }
            };
        }
        if let PatternVerdict::Match { detection } = facts.pattern
            && !facts.allowance.overrides(detection)
        {
            return LaunchDecision::BlockAndAsk { detection };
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

    // The first-run prompt is a consent step, not a detection, so it stays
    // even while protection is paused or off.
    if facts.origin == Origin::FromOutside && !facts.allowance.is_allowed() {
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

#[cfg(test)]
mod tests {
    use super::*;

    const ORIGINS: [Origin; 4] = [
        Origin::BaseSystem,
        Origin::SignedPackage,
        Origin::LocalBuild,
        Origin::FromOutside,
    ];
    const PROTECTIONS: [Protection; 3] = [Protection::On, Protection::Paused, Protection::Off];

    fn clean(origin: Origin) -> LaunchFacts<'static> {
        LaunchFacts {
            origin,
            hash: HashVerdict::Clean,
            pattern: if needs_pattern_scan(origin) {
                PatternVerdict::Clean
            } else {
                PatternVerdict::NotChecked
            },
            allowance: Allowance::None,
            protection: Protection::On,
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
    fn paused_or_off_skips_detections_but_keeps_the_first_run_prompt() {
        for protection in [Protection::Paused, Protection::Off] {
            for origin in ORIGINS {
                let facts = LaunchFacts {
                    hash: HashVerdict::Match {
                        detection: "Test.Trojan",
                        high_confidence: true,
                    },
                    pattern: PatternVerdict::NotChecked,
                    protection,
                    ..clean(origin)
                };
                let expected = if origin == Origin::FromOutside {
                    LaunchDecision::AskFirstRun
                } else {
                    LaunchDecision::Run
                };
                assert_eq!(decide(&facts), expected, "{protection:?} {origin:?}");
            }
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
        ];
        let patterns = [
            PatternVerdict::NotChecked,
            PatternVerdict::Clean,
            PatternVerdict::Match { detection: "A" },
            PatternVerdict::Match { detection: "C" },
        ];
        let allowances = [
            Allowance::None,
            Allowance::Allowed,
            Allowance::AllowedDespite("A"),
            Allowance::AllowedDespite("B"),
        ];
        for origin in ORIGINS {
            for hash in hashes {
                for pattern in patterns {
                    for allowance in allowances {
                        for protection in PROTECTIONS {
                            let facts = LaunchFacts {
                                origin,
                                hash,
                                pattern,
                                allowance,
                                protection,
                            };
                            let decision = decide(&facts);
                            // A program from outside never runs without the
                            // prompt unless the owner allowed it.
                            if origin == Origin::FromOutside && allowance == Allowance::None {
                                assert_ne!(decision, LaunchDecision::Run);
                            }
                            // With protection on, a non-overridden hash match
                            // never runs.
                            if protection == Protection::On
                                && let HashVerdict::Match { detection, .. } = hash
                                && !allowance.overrides(detection)
                            {
                                assert!(matches!(
                                    decision,
                                    LaunchDecision::BlockAndQuarantine { .. }
                                        | LaunchDecision::BlockAndAsk { .. }
                                ));
                            }
                        }
                    }
                }
            }
        }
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
