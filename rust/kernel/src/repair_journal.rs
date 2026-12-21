//! The repair journal ("SSRJ" version 1): an append-only record of what the
//! Sentinel repair executor did, and what to do after a power cut.
//!
//! Design: `docs/security/REPAIR_JOURNAL.md`, `docs/security/SECURITY_DESIGN.md`
//! section 6.4 and `docs/architecture/fyxa-sentinel.md` section 8.
//!
//! Each entry is 64 bytes. A plan run writes:
//!
//! ```text
//! PlanStarted(steps = n)
//!   StepStarted(i) -> StepSucceeded(i)                  for each step, in order
//!   StepStarted(i) -> StepFailed(i) -> RolledBack(i)    or RollbackFailed(i)
//! PlanFinished
//! ```
//!
//! Each step is its own transaction: it is checked after it runs, and undone
//! from its backup if the check fails. After a failed step the plan stops;
//! steps that already succeeded stay, because each one was checked.
//!
//! An entry holds only numbers: the operation code, its number targets, a
//! backup reference and a few flags. It never holds a password, a key, a file
//! name or file contents.
//!
//! [`read`] checks a whole journal against these rules and tells the executor
//! what to do next ([`Resume`]). [`Journal::check_append`] checks one new entry
//! before it is written. The checksum catches accidental damage only; the
//! journal lives in Storage's protected area, which untrusted programs cannot
//! write.
//!
//! This module is pure logic. It does no I/O and never allocates.

use crate::fyxa_grants::{Level, RepairOp};

/// "SSRJ" in file order.
pub const MAGIC: [u8; 4] = *b"SSRJ";
/// The only format version this code reads and writes.
pub const VERSION: u16 = 1;
/// Size of one entry in bytes.
pub const ENTRY_SIZE: usize = 64;
/// The most steps one plan may have (matches `repair_plan::MAX_STEPS`).
pub const MAX_STEPS: u8 = 16;

/// Flag: the step's preconditions passed before it started.
pub const FLAG_PRECONDITIONS_OK: u8 = 1 << 0;
/// Flag: the owner confirmed the step on the recovery screen.
pub const FLAG_OWNER_CONFIRMED: u8 = 1 << 1;
/// Flag: the owner re-entered their password for the step.
pub const FLAG_OWNER_REAUTHENTICATED: u8 = 1 << 2;
const KNOWN_FLAGS: u8 = FLAG_PRECONDITIONS_OK | FLAG_OWNER_CONFIRMED | FLAG_OWNER_REAUTHENTICATED;

/// What an entry records.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A plan begins. `target` holds the step count.
    PlanStarted,
    /// A step begins. Written before the step changes anything.
    StepStarted,
    /// The step ran and its result checked out.
    StepSucceeded,
    /// The step failed, or its result did not check out.
    StepFailed,
    /// The step was undone from its backup.
    RolledBack,
    /// The step could not be undone. Sentinel stays in recovery and tells
    /// the owner.
    RollbackFailed,
    /// The plan is over. Nothing more runs from it.
    PlanFinished,
}

impl Kind {
    const fn wire(self) -> u8 {
        match self {
            Kind::PlanStarted => 1,
            Kind::StepStarted => 2,
            Kind::StepSucceeded => 3,
            Kind::StepFailed => 4,
            Kind::RolledBack => 5,
            Kind::RollbackFailed => 6,
            Kind::PlanFinished => 7,
        }
    }

    const fn from_wire(value: u8) -> Option<Kind> {
        match value {
            1 => Some(Kind::PlanStarted),
            2 => Some(Kind::StepStarted),
            3 => Some(Kind::StepSucceeded),
            4 => Some(Kind::StepFailed),
            5 => Some(Kind::RolledBack),
            6 => Some(Kind::RollbackFailed),
            7 => Some(Kind::PlanFinished),
            _ => None,
        }
    }

    const fn is_step(self) -> bool {
        !matches!(self, Kind::PlanStarted | Kind::PlanFinished)
    }
}

/// One journal entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Entry {
    /// Counts up by one for every entry ever written.
    pub sequence: u64,
    /// Number of the plan run. Grows with each new plan; never 0.
    pub plan_id: u64,
    pub kind: Kind,
    /// Step number from 0. Zero for plan entries.
    pub step: u8,
    /// `RepairOp` code. Zero for plan entries.
    pub op: u16,
    /// The step's target; for `PlanStarted`, the step count.
    pub target: u32,
    /// The step's extra value (for example a driver version).
    pub extra: u32,
    /// The backup or recovery point the step can be undone from.
    pub backup: u64,
    /// `FLAG_*` bits. Zero for plan entries.
    pub flags: u8,
}

impl Entry {
    /// A `PlanStarted` entry.
    pub const fn plan_started(sequence: u64, plan_id: u64, steps: u8) -> Entry {
        Entry {
            sequence,
            plan_id,
            kind: Kind::PlanStarted,
            step: 0,
            op: 0,
            target: steps as u32,
            extra: 0,
            backup: 0,
            flags: 0,
        }
    }

    /// A `PlanFinished` entry.
    pub const fn plan_finished(sequence: u64, plan_id: u64) -> Entry {
        Entry {
            sequence,
            plan_id,
            kind: Kind::PlanFinished,
            step: 0,
            op: 0,
            target: 0,
            extra: 0,
            backup: 0,
            flags: 0,
        }
    }

    /// The same step with another kind and sequence number. The executor
    /// uses this to write the end of a step it started.
    pub const fn with_kind(self, sequence: u64, kind: Kind) -> Entry {
        Entry {
            sequence,
            kind,
            ..self
        }
    }

    /// Write the entry in wire form.
    pub fn encode(&self) -> [u8; ENTRY_SIZE] {
        let mut out = [0u8; ENTRY_SIZE];
        out[0..4].copy_from_slice(&MAGIC);
        out[4..6].copy_from_slice(&VERSION.to_le_bytes());
        out[6..8].copy_from_slice(&(ENTRY_SIZE as u16).to_le_bytes());
        out[8..16].copy_from_slice(&self.sequence.to_le_bytes());
        out[16..24].copy_from_slice(&self.plan_id.to_le_bytes());
        out[24] = self.kind.wire();
        out[25] = self.step;
        out[26..28].copy_from_slice(&self.op.to_le_bytes());
        out[28..32].copy_from_slice(&self.target.to_le_bytes());
        out[32..36].copy_from_slice(&self.extra.to_le_bytes());
        out[36..44].copy_from_slice(&self.backup.to_le_bytes());
        out[44] = self.flags;
        let crc = crc32(&out[..60]);
        out[60..64].copy_from_slice(&crc.to_le_bytes());
        out
    }

    /// Read one entry. `None` if the bytes are not a whole, undamaged entry.
    pub fn decode(data: &[u8]) -> Option<Entry> {
        let data: &[u8; ENTRY_SIZE] = data.try_into().ok()?;
        if data[0..4] != MAGIC
            || u16_at(data, 4) != VERSION
            || usize::from(u16_at(data, 6)) != ENTRY_SIZE
            || data[45..60].iter().any(|&b| b != 0)
            || u32_at(data, 60) != crc32(&data[..60])
        {
            return None;
        }
        Some(Entry {
            sequence: u64_at(data, 8),
            plan_id: u64_at(data, 16),
            kind: Kind::from_wire(data[24])?,
            step: data[25],
            op: u16_at(data, 26),
            target: u32_at(data, 28),
            extra: u32_at(data, 32),
            backup: u64_at(data, 36),
            flags: data[44],
        })
    }
}

fn u16_at(d: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([d[at], d[at + 1]])
}

fn u32_at(d: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([d[at], d[at + 1], d[at + 2], d[at + 3]])
}

fn u64_at(d: &[u8], at: usize) -> u64 {
    let mut b = [0u8; 8];
    b.copy_from_slice(&d[at..at + 8]);
    u64::from_le_bytes(b)
}

/// CRC-32 (IEEE, as in zlib), bit by bit so it needs no table.
pub fn crc32(data: &[u8]) -> u32 {
    let mut crc = 0xffff_ffffu32;
    for &byte in data {
        crc ^= u32::from(byte);
        for _ in 0..8 {
            let mask = (crc & 1).wrapping_neg();
            crc = (crc >> 1) ^ (0xedb8_8320 & mask);
        }
    }
    !crc
}

/// Why an entry breaks the journal rules.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RuleError {
    /// The sequence number is not one more than the last one (or is 0).
    Sequence,
    /// The plan number is 0, does not match the open plan, or does not grow.
    PlanId,
    /// A plan entry with step fields set, or a step count of 0 or over 16.
    PlanFields,
    /// A plan starts while another is still open.
    PlanAlreadyOpen,
    /// A step or plan end with no open plan.
    NoOpenPlan,
    /// The plan finishes while a step is still running or failed.
    StepStillOpen,
    /// A step starts while another is running, after a failure, out of
    /// order, or past the step count.
    StepOrder,
    /// The operation is unknown or at the Never level.
    Operation,
    /// A step with no backup to undo it from.
    NoBackup,
    /// Unknown flag bits, or a step whose level needed the owner's
    /// confirmation, or passing preconditions, that the flags do not show.
    Flags,
    /// A step end that does not match the step that started.
    StepMismatch,
    /// A step end that does not follow from the step's last state.
    Transition,
}

/// What the executor does after reading the journal.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Resume {
    /// No plan is open. A new plan may start.
    Idle,
    /// A step started (or failed) and its end was never written, usually
    /// because of a power cut. Undo it from its backup, write `RolledBack`
    /// or `RollbackFailed`, then finish the plan.
    RollBackStep(Entry),
    /// The plan is open but nothing is running. Write `PlanFinished`.
    /// Remaining steps do not run: the system restarted since the owner
    /// saw the plan, so Sentinel checks again and makes a fresh plan.
    FinishPlan {
        plan_id: u64,
        /// A step in this plan could not be undone. Stay in recovery and
        /// tell the owner.
        rollback_failed: bool,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct OpenPlan {
    id: u64,
    steps: u8,
    next: u8,
    /// The step that started and has not ended (its last entry).
    open_step: Option<Entry>,
    stopped: bool,
    rollback_failed: bool,
}

/// The journal as read so far: enough to check the next entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Journal {
    last_sequence: Option<u64>,
    last_plan_id: u64,
    plan: Option<OpenPlan>,
    entries: usize,
    /// A plan whose last step could not be undone and that is now finished.
    last_rollback_failed: bool,
}

impl Default for Journal {
    fn default() -> Self {
        Self::new()
    }
}

impl Journal {
    /// An empty journal.
    pub const fn new() -> Journal {
        Journal {
            last_sequence: None,
            last_plan_id: 0,
            plan: None,
            entries: 0,
            last_rollback_failed: false,
        }
    }

    /// Number of valid entries read or appended.
    pub const fn entries(&self) -> usize {
        self.entries
    }

    /// The sequence number the next entry must carry.
    pub const fn next_sequence(&self) -> u64 {
        match self.last_sequence {
            Some(s) => s + 1,
            None => 1,
        }
    }

    /// A plan number a new plan may use.
    pub const fn next_plan_id(&self) -> u64 {
        self.last_plan_id + 1
    }

    /// True when the most recent finished plan had a step that could not be
    /// undone.
    pub const fn last_plan_rollback_failed(&self) -> bool {
        self.last_rollback_failed
    }

    /// What the executor must do now.
    pub fn resume(&self) -> Resume {
        match self.plan {
            None => Resume::Idle,
            Some(p) => match p.open_step {
                Some(step) => Resume::RollBackStep(step),
                None => Resume::FinishPlan {
                    plan_id: p.id,
                    rollback_failed: p.rollback_failed,
                },
            },
        }
    }

    /// Check that `entry` may be written next, without changing anything.
    pub fn check_append(&self, entry: &Entry) -> Result<(), RuleError> {
        let mut copy = *self;
        copy.apply(entry)
    }

    /// Check `entry` and, if it follows the rules, record it.
    pub fn apply(&mut self, e: &Entry) -> Result<(), RuleError> {
        let sequence_ok = match self.last_sequence {
            None => e.sequence != 0,
            Some(last) => last.checked_add(1) == Some(e.sequence),
        };
        if !sequence_ok {
            return Err(RuleError::Sequence);
        }
        if e.plan_id == 0 {
            return Err(RuleError::PlanId);
        }

        if !e.kind.is_step() {
            if e.step != 0 || e.op != 0 || e.extra != 0 || e.backup != 0 || e.flags != 0 {
                return Err(RuleError::PlanFields);
            }
        } else if e.flags & !KNOWN_FLAGS != 0 {
            return Err(RuleError::Flags);
        }

        match e.kind {
            Kind::PlanStarted => {
                if self.plan.is_some() {
                    return Err(RuleError::PlanAlreadyOpen);
                }
                if e.plan_id <= self.last_plan_id {
                    return Err(RuleError::PlanId);
                }
                if e.target == 0 || e.target > u32::from(MAX_STEPS) {
                    return Err(RuleError::PlanFields);
                }
                self.plan = Some(OpenPlan {
                    id: e.plan_id,
                    steps: e.target as u8,
                    next: 0,
                    open_step: None,
                    stopped: false,
                    rollback_failed: false,
                });
            }
            Kind::PlanFinished => {
                let plan = self.open_plan(e)?;
                if e.target != 0 {
                    return Err(RuleError::PlanFields);
                }
                if plan.open_step.is_some() {
                    return Err(RuleError::StepStillOpen);
                }
                self.last_rollback_failed = plan.rollback_failed;
                self.last_plan_id = plan.id;
                self.plan = None;
            }
            Kind::StepStarted => {
                let plan = self.open_plan(e)?;
                if plan.open_step.is_some()
                    || plan.stopped
                    || e.step != plan.next
                    || plan.next >= plan.steps
                {
                    return Err(RuleError::StepOrder);
                }
                let op = RepairOp::from_code(e.op).ok_or(RuleError::Operation)?;
                let level = op.level();
                if level == Level::Never {
                    return Err(RuleError::Operation);
                }
                if e.backup == 0 {
                    return Err(RuleError::NoBackup);
                }
                let needs_owner = matches!(level, Level::Confirm | Level::Protected);
                if e.flags & FLAG_PRECONDITIONS_OK == 0
                    || (needs_owner && e.flags & FLAG_OWNER_CONFIRMED == 0)
                {
                    return Err(RuleError::Flags);
                }
                self.plan_mut().open_step = Some(*e);
            }
            Kind::StepSucceeded | Kind::StepFailed | Kind::RolledBack | Kind::RollbackFailed => {
                let plan = self.open_plan(e)?;
                let open = plan.open_step.ok_or(RuleError::Transition)?;
                if open.step != e.step
                    || open.op != e.op
                    || open.target != e.target
                    || open.extra != e.extra
                    || open.backup != e.backup
                    || open.flags != e.flags
                {
                    return Err(RuleError::StepMismatch);
                }
                let allowed = match e.kind {
                    Kind::StepSucceeded | Kind::StepFailed => open.kind == Kind::StepStarted,
                    // A step that was cut off by a power cut is undone
                    // straight from Started.
                    _ => matches!(open.kind, Kind::StepStarted | Kind::StepFailed),
                };
                if !allowed {
                    return Err(RuleError::Transition);
                }
                let p = self.plan_mut();
                match e.kind {
                    Kind::StepSucceeded => {
                        p.open_step = None;
                        p.next += 1;
                    }
                    Kind::StepFailed => p.open_step = Some(*e),
                    Kind::RolledBack => {
                        p.open_step = None;
                        p.stopped = true;
                    }
                    _ => {
                        p.open_step = None;
                        p.stopped = true;
                        p.rollback_failed = true;
                    }
                }
            }
        }
        self.last_sequence = Some(e.sequence);
        self.entries += 1;
        Ok(())
    }

    fn open_plan(&self, e: &Entry) -> Result<OpenPlan, RuleError> {
        let plan = self.plan.ok_or(RuleError::NoOpenPlan)?;
        if plan.id != e.plan_id {
            return Err(RuleError::PlanId);
        }
        Ok(plan)
    }

    fn plan_mut(&mut self) -> &mut OpenPlan {
        // Only called after open_plan succeeded.
        self.plan.as_mut().expect("open plan")
    }
}

/// Why a stored journal cannot be trusted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum JournalError {
    /// Entry `index` is damaged, but later entries exist. This is not a cut
    /// off write, so the journal is not trusted. The executor runs nothing
    /// and Sentinel tells the owner.
    Damaged { index: usize },
    /// Entry `index` is undamaged but breaks the rules.
    Rule { index: usize, error: RuleError },
}

/// Read a stored journal: whole 64-byte entries from the start of `data`.
///
/// The end of the area may hold a cut-off write (a partial or damaged last
/// entry) or unused space (all-zero entries). Both end the journal. Any
/// damaged or rule-breaking entry before the end is an error.
pub fn read(data: &[u8]) -> Result<Journal, JournalError> {
    let whole = data.len() / ENTRY_SIZE;
    // Find the end: the first entry that is all zero or does not decode.
    let mut end = whole;
    for index in 0..whole {
        let bytes = &data[index * ENTRY_SIZE..(index + 1) * ENTRY_SIZE];
        if Entry::decode(bytes).is_none() {
            end = index;
            break;
        }
    }
    // Everything after the end must be unused (all zero). One damaged entry
    // followed only by unused space is a cut-off write and is ignored. A
    // trailing partial entry is ignored too.
    for index in end + 1..whole {
        let bytes = &data[index * ENTRY_SIZE..(index + 1) * ENTRY_SIZE];
        if bytes.iter().any(|&b| b != 0) {
            return Err(JournalError::Damaged { index: end });
        }
    }

    let mut journal = Journal::new();
    for index in 0..end {
        let bytes = &data[index * ENTRY_SIZE..(index + 1) * ENTRY_SIZE];
        // Decoded above.
        let entry = Entry::decode(bytes).expect("checked");
        journal
            .apply(&entry)
            .map_err(|error| JournalError::Rule { index, error })?;
    }
    Ok(journal)
}

#[cfg(test)]
mod tests {
    use super::*;

    const AREA: usize = ENTRY_SIZE * 32;

    fn step(seq: u64, plan: u64, i: u8, op: RepairOp, kind: Kind) -> Entry {
        let flags = match op.level() {
            Level::Automatic => FLAG_PRECONDITIONS_OK,
            _ => FLAG_PRECONDITIONS_OK | FLAG_OWNER_CONFIRMED,
        };
        Entry {
            sequence: seq,
            plan_id: plan,
            kind,
            step: i,
            op: op.code(),
            target: 10 + u32::from(i),
            extra: 0,
            backup: 500 + u64::from(i),
            flags,
        }
    }

    /// Write entries into a zeroed area.
    fn store(entries: &[Entry]) -> [u8; AREA] {
        let mut area = [0u8; AREA];
        for (i, e) in entries.iter().enumerate() {
            area[i * ENTRY_SIZE..(i + 1) * ENTRY_SIZE].copy_from_slice(&e.encode());
        }
        area
    }

    /// A finished two-step plan that succeeded.
    fn good_run() -> [Entry; 6] {
        [
            Entry::plan_started(1, 1, 2),
            step(2, 1, 0, RepairOp::RebuildCaches, Kind::StepStarted),
            step(3, 1, 0, RepairOp::RebuildCaches, Kind::StepSucceeded),
            step(4, 1, 1, RepairOp::RestoreSystemConfig, Kind::StepStarted),
            step(5, 1, 1, RepairOp::RestoreSystemConfig, Kind::StepSucceeded),
            Entry::plan_finished(6, 1),
        ]
    }

    #[test]
    fn crc32_matches_the_standard_check_value() {
        assert_eq!(crc32(b"123456789"), 0xcbf4_3926);
        assert_eq!(crc32(b""), 0);
    }

    #[test]
    fn entry_round_trips_and_layout_is_fixed() {
        let e = Entry {
            sequence: 0x0102_0304_0506_0708,
            plan_id: 9,
            kind: Kind::StepStarted,
            step: 3,
            op: 5,
            target: 0xaabb_ccdd,
            extra: 7,
            backup: 0x1122_3344_5566_7788,
            flags: FLAG_PRECONDITIONS_OK | FLAG_OWNER_CONFIRMED,
        };
        let bytes = e.encode();
        assert_eq!(&bytes[0..8], b"SSRJ\x01\x00\x40\x00");
        assert_eq!(&bytes[8..16], &[8, 7, 6, 5, 4, 3, 2, 1]);
        assert_eq!(bytes[24], 2);
        assert_eq!(bytes[25], 3);
        assert_eq!(&bytes[28..32], &[0xdd, 0xcc, 0xbb, 0xaa]);
        assert_eq!(bytes[44], 3);
        assert!(bytes[45..60].iter().all(|&b| b == 0));
        assert_eq!(u32_at(&bytes, 60), crc32(&bytes[..60]));
        assert_eq!(Entry::decode(&bytes), Some(e));
    }

    #[test]
    fn every_bit_flip_of_an_entry_is_caught() {
        let bytes = step(4, 2, 1, RepairOp::RevertDriver, Kind::StepStarted).encode();
        for bit in 0..ENTRY_SIZE * 8 {
            let mut d = bytes;
            d[bit / 8] ^= 1 << (bit % 8);
            assert_eq!(Entry::decode(&d), None, "bit {bit}");
        }
        assert_eq!(Entry::decode(&bytes[..ENTRY_SIZE - 1]), None);
    }

    #[test]
    fn reserved_and_header_fields_are_checked() {
        let good = Entry::plan_started(1, 1, 1).encode();
        let reseal = |mut d: [u8; ENTRY_SIZE]| {
            let crc = crc32(&d[..60]);
            d[60..64].copy_from_slice(&crc.to_le_bytes());
            d
        };
        for offset in 45..60 {
            let mut d = good;
            d[offset] = 1;
            assert_eq!(Entry::decode(&reseal(d)), None, "offset {offset}");
        }
        for (offset, value) in [(0, b'X'), (4, 2), (6, 32), (24, 0), (24, 8)] {
            let mut d = good;
            d[offset] = value;
            assert_eq!(Entry::decode(&reseal(d)), None, "offset {offset}");
        }
    }

    #[test]
    fn a_good_run_reads_as_idle() {
        let j = read(&store(&good_run())).unwrap();
        assert_eq!(j.resume(), Resume::Idle);
        assert_eq!(j.entries(), 6);
        assert_eq!(j.next_sequence(), 7);
        assert_eq!(j.next_plan_id(), 2);
        assert!(!j.last_plan_rollback_failed());
    }

    #[test]
    fn empty_area_reads_as_idle() {
        let j = read(&[0u8; AREA]).unwrap();
        assert_eq!(j.resume(), Resume::Idle);
        assert_eq!(j.next_sequence(), 1);
        assert_eq!(j.next_plan_id(), 1);
        assert_eq!(read(&[]).unwrap().resume(), Resume::Idle);
    }

    #[test]
    fn resume_after_a_power_cut_at_every_point() {
        let run = good_run();
        let expected = [
            Resume::Idle,
            Resume::FinishPlan {
                plan_id: 1,
                rollback_failed: false,
            },
            Resume::RollBackStep(run[1]),
            Resume::FinishPlan {
                plan_id: 1,
                rollback_failed: false,
            },
            Resume::RollBackStep(run[3]),
            Resume::FinishPlan {
                plan_id: 1,
                rollback_failed: false,
            },
            Resume::Idle,
        ];
        for (cut, want) in expected.iter().enumerate() {
            let j = read(&store(&run[..cut])).unwrap();
            assert_eq!(j.resume(), *want, "cut after {cut} entries");
        }
    }

    #[test]
    fn a_cut_off_last_write_is_ignored() {
        let run = good_run();
        for keep in 1..run.len() {
            // A half-written entry after `keep` good ones.
            let mut area = store(&run[..keep]);
            let half = run[keep].encode();
            area[keep * ENTRY_SIZE..keep * ENTRY_SIZE + 30].copy_from_slice(&half[..30]);
            let j = read(&area).unwrap();
            assert_eq!(j.entries(), keep);
            // A trailing partial entry in a short buffer is ignored too.
            let short = &store(&run)[..keep * ENTRY_SIZE + 17];
            assert_eq!(read(short).unwrap().entries(), keep);
        }
    }

    #[test]
    fn damage_before_the_end_is_refused() {
        let run = good_run();
        for broken in 0..run.len() - 1 {
            let mut area = store(&run);
            area[broken * ENTRY_SIZE + 9] ^= 0x40;
            assert_eq!(read(&area), Err(JournalError::Damaged { index: broken }));
        }
        // A zero gap followed by an entry is damage too.
        let mut area = store(&run[..3]);
        area[4 * ENTRY_SIZE..5 * ENTRY_SIZE].copy_from_slice(&run[3].encode());
        assert_eq!(read(&area), Err(JournalError::Damaged { index: 3 }));
    }

    #[test]
    fn failure_and_rollback() {
        let op = RepairOp::RevertDriver;
        let mut entries = [
            Entry::plan_started(1, 4, 3),
            step(2, 4, 0, RepairOp::RebuildCaches, Kind::StepStarted),
            step(3, 4, 0, RepairOp::RebuildCaches, Kind::StepSucceeded),
            step(4, 4, 1, op, Kind::StepStarted),
            step(5, 4, 1, op, Kind::StepFailed),
            step(6, 4, 1, op, Kind::RolledBack),
            Entry::plan_finished(7, 4),
        ];
        assert_eq!(
            read(&store(&entries[..5])).unwrap().resume(),
            Resume::RollBackStep(entries[4])
        );
        assert_eq!(
            read(&store(&entries[..6])).unwrap().resume(),
            Resume::FinishPlan {
                plan_id: 4,
                rollback_failed: false
            }
        );
        let j = read(&store(&entries)).unwrap();
        assert_eq!(j.resume(), Resume::Idle);
        assert!(!j.last_plan_rollback_failed());

        // The plan stopped: step 2 may not start after the failure.
        let mut stopped = Journal::new();
        for e in &entries[..6] {
            stopped.apply(e).unwrap();
        }
        assert_eq!(
            stopped.check_append(&step(7, 4, 2, RepairOp::RebuildCaches, Kind::StepStarted)),
            Err(RuleError::StepOrder)
        );
        // Nor may the failed step be tried again in the same plan.
        assert_eq!(
            stopped.check_append(&step(7, 4, 1, op, Kind::StepStarted)),
            Err(RuleError::StepOrder)
        );

        entries[5] = step(6, 4, 1, op, Kind::RollbackFailed);
        assert_eq!(
            read(&store(&entries[..6])).unwrap().resume(),
            Resume::FinishPlan {
                plan_id: 4,
                rollback_failed: true
            }
        );
        let j = read(&store(&entries)).unwrap();
        assert_eq!(j.resume(), Resume::Idle);
        assert!(j.last_plan_rollback_failed());
    }

    #[test]
    fn a_cut_off_step_is_rolled_back_straight_from_started() {
        let op = RepairOp::RepairFilesystemMetadata;
        let entries = [
            Entry::plan_started(10, 2, 1),
            step(11, 2, 0, op, Kind::StepStarted),
            step(12, 2, 0, op, Kind::RolledBack),
            Entry::plan_finished(13, 2),
        ];
        assert_eq!(read(&store(&entries)).unwrap().resume(), Resume::Idle);
    }

    #[test]
    fn sequence_rules() {
        let run = good_run();
        let mut j = Journal::new();
        assert_eq!(
            j.check_append(&Entry::plan_started(0, 1, 1)),
            Err(RuleError::Sequence)
        );
        // The first entry may carry any sequence (old plans may be trimmed).
        assert_eq!(j.check_append(&Entry::plan_started(900, 1, 1)), Ok(()));
        j.apply(&run[0]).unwrap();
        for bad in [1u64, 3, 100, 0] {
            let mut e = run[1];
            e.sequence = bad;
            assert_eq!(j.check_append(&e), Err(RuleError::Sequence), "{bad}");
        }
        let mut max = Journal::new();
        max.apply(&Entry::plan_started(u64::MAX, 1, 1)).unwrap();
        let mut wrapped = step(0, 1, 0, RepairOp::RebuildCaches, Kind::StepStarted);
        wrapped.sequence = 0;
        assert_eq!(max.check_append(&wrapped), Err(RuleError::Sequence));
    }

    #[test]
    fn plan_rules() {
        let mut j = Journal::new();
        assert_eq!(
            j.check_append(&Entry::plan_started(1, 0, 1)),
            Err(RuleError::PlanId)
        );
        assert_eq!(
            j.check_append(&Entry::plan_started(1, 1, 0)),
            Err(RuleError::PlanFields)
        );
        assert_eq!(
            j.check_append(&Entry::plan_started(1, 1, MAX_STEPS + 1)),
            Err(RuleError::PlanFields)
        );
        assert_eq!(
            j.check_append(&Entry::plan_finished(1, 1)),
            Err(RuleError::NoOpenPlan)
        );
        assert_eq!(
            j.check_append(&step(1, 1, 0, RepairOp::RebuildCaches, Kind::StepStarted)),
            Err(RuleError::NoOpenPlan)
        );
        let mut with_op = Entry::plan_started(1, 1, 1);
        with_op.op = 3;
        assert_eq!(j.check_append(&with_op), Err(RuleError::PlanFields));
        let mut finish_target = Entry::plan_finished(2, 1);
        finish_target.target = 1;

        j.apply(&Entry::plan_started(1, 1, 1)).unwrap();
        assert_eq!(
            j.check_append(&Entry::plan_started(2, 2, 1)),
            Err(RuleError::PlanAlreadyOpen)
        );
        assert_eq!(
            j.check_append(&Entry::plan_finished(2, 2)),
            Err(RuleError::PlanId)
        );
        assert_eq!(j.check_append(&finish_target), Err(RuleError::PlanFields));
        j.apply(&Entry::plan_finished(2, 1)).unwrap();
        // Plan numbers must grow.
        assert_eq!(
            j.check_append(&Entry::plan_started(3, 1, 1)),
            Err(RuleError::PlanId)
        );
        assert_eq!(j.check_append(&Entry::plan_started(3, 5, 1)), Ok(()));
    }

    #[test]
    fn step_rules() {
        let mut j = Journal::new();
        j.apply(&Entry::plan_started(1, 1, 2)).unwrap();
        let cache = |seq, i, kind| step(seq, 1, i, RepairOp::RebuildCaches, kind);

        // Out of order.
        assert_eq!(
            j.check_append(&cache(2, 1, Kind::StepStarted)),
            Err(RuleError::StepOrder)
        );
        // Unknown and Never operations.
        for code in [0u16, 9, 11, 14, 15, 999] {
            let mut e = cache(2, 0, Kind::StepStarted);
            e.op = code;
            assert_eq!(j.check_append(&e), Err(RuleError::Operation), "{code}");
        }
        // No backup.
        let mut e = cache(2, 0, Kind::StepStarted);
        e.backup = 0;
        assert_eq!(j.check_append(&e), Err(RuleError::NoBackup));
        // Preconditions flag missing, unknown flag set.
        let mut e = cache(2, 0, Kind::StepStarted);
        e.flags = 0;
        assert_eq!(j.check_append(&e), Err(RuleError::Flags));
        e.flags = FLAG_PRECONDITIONS_OK | 0x80;
        assert_eq!(j.check_append(&e), Err(RuleError::Flags));
        // Confirm and Protected steps need the owner's confirmation.
        for op in [
            RepairOp::RestoreSystemConfig,
            RepairOp::RevertDriver,
            RepairOp::DisableFailingService,
            RepairOp::RepairFilesystemMetadata,
            RepairOp::BroaderRollback,
        ] {
            let mut e = step(2, 1, 0, op, Kind::StepStarted);
            assert_eq!(j.check_append(&e), Ok(()), "{op:?}");
            e.flags = FLAG_PRECONDITIONS_OK;
            assert_eq!(j.check_append(&e), Err(RuleError::Flags), "{op:?}");
        }
        // An end with nothing started.
        assert_eq!(
            j.check_append(&cache(2, 0, Kind::StepSucceeded)),
            Err(RuleError::Transition)
        );

        j.apply(&cache(2, 0, Kind::StepStarted)).unwrap();
        // A second step while one runs.
        assert_eq!(
            j.check_append(&cache(3, 1, Kind::StepStarted)),
            Err(RuleError::StepOrder)
        );
        // Finishing the plan while a step runs.
        assert_eq!(
            j.check_append(&Entry::plan_finished(3, 1)),
            Err(RuleError::StepStillOpen)
        );
        // Ends must match the started step exactly.
        let started = cache(3, 0, Kind::StepSucceeded);
        for change in 0..6 {
            let mut e = started;
            match change {
                0 => e.step = 1,
                1 => e.op = RepairOp::RevertDriver.code(),
                2 => e.target += 1,
                3 => e.extra = 1,
                4 => e.backup += 1,
                _ => e.flags |= FLAG_OWNER_CONFIRMED,
            }
            assert_eq!(j.check_append(&e), Err(RuleError::StepMismatch), "{change}");
        }
        j.apply(&cache(3, 0, Kind::StepFailed)).unwrap();
        // After a failure only a roll back may follow.
        assert_eq!(
            j.check_append(&cache(4, 0, Kind::StepSucceeded)),
            Err(RuleError::Transition)
        );
        assert_eq!(
            j.check_append(&cache(4, 0, Kind::StepFailed)),
            Err(RuleError::Transition)
        );
        assert_eq!(
            j.check_append(&Entry::plan_finished(4, 1)),
            Err(RuleError::StepStillOpen)
        );
        assert_eq!(j.check_append(&cache(4, 0, Kind::RolledBack)), Ok(()));
        assert_eq!(j.check_append(&cache(4, 0, Kind::RollbackFailed)), Ok(()));
    }

    #[test]
    fn steps_cannot_exceed_the_plan() {
        let mut j = Journal::new();
        j.apply(&Entry::plan_started(1, 1, 1)).unwrap();
        j.apply(&step(2, 1, 0, RepairOp::RebuildCaches, Kind::StepStarted))
            .unwrap();
        j.apply(&step(3, 1, 0, RepairOp::RebuildCaches, Kind::StepSucceeded))
            .unwrap();
        assert_eq!(
            j.check_append(&step(4, 1, 1, RepairOp::RebuildCaches, Kind::StepStarted)),
            Err(RuleError::StepOrder)
        );
        assert_eq!(
            j.resume(),
            Resume::FinishPlan {
                plan_id: 1,
                rollback_failed: false
            }
        );
    }

    #[test]
    fn check_append_changes_nothing() {
        let mut j = Journal::new();
        j.apply(&Entry::plan_started(1, 1, 1)).unwrap();
        let before = j;
        let e = step(2, 1, 0, RepairOp::RebuildCaches, Kind::StepStarted);
        assert_eq!(j.check_append(&e), Ok(()));
        assert_eq!(j, before);
        assert_eq!(
            j.apply(&e.with_kind(3, Kind::StepFailed)),
            Err(RuleError::Sequence)
        );
        assert_eq!(j, before);
    }

    #[test]
    fn rule_errors_name_the_entry() {
        let mut run = good_run();
        run[4].target = 99;
        assert_eq!(
            read(&store(&run)),
            Err(JournalError::Rule {
                index: 4,
                error: RuleError::StepMismatch
            })
        );
    }

    #[test]
    fn many_plans_in_a_row() {
        let mut area = [0u8; ENTRY_SIZE * 40];
        let mut seq = 1;
        let mut n = 0;
        for plan in 1..=10u64 {
            let start = step(
                seq + 1,
                plan,
                0,
                RepairOp::BootPreviousSlot,
                Kind::StepStarted,
            );
            for e in [
                Entry::plan_started(seq, plan, 1),
                start,
                start.with_kind(seq + 2, Kind::StepSucceeded),
                Entry::plan_finished(seq + 3, plan),
            ] {
                area[n * ENTRY_SIZE..(n + 1) * ENTRY_SIZE].copy_from_slice(&e.encode());
                n += 1;
            }
            seq += 4;
        }
        let j = read(&area).unwrap();
        assert_eq!(j.resume(), Resume::Idle);
        assert_eq!(j.entries(), 40);
        assert_eq!(j.next_plan_id(), 11);
        assert_eq!(j.next_sequence(), 41);
    }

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

    /// Random executor runs with power cuts. Whatever is cut, reading the
    /// journal gives an action that, when carried out, leads back to Idle.
    #[test]
    fn simulated_runs_with_power_cuts_always_recover() {
        let ops = [
            RepairOp::BootPreviousSlot,
            RepairOp::RollbackFailedUpdate,
            RepairOp::RebuildCaches,
            RepairOp::RestoreSystemConfig,
            RepairOp::RevertDriver,
            RepairOp::DisableFailingService,
            RepairOp::RepairFilesystemMetadata,
            RepairOp::BroaderRollback,
        ];
        let mut rng = Lcg(0x5353_524a);
        let mut area = [0u8; ENTRY_SIZE * 64];
        let mut recoveries = 0;
        for _ in 0..20_000 {
            area.fill(0);
            let mut j = Journal::new();
            let mut n = 0usize;
            let write = |j: &mut Journal, area: &mut [u8], n: &mut usize, e: Entry| {
                j.apply(&e).expect("executor follows the rules");
                area[*n * ENTRY_SIZE..(*n + 1) * ENTRY_SIZE].copy_from_slice(&e.encode());
                *n += 1;
            };
            // Run a plan, cut at a random entry.
            let steps = 1 + (rng.next() % u64::from(MAX_STEPS)) as u8;
            let cut = (rng.next() % 40) as usize;
            let plan = j.next_plan_id();
            let s = j.next_sequence();
            write(
                &mut j,
                &mut area,
                &mut n,
                Entry::plan_started(s, plan, steps),
            );
            'run: for i in 0..steps {
                let op = ops[(rng.next() % ops.len() as u64) as usize];
                let s = j.next_sequence();
                let start = step(s, plan, i, op, Kind::StepStarted);
                if n >= cut {
                    break 'run;
                }
                write(&mut j, &mut area, &mut n, start);
                if n >= cut {
                    break 'run;
                }
                let s = j.next_sequence();
                if rng.next().is_multiple_of(5) {
                    write(
                        &mut j,
                        &mut area,
                        &mut n,
                        start.with_kind(s, Kind::StepFailed),
                    );
                    if n >= cut {
                        break 'run;
                    }
                    let s = j.next_sequence();
                    let end = if rng.next().is_multiple_of(4) {
                        Kind::RollbackFailed
                    } else {
                        Kind::RolledBack
                    };
                    write(&mut j, &mut area, &mut n, start.with_kind(s, end));
                    break 'run;
                }
                write(
                    &mut j,
                    &mut area,
                    &mut n,
                    start.with_kind(s, Kind::StepSucceeded),
                );
            }
            if n < cut {
                let s = j.next_sequence();
                write(&mut j, &mut area, &mut n, Entry::plan_finished(s, plan));
            }
            // Sometimes the cut also leaves half an entry behind.
            if rng.next().is_multiple_of(3) && n < 63 {
                let junk = Entry::plan_finished(999, 999).encode();
                area[n * ENTRY_SIZE..n * ENTRY_SIZE + 20].copy_from_slice(&junk[..20]);
            }

            // Restart: read and follow Resume until Idle.
            let mut j = read(&area).expect("journal readable after a cut");
            for _ in 0..3 {
                match j.resume() {
                    Resume::Idle => break,
                    Resume::RollBackStep(open) => {
                        recoveries += 1;
                        let s = j.next_sequence();
                        // Clear any half entry before writing over it.
                        area[n * ENTRY_SIZE..(n + 1) * ENTRY_SIZE].fill(0);
                        write(
                            &mut j,
                            &mut area,
                            &mut n,
                            open.with_kind(s, Kind::RolledBack),
                        );
                    }
                    Resume::FinishPlan { plan_id, .. } => {
                        let s = j.next_sequence();
                        area[n * ENTRY_SIZE..(n + 1) * ENTRY_SIZE].fill(0);
                        write(&mut j, &mut area, &mut n, Entry::plan_finished(s, plan_id));
                    }
                }
            }
            assert_eq!(j.resume(), Resume::Idle);
            assert_eq!(read(&area).unwrap().resume(), Resume::Idle);
        }
        assert!(recoveries > 1000, "recoveries {recoveries}");
    }
}
