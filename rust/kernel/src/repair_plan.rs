//! The typed repair plan format ("SSRP" version 1).
//!
//! A repair plan is the only thing Sentinel's deterministic rules or Fyxa's
//! local model can hand to the repair executor. Design:
//! `docs/security/REPAIR_PLAN.md` and `docs/security/SECURITY_DESIGN.md`
//! section 6.2.
//!
//! The format is built so that a plan cannot carry anything dangerous:
//!
//! - It is fixed-size binary: a 16-byte header and up to 16 steps of 16 bytes.
//!   There are no strings, so no paths, shell text, scripts or file names.
//! - Each step names one operation from the fixed allowlist in
//!   [`crate::fyxa_grants::RepairOp`] and opaque numeric targets (a slot, a
//!   cache id, a service id ...). The executor looks targets up in its own
//!   inventory with [`check_targets`]; it never treats one as a path.
//! - A Never-level operation (format, repartition, delete user files,
//!   reinstall, Secure Boot keys, firmware) cannot be expressed as a [`Step`].
//!   A plan that asks for one is refused whole.
//! - Every reserved byte must be zero, every size must be exact, and steps
//!   must not repeat or conflict, so a plan has one meaning only.
//!
//! Decoding a plan only proves it is well formed. Each step still goes
//! through [`crate::fyxa_grants::check_step`] (grants, preconditions, owner
//! confirmation) before it runs.
//!
//! This module is pure logic. It does no I/O and never allocates.

use crate::fyxa_grants::{Level, PlanSource, RepairOp};

/// "SSRP" in file order.
pub const MAGIC: [u8; 4] = *b"SSRP";
/// The only format version this code reads and writes.
pub const VERSION: u16 = 1;
/// Size of the plan header in bytes.
pub const HEADER_SIZE: usize = 16;
/// Size of one step in bytes.
pub const STEP_SIZE: usize = 16;
/// The most steps a plan may hold.
pub const MAX_STEPS: usize = 16;
/// The largest valid plan in bytes.
pub const MAX_PLAN_SIZE: usize = HEADER_SIZE + STEP_SIZE * MAX_STEPS;

/// Wire value of [`PlanSource::Sentinel`].
pub const SOURCE_SENTINEL: u8 = 1;
/// Wire value of [`PlanSource::Fyxa`].
pub const SOURCE_FYXA: u8 = 2;

/// One of the two A/B system slots.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    A,
    B,
}

impl Slot {
    const fn wire(self) -> u32 {
        match self {
            Slot::A => 0,
            Slot::B => 1,
        }
    }

    const fn from_wire(value: u32) -> Option<Slot> {
        match value {
            0 => Some(Slot::A),
            1 => Some(Slot::B),
            _ => None,
        }
    }
}

/// One step of a decoded plan. Every variant is an allowed operation; there
/// is no variant for a Never-level operation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
    /// Start the other, previously working system slot.
    BootPreviousSlot { slot: Slot },
    /// Undo the update that is failing its trial boot.
    RollbackFailedUpdate,
    /// Throw away and rebuild one cache of generated data.
    RebuildCache { cache: u32 },
    /// Put back one system settings file from its checked copy.
    RestoreSystemConfig { config: u32 },
    /// Go back to an earlier, checked version of one driver package.
    RevertDriver { package: u32, version: u32 },
    /// Stop one optional service from starting.
    DisableService { service: u32 },
    /// Repair the file system records of one volume.
    RepairFilesystemMetadata { volume: u32 },
    /// Go back to one recovery point.
    BroaderRollback { point: u32 },
}

/// What kind of thing a step's target is, for the inventory lookup.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TargetKind {
    /// A system slot that holds a working system (id 0 = A, 1 = B).
    WorkingSlot,
    /// An update that is failing its trial boot (id is always 0).
    FailedUpdate,
    Cache,
    /// A system settings file with a checked copy.
    Config,
    /// A driver package and an earlier checked version of it (id, extra).
    DriverVersion,
    /// An optional service (one that startup does not need).
    OptionalService,
    Volume,
    RecoveryPoint,
}

impl Step {
    /// The allowlisted operation this step performs.
    pub const fn op(&self) -> RepairOp {
        match self {
            Step::BootPreviousSlot { .. } => RepairOp::BootPreviousSlot,
            Step::RollbackFailedUpdate => RepairOp::RollbackFailedUpdate,
            Step::RebuildCache { .. } => RepairOp::RebuildCaches,
            Step::RestoreSystemConfig { .. } => RepairOp::RestoreSystemConfig,
            Step::RevertDriver { .. } => RepairOp::RevertDriver,
            Step::DisableService { .. } => RepairOp::DisableFailingService,
            Step::RepairFilesystemMetadata { .. } => RepairOp::RepairFilesystemMetadata,
            Step::BroaderRollback { .. } => RepairOp::BroaderRollback,
        }
    }

    /// The target the executor must find in its inventory: kind, id, extra.
    pub const fn target(&self) -> (TargetKind, u32, u32) {
        match *self {
            Step::BootPreviousSlot { slot } => (TargetKind::WorkingSlot, slot.wire(), 0),
            Step::RollbackFailedUpdate => (TargetKind::FailedUpdate, 0, 0),
            Step::RebuildCache { cache } => (TargetKind::Cache, cache, 0),
            Step::RestoreSystemConfig { config } => (TargetKind::Config, config, 0),
            Step::RevertDriver { package, version } => {
                (TargetKind::DriverVersion, package, version)
            }
            Step::DisableService { service } => (TargetKind::OptionalService, service, 0),
            Step::RepairFilesystemMetadata { volume } => (TargetKind::Volume, volume, 0),
            Step::BroaderRollback { point } => (TargetKind::RecoveryPoint, point, 0),
        }
    }

    /// True for steps that change which system starts next. The executor
    /// restarts after such a step, so it must be the plan's last step, and a
    /// plan may hold only one.
    pub const fn changes_boot(&self) -> bool {
        matches!(
            self,
            Step::BootPreviousSlot { .. }
                | Step::RollbackFailedUpdate
                | Step::BroaderRollback { .. }
        )
    }

    /// Two steps that act on the same thing are duplicates, even with a
    /// different extra value (for example two versions of one driver).
    fn same_target(&self, other: &Step) -> bool {
        let (kind_a, id_a, _) = self.target();
        let (kind_b, id_b, _) = other.target();
        self.op() == other.op() && kind_a == kind_b && id_a == id_b
    }

    fn decode(code: u16, target: u32, extra: u32) -> Result<Step, StepError> {
        let op = RepairOp::from_code(code).ok_or(StepError::UnknownOperation)?;
        if op.level() == Level::Never {
            return Err(StepError::NeverOperation);
        }
        let nonzero = |value: u32| {
            if value == 0 {
                Err(StepError::BadTarget)
            } else {
                Ok(value)
            }
        };
        let no_extra = || {
            if extra == 0 {
                Ok(())
            } else {
                Err(StepError::BadTarget)
            }
        };
        Ok(match op {
            RepairOp::BootPreviousSlot => {
                no_extra()?;
                Step::BootPreviousSlot {
                    slot: Slot::from_wire(target).ok_or(StepError::BadTarget)?,
                }
            }
            RepairOp::RollbackFailedUpdate => {
                no_extra()?;
                if target != 0 {
                    return Err(StepError::BadTarget);
                }
                Step::RollbackFailedUpdate
            }
            RepairOp::RebuildCaches => {
                no_extra()?;
                Step::RebuildCache {
                    cache: nonzero(target)?,
                }
            }
            RepairOp::RestoreSystemConfig => {
                no_extra()?;
                Step::RestoreSystemConfig {
                    config: nonzero(target)?,
                }
            }
            RepairOp::RevertDriver => Step::RevertDriver {
                package: nonzero(target)?,
                version: nonzero(extra)?,
            },
            RepairOp::DisableFailingService => {
                no_extra()?;
                Step::DisableService {
                    service: nonzero(target)?,
                }
            }
            RepairOp::RepairFilesystemMetadata => {
                no_extra()?;
                Step::RepairFilesystemMetadata {
                    volume: nonzero(target)?,
                }
            }
            RepairOp::BroaderRollback => {
                no_extra()?;
                Step::BroaderRollback {
                    point: nonzero(target)?,
                }
            }
            // Never-level operations were refused above.
            RepairOp::Format
            | RepairOp::Repartition
            | RepairOp::DeleteUserFiles
            | RepairOp::Reinstall
            | RepairOp::ChangeSecureBootKeys
            | RepairOp::ChangeFirmware => return Err(StepError::NeverOperation),
        })
    }
}

/// Why one step was refused while decoding.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StepError {
    /// The operation code is not in the allowlist.
    UnknownOperation,
    /// The operation is at the Never level.
    NeverOperation,
    /// A reserved field is not zero.
    Reserved,
    /// The target or extra value is not valid for this operation.
    BadTarget,
    /// The same operation on the same target appears earlier in the plan.
    Duplicate,
    /// A step after the one that changes which system starts next. This
    /// also covers a second step that changes which system starts.
    AfterBootChange,
}

/// Why a whole plan was refused. A refused plan runs no steps at all.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PlanError {
    /// Not exactly header plus `step_count` steps.
    Size,
    Magic,
    Version,
    HeaderSize,
    /// Zero steps, or more than [`MAX_STEPS`].
    StepCount,
    Source,
    /// A reserved header byte is not zero.
    Reserved,
    /// Step number `index` (from 0) was refused.
    Step {
        index: usize,
        error: StepError,
    },
}

/// A decoded, well-formed plan.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Plan {
    source: PlanSource,
    steps: [Option<Step>; MAX_STEPS],
    len: usize,
}

impl Plan {
    /// Build a plan from steps, applying the same rules as [`decode`].
    pub fn new(source: PlanSource, steps: &[Step]) -> Result<Plan, PlanError> {
        if steps.is_empty() || steps.len() > MAX_STEPS {
            return Err(PlanError::StepCount);
        }
        let mut plan = Plan {
            source,
            steps: [None; MAX_STEPS],
            len: 0,
        };
        for (index, step) in steps.iter().enumerate() {
            plan.push(*step)
                .map_err(|error| PlanError::Step { index, error })?;
        }
        Ok(plan)
    }

    fn push(&mut self, step: Step) -> Result<(), StepError> {
        for earlier in self.steps() {
            if earlier.changes_boot() {
                return Err(StepError::AfterBootChange);
            }
            if earlier.same_target(&step) {
                return Err(StepError::Duplicate);
            }
        }
        // Reached only when no earlier step changes boot, so a boot change
        // here is the first one; a second one fails as AfterBootChange.
        self.steps[self.len] = Some(step);
        self.len += 1;
        Ok(())
    }

    /// Where the plan came from.
    pub const fn source(&self) -> PlanSource {
        self.source
    }

    /// Number of steps (1 to [`MAX_STEPS`]).
    pub const fn len(&self) -> usize {
        self.len
    }

    /// A decoded plan always has at least one step.
    pub const fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// The steps, in the order they run.
    pub fn steps(&self) -> impl Iterator<Item = Step> + '_ {
        self.steps[..self.len].iter().flatten().copied()
    }

    /// The step at `index`, if any.
    pub fn step(&self, index: usize) -> Option<Step> {
        if index < self.len {
            self.steps[index]
        } else {
            None
        }
    }

    /// The plan's size on the wire.
    pub const fn encoded_size(&self) -> usize {
        HEADER_SIZE + STEP_SIZE * self.len
    }
}

fn u16_at(data: &[u8], offset: usize) -> u16 {
    u16::from(data[offset]) | (u16::from(data[offset + 1]) << 8)
}

fn u32_at(data: &[u8], offset: usize) -> u32 {
    u32::from(data[offset])
        | (u32::from(data[offset + 1]) << 8)
        | (u32::from(data[offset + 2]) << 16)
        | (u32::from(data[offset + 3]) << 24)
}

fn put_u16(out: &mut [u8], offset: usize, value: u16) {
    out[offset] = value as u8;
    out[offset + 1] = (value >> 8) as u8;
}

fn put_u32(out: &mut [u8], offset: usize, value: u32) {
    out[offset] = value as u8;
    out[offset + 1] = (value >> 8) as u8;
    out[offset + 2] = (value >> 16) as u8;
    out[offset + 3] = (value >> 24) as u8;
}

/// Decode an untrusted plan. Any problem refuses the whole plan.
pub fn decode(data: &[u8]) -> Result<Plan, PlanError> {
    if data.len() < HEADER_SIZE || data.len() > MAX_PLAN_SIZE {
        return Err(PlanError::Size);
    }
    if data[0..4] != MAGIC {
        return Err(PlanError::Magic);
    }
    if u16_at(data, 4) != VERSION {
        return Err(PlanError::Version);
    }
    if usize::from(u16_at(data, 6)) != HEADER_SIZE {
        return Err(PlanError::HeaderSize);
    }
    let count = usize::from(u16_at(data, 8));
    if count == 0 || count > MAX_STEPS {
        return Err(PlanError::StepCount);
    }
    if data.len() != HEADER_SIZE + STEP_SIZE * count {
        return Err(PlanError::Size);
    }
    let source = match data[10] {
        SOURCE_SENTINEL => PlanSource::Sentinel,
        SOURCE_FYXA => PlanSource::Fyxa,
        _ => return Err(PlanError::Source),
    };
    if data[11..HEADER_SIZE].iter().any(|&b| b != 0) {
        return Err(PlanError::Reserved);
    }

    let mut plan = Plan {
        source,
        steps: [None; MAX_STEPS],
        len: 0,
    };
    for index in 0..count {
        let at = HEADER_SIZE + STEP_SIZE * index;
        let fail = |error| PlanError::Step { index, error };
        if u16_at(data, at + 2) != 0 || u32_at(data, at + 12) != 0 {
            return Err(fail(StepError::Reserved));
        }
        let step = Step::decode(u16_at(data, at), u32_at(data, at + 4), u32_at(data, at + 8))
            .map_err(fail)?;
        plan.push(step).map_err(fail)?;
    }
    Ok(plan)
}

/// Write a plan in wire form. Returns the number of bytes written, or `None`
/// if `out` is too small.
pub fn encode(plan: &Plan, out: &mut [u8]) -> Option<usize> {
    let size = plan.encoded_size();
    let out = out.get_mut(..size)?;
    out.fill(0);
    out[0..4].copy_from_slice(&MAGIC);
    put_u16(out, 4, VERSION);
    put_u16(out, 6, HEADER_SIZE as u16);
    put_u16(out, 8, plan.len as u16);
    out[10] = match plan.source {
        PlanSource::Sentinel => SOURCE_SENTINEL,
        PlanSource::Fyxa => SOURCE_FYXA,
    };
    for (index, step) in plan.steps().enumerate() {
        let at = HEADER_SIZE + STEP_SIZE * index;
        let (_, target, extra) = step.target();
        put_u16(out, at, step.op().code());
        put_u32(out, at + 4, target);
        put_u32(out, at + 8, extra);
    }
    Some(size)
}

/// What the executor knows about the system it is repairing.
pub trait Inventory {
    /// True when the thing exists and is a valid target of that kind: for
    /// example a cache Sentinel knows how to rebuild, a service that startup
    /// does not need, or a driver version with a checked copy.
    fn has(&self, kind: TargetKind, id: u32, extra: u32) -> bool;
}

/// Check that every step's target exists. Returns the index of the first
/// step whose target is unknown; the executor then refuses the whole plan.
pub fn check_targets(plan: &Plan, inventory: &impl Inventory) -> Result<(), usize> {
    for (index, step) in plan.steps().enumerate() {
        let (kind, id, extra) = step.target();
        if !inventory.has(kind, id, extra) {
            return Err(index);
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fyxa_grants::{FyxaGrants, StepContext, StepDecision, check_step};

    const ONE_OF_EACH_NON_BOOT: [Step; 5] = [
        Step::RebuildCache { cache: 7 },
        Step::RestoreSystemConfig { config: 3 },
        Step::RevertDriver {
            package: 11,
            version: 4,
        },
        Step::DisableService { service: 9 },
        Step::RepairFilesystemMetadata { volume: 2 },
    ];

    const BOOT_STEPS: [Step; 4] = [
        Step::BootPreviousSlot { slot: Slot::A },
        Step::BootPreviousSlot { slot: Slot::B },
        Step::RollbackFailedUpdate,
        Step::BroaderRollback { point: 5 },
    ];

    fn wire(plan: &Plan) -> ([u8; MAX_PLAN_SIZE], usize) {
        let mut out = [0u8; MAX_PLAN_SIZE];
        let size = encode(plan, &mut out).expect("fits");
        (out, size)
    }

    fn header(count: u16, source: u8) -> [u8; HEADER_SIZE] {
        let mut h = [0u8; HEADER_SIZE];
        h[0..4].copy_from_slice(&MAGIC);
        put_u16(&mut h, 4, VERSION);
        put_u16(&mut h, 6, HEADER_SIZE as u16);
        put_u16(&mut h, 8, count);
        h[10] = source;
        h
    }

    /// A one-step plan with raw step fields.
    fn raw_one(code: u16, target: u32, extra: u32) -> [u8; HEADER_SIZE + STEP_SIZE] {
        let mut data = [0u8; HEADER_SIZE + STEP_SIZE];
        data[..HEADER_SIZE].copy_from_slice(&header(1, SOURCE_FYXA));
        put_u16(&mut data, HEADER_SIZE, code);
        put_u32(&mut data, HEADER_SIZE + 4, target);
        put_u32(&mut data, HEADER_SIZE + 8, extra);
        data
    }

    fn step_error(result: Result<Plan, PlanError>) -> StepError {
        match result {
            Err(PlanError::Step { error, .. }) => error,
            other => panic!("expected a step error, got {other:?}"),
        }
    }

    #[test]
    fn every_step_round_trips_alone() {
        for step in ONE_OF_EACH_NON_BOOT.iter().chain(BOOT_STEPS.iter()) {
            for source in [PlanSource::Sentinel, PlanSource::Fyxa] {
                let plan = Plan::new(source, &[*step]).unwrap();
                let (out, size) = wire(&plan);
                assert_eq!(size, HEADER_SIZE + STEP_SIZE);
                assert_eq!(decode(&out[..size]), Ok(plan));
            }
        }
    }

    #[test]
    fn full_plan_round_trips() {
        let mut steps = [Step::RollbackFailedUpdate; MAX_STEPS];
        for (i, step) in steps.iter_mut().enumerate().take(MAX_STEPS - 1) {
            *step = Step::RebuildCache {
                cache: i as u32 + 1,
            };
        }
        let plan = Plan::new(PlanSource::Sentinel, &steps).unwrap();
        assert_eq!(plan.len(), MAX_STEPS);
        assert!(!plan.is_empty());
        let (out, size) = wire(&plan);
        assert_eq!(size, MAX_PLAN_SIZE);
        let back = decode(&out[..size]).unwrap();
        assert_eq!(back, plan);
        assert!(back.steps().eq(steps.iter().copied()));
        assert_eq!(back.step(MAX_STEPS), None);
        assert_eq!(back.step(MAX_STEPS - 1), Some(Step::RollbackFailedUpdate));
    }

    #[test]
    fn layout_is_little_endian_and_fixed() {
        let plan = Plan::new(
            PlanSource::Fyxa,
            &[Step::RevertDriver {
                package: 0x0403_0201,
                version: 0x0807_0605,
            }],
        )
        .unwrap();
        let (out, size) = wire(&plan);
        let expected: [u8; 32] = [
            b'S', b'S', b'R', b'P', 1, 0, 16, 0, 1, 0, 2, 0, 0, 0, 0, 0, // header
            5, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0, // step
        ];
        assert_eq!(&out[..size], &expected);
    }

    #[test]
    fn encode_refuses_a_small_buffer() {
        let plan = Plan::new(PlanSource::Sentinel, &[Step::RollbackFailedUpdate]).unwrap();
        let mut small = [0u8; HEADER_SIZE + STEP_SIZE - 1];
        assert_eq!(encode(&plan, &mut small), None);
    }

    #[test]
    fn header_errors() {
        let plan = Plan::new(PlanSource::Fyxa, &[Step::RebuildCache { cache: 1 }]).unwrap();
        let (good, size) = wire(&plan);
        let good = &good[..size];

        let edit = |offset: usize, value: u8| {
            let mut d = [0u8; HEADER_SIZE + STEP_SIZE];
            d.copy_from_slice(good);
            d[offset] = value;
            decode(&d)
        };
        assert_eq!(edit(0, b'X'), Err(PlanError::Magic));
        assert_eq!(edit(3, b'Q'), Err(PlanError::Magic));
        assert_eq!(edit(4, 2), Err(PlanError::Version));
        assert_eq!(edit(5, 1), Err(PlanError::Version));
        assert_eq!(edit(6, 32), Err(PlanError::HeaderSize));
        assert_eq!(edit(8, 0), Err(PlanError::StepCount));
        assert_eq!(edit(8, 2), Err(PlanError::Size));
        assert_eq!(edit(8, 17), Err(PlanError::StepCount));
        assert_eq!(edit(9, 1), Err(PlanError::StepCount));
        assert_eq!(edit(10, 0), Err(PlanError::Source));
        assert_eq!(edit(10, 3), Err(PlanError::Source));
        for offset in 11..HEADER_SIZE {
            assert_eq!(edit(offset, 1), Err(PlanError::Reserved), "offset {offset}");
        }
    }

    #[test]
    fn size_must_be_exact() {
        let plan = Plan::new(PlanSource::Fyxa, &[Step::RebuildCache { cache: 1 }]).unwrap();
        let (good, size) = wire(&plan);
        for len in 0..size {
            assert!(decode(&good[..len]).is_err(), "length {len}");
        }
        let mut longer = [0u8; HEADER_SIZE + STEP_SIZE + 1];
        longer[..size].copy_from_slice(&good[..size]);
        assert_eq!(decode(&longer), Err(PlanError::Size));
        let huge = [0u8; MAX_PLAN_SIZE + 1];
        assert_eq!(decode(&huge), Err(PlanError::Size));
    }

    #[test]
    fn step_reserved_fields_must_be_zero() {
        let good = raw_one(RepairOp::RebuildCaches.code(), 1, 0);
        assert!(decode(&good).is_ok());
        for offset in [2usize, 3, 12, 13, 14, 15] {
            let mut d = good;
            d[HEADER_SIZE + offset] = 1;
            assert_eq!(
                step_error(decode(&d)),
                StepError::Reserved,
                "offset {offset}"
            );
        }
    }

    #[test]
    fn unknown_operation_codes_are_refused() {
        for code in [0u16, 15, 16, 255, 256, 0x7fff, u16::MAX] {
            assert_eq!(
                step_error(decode(&raw_one(code, 1, 0))),
                StepError::UnknownOperation,
                "code {code}"
            );
        }
        // Every code that is not in the allowlist is unknown.
        for code in 0..=u16::MAX {
            if RepairOp::from_code(code).is_none() {
                assert_eq!(
                    step_error(decode(&raw_one(code, 1, 0))),
                    StepError::UnknownOperation
                );
            }
        }
    }

    #[test]
    fn never_operations_cannot_be_planned() {
        let mut never = 0;
        for op in RepairOp::ALL {
            if op.level() == Level::Never {
                never += 1;
                for (target, extra) in [(0, 0), (1, 0), (1, 1), (u32::MAX, u32::MAX)] {
                    assert_eq!(
                        step_error(decode(&raw_one(op.code(), target, extra))),
                        StepError::NeverOperation,
                        "{op:?}"
                    );
                }
            }
        }
        assert_eq!(never, 6);
    }

    #[test]
    fn every_allowed_operation_has_a_step() {
        for op in RepairOp::ALL {
            if op.level() == Level::Never {
                continue;
            }
            let found = ONE_OF_EACH_NON_BOOT
                .iter()
                .chain(BOOT_STEPS.iter())
                .any(|s| s.op() == op);
            assert!(found, "{op:?} has no step");
        }
    }

    #[test]
    fn target_rules() {
        use RepairOp as R;
        let ok = |code, t, e| decode(&raw_one(code, t, e)).is_ok();
        let bad = |code, t, e| step_error(decode(&raw_one(code, t, e))) == StepError::BadTarget;

        assert!(ok(R::BootPreviousSlot.code(), 0, 0));
        assert!(ok(R::BootPreviousSlot.code(), 1, 0));
        assert!(bad(R::BootPreviousSlot.code(), 2, 0));
        assert!(bad(R::BootPreviousSlot.code(), u32::MAX, 0));
        assert!(bad(R::BootPreviousSlot.code(), 0, 1));

        assert!(ok(R::RollbackFailedUpdate.code(), 0, 0));
        assert!(bad(R::RollbackFailedUpdate.code(), 1, 0));
        assert!(bad(R::RollbackFailedUpdate.code(), 0, 1));

        assert!(ok(R::RevertDriver.code(), 1, 1));
        assert!(bad(R::RevertDriver.code(), 0, 1));
        assert!(bad(R::RevertDriver.code(), 1, 0));

        for op in [
            R::RebuildCaches,
            R::RestoreSystemConfig,
            R::DisableFailingService,
            R::RepairFilesystemMetadata,
            R::BroaderRollback,
        ] {
            assert!(ok(op.code(), 1, 0), "{op:?}");
            assert!(ok(op.code(), u32::MAX, 0), "{op:?}");
            assert!(bad(op.code(), 0, 0), "{op:?}");
            assert!(bad(op.code(), 1, 1), "{op:?}");
        }
    }

    #[test]
    fn duplicates_are_refused() {
        for step in ONE_OF_EACH_NON_BOOT {
            assert_eq!(
                Plan::new(PlanSource::Fyxa, &[step, step]),
                Err(PlanError::Step {
                    index: 1,
                    error: StepError::Duplicate
                })
            );
        }
        // Two versions of one driver are one target.
        let a = Step::RevertDriver {
            package: 3,
            version: 1,
        };
        let b = Step::RevertDriver {
            package: 3,
            version: 2,
        };
        assert_eq!(
            Plan::new(PlanSource::Sentinel, &[a, b]),
            Err(PlanError::Step {
                index: 1,
                error: StepError::Duplicate
            })
        );
        // Same id, different operation, is fine.
        let plan = Plan::new(
            PlanSource::Sentinel,
            &[
                Step::RebuildCache { cache: 3 },
                Step::RestoreSystemConfig { config: 3 },
                Step::DisableService { service: 3 },
                Step::RevertDriver {
                    package: 3,
                    version: 3,
                },
            ],
        );
        assert!(plan.is_ok());
    }

    #[test]
    fn boot_change_must_be_last_and_alone() {
        for boot in BOOT_STEPS {
            assert!(Plan::new(PlanSource::Fyxa, &[Step::RebuildCache { cache: 1 }, boot]).is_ok());
            assert_eq!(
                Plan::new(PlanSource::Fyxa, &[boot, Step::RebuildCache { cache: 1 }]),
                Err(PlanError::Step {
                    index: 1,
                    error: StepError::AfterBootChange
                })
            );
            for second in BOOT_STEPS {
                assert_eq!(
                    Plan::new(PlanSource::Sentinel, &[boot, second]),
                    Err(PlanError::Step {
                        index: 1,
                        error: StepError::AfterBootChange
                    })
                );
            }
        }
        // The same rules hold on the wire.
        let mut data = [0u8; HEADER_SIZE + 2 * STEP_SIZE];
        data[..HEADER_SIZE].copy_from_slice(&header(2, SOURCE_FYXA));
        put_u16(
            &mut data,
            HEADER_SIZE,
            RepairOp::RollbackFailedUpdate.code(),
        );
        put_u16(
            &mut data,
            HEADER_SIZE + STEP_SIZE,
            RepairOp::RebuildCaches.code(),
        );
        put_u32(&mut data, HEADER_SIZE + STEP_SIZE + 4, 1);
        assert_eq!(
            decode(&data),
            Err(PlanError::Step {
                index: 1,
                error: StepError::AfterBootChange
            })
        );
    }

    #[test]
    fn plan_new_checks_step_count() {
        assert_eq!(Plan::new(PlanSource::Fyxa, &[]), Err(PlanError::StepCount));
        let mut many = [Step::RebuildCache { cache: 1 }; MAX_STEPS + 1];
        for (i, s) in many.iter_mut().enumerate() {
            *s = Step::RebuildCache {
                cache: i as u32 + 1,
            };
        }
        assert_eq!(
            Plan::new(PlanSource::Fyxa, &many),
            Err(PlanError::StepCount)
        );
    }

    #[test]
    fn errors_report_the_first_bad_step() {
        let mut data = [0u8; HEADER_SIZE + 3 * STEP_SIZE];
        data[..HEADER_SIZE].copy_from_slice(&header(3, SOURCE_SENTINEL));
        for i in 0..3 {
            let at = HEADER_SIZE + STEP_SIZE * i;
            put_u16(&mut data, at, RepairOp::RebuildCaches.code());
            put_u32(&mut data, at + 4, i as u32 + 1);
        }
        assert!(decode(&data).is_ok());
        put_u16(
            &mut data,
            HEADER_SIZE + 2 * STEP_SIZE,
            RepairOp::Format.code(),
        );
        assert_eq!(
            decode(&data),
            Err(PlanError::Step {
                index: 2,
                error: StepError::NeverOperation
            })
        );
        put_u16(&mut data, HEADER_SIZE + STEP_SIZE, 999);
        assert_eq!(
            decode(&data),
            Err(PlanError::Step {
                index: 1,
                error: StepError::UnknownOperation
            })
        );
    }

    /// Small deterministic generator so the fuzz tests repeat exactly.
    struct Lcg(u64);
    impl Lcg {
        fn next(&mut self) -> u64 {
            self.0 = self
                .0
                .wrapping_mul(6_364_136_223_846_793_005)
                .wrapping_add(1_442_695_040_888_963_407);
            self.0 >> 33
        }
    }

    #[test]
    fn single_bit_flips_never_yield_a_never_step_or_panic() {
        let plan = Plan::new(
            PlanSource::Fyxa,
            &[
                Step::RebuildCache { cache: 2 },
                Step::RevertDriver {
                    package: 6,
                    version: 1,
                },
                Step::DisableService { service: 4 },
                Step::BootPreviousSlot { slot: Slot::B },
            ],
        )
        .unwrap();
        let (good, size) = wire(&plan);
        let mut changed = 0;
        for bit in 0..size * 8 {
            let mut d = good;
            d[bit / 8] ^= 1 << (bit % 8);
            if let Ok(other) = decode(&d[..size]) {
                assert_ne!(other, plan, "bit {bit}");
                assert!(other.steps().all(|s| s.op().level() != Level::Never));
                // A decoded plan always re-encodes to the same bytes.
                let (again, n) = wire(&other);
                assert_eq!(&again[..n], &d[..size]);
                changed += 1;
            }
        }
        assert!(changed > 0);
    }

    #[test]
    fn random_input_is_refused_or_canonical() {
        let mut rng = Lcg(0x5353_5250);
        let mut buf = [0u8; MAX_PLAN_SIZE + 8];
        let mut accepted = 0;
        for round in 0..200_000 {
            let len = (rng.next() as usize) % buf.len();
            for b in buf[..len].iter_mut() {
                *b = rng.next() as u8;
            }
            // Give most rounds a valid header so the step checks get exercised.
            if round % 4 != 0 && len >= HEADER_SIZE + STEP_SIZE {
                let count = ((len - HEADER_SIZE) / STEP_SIZE).min(MAX_STEPS);
                let len = HEADER_SIZE + count * STEP_SIZE;
                buf[..HEADER_SIZE].copy_from_slice(&header(count as u16, SOURCE_FYXA));
                for i in 0..count {
                    let at = HEADER_SIZE + STEP_SIZE * i;
                    put_u16(&mut buf, at, (rng.next() % 16) as u16);
                    buf[at + 2] = 0;
                    buf[at + 3] = 0;
                    put_u32(&mut buf, at + 4, (rng.next() % 3) as u32);
                    put_u32(&mut buf, at + 8, (rng.next() % 2) as u32);
                    put_u32(&mut buf, at + 12, 0);
                }
                if let Ok(plan) = decode(&buf[..len]) {
                    accepted += 1;
                    assert!(plan.steps().all(|s| s.op().level() != Level::Never));
                    let (again, n) = wire(&plan);
                    assert_eq!(&again[..n], &buf[..len]);
                }
            } else if let Ok(plan) = decode(&buf[..len]) {
                let (again, n) = wire(&plan);
                assert_eq!(&again[..n], &buf[..len]);
            }
        }
        assert!(accepted > 100, "accepted {accepted}");
    }

    struct Known;
    impl Inventory for Known {
        fn has(&self, kind: TargetKind, id: u32, extra: u32) -> bool {
            match kind {
                TargetKind::WorkingSlot => id == 1,
                TargetKind::FailedUpdate => false,
                TargetKind::Cache => id == 7,
                TargetKind::Config => id == 3,
                TargetKind::DriverVersion => id == 11 && extra == 4,
                TargetKind::OptionalService => id == 9,
                TargetKind::Volume => id == 2,
                TargetKind::RecoveryPoint => id == 5,
            }
        }
    }

    #[test]
    fn targets_are_looked_up_in_the_inventory() {
        let plan = Plan::new(PlanSource::Fyxa, &ONE_OF_EACH_NON_BOOT).unwrap();
        assert_eq!(check_targets(&plan, &Known), Ok(()));

        let with_slot = |slot| {
            Plan::new(
                PlanSource::Fyxa,
                &[
                    Step::RebuildCache { cache: 7 },
                    Step::BootPreviousSlot { slot },
                ],
            )
            .unwrap()
        };
        assert_eq!(check_targets(&with_slot(Slot::B), &Known), Ok(()));
        assert_eq!(check_targets(&with_slot(Slot::A), &Known), Err(1));

        let rollback = Plan::new(PlanSource::Sentinel, &[Step::RollbackFailedUpdate]).unwrap();
        assert_eq!(check_targets(&rollback, &Known), Err(0));

        let wrong_version = Plan::new(
            PlanSource::Fyxa,
            &[
                Step::RebuildCache { cache: 7 },
                Step::RestoreSystemConfig { config: 3 },
                Step::RevertDriver {
                    package: 11,
                    version: 5,
                },
            ],
        )
        .unwrap();
        assert_eq!(check_targets(&wrong_version, &Known), Err(2));

        let unknown_service =
            Plan::new(PlanSource::Fyxa, &[Step::DisableService { service: 10 }]).unwrap();
        assert_eq!(check_targets(&unknown_service, &Known), Err(0));
    }

    #[test]
    fn decoded_steps_still_go_through_the_grant_check() {
        // A well-formed Fyxa plan is refused while Fyxa is off.
        let grants = FyxaGrants::defaults();
        let plan = Plan::new(PlanSource::Fyxa, &[Step::RebuildCache { cache: 7 }]).unwrap();
        let ctx = StepContext {
            preconditions_ok: true,
            recovery_point: true,
            ..StepContext::default()
        };
        for step in plan.steps() {
            assert!(matches!(
                check_step(&grants, plan.source(), step.op(), ctx),
                StepDecision::Refuse(_)
            ));
        }
        // A Sentinel plan with the same step runs.
        let sentinel = Plan::new(PlanSource::Sentinel, &[Step::RebuildCache { cache: 7 }]).unwrap();
        for step in sentinel.steps() {
            assert_eq!(
                check_step(&grants, sentinel.source(), step.op(), ctx),
                StepDecision::Run
            );
        }
    }
}
