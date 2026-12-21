//! Sentinel findings: what recovery found, how sure it is, and which repairs
//! that finding can justify.
//!
//! Design: `docs/security/SENTINEL_FINDINGS.md`,
//! `docs/architecture/fyxa-sentinel.md` section 6 ("Every finding should
//! include evidence, confidence, affected component, and whether the
//! conclusion is confirmed or only suspected. A model-generated explanation
//! is not evidence by itself.") and `docs/security/SECURITY_DESIGN.md`
//! section 6.
//!
//! Two rules live here:
//!
//! 1. **Confidence is earned by evidence.** A finding's confidence can be no
//!    higher than its evidence allows ([`max_confidence`]). The model's own
//!    opinion counts for nothing towards it.
//! 2. **No repair without a finding.** Every step of a repair plan must be
//!    backed by a finding about the same part of the system, in a problem
//!    area that step can fix, and sure enough for the step's level
//!    ([`check_plan`]).
//!
//! Pure logic: no I/O, no allocation, and nothing here holds text.

use crate::fyxa_grants::{Level, RepairOp};
use crate::repair_plan::{Plan, Step, TargetKind};

/// The most evidence items one finding may hold.
pub const MAX_EVIDENCE: usize = 4;

/// The problem areas Sentinel looks at (fyxa-sentinel.md section 6).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Domain {
    /// Boot image missing, damaged, unsigned or not matching its manifest.
    BootImage,
    /// Repeated failed starts or missed health checkpoints.
    RepeatedBootFailure,
    /// Kernel panic or watchdog records.
    KernelCrash,
    /// A system update failed or did not finish.
    FailedUpdate,
    /// A driver failed to load, or a recent driver change.
    Driver,
    /// File system mount or integrity errors.
    FileSystem,
    /// System files whose hash does not match the signed manifest.
    SystemFileMismatch,
    /// A service fails to start, or its settings are invalid.
    Service,
    /// A system settings file is damaged or invalid.
    SystemConfig,
    /// Generated data (caches, indexes) is damaged.
    Cache,
    /// Health signals from the storage device itself.
    StorageHealth,
    /// Memory errors reported by platform diagnostics.
    Memory,
}

/// Where a piece of evidence came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// A signature or signed-manifest hash check failed. Proof.
    SignatureOrHashCheck,
    /// The boot-state or A/B slot record shows failed starts. Proof.
    BootRecord,
    /// A file system refused to mount or failed its own check. Proof.
    MountCheck,
    /// A validated kernel crash record. Signal.
    CrashRecord,
    /// A driver load failure report. Signal.
    DriverReport,
    /// A service start failure report. Signal.
    ServiceReport,
    /// A recent change from the update or package history. Signal.
    ChangeHistory,
    /// Storage device health data. Signal.
    StorageReport,
    /// A memory test or platform memory error report. Signal.
    MemoryReport,
    /// The local model said so. Never counts towards confidence.
    Model,
}

/// How much a source can prove on its own.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Strength {
    /// An opinion. Shown to the owner, never counted.
    Opinion,
    /// Points at a cause but could have other explanations.
    Signal,
    /// A check that cannot pass by accident.
    Proof,
}

impl Source {
    /// How much this source proves on its own.
    pub const fn strength(self) -> Strength {
        match self {
            Source::SignatureOrHashCheck | Source::BootRecord | Source::MountCheck => {
                Strength::Proof
            }
            Source::CrashRecord
            | Source::DriverReport
            | Source::ServiceReport
            | Source::ChangeHistory
            | Source::StorageReport
            | Source::MemoryReport => Strength::Signal,
            Source::Model => Strength::Opinion,
        }
    }
}

/// How sure Sentinel is. Ordered: `Possible < Likely < Confirmed`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Confidence {
    /// Shown as "maybe". Can justify no repair.
    Possible,
    /// Two separate signals agree, or one proof. Enough for steps the owner
    /// confirms.
    Likely,
    /// A proof plus another separate source. Enough for any allowed step.
    Confirmed,
}

/// One piece of evidence: its source and a reference number (a journal
/// entry, a record sequence, a log position). Never text.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Evidence {
    pub source: Source,
    pub reference: u64,
}

/// A finding about one part of the system.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Finding {
    pub domain: Domain,
    /// The part of the system it is about, as a repair target: for example
    /// a service id, a driver package id or a slot.
    pub target: (TargetKind, u32),
    pub confidence: Confidence,
    evidence: [Option<Evidence>; MAX_EVIDENCE],
    count: usize,
}

/// Why a finding was refused.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FindingError {
    /// No evidence, or more than [`MAX_EVIDENCE`].
    EvidenceCount,
    /// The same source and reference listed twice.
    DuplicateEvidence,
    /// The claimed confidence is higher than the evidence allows.
    Overclaimed,
    /// The target kind does not fit the problem area.
    TargetKind,
}

/// The highest confidence a set of evidence allows.
///
/// Only distinct sources count: three service reports are one signal.
/// The model never counts.
pub fn max_confidence(evidence: &[Evidence]) -> Confidence {
    let mut kinds = [None::<Source>; MAX_EVIDENCE + 8];
    let mut distinct = 0usize;
    let mut proofs = 0usize;
    for item in evidence {
        if item.source.strength() == Strength::Opinion {
            continue;
        }
        if kinds[..distinct].contains(&Some(item.source)) {
            continue;
        }
        if distinct < kinds.len() {
            kinds[distinct] = Some(item.source);
            distinct += 1;
        }
        if item.source.strength() == Strength::Proof {
            proofs += 1;
        }
    }
    if proofs >= 1 && distinct >= 2 {
        Confidence::Confirmed
    } else if proofs >= 1 || distinct >= 2 {
        Confidence::Likely
    } else {
        Confidence::Possible
    }
}

/// The target kinds a problem area can be about.
pub const fn domain_fits(domain: Domain, kind: TargetKind) -> bool {
    use TargetKind as K;
    match domain {
        Domain::BootImage | Domain::RepeatedBootFailure | Domain::KernelCrash => {
            matches!(kind, K::WorkingSlot | K::FailedUpdate | K::RecoveryPoint)
        }
        Domain::FailedUpdate => matches!(kind, K::FailedUpdate | K::WorkingSlot),
        Domain::Driver => matches!(kind, K::DriverVersion),
        Domain::FileSystem => matches!(kind, K::Volume | K::RecoveryPoint),
        Domain::SystemFileMismatch => {
            matches!(kind, K::WorkingSlot | K::RecoveryPoint | K::Config)
        }
        Domain::Service => matches!(kind, K::OptionalService),
        Domain::SystemConfig => matches!(kind, K::Config),
        Domain::Cache => matches!(kind, K::Cache),
        // Hardware problems: Sentinel reports them, but no software repair
        // targets them.
        Domain::StorageHealth | Domain::Memory => false,
    }
}

impl Finding {
    /// Build a finding, checking its evidence and confidence.
    pub fn new(
        domain: Domain,
        target: (TargetKind, u32),
        confidence: Confidence,
        evidence: &[Evidence],
    ) -> Result<Finding, FindingError> {
        if evidence.is_empty() || evidence.len() > MAX_EVIDENCE {
            return Err(FindingError::EvidenceCount);
        }
        for (i, a) in evidence.iter().enumerate() {
            if evidence[..i].contains(a) {
                return Err(FindingError::DuplicateEvidence);
            }
        }
        if confidence > max_confidence(evidence) {
            return Err(FindingError::Overclaimed);
        }
        if !domain_fits(domain, target.0) {
            return Err(FindingError::TargetKind);
        }
        let mut stored = [None; MAX_EVIDENCE];
        for (slot, item) in stored.iter_mut().zip(evidence) {
            *slot = Some(*item);
        }
        Ok(Finding {
            domain,
            target,
            confidence,
            evidence: stored,
            count: evidence.len(),
        })
    }

    /// The evidence, in the order given.
    pub fn evidence(&self) -> impl Iterator<Item = Evidence> + '_ {
        self.evidence[..self.count].iter().flatten().copied()
    }
}

/// The problem areas a repair operation can fix.
pub const fn op_fixes(op: RepairOp, domain: Domain) -> bool {
    use Domain as D;
    match op {
        RepairOp::BootPreviousSlot => matches!(
            domain,
            D::BootImage
                | D::RepeatedBootFailure
                | D::KernelCrash
                | D::FailedUpdate
                | D::SystemFileMismatch
        ),
        RepairOp::RollbackFailedUpdate => matches!(
            domain,
            D::FailedUpdate | D::RepeatedBootFailure | D::KernelCrash | D::BootImage
        ),
        RepairOp::RebuildCaches => matches!(domain, D::Cache),
        RepairOp::RestoreSystemConfig => matches!(domain, D::SystemConfig | D::SystemFileMismatch),
        RepairOp::RevertDriver => matches!(domain, D::Driver),
        RepairOp::DisableFailingService => matches!(domain, D::Service),
        RepairOp::RepairFilesystemMetadata => matches!(domain, D::FileSystem),
        RepairOp::BroaderRollback => matches!(
            domain,
            D::BootImage
                | D::RepeatedBootFailure
                | D::KernelCrash
                | D::FileSystem
                | D::SystemFileMismatch
        ),
        RepairOp::Format
        | RepairOp::Repartition
        | RepairOp::DeleteUserFiles
        | RepairOp::Reinstall
        | RepairOp::ChangeSecureBootKeys
        | RepairOp::ChangeFirmware => false,
    }
}

/// The confidence a step's level needs.
pub const fn needed_confidence(level: Level) -> Option<Confidence> {
    match level {
        // Runs without asking, so it must rest on a proof plus another source.
        Level::Automatic => Some(Confidence::Confirmed),
        // The owner sees the finding and decides.
        Level::Confirm => Some(Confidence::Likely),
        // Bigger changes: the owner decides, but only on solid ground.
        Level::Protected => Some(Confidence::Confirmed),
        Level::Never => None,
    }
}

/// Is this step backed by one of the findings?
///
/// The finding must be about the same target (kind and id), in a problem
/// area the step's operation can fix, and sure enough for its level.
pub fn step_supported(step: &Step, findings: &[Finding]) -> bool {
    let op = step.op();
    let Some(needed) = needed_confidence(op.level()) else {
        return false;
    };
    let (kind, id, _) = step.target();
    findings
        .iter()
        .any(|f| f.target == (kind, id) && op_fixes(op, f.domain) && f.confidence >= needed)
}

/// Check that every step of a plan is backed by a finding. Returns the index
/// of the first step that is not; the executor then refuses the whole plan.
pub fn check_plan(plan: &Plan, findings: &[Finding]) -> Result<(), usize> {
    for (index, step) in plan.steps().enumerate() {
        if !step_supported(&step, findings) {
            return Err(index);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fyxa_grants::PlanSource;
    use crate::repair_plan::Slot;

    const ALL_SOURCES: [Source; 10] = [
        Source::SignatureOrHashCheck,
        Source::BootRecord,
        Source::MountCheck,
        Source::CrashRecord,
        Source::DriverReport,
        Source::ServiceReport,
        Source::ChangeHistory,
        Source::StorageReport,
        Source::MemoryReport,
        Source::Model,
    ];

    const ALL_DOMAINS: [Domain; 12] = [
        Domain::BootImage,
        Domain::RepeatedBootFailure,
        Domain::KernelCrash,
        Domain::FailedUpdate,
        Domain::Driver,
        Domain::FileSystem,
        Domain::SystemFileMismatch,
        Domain::Service,
        Domain::SystemConfig,
        Domain::Cache,
        Domain::StorageHealth,
        Domain::Memory,
    ];

    const ALL_KINDS: [TargetKind; 8] = [
        TargetKind::WorkingSlot,
        TargetKind::FailedUpdate,
        TargetKind::Cache,
        TargetKind::Config,
        TargetKind::DriverVersion,
        TargetKind::OptionalService,
        TargetKind::Volume,
        TargetKind::RecoveryPoint,
    ];

    fn ev(source: Source, reference: u64) -> Evidence {
        Evidence { source, reference }
    }

    #[test]
    fn confidence_from_evidence() {
        use Confidence::*;
        use Source as S;
        assert_eq!(max_confidence(&[]), Possible);
        assert_eq!(max_confidence(&[ev(S::Model, 1)]), Possible);
        assert_eq!(
            max_confidence(&[ev(S::Model, 1), ev(S::Model, 2), ev(S::Model, 3)]),
            Possible
        );
        assert_eq!(max_confidence(&[ev(S::ServiceReport, 1)]), Possible);
        // The same source twice is one signal.
        assert_eq!(
            max_confidence(&[ev(S::ServiceReport, 1), ev(S::ServiceReport, 2)]),
            Possible
        );
        assert_eq!(
            max_confidence(&[ev(S::ServiceReport, 1), ev(S::ChangeHistory, 2)]),
            Likely
        );
        assert_eq!(max_confidence(&[ev(S::BootRecord, 1)]), Likely);
        assert_eq!(
            max_confidence(&[ev(S::BootRecord, 1), ev(S::Model, 2)]),
            Likely
        );
        assert_eq!(
            max_confidence(&[ev(S::BootRecord, 1), ev(S::BootRecord, 2)]),
            Likely
        );
        assert_eq!(
            max_confidence(&[ev(S::BootRecord, 1), ev(S::CrashRecord, 2)]),
            Confirmed
        );
        assert_eq!(
            max_confidence(&[ev(S::SignatureOrHashCheck, 1), ev(S::MountCheck, 2)]),
            Confirmed
        );
    }

    #[test]
    fn the_model_never_raises_confidence() {
        // For every set of up to three real sources, adding model evidence
        // changes nothing.
        let real = &ALL_SOURCES[..9];
        for a in real {
            for b in real {
                for c in real {
                    let base = [ev(*a, 1), ev(*b, 2), ev(*c, 3)];
                    let with_model = [ev(*a, 1), ev(*b, 2), ev(*c, 3), ev(Source::Model, 4)];
                    assert_eq!(max_confidence(&base), max_confidence(&with_model));
                    assert_eq!(
                        max_confidence(&base[..1]),
                        max_confidence(&[base[0], ev(Source::Model, 9)])
                    );
                }
            }
        }
    }

    #[test]
    fn strength_table() {
        let proofs = ALL_SOURCES
            .iter()
            .filter(|s| s.strength() == Strength::Proof)
            .count();
        let opinions = ALL_SOURCES
            .iter()
            .filter(|s| s.strength() == Strength::Opinion)
            .count();
        assert_eq!(proofs, 3);
        assert_eq!(opinions, 1);
        assert_eq!(Source::Model.strength(), Strength::Opinion);
    }

    #[test]
    fn finding_rules() {
        let target = (TargetKind::OptionalService, 9);
        let two = [ev(Source::ServiceReport, 1), ev(Source::ChangeHistory, 2)];
        assert!(Finding::new(Domain::Service, target, Confidence::Likely, &two).is_ok());
        assert_eq!(
            Finding::new(Domain::Service, target, Confidence::Confirmed, &two),
            Err(FindingError::Overclaimed)
        );
        assert_eq!(
            Finding::new(Domain::Service, target, Confidence::Possible, &[]),
            Err(FindingError::EvidenceCount)
        );
        let five = [
            ev(Source::ServiceReport, 1),
            ev(Source::ChangeHistory, 2),
            ev(Source::CrashRecord, 3),
            ev(Source::BootRecord, 4),
            ev(Source::Model, 5),
        ];
        assert_eq!(
            Finding::new(Domain::Service, target, Confidence::Possible, &five),
            Err(FindingError::EvidenceCount)
        );
        assert_eq!(
            Finding::new(
                Domain::Service,
                target,
                Confidence::Possible,
                &[ev(Source::ServiceReport, 1), ev(Source::ServiceReport, 1)]
            ),
            Err(FindingError::DuplicateEvidence)
        );
        assert_eq!(
            Finding::new(
                Domain::Service,
                (TargetKind::Cache, 9),
                Confidence::Likely,
                &two
            ),
            Err(FindingError::TargetKind)
        );
        let f = Finding::new(Domain::Service, target, Confidence::Possible, &two).unwrap();
        assert!(f.evidence().eq(two.iter().copied()));
    }

    #[test]
    fn hardware_findings_justify_no_repair() {
        for kind in ALL_KINDS {
            assert!(!domain_fits(Domain::StorageHealth, kind));
            assert!(!domain_fits(Domain::Memory, kind));
        }
        for op in RepairOp::ALL {
            assert!(!op_fixes(op, Domain::StorageHealth), "{op:?}");
            assert!(!op_fixes(op, Domain::Memory), "{op:?}");
        }
    }

    #[test]
    fn never_operations_fix_nothing() {
        for op in RepairOp::ALL {
            if op.level() == Level::Never {
                assert_eq!(needed_confidence(op.level()), None);
                for d in ALL_DOMAINS {
                    assert!(!op_fixes(op, d), "{op:?} {d:?}");
                }
            }
        }
    }

    #[test]
    fn every_allowed_operation_fixes_something_it_can_target() {
        // For each allowed op there is a domain it fixes whose target kind
        // matches the op's own target kind, so a finding can back it.
        let steps = [
            Step::BootPreviousSlot { slot: Slot::A },
            Step::RollbackFailedUpdate,
            Step::RebuildCache { cache: 1 },
            Step::RestoreSystemConfig { config: 1 },
            Step::RevertDriver {
                package: 1,
                version: 1,
            },
            Step::DisableService { service: 1 },
            Step::RepairFilesystemMetadata { volume: 1 },
            Step::BroaderRollback { point: 1 },
        ];
        for step in steps {
            let (kind, _, _) = step.target();
            let ok = ALL_DOMAINS
                .iter()
                .any(|d| op_fixes(step.op(), *d) && domain_fits(*d, kind));
            assert!(ok, "{step:?}");
        }
    }

    fn confirmed(domain: Domain, kind: TargetKind, id: u32) -> Finding {
        Finding::new(
            domain,
            (kind, id),
            Confidence::Confirmed,
            &[ev(Source::BootRecord, 1), ev(Source::CrashRecord, 2)],
        )
        .unwrap()
    }

    fn likely(domain: Domain, kind: TargetKind, id: u32) -> Finding {
        Finding::new(
            domain,
            (kind, id),
            Confidence::Likely,
            &[ev(Source::ServiceReport, 1), ev(Source::ChangeHistory, 2)],
        )
        .unwrap()
    }

    #[test]
    fn steps_need_a_matching_finding() {
        let service = Step::DisableService { service: 9 };
        assert!(!step_supported(&service, &[]));
        // Same area, same target: yes (Confirm level needs Likely).
        assert!(step_supported(
            &service,
            &[likely(Domain::Service, TargetKind::OptionalService, 9)]
        ));
        // Another service: no.
        assert!(!step_supported(
            &service,
            &[likely(Domain::Service, TargetKind::OptionalService, 8)]
        ));
        // Possible is not enough.
        let maybe = Finding::new(
            Domain::Service,
            (TargetKind::OptionalService, 9),
            Confidence::Possible,
            &[ev(Source::Model, 1)],
        )
        .unwrap();
        assert!(!step_supported(&service, &[maybe]));

        // Automatic steps need Confirmed.
        let cache = Step::RebuildCache { cache: 4 };
        assert!(!step_supported(
            &cache,
            &[Finding::new(
                Domain::Cache,
                (TargetKind::Cache, 4),
                Confidence::Likely,
                &[ev(Source::ServiceReport, 1), ev(Source::ChangeHistory, 2)]
            )
            .unwrap()]
        ));
        assert!(step_supported(
            &cache,
            &[confirmed(Domain::Cache, TargetKind::Cache, 4)]
        ));

        // A finding in an area the step can't fix: no.
        let slot = Step::BootPreviousSlot { slot: Slot::B };
        assert!(!step_supported(
            &slot,
            &[Finding::new(
                Domain::SystemConfig,
                (TargetKind::Config, 1),
                Confidence::Confirmed,
                &[
                    ev(Source::SignatureOrHashCheck, 1),
                    ev(Source::ChangeHistory, 2)
                ]
            )
            .unwrap()]
        ));
        assert!(step_supported(
            &slot,
            &[confirmed(
                Domain::RepeatedBootFailure,
                TargetKind::WorkingSlot,
                1
            )]
        ));
        // Wrong slot.
        assert!(!step_supported(
            &slot,
            &[confirmed(
                Domain::RepeatedBootFailure,
                TargetKind::WorkingSlot,
                0
            )]
        ));

        // Protected steps need Confirmed.
        let fs = Step::RepairFilesystemMetadata { volume: 2 };
        let fs_likely = Finding::new(
            Domain::FileSystem,
            (TargetKind::Volume, 2),
            Confidence::Likely,
            &[ev(Source::MountCheck, 1)],
        )
        .unwrap();
        assert!(!step_supported(&fs, &[fs_likely]));
        let fs_sure = Finding::new(
            Domain::FileSystem,
            (TargetKind::Volume, 2),
            Confidence::Confirmed,
            &[ev(Source::MountCheck, 1), ev(Source::StorageReport, 2)],
        )
        .unwrap();
        assert!(step_supported(&fs, &[fs_likely, fs_sure]));
    }

    #[test]
    fn step_and_area_must_match_even_for_a_hand_built_finding() {
        // Built directly (skipping Finding::new) so that only the
        // operation-to-area rule can refuse it.
        let odd = Finding {
            domain: Domain::Service,
            target: (TargetKind::WorkingSlot, 1),
            confidence: Confidence::Confirmed,
            evidence: [None; MAX_EVIDENCE],
            count: 0,
        };
        assert!(!step_supported(
            &Step::BootPreviousSlot { slot: Slot::B },
            &[odd]
        ));
        assert!(op_fixes(RepairOp::RebuildCaches, Domain::Cache));
        for d in ALL_DOMAINS {
            if d != Domain::Cache {
                assert!(!op_fixes(RepairOp::RebuildCaches, d), "{d:?}");
            }
        }
        assert!(!op_fixes(RepairOp::RevertDriver, Domain::Service));
        assert!(!op_fixes(RepairOp::DisableFailingService, Domain::Driver));
    }

    #[test]
    fn whole_plans_are_checked() {
        let plan = Plan::new(
            PlanSource::Fyxa,
            &[
                Step::DisableService { service: 9 },
                Step::RevertDriver {
                    package: 3,
                    version: 2,
                },
                Step::RollbackFailedUpdate,
            ],
        )
        .unwrap();
        let mut findings = [
            likely(Domain::Service, TargetKind::OptionalService, 9),
            likely(Domain::Driver, TargetKind::DriverVersion, 3),
            confirmed(Domain::FailedUpdate, TargetKind::FailedUpdate, 0),
        ];
        assert_eq!(check_plan(&plan, &findings), Ok(()));
        findings[2] = likely(Domain::FailedUpdate, TargetKind::FailedUpdate, 0);
        assert_eq!(check_plan(&plan, &findings), Err(2));
        assert_eq!(check_plan(&plan, &findings[..1]), Err(1));
        assert_eq!(check_plan(&plan, &[]), Err(0));
    }

    /// Exhaustive check over every source pair: a finding built with any
    /// claimed confidence is accepted exactly when the evidence allows it.
    #[test]
    fn overclaiming_is_always_caught() {
        let levels = [
            Confidence::Possible,
            Confidence::Likely,
            Confidence::Confirmed,
        ];
        for a in ALL_SOURCES {
            for b in ALL_SOURCES {
                let evidence = [ev(a, 1), ev(b, 2)];
                let max = max_confidence(&evidence);
                for c in levels {
                    let result = Finding::new(
                        Domain::Service,
                        (TargetKind::OptionalService, 1),
                        c,
                        &evidence,
                    );
                    assert_eq!(result.is_ok(), c <= max, "{a:?} {b:?} {c:?}");
                }
            }
        }
    }
}
