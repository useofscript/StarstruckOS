//! Behavior monitoring: watch running programs for dangerous actions and
//! stop or block them (`docs/security/WRAITH_PROTECTIONS.md` §5).
//!
//! Pure logic. The kernel hooks that deliver these events do not exist yet
//! (§5.1); the WRAITH service will feed [`Monitor`] from them and carry out
//! the [`Verdict`]s. Until then this is the tested interface.
//!
//! Light by design: a fixed table of [`MAX_TRACKED`] programs with a few
//! one-byte counters each, no allocation, no timers, no clock reads. Time
//! comes in with each event as monotonic milliseconds.

use crate::settings::{Protection, ProtectionSettings};

/// Kernel process id.
pub type ProcessId = u32;

/// Programs tracked at once. The least recently active one is dropped
/// when a new one needs a slot.
pub const MAX_TRACKED: usize = 64;
/// Seconds over which ransomware-like file changes are counted.
pub const RANSOM_WINDOW_SECS: u64 = 10;
/// File changes within the window that stop a program.
pub const RANSOM_THRESHOLD: u32 = 20;

/// The dangerous behaviors WRAITH watches for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Behavior {
    /// Many of the owner's files scrambled, renamed to a new extension, or
    /// replaced by scrambled copies, in a short time.
    Ransomware,
    /// Deleting recovery points or backups.
    DeletingRecoveryPoints,
    /// Changing the system slot, boot files, WRAITH's files or other
    /// programs' install folders.
    ProtectedAreaWrite,
    /// Adding itself to startup, scheduled tasks or login items.
    Startup,
    /// Deleting its own program file, taking a system program's name, or
    /// hiding from the process list.
    Hiding,
    /// Reading or writing another program's memory, or attaching as a
    /// debugger.
    ReachingIntoOthers,
}

impl Behavior {
    const fn bit(self) -> u8 {
        match self {
            Behavior::Ransomware => 1,
            Behavior::DeletingRecoveryPoints => 2,
            Behavior::ProtectedAreaWrite => 4,
            Behavior::Startup => 8,
            Behavior::Hiding => 16,
            Behavior::ReachingIntoOthers => 32,
        }
    }

    /// One line for the notification or question, after the program name.
    pub const fn explanation(self) -> &'static str {
        match self {
            Behavior::Ransomware => "started changing a lot of your files the way ransomware does.",
            Behavior::DeletingRecoveryPoints => "tried to delete your recovery points.",
            Behavior::ProtectedAreaWrite => "tried to change protected system files.",
            Behavior::Startup => "wants to start every time you sign in.",
            Behavior::Hiding => "is trying to hide itself.",
            Behavior::ReachingIntoOthers => "tried to reach into another app's memory.",
        }
    }
}

/// Behaviors the owner allowed for one program (its behavior allow-list
/// entry, looked up by the service by the program file's SHA-256).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct BehaviorSet(u8);

impl BehaviorSet {
    pub const NONE: Self = Self(0);

    pub const fn with(self, b: Behavior) -> Self {
        Self(self.0 | b.bit())
    }

    pub const fn contains(self, b: Behavior) -> bool {
        self.0 & b.bit() != 0
    }
}

/// What kind of program this is, from the kernel's process facts.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ProcessKind {
    Ordinary,
    /// The system updater: may write the system slot.
    SystemUpdater,
    /// `spm`: may write install folders and add startup entries for the
    /// package it is installing.
    PackageManager,
    /// The system's own recovery tools: may delete recovery points.
    RecoveryTool,
}

/// Facts about the program doing something.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ProcessFacts {
    pub kind: ProcessKind,
    /// The owner started a debugger from a trusted launcher.
    pub owner_debugging: bool,
    /// What the owner allowed this program to do.
    pub allowed: BehaviorSet,
}

impl ProcessFacts {
    pub const ORDINARY: Self = Self {
        kind: ProcessKind::Ordinary,
        owner_debugging: false,
        allowed: BehaviorSet::NONE,
    };
}

/// A change to a file, delivered after it happened. May be dropped under
/// load.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FileEvent {
    pub pid: ProcessId,
    /// Monotonic milliseconds.
    pub at_ms: u64,
    pub change: FileChange,
    /// The file is one of the owner's (Home folders, user data).
    pub owners_file: bool,
    /// A rename changed the extension (`report.docx` to `report.docx.locked`).
    pub extension_changed: bool,
    /// The written content looks scrambled (a sample of the first block
    /// has very high entropy and no known file header).
    pub scrambled: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileChange {
    Overwrite,
    Rename,
    Delete,
    Create,
}

/// An action the kernel holds until WRAITH answers (2 s limit; no answer
/// means allow).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GuardedAction {
    ProtectedAreaWrite,
    StartupEntry,
    RecoveryPointDelete,
    OtherProcessMemory,
    DebuggerAttach,
}

/// A sign that a program is hiding.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HidingSign {
    DeletedOwnProgramFile,
    TookSystemProgramName,
    HiddenFromProcessList,
}

/// What the service does.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Verdict {
    Allow,
    /// Notify the owner; the program keeps running.
    Flag(Behavior),
    /// Refuse this one action, notify; the program keeps running.
    BlockAction(Behavior),
    /// Hold the action and ask: *Don't allow* (default) / *Allow*.
    HoldAndAsk(Behavior),
    /// Suspend the program and ask: *End it* (default) / *Let it continue*.
    StopAndAsk(Behavior),
}

#[derive(Clone, Copy, Debug, Default)]
struct Slot {
    /// Scrambled overwrites and extension-changing renames.
    changes: u8,
    /// Scrambled new files.
    scrambled_creates: u8,
    deletes: u8,
}

#[derive(Clone, Copy, Debug)]
struct Entry {
    pid: ProcessId,
    last_seen_ms: u64,
    /// Second of the newest slot.
    newest_second: u64,
    slots: [Slot; RANSOM_WINDOW_SECS as usize],
    stopped: bool,
    flagged_hiding: bool,
}

impl Entry {
    fn new(pid: ProcessId, at_ms: u64) -> Self {
        Self {
            pid,
            last_seen_ms: at_ms,
            newest_second: at_ms / 1000,
            slots: [Slot::default(); RANSOM_WINDOW_SECS as usize],
            stopped: false,
            flagged_hiding: false,
        }
    }

    /// The slot for `second`, dropping slots that fell out of the window.
    /// Events that arrive late count in the newest slot.
    fn slot(&mut self, second: u64) -> &mut Slot {
        let len = RANSOM_WINDOW_SECS;
        if second > self.newest_second {
            let gap = (second - self.newest_second).min(len);
            for step in 1..=gap {
                self.slots[((self.newest_second + step) % len) as usize] = Slot::default();
            }
            self.newest_second = second;
        }
        &mut self.slots[(self.newest_second % len) as usize]
    }

    fn ransom_score(&self) -> u32 {
        let (mut changes, mut creates, mut deletes) = (0u32, 0u32, 0u32);
        for s in &self.slots {
            changes += u32::from(s.changes);
            creates += u32::from(s.scrambled_creates);
            deletes += u32::from(s.deletes);
        }
        // A scrambled copy plus a delete is an encrypt-and-replace.
        changes + creates.min(deletes)
    }
}

/// The behavior monitor. One per machine, owned by the WRAITH service.
#[derive(Clone, Debug)]
pub struct Monitor {
    enabled: bool,
    table: [Option<Entry>; MAX_TRACKED],
}

impl Default for Monitor {
    fn default() -> Self {
        Self::new(true)
    }
}

impl Monitor {
    pub const fn new(enabled: bool) -> Self {
        Self {
            enabled,
            table: [None; MAX_TRACKED],
        }
    }

    /// Follows the owner's Behavior monitoring setting. Turning it off
    /// forgets everything tracked so far.
    pub fn apply_settings(&mut self, settings: &ProtectionSettings, now_secs: u64) {
        let on = settings.is_on(Protection::Behavior, now_secs);
        if on != self.enabled {
            self.enabled = on;
            self.table = [None; MAX_TRACKED];
        }
    }

    pub fn is_enabled(&self) -> bool {
        self.enabled
    }

    /// How many programs are tracked right now.
    pub fn tracked(&self) -> usize {
        self.table.iter().filter(|e| e.is_some()).count()
    }

    fn entry(&mut self, pid: ProcessId, at_ms: u64) -> &mut Entry {
        let index = match self
            .table
            .iter()
            .position(|e| matches!(e, Some(e) if e.pid == pid))
        {
            Some(i) => i,
            None => {
                let i = match self.table.iter().position(Option::is_none) {
                    Some(free) => free,
                    None => {
                        // Drop the least recently active program.
                        let mut oldest = 0;
                        for (i, e) in self.table.iter().enumerate() {
                            if let (Some(e), Some(o)) = (e, &self.table[oldest])
                                && e.last_seen_ms < o.last_seen_ms
                            {
                                oldest = i;
                            }
                        }
                        oldest
                    }
                };
                self.table[i] = Some(Entry::new(pid, at_ms));
                i
            }
        };
        let e = self.table[index].as_mut().expect("slot was just filled");
        e.last_seen_ms = e.last_seen_ms.max(at_ms);
        e
    }

    /// A file changed. Returns [`Verdict::StopAndAsk`] once, when a program
    /// crosses the ransomware threshold; everything else is allowed.
    pub fn file_event(&mut self, event: FileEvent, facts: ProcessFacts) -> Verdict {
        if !self.enabled || !event.owners_file || facts.allowed.contains(Behavior::Ransomware) {
            return Verdict::Allow;
        }
        let counts = match event.change {
            FileChange::Overwrite => event.scrambled,
            FileChange::Rename => event.extension_changed,
            FileChange::Create => event.scrambled,
            FileChange::Delete => true,
        };
        if !counts {
            return Verdict::Allow;
        }
        let e = self.entry(event.pid, event.at_ms);
        if e.stopped {
            return Verdict::Allow;
        }
        let slot = e.slot(event.at_ms / 1000);
        let counter = match event.change {
            FileChange::Overwrite | FileChange::Rename => &mut slot.changes,
            FileChange::Create => &mut slot.scrambled_creates,
            FileChange::Delete => &mut slot.deletes,
        };
        *counter = counter.saturating_add(1);
        if e.ransom_score() >= RANSOM_THRESHOLD {
            e.stopped = true;
            return Verdict::StopAndAsk(Behavior::Ransomware);
        }
        Verdict::Allow
    }

    /// The kernel is holding an action until WRAITH answers.
    pub fn guarded_action(
        &mut self,
        pid: ProcessId,
        at_ms: u64,
        action: GuardedAction,
        facts: ProcessFacts,
    ) -> Verdict {
        if !self.enabled {
            return Verdict::Allow;
        }
        let (behavior, trusted) = match action {
            GuardedAction::ProtectedAreaWrite => (
                Behavior::ProtectedAreaWrite,
                matches!(
                    facts.kind,
                    ProcessKind::SystemUpdater | ProcessKind::PackageManager
                ),
            ),
            GuardedAction::StartupEntry => {
                (Behavior::Startup, facts.kind == ProcessKind::PackageManager)
            }
            GuardedAction::RecoveryPointDelete => (
                Behavior::DeletingRecoveryPoints,
                facts.kind == ProcessKind::RecoveryTool,
            ),
            GuardedAction::OtherProcessMemory | GuardedAction::DebuggerAttach => {
                (Behavior::ReachingIntoOthers, facts.owner_debugging)
            }
        };
        if trusted || facts.allowed.contains(behavior) {
            return Verdict::Allow;
        }
        let verdict = match behavior {
            Behavior::ProtectedAreaWrite => Verdict::BlockAction(behavior),
            Behavior::Startup => Verdict::HoldAndAsk(behavior),
            _ => Verdict::StopAndAsk(behavior),
        };
        if let Verdict::StopAndAsk(_) = verdict {
            let e = self.entry(pid, at_ms);
            if e.stopped {
                // Already suspended and asked about; refuse quietly.
                return Verdict::BlockAction(behavior);
            }
            e.stopped = true;
        }
        verdict
    }

    /// A program showed a sign of hiding. Flagged once per program.
    pub fn hiding(
        &mut self,
        pid: ProcessId,
        at_ms: u64,
        _sign: HidingSign,
        facts: ProcessFacts,
    ) -> Verdict {
        if !self.enabled || facts.allowed.contains(Behavior::Hiding) {
            return Verdict::Allow;
        }
        let e = self.entry(pid, at_ms);
        if e.flagged_hiding {
            return Verdict::Allow;
        }
        e.flagged_hiding = true;
        Verdict::Flag(Behavior::Hiding)
    }

    /// The owner chose *Let it continue* for a stopped program: it is
    /// resumed and its counts start over. (The service also adds the
    /// behavior to the program's allow-list.)
    pub fn resumed(&mut self, pid: ProcessId, at_ms: u64) {
        if let Some(slot) = self
            .table
            .iter_mut()
            .find(|e| matches!(e, Some(e) if e.pid == pid))
        {
            let flagged = slot.map(|e| e.flagged_hiding).unwrap_or(false);
            let mut fresh = Entry::new(pid, at_ms);
            fresh.flagged_hiding = flagged;
            *slot = Some(fresh);
        }
    }

    /// A program ended (or the owner chose *End it*): forget it, so a new
    /// program with the same id starts clean.
    pub fn process_ended(&mut self, pid: ProcessId) {
        for slot in &mut self.table {
            if matches!(slot, Some(e) if e.pid == pid) {
                *slot = None;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::settings::OffFor;

    fn change(pid: ProcessId, at_ms: u64, change: FileChange) -> FileEvent {
        FileEvent {
            pid,
            at_ms,
            change,
            owners_file: true,
            extension_changed: true,
            scrambled: true,
        }
    }

    /// Feeds `n` events spread evenly over `span_ms`; returns the verdicts
    /// that were not Allow, with the event number.
    fn burst(
        m: &mut Monitor,
        pid: ProcessId,
        start_ms: u64,
        span_ms: u64,
        n: u64,
        kind: FileChange,
    ) -> std::vec::Vec<(u64, Verdict)> {
        let mut out = std::vec::Vec::new();
        for i in 0..n {
            let at = start_ms + span_ms * i / n.max(1);
            let v = m.file_event(change(pid, at, kind), ProcessFacts::ORDINARY);
            if v != Verdict::Allow {
                out.push((i, v));
            }
        }
        out
    }

    #[test]
    fn mass_scrambling_stops_the_program_once() {
        let mut m = Monitor::default();
        let got = burst(&mut m, 7, 0, 5_000, 30, FileChange::Overwrite);
        assert_eq!(got, [(19, Verdict::StopAndAsk(Behavior::Ransomware))]);
        // Renames to a new extension count the same.
        let got = burst(&mut m, 8, 0, 9_000, 25, FileChange::Rename);
        assert_eq!(got, [(19, Verdict::StopAndAsk(Behavior::Ransomware))]);
    }

    #[test]
    fn encrypt_and_replace_counts_copy_plus_delete() {
        let mut m = Monitor::default();
        let mut stops = 0;
        for i in 0..19u64 {
            for c in [FileChange::Create, FileChange::Delete] {
                if m.file_event(change(3, i * 100, c), ProcessFacts::ORDINARY) != Verdict::Allow {
                    stops += 1;
                }
            }
        }
        assert_eq!(stops, 0);
        assert_eq!(
            m.file_event(change(3, 2_000, FileChange::Create), ProcessFacts::ORDINARY),
            Verdict::Allow
        );
        assert_eq!(
            m.file_event(change(3, 2_000, FileChange::Delete), ProcessFacts::ORDINARY),
            Verdict::StopAndAsk(Behavior::Ransomware)
        );
    }

    #[test]
    fn ordinary_work_is_left_alone() {
        let mut m = Monitor::default();
        // Deleting many files (emptying a folder) is not ransomware.
        assert!(burst(&mut m, 1, 0, 1_000, 500, FileChange::Delete).is_empty());
        // Saving normal documents is not scrambled.
        for i in 0..500 {
            let e = FileEvent {
                scrambled: false,
                extension_changed: false,
                ..change(2, i, FileChange::Overwrite)
            };
            assert_eq!(m.file_event(e, ProcessFacts::ORDINARY), Verdict::Allow);
        }
        // System and program files are not the owner's files.
        for i in 0..500 {
            let e = FileEvent {
                owners_file: false,
                ..change(4, i, FileChange::Overwrite)
            };
            assert_eq!(m.file_event(e, ProcessFacts::ORDINARY), Verdict::Allow);
        }
        // Slow changes never add up: about 15 per window, forever.
        assert!(burst(&mut m, 5, 0, 100_000, 150, FileChange::Overwrite).is_empty());
    }

    #[test]
    fn the_window_forgets_old_changes() {
        let mut m = Monitor::default();
        assert!(burst(&mut m, 9, 0, 1_000, 19, FileChange::Overwrite).is_empty());
        // Ten seconds later, the earlier 19 have dropped out.
        assert!(burst(&mut m, 9, 11_000, 1_000, 19, FileChange::Overwrite).is_empty());
        // But within the window they add up.
        assert_eq!(
            burst(&mut m, 9, 12_000, 100, 1, FileChange::Overwrite),
            [(0, Verdict::StopAndAsk(Behavior::Ransomware))]
        );
    }

    #[test]
    fn late_events_count_in_the_newest_second() {
        let mut m = Monitor::default();
        for i in 0..10u64 {
            m.file_event(
                change(1, 9_000 + i, FileChange::Overwrite),
                ProcessFacts::ORDINARY,
            );
        }
        // Delivered late, stamped earlier: still counted, no panic.
        let mut stopped = false;
        for i in 0..10u64 {
            stopped |= m.file_event(change(1, i, FileChange::Overwrite), ProcessFacts::ORDINARY)
                != Verdict::Allow;
        }
        assert!(stopped);
    }

    #[test]
    fn owner_allowed_programs_and_resume() {
        let mut m = Monitor::default();
        let backup = ProcessFacts {
            allowed: BehaviorSet::NONE.with(Behavior::Ransomware),
            ..ProcessFacts::ORDINARY
        };
        for i in 0..1_000 {
            assert_eq!(
                m.file_event(change(11, i, FileChange::Overwrite), backup),
                Verdict::Allow
            );
        }
        // Let it continue: counts start over, and it can be stopped again
        // only after another full burst.
        burst(&mut m, 12, 0, 1_000, 20, FileChange::Overwrite);
        m.resumed(12, 1_000);
        assert!(burst(&mut m, 12, 1_000, 1_000, 19, FileChange::Overwrite).is_empty());
        assert_eq!(
            burst(&mut m, 12, 2_000, 10, 1, FileChange::Overwrite).len(),
            1
        );
    }

    #[test]
    fn guarded_actions() {
        let mut m = Monitor::default();
        let o = ProcessFacts::ORDINARY;
        assert_eq!(
            m.guarded_action(1, 0, GuardedAction::ProtectedAreaWrite, o),
            Verdict::BlockAction(Behavior::ProtectedAreaWrite)
        );
        assert_eq!(
            m.guarded_action(1, 0, GuardedAction::StartupEntry, o),
            Verdict::HoldAndAsk(Behavior::Startup)
        );
        assert_eq!(
            m.guarded_action(1, 0, GuardedAction::RecoveryPointDelete, o),
            Verdict::StopAndAsk(Behavior::DeletingRecoveryPoints)
        );
        // Already stopped and asked: a second stop-worthy action is refused
        // without a second question.
        assert_eq!(
            m.guarded_action(1, 0, GuardedAction::DebuggerAttach, o),
            Verdict::BlockAction(Behavior::ReachingIntoOthers)
        );
        assert_eq!(
            m.guarded_action(2, 0, GuardedAction::OtherProcessMemory, o),
            Verdict::StopAndAsk(Behavior::ReachingIntoOthers)
        );

        let as_kind = |kind| ProcessFacts { kind, ..o };
        for (action, kind) in [
            (
                GuardedAction::ProtectedAreaWrite,
                ProcessKind::SystemUpdater,
            ),
            (
                GuardedAction::ProtectedAreaWrite,
                ProcessKind::PackageManager,
            ),
            (GuardedAction::StartupEntry, ProcessKind::PackageManager),
            (
                GuardedAction::RecoveryPointDelete,
                ProcessKind::RecoveryTool,
            ),
        ] {
            assert_eq!(
                m.guarded_action(3, 0, action, as_kind(kind)),
                Verdict::Allow
            );
        }
        // The updater may not add startup entries or delete recovery points.
        assert_ne!(
            m.guarded_action(
                4,
                0,
                GuardedAction::StartupEntry,
                as_kind(ProcessKind::SystemUpdater)
            ),
            Verdict::Allow
        );
        assert_ne!(
            m.guarded_action(
                5,
                0,
                GuardedAction::RecoveryPointDelete,
                as_kind(ProcessKind::SystemUpdater)
            ),
            Verdict::Allow
        );
        let debugging = ProcessFacts {
            owner_debugging: true,
            ..o
        };
        assert_eq!(
            m.guarded_action(6, 0, GuardedAction::DebuggerAttach, debugging),
            Verdict::Allow
        );
        let allowed = ProcessFacts {
            allowed: BehaviorSet::NONE.with(Behavior::Startup),
            ..o
        };
        assert_eq!(
            m.guarded_action(7, 0, GuardedAction::StartupEntry, allowed),
            Verdict::Allow
        );
        // Allowing one behavior does not allow another.
        assert_eq!(
            m.guarded_action(7, 0, GuardedAction::ProtectedAreaWrite, allowed),
            Verdict::BlockAction(Behavior::ProtectedAreaWrite)
        );
    }

    #[test]
    fn hiding_is_flagged_once() {
        let mut m = Monitor::default();
        let o = ProcessFacts::ORDINARY;
        assert_eq!(
            m.hiding(1, 0, HidingSign::DeletedOwnProgramFile, o),
            Verdict::Flag(Behavior::Hiding)
        );
        assert_eq!(
            m.hiding(1, 5, HidingSign::HiddenFromProcessList, o),
            Verdict::Allow
        );
        assert_eq!(
            m.hiding(2, 5, HidingSign::TookSystemProgramName, o),
            Verdict::Flag(Behavior::Hiding)
        );
        // A new program reusing the id starts clean.
        m.process_ended(1);
        assert_eq!(
            m.hiding(1, 9, HidingSign::TookSystemProgramName, o),
            Verdict::Flag(Behavior::Hiding)
        );
    }

    #[test]
    fn turned_off_means_everything_allowed() {
        let mut settings = ProtectionSettings::default();
        let mut m = Monitor::default();
        burst(&mut m, 1, 0, 1_000, 10, FileChange::Overwrite);
        let w = settings
            .request_turn_off(Protection::Behavior, OffFor::UntilTurnedOn, 0)
            .unwrap();
        settings.confirm_turn_off(&w, true, 0).unwrap();
        m.apply_settings(&settings, 0);
        assert!(!m.is_enabled());
        assert_eq!(m.tracked(), 0);
        assert!(burst(&mut m, 1, 0, 1_000, 100, FileChange::Overwrite).is_empty());
        let o = ProcessFacts::ORDINARY;
        for action in [
            GuardedAction::ProtectedAreaWrite,
            GuardedAction::StartupEntry,
            GuardedAction::RecoveryPointDelete,
            GuardedAction::OtherProcessMemory,
            GuardedAction::DebuggerAttach,
        ] {
            assert_eq!(m.guarded_action(1, 0, action, o), Verdict::Allow);
        }
        assert_eq!(
            m.hiding(1, 0, HidingSign::HiddenFromProcessList, o),
            Verdict::Allow
        );
        assert_eq!(m.tracked(), 0);

        settings.turn_on(Protection::Behavior, 0);
        m.apply_settings(&settings, 0);
        assert!(m.is_enabled());
        // Counting starts fresh: the earlier events do not count.
        assert!(burst(&mut m, 1, 0, 1_000, 19, FileChange::Overwrite).is_empty());
    }

    #[test]
    fn the_table_is_small_and_drops_the_quietest_program() {
        assert!(
            core::mem::size_of::<Monitor>() <= 4 * 1024,
            "{}",
            core::mem::size_of::<Monitor>()
        );
        let mut m = Monitor::default();
        // Program 0 is halfway to the threshold, then goes quiet.
        burst(&mut m, 0, 0, 100, 10, FileChange::Overwrite);
        for pid in 1..MAX_TRACKED as u32 {
            burst(&mut m, pid, 1_000, 10, 1, FileChange::Overwrite);
        }
        assert_eq!(m.tracked(), MAX_TRACKED);
        // One more program pushes out program 0, the least recently active.
        burst(&mut m, 1_000, 2_000, 10, 1, FileChange::Overwrite);
        assert_eq!(m.tracked(), MAX_TRACKED);
        // Program 0 starts over: 10 more changes do not stop it.
        assert!(burst(&mut m, 0, 2_100, 100, 10, FileChange::Overwrite).is_empty());
    }

    #[test]
    fn random_events_never_panic_and_stop_each_program_at_most_once() {
        let mut x: u64 = 0xdead_beef_1234_5678;
        let mut next = move |n: u64| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            x % n
        };
        let mut m = Monitor::default();
        // Fewer programs than table slots, so none is ever dropped.
        let mut stops = [0u32; 50];
        let mut now = 0u64;
        for _ in 0..100_000 {
            now += next(50);
            let pid = next(50) as u32;
            let changes = [
                FileChange::Overwrite,
                FileChange::Rename,
                FileChange::Delete,
                FileChange::Create,
            ];
            let e = FileEvent {
                pid,
                at_ms: now.saturating_sub(next(3_000)),
                change: changes[next(4) as usize],
                owners_file: next(4) != 0,
                extension_changed: next(2) == 0,
                scrambled: next(2) == 0,
            };
            if let Verdict::StopAndAsk(Behavior::Ransomware) =
                m.file_event(e, ProcessFacts::ORDINARY)
            {
                stops[pid as usize] += 1;
            }
            if next(500) == 0 {
                m.process_ended(pid);
                stops[pid as usize] = 0;
            }
            assert!(m.tracked() <= 50);
            // Stopped at most once until it ends or the owner resumes it.
            assert!(stops[pid as usize] <= 1);
        }
    }
}
