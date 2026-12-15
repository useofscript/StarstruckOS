//! Settings › Updates: the rules behind the update settings page.
//!
//! Pure logic, no drawing, no storage, no network. Design:
//! `docs/security/UPDATE_SETTINGS.md`. The update service owns an
//! [`UpdateSettings`] (what the owner chose) and an [`UpdateState`] (what has
//! happened), asks [`next_action`] what to do whenever something changes or
//! [`next_wake`] comes due, and carries out the [`Effects`] that [`apply`]
//! returns for the owner's commands. The Desktop settings page shows
//! [`page_status`] and [`rollback_status`] and sends [`Command`]s.
//!
//! Rules (vision: private by default, easy, never surprising):
//!
//! - Automatic checks are **off** by default, because a check tells a server
//!   that a StarstruckOS machine exists. While they are off, a local reminder
//!   appears every 30 days ("Check now", "Turn on automatic checks", "Remind
//!   me later"). The reminder uses no network.
//! - With automatic checks on, the service checks about once a day, waits
//!   4 hours after a failed check, and skips metered networks unless allowed.
//! - Installing means writing the new release to the spare slot. "Ask me"
//!   (default) waits for the owner; "Automatic" writes it in the background
//!   unless the battery is low. The new release is used at the next restart.
//!   The system **never restarts by itself**.
//! - Updates can be paused for 1 to 35 days. A pause stops automatic checks,
//!   automatic installs and the reminder. "Check now" and "Install now"
//!   still work, because the owner asked.
//! - Rolling back is offered only to a previous release that is intact and
//!   has no known security holes (its security version is not below the
//!   stored minimum). Going further back would undo security fixes.
//! - An unknown clock (`now == None`) means no automatic checks and no
//!   reminders: the service cannot tell how much time has passed.

/// Seconds in a day.
pub const DAY: u64 = 86_400;
/// Seconds in an hour.
pub const HOUR: u64 = 3_600;
/// Time between automatic checks.
pub const CHECK_EVERY: u64 = DAY;
/// Wait after a failed automatic check.
pub const RETRY_AFTER_FAILURE: u64 = 4 * HOUR;
/// Reminder interval while automatic checks are off.
pub const REMINDER_EVERY: u64 = 30 * DAY;
/// "Remind me later" asks again after this long.
pub const REMIND_LATER: u64 = 7 * DAY;
/// Longest pause the owner can choose, in days.
pub const MAX_PAUSE_DAYS: u16 = 35;
/// Entries kept in the update history.
pub const HISTORY_LEN: usize = 32;

/// When a ready update is written to the spare slot.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InstallMode {
    /// Show "Update ready" and wait for Install now. Default.
    Ask,
    /// Write it in the background; it is used at the next restart.
    Automatic,
}

/// What the owner chose. Defaults match `etc/starstruckos/setup-defaults.conf`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UpdateSettings {
    /// UPDATE_CHECK: check for updates automatically.
    pub auto_check: bool,
    /// Allow automatic checks on a metered (pay-per-use) connection.
    pub check_on_metered: bool,
    /// UPDATE_AUTO_INSTALL: [`InstallMode::Automatic`] when set.
    pub install: InstallMode,
    /// UPDATE_RECOVERY_POINT: make a recovery point before each install.
    pub recovery_point: bool,
    /// Updates paused until this time (seconds since 1970); 0 = not paused.
    pub paused_until: u64,
}

impl Default for UpdateSettings {
    fn default() -> Self {
        Self {
            auto_check: false,
            check_on_metered: false,
            install: InstallMode::Ask,
            recovery_point: true,
            paused_until: 0,
        }
    }
}

impl UpdateSettings {
    /// True while a pause is in force at `now`.
    pub fn paused(&self, now: Option<u64>) -> bool {
        match now {
            Some(t) => self.paused_until != 0 && t < self.paused_until,
            // Unknown clock: honour a pause the owner set.
            None => self.paused_until != 0,
        }
    }
}

/// A checked update waiting in the download area.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ReadyUpdate {
    pub release_id: u64,
    pub security_version: u32,
    /// Seconds since 1970 when it was found; 0 if the clock was unknown.
    pub found_at: u64,
}

/// What has happened so far. All times are seconds since 1970, 0 = never.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct UpdateState {
    pub last_check_attempt: u64,
    pub last_check_success: u64,
    /// The local reminder is due at this time (0 = start counting now).
    pub reminder_due_at: u64,
    /// Verified update waiting to be written to the spare slot.
    pub ready: Option<ReadyUpdate>,
    /// Release written to the spare slot and waiting for a restart.
    pub restart_pending: Option<u64>,
    /// A check or install is running right now.
    pub busy: bool,
}

/// Network as the update service sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Network {
    None,
    Unmetered,
    Metered,
}

/// Facts about the machine at the moment of the decision.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Conditions {
    /// Seconds since 1970, or None if the clock is not trusted.
    pub now: Option<u64>,
    pub network: Network,
    pub low_battery: bool,
}

/// What the update service should do now. Only one thing at a time.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    Nothing,
    /// Ask the update server for the latest signed manifest.
    CheckInBackground,
    /// Write the ready update to the spare slot (recovery point first if set).
    InstallInBackground {
        release_id: u64,
        recovery_point: bool,
    },
    /// Show the local "check for updates?" reminder.
    ShowReminder,
}

/// Decides what the update service does next. Called whenever settings,
/// state or conditions change, and when [`next_wake`] comes due.
pub fn next_action(settings: &UpdateSettings, state: &UpdateState, cond: &Conditions) -> Action {
    if state.busy || state.restart_pending.is_some() {
        return Action::Nothing;
    }
    let Some(now) = cond.now else {
        return Action::Nothing;
    };
    if settings.paused(Some(now)) {
        return Action::Nothing;
    }
    if let Some(ready) = state.ready {
        if settings.install == InstallMode::Automatic && !cond.low_battery {
            return Action::InstallInBackground {
                release_id: ready.release_id,
                recovery_point: settings.recovery_point,
            };
        }
        // An update is waiting for the owner; no need to look for another.
        return Action::Nothing;
    }
    if settings.auto_check {
        let network_ok = match cond.network {
            Network::None => false,
            Network::Unmetered => true,
            Network::Metered => settings.check_on_metered,
        };
        if network_ok && check_due_at(state) <= now {
            return Action::CheckInBackground;
        }
        return Action::Nothing;
    }
    if reminder_due(state, now) {
        return Action::ShowReminder;
    }
    Action::Nothing
}

/// When the next automatic check is due (may be in the past).
fn check_due_at(state: &UpdateState) -> u64 {
    let after_success = if state.last_check_success == 0 {
        0
    } else {
        state.last_check_success.saturating_add(CHECK_EVERY)
    };
    let failed_last = state.last_check_attempt > state.last_check_success;
    let after_attempt = if failed_last {
        state.last_check_attempt.saturating_add(RETRY_AFTER_FAILURE)
    } else {
        0
    };
    after_success.max(after_attempt)
}

fn reminder_due(state: &UpdateState, now: u64) -> bool {
    state.reminder_due_at != 0 && now >= state.reminder_due_at
}

/// The next time the service should call [`next_action`] again even if
/// nothing else changes, so it can sleep instead of polling. None means
/// "only when something changes".
pub fn next_wake(settings: &UpdateSettings, state: &UpdateState, now: Option<u64>) -> Option<u64> {
    let now = now?;
    if state.busy || state.restart_pending.is_some() {
        return None;
    }
    if settings.paused(Some(now)) {
        return Some(settings.paused_until);
    }
    if state.ready.is_some() {
        return None;
    }
    let due = if settings.auto_check {
        check_due_at(state)
    } else if state.reminder_due_at != 0 {
        state.reminder_due_at
    } else {
        return None;
    };
    Some(due.max(now))
}

/// Brings the state up to date when the service starts or the clock becomes
/// known: starts the reminder count, and restarts it if the clock went back.
pub fn refresh(settings: &UpdateSettings, state: &mut UpdateState, now: Option<u64>) -> bool {
    let Some(now) = now else {
        return false;
    };
    let before = *state;
    if !settings.auto_check {
        let limit = now.saturating_add(REMINDER_EVERY);
        if state.reminder_due_at == 0 || state.reminder_due_at > limit {
            state.reminder_due_at = limit;
        }
    }
    if state.last_check_attempt > now {
        state.last_check_attempt = now;
    }
    if state.last_check_success > now {
        state.last_check_success = now;
    }
    *state != before
}

/// Marks a check as started. The service calls this when it acts on
/// [`Action::CheckInBackground`]; [`Command::CheckNow`] calls it too.
pub fn begin_check(state: &mut UpdateState, now: Option<u64>) {
    state.busy = true;
    if let Some(t) = now {
        state.last_check_attempt = t;
    }
}

/// Marks an install as started, for [`Action::InstallInBackground`].
pub fn begin_install(state: &mut UpdateState) {
    state.busy = true;
}

/// Something the owner did on the settings page or the reminder.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Command {
    CheckNow,
    SetAutoCheck(bool),
    SetCheckOnMetered(bool),
    SetInstallMode(InstallMode),
    SetRecoveryPoint(bool),
    /// Pause for 1 to [`MAX_PAUSE_DAYS`] days.
    Pause {
        days: u16,
    },
    Resume,
    RemindLater,
    InstallNow,
    RollBack,
}

/// Why a command was not carried out. The page shows each one in plain words.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CommandError {
    /// A check or install is already running.
    Busy,
    /// No network. Local media (USB stick or file) still works.
    NoNetwork,
    /// The clock is not set, so a pause length cannot be measured.
    ClockUnknown,
    /// Pause length outside 1 to 35 days.
    BadPauseLength,
    /// Nothing is ready to install.
    NothingToInstall,
    /// A new release already waits for a restart.
    RestartPending,
    /// Roll back is not possible; see [`rollback_status`].
    CannotRollBack(RollbackStatus),
}

/// What the service must do after a command.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Effects {
    pub save_settings: bool,
    pub save_state: bool,
    pub start_check: bool,
    pub start_install: Option<u64>,
    pub make_recovery_point: bool,
    /// Make the previous release the one used at the next restart.
    pub roll_back_to: Option<u64>,
    pub history: Option<HistoryEvent>,
}

/// Facts about the release slots (from the slot record, `UPDATE_SLOTS.md`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SlotFacts {
    pub current_release: u64,
    /// The other slot, if it holds a release.
    pub previous: Option<PreviousRelease>,
    /// Stored minimum security version.
    pub minimum_svn: u32,
    /// A new release is on trial (not yet confirmed healthy).
    pub trial_in_progress: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PreviousRelease {
    pub release_id: u64,
    pub security_version: u32,
    /// Slot marked valid and not marked bad.
    pub intact: bool,
}

/// Whether "Roll back to the previous version" can be offered.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RollbackStatus {
    Available {
        release_id: u64,
    },
    /// Only one release is installed (first install, or the spare slot was
    /// cleared for a new update).
    NoPreviousRelease,
    /// The previous release's files failed their check or it failed to start.
    PreviousDamaged,
    /// The previous release has security holes fixed since; going back
    /// would reopen them.
    PreviousHasSecurityHoles,
    /// A new release is being tried or written; wait until it settles.
    UpdateInProgress,
}

pub fn rollback_status(slots: &SlotFacts, state: &UpdateState) -> RollbackStatus {
    if slots.trial_in_progress || state.busy || state.restart_pending.is_some() {
        return RollbackStatus::UpdateInProgress;
    }
    let Some(prev) = slots.previous else {
        return RollbackStatus::NoPreviousRelease;
    };
    if !prev.intact {
        return RollbackStatus::PreviousDamaged;
    }
    if prev.security_version < slots.minimum_svn {
        return RollbackStatus::PreviousHasSecurityHoles;
    }
    RollbackStatus::Available {
        release_id: prev.release_id,
    }
}

/// Carries out an owner's command on the settings and state.
pub fn apply(
    settings: &mut UpdateSettings,
    state: &mut UpdateState,
    command: Command,
    cond: &Conditions,
    slots: &SlotFacts,
) -> Result<Effects, CommandError> {
    let now = cond.now;
    let at = now.unwrap_or(0);
    let mut fx = Effects::default();
    match command {
        Command::CheckNow => {
            if state.busy {
                return Err(CommandError::Busy);
            }
            if cond.network == Network::None {
                return Err(CommandError::NoNetwork);
            }
            begin_check(state, now);
            fx.start_check = true;
            fx.save_state = true;
        }
        Command::SetAutoCheck(on) => {
            settings.auto_check = on;
            fx.save_settings = true;
            fx.save_state = true;
            if on {
                state.reminder_due_at = 0;
            } else {
                state.reminder_due_at = match now {
                    Some(t) => t.saturating_add(REMINDER_EVERY),
                    None => 0,
                };
            }
        }
        Command::SetCheckOnMetered(on) => {
            settings.check_on_metered = on;
            fx.save_settings = true;
        }
        Command::SetInstallMode(mode) => {
            settings.install = mode;
            fx.save_settings = true;
        }
        Command::SetRecoveryPoint(on) => {
            settings.recovery_point = on;
            fx.save_settings = true;
        }
        Command::Pause { days } => {
            if days == 0 || days > MAX_PAUSE_DAYS {
                return Err(CommandError::BadPauseLength);
            }
            let Some(t) = now else {
                return Err(CommandError::ClockUnknown);
            };
            settings.paused_until = t.saturating_add(u64::from(days) * DAY);
            fx.save_settings = true;
            fx.history = Some(HistoryEvent::new(at, EventKind::Paused, 0, 0));
        }
        Command::Resume => {
            settings.paused_until = 0;
            fx.save_settings = true;
            fx.history = Some(HistoryEvent::new(at, EventKind::Resumed, 0, 0));
        }
        Command::RemindLater => {
            if let Some(t) = now {
                state.reminder_due_at = t.saturating_add(REMIND_LATER);
                fx.save_state = true;
            }
        }
        Command::InstallNow => {
            if state.busy {
                return Err(CommandError::Busy);
            }
            if state.restart_pending.is_some() {
                return Err(CommandError::RestartPending);
            }
            let Some(ready) = state.ready else {
                return Err(CommandError::NothingToInstall);
            };
            begin_install(state);
            fx.start_install = Some(ready.release_id);
            fx.make_recovery_point = settings.recovery_point;
            fx.save_state = true;
        }
        Command::RollBack => match rollback_status(slots, state) {
            RollbackStatus::Available { release_id } => {
                state.ready = None;
                state.restart_pending = Some(release_id);
                fx.roll_back_to = Some(release_id);
                fx.make_recovery_point = settings.recovery_point;
                fx.save_state = true;
                fx.history = Some(HistoryEvent::new(
                    at,
                    EventKind::RolledBackByOwner,
                    release_id,
                    slots.previous.map_or(0, |p| p.security_version),
                ));
            }
            other => return Err(CommandError::CannotRollBack(other)),
        },
    }
    Ok(fx)
}

/// How a check ended, reported by the update service.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CheckOutcome {
    /// The server's signed manifest names nothing newer.
    UpToDate,
    /// A newer release passed every check and is downloaded.
    Found(ReadyUpdate),
    /// Could not reach the server or the download broke.
    Failed,
    /// The download failed its signature, freshness or file checks.
    Refused,
}

/// Records the end of a check. Returns the history entry to add.
pub fn finish_check(
    settings: &UpdateSettings,
    state: &mut UpdateState,
    now: Option<u64>,
    outcome: CheckOutcome,
) -> HistoryEvent {
    let at = now.unwrap_or(0);
    state.busy = false;
    let event = match outcome {
        CheckOutcome::UpToDate => HistoryEvent::new(at, EventKind::CheckedUpToDate, 0, 0),
        CheckOutcome::Found(u) => {
            state.ready = Some(u);
            HistoryEvent::new(at, EventKind::Found, u.release_id, u.security_version)
        }
        CheckOutcome::Failed => {
            return HistoryEvent::new(at, EventKind::CheckFailed, 0, 0);
        }
        CheckOutcome::Refused => {
            // Treated as a failure for scheduling; the bad download is gone.
            return HistoryEvent::new(at, EventKind::Refused, 0, 0);
        }
    };
    state.last_check_success = at;
    if !settings.auto_check
        && let Some(t) = now
    {
        state.reminder_due_at = t.saturating_add(REMINDER_EVERY);
    }
    event
}

/// Records an update the owner opened from a USB stick or a file. The
/// service checks it exactly like a downloaded one (signature, expiry
/// allowed, rollback, every file) before calling this. Works offline and
/// while paused, because the owner chose it. Replaces any update already
/// waiting.
pub fn found_local_update(
    state: &mut UpdateState,
    now: Option<u64>,
    update: ReadyUpdate,
) -> Result<HistoryEvent, CommandError> {
    if state.busy {
        return Err(CommandError::Busy);
    }
    if state.restart_pending.is_some() {
        return Err(CommandError::RestartPending);
    }
    state.ready = Some(update);
    Ok(HistoryEvent::new(
        now.unwrap_or(0),
        EventKind::FoundOnLocalMedia,
        update.release_id,
        update.security_version,
    ))
}

/// Records the end of an install into the spare slot.
pub fn finish_install(state: &mut UpdateState, now: Option<u64>, ok: bool) -> HistoryEvent {
    let at = now.unwrap_or(0);
    state.busy = false;
    let ready = state.ready.take();
    let (release, svn) = ready.map_or((0, 0), |u| (u.release_id, u.security_version));
    if ok {
        state.restart_pending = Some(release);
        HistoryEvent::new(at, EventKind::Installed, release, svn)
    } else {
        HistoryEvent::new(at, EventKind::InstallFailed, release, svn)
    }
}

/// Records what the boot after a restart found (from the slot record).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BootOutcome {
    /// The new release started and was confirmed healthy.
    NewReleaseKept {
        release_id: u64,
        security_version: u32,
    },
    /// The new release failed to start and the previous one came back.
    RolledBackAutomatically { release_id: u64 },
    /// The owner's roll back took effect.
    RollBackDone { release_id: u64 },
}

pub fn finish_restart(
    state: &mut UpdateState,
    now: Option<u64>,
    outcome: BootOutcome,
) -> HistoryEvent {
    let at = now.unwrap_or(0);
    state.restart_pending = None;
    match outcome {
        BootOutcome::NewReleaseKept {
            release_id,
            security_version,
        } => HistoryEvent::new(at, EventKind::NowRunning, release_id, security_version),
        BootOutcome::RolledBackAutomatically { release_id } => {
            HistoryEvent::new(at, EventKind::RolledBackAutomatically, release_id, 0)
        }
        BootOutcome::RollBackDone { release_id } => {
            HistoryEvent::new(at, EventKind::NowRunning, release_id, 0)
        }
    }
}

/// The top line of the settings page.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PageStatus {
    /// A check or install is running.
    Working,
    RestartNeeded {
        release_id: u64,
    },
    UpdateReady {
        release_id: u64,
    },
    Paused {
        until: u64,
    },
    /// Automatic checks on; last good check at this time (0 = never yet).
    UpToDate {
        last_checked: u64,
    },
    /// Automatic checks off; last good check at this time (0 = never).
    ChecksOff {
        last_checked: u64,
    },
    /// The clock is not set; times cannot be shown.
    ClockUnknown,
}

pub fn page_status(settings: &UpdateSettings, state: &UpdateState, now: Option<u64>) -> PageStatus {
    if state.busy {
        return PageStatus::Working;
    }
    if let Some(release_id) = state.restart_pending {
        return PageStatus::RestartNeeded { release_id };
    }
    if let Some(u) = state.ready {
        return PageStatus::UpdateReady {
            release_id: u.release_id,
        };
    }
    if now.is_none() {
        return PageStatus::ClockUnknown;
    }
    if settings.paused(now) {
        return PageStatus::Paused {
            until: settings.paused_until,
        };
    }
    if settings.auto_check {
        PageStatus::UpToDate {
            last_checked: state.last_check_success,
        }
    } else {
        PageStatus::ChecksOff {
            last_checked: state.last_check_success,
        }
    }
}

/// Kinds of entries in the update history.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EventKind {
    CheckedUpToDate,
    Found,
    /// Opened from a USB stick or a file.
    FoundOnLocalMedia,
    CheckFailed,
    /// A download failed its checks and was deleted.
    Refused,
    /// Written to the spare slot; used after restart.
    Installed,
    InstallFailed,
    /// This release is now running (confirmed after restart).
    NowRunning,
    RolledBackByOwner,
    RolledBackAutomatically,
    Paused,
    Resumed,
}

/// One line of the update history.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HistoryEvent {
    /// Seconds since 1970; 0 if the clock was unknown.
    pub at: u64,
    pub kind: EventKind,
    /// 0 when the event is not about one release.
    pub release_id: u64,
    pub security_version: u32,
}

impl HistoryEvent {
    pub const fn new(at: u64, kind: EventKind, release_id: u64, security_version: u32) -> Self {
        Self {
            at,
            kind,
            release_id,
            security_version,
        }
    }
}

/// The last [`HISTORY_LEN`] events, oldest dropped first. Fixed size, no
/// allocation.
#[derive(Clone, Debug)]
pub struct UpdateHistory {
    entries: [Option<HistoryEvent>; HISTORY_LEN],
    next: usize,
    len: usize,
}

impl Default for UpdateHistory {
    fn default() -> Self {
        Self::new()
    }
}

impl UpdateHistory {
    pub const fn new() -> Self {
        Self {
            entries: [None; HISTORY_LEN],
            next: 0,
            len: 0,
        }
    }

    pub fn record(&mut self, event: HistoryEvent) {
        self.entries[self.next] = Some(event);
        self.next = (self.next + 1) % HISTORY_LEN;
        if self.len < HISTORY_LEN {
            self.len += 1;
        }
    }

    pub fn len(&self) -> usize {
        self.len
    }

    pub fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// The i-th newest entry (0 = newest).
    pub fn newest(&self, i: usize) -> Option<HistoryEvent> {
        if i >= self.len {
            return None;
        }
        let index = (self.next + HISTORY_LEN - 1 - i) % HISTORY_LEN;
        self.entries[index]
    }

    /// Newest first, as the page lists them.
    pub fn iter_newest_first(&self) -> impl Iterator<Item = HistoryEvent> + '_ {
        (0..self.len).filter_map(move |i| self.newest(i))
    }

    /// "Clear history" on the page. Removes the record only; it changes
    /// nothing about what is installed.
    pub fn clear(&mut self) {
        *self = Self::new();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const T0: u64 = 1_800_000_000;

    fn cond(now: u64) -> Conditions {
        Conditions {
            now: Some(now),
            network: Network::Unmetered,
            low_battery: false,
        }
    }

    fn slots() -> SlotFacts {
        SlotFacts {
            current_release: 100,
            previous: Some(PreviousRelease {
                release_id: 90,
                security_version: 5,
                intact: true,
            }),
            minimum_svn: 5,
            trial_in_progress: false,
        }
    }

    fn ready(release_id: u64) -> ReadyUpdate {
        ReadyUpdate {
            release_id,
            security_version: 6,
            found_at: T0,
        }
    }

    /// Settings and state after first-boot setup, clock known at T0.
    fn fresh() -> (UpdateSettings, UpdateState) {
        let s = UpdateSettings::default();
        let mut st = UpdateState::default();
        assert!(refresh(&s, &mut st, Some(T0)));
        (s, st)
    }

    #[test]
    fn defaults_match_setup_defaults_file() {
        let s = UpdateSettings::default();
        assert!(!s.auto_check); // UPDATE_CHECK=0
        assert_eq!(s.install, InstallMode::Ask); // UPDATE_AUTO_INSTALL=0
        assert!(s.recovery_point); // UPDATE_RECOVERY_POINT=1
        assert!(!s.check_on_metered);
        assert_eq!(REMINDER_EVERY, 30 * DAY); // UPDATE_REMINDER_DAYS=30
        let defaults = include_str!("../../../etc/starstruckos/setup-defaults.conf");
        assert!(defaults.contains("UPDATE_CHECK=0"));
        assert!(defaults.contains("UPDATE_REMINDER_DAYS=30"));
        assert!(defaults.contains("UPDATE_AUTO_INSTALL=0"));
        assert!(defaults.contains("UPDATE_RECOVERY_POINT=1"));
    }

    #[test]
    fn defaults_never_touch_the_network() {
        let (s, mut st) = fresh();
        // A whole year, hour by hour: only reminders, never a check.
        let mut reminders = 0;
        let mut t = T0;
        while t < T0 + 365 * DAY {
            match next_action(&s, &st, &cond(t)) {
                Action::Nothing => {}
                Action::ShowReminder => {
                    reminders += 1;
                    let fx = apply(
                        &mut s.clone(),
                        &mut st,
                        Command::RemindLater,
                        &cond(t),
                        &slots(),
                    )
                    .unwrap();
                    assert!(fx.save_state && !fx.start_check);
                }
                other => panic!("unexpected {other:?}"),
            }
            t += HOUR;
        }
        // First at 30 days, then every 7 days after "Remind me later".
        assert_eq!(reminders, 1 + (365 - 30) / 7);
    }

    #[test]
    fn reminder_after_thirty_days_and_its_buttons() {
        let (mut s, mut st) = fresh();
        assert_eq!(
            next_action(&s, &st, &cond(T0 + 30 * DAY - 1)),
            Action::Nothing
        );
        assert_eq!(
            next_action(&s, &st, &cond(T0 + 30 * DAY)),
            Action::ShowReminder
        );
        assert_eq!(next_wake(&s, &st, Some(T0)), Some(T0 + 30 * DAY));

        // "Check now" from the reminder: a good check restarts the 30 days.
        let now = T0 + 30 * DAY;
        let fx = apply(&mut s, &mut st, Command::CheckNow, &cond(now), &slots()).unwrap();
        assert!(fx.start_check);
        assert_eq!(next_action(&s, &st, &cond(now)), Action::Nothing); // busy
        let ev = finish_check(&s, &mut st, Some(now), CheckOutcome::UpToDate);
        assert_eq!(ev.kind, EventKind::CheckedUpToDate);
        assert_eq!(st.reminder_due_at, now + 30 * DAY);
        assert_eq!(next_action(&s, &st, &cond(now + DAY)), Action::Nothing);

        // "Turn on automatic checks" from the reminder: no more reminders.
        let fx = apply(
            &mut s,
            &mut st,
            Command::SetAutoCheck(true),
            &cond(now),
            &slots(),
        )
        .unwrap();
        assert!(fx.save_settings);
        assert_eq!(st.reminder_due_at, 0);
        // Turning them off again starts a new 30-day count.
        apply(
            &mut s,
            &mut st,
            Command::SetAutoCheck(false),
            &cond(now + 5),
            &slots(),
        )
        .unwrap();
        assert_eq!(st.reminder_due_at, now + 5 + 30 * DAY);
    }

    #[test]
    fn failed_check_does_not_reset_the_reminder() {
        let (mut s, mut st) = fresh();
        let now = T0 + 30 * DAY;
        apply(&mut s, &mut st, Command::CheckNow, &cond(now), &slots()).unwrap();
        let ev = finish_check(&s, &mut st, Some(now), CheckOutcome::Failed);
        assert_eq!(ev.kind, EventKind::CheckFailed);
        assert!(!st.busy);
        assert_eq!(next_action(&s, &st, &cond(now)), Action::ShowReminder);
        apply(&mut s, &mut st, Command::CheckNow, &cond(now), &slots()).unwrap();
        assert_eq!(
            finish_check(&s, &mut st, Some(now), CheckOutcome::Refused).kind,
            EventKind::Refused
        );
        assert_eq!(st.last_check_success, 0);
        assert_eq!(st.ready, None);
    }

    #[test]
    fn clock_going_back_restarts_the_count_instead_of_waiting_years() {
        let (s, mut st) = fresh();
        // Clock jumps back two years (dead CMOS battery, then corrected).
        let back = T0 - 2 * 365 * DAY;
        assert!(refresh(&s, &mut st, Some(back)));
        assert_eq!(st.reminder_due_at, back + 30 * DAY);
        assert!(!refresh(&s, &mut st, Some(back)));
        // Unknown clock: nothing happens, nothing changes.
        assert!(!refresh(&s, &mut st, None));
        let unknown = Conditions {
            now: None,
            ..cond(0)
        };
        assert_eq!(next_action(&s, &st, &unknown), Action::Nothing);
        assert_eq!(next_wake(&s, &st, None), None);
        assert_eq!(page_status(&s, &st, None), PageStatus::ClockUnknown);
    }

    #[test]
    fn automatic_checks_daily_with_retry_and_metered_rule() {
        let (mut s, mut st) = fresh();
        apply(
            &mut s,
            &mut st,
            Command::SetAutoCheck(true),
            &cond(T0),
            &slots(),
        )
        .unwrap();
        // Never checked: due now.
        assert_eq!(next_action(&s, &st, &cond(T0)), Action::CheckInBackground);
        // No network or metered: wait.
        let mut c = cond(T0);
        c.network = Network::None;
        assert_eq!(next_action(&s, &st, &c), Action::Nothing);
        c.network = Network::Metered;
        assert_eq!(next_action(&s, &st, &c), Action::Nothing);
        apply(
            &mut s,
            &mut st,
            Command::SetCheckOnMetered(true),
            &c,
            &slots(),
        )
        .unwrap();
        assert_eq!(next_action(&s, &st, &c), Action::CheckInBackground);

        // The service runs the check (same path as Check now).
        apply(&mut s, &mut st, Command::CheckNow, &cond(T0), &slots()).unwrap();
        finish_check(&s, &mut st, Some(T0), CheckOutcome::UpToDate);
        assert_eq!(next_action(&s, &st, &cond(T0 + DAY - 1)), Action::Nothing);
        assert_eq!(next_wake(&s, &st, Some(T0 + 10)), Some(T0 + DAY));
        assert_eq!(
            next_action(&s, &st, &cond(T0 + DAY)),
            Action::CheckInBackground
        );

        // A failed check retries after 4 hours, not a day.
        let t = T0 + DAY;
        apply(&mut s, &mut st, Command::CheckNow, &cond(t), &slots()).unwrap();
        finish_check(&s, &mut st, Some(t), CheckOutcome::Failed);
        assert_eq!(
            next_action(&s, &st, &cond(t + 4 * HOUR - 1)),
            Action::Nothing
        );
        assert_eq!(
            next_action(&s, &st, &cond(t + 4 * HOUR)),
            Action::CheckInBackground
        );
        // No reminder while automatic checks are on.
        assert_eq!(st.reminder_due_at, 0);
    }

    #[test]
    fn check_now_needs_network_and_not_busy() {
        let (mut s, mut st) = fresh();
        let mut c = cond(T0);
        c.network = Network::None;
        assert_eq!(
            apply(&mut s, &mut st, Command::CheckNow, &c, &slots()),
            Err(CommandError::NoNetwork)
        );
        // Check now works on metered: the owner asked.
        c.network = Network::Metered;
        assert!(apply(&mut s, &mut st, Command::CheckNow, &c, &slots()).is_ok());
        assert_eq!(
            apply(&mut s, &mut st, Command::CheckNow, &c, &slots()),
            Err(CommandError::Busy)
        );
        assert_eq!(page_status(&s, &st, Some(T0)), PageStatus::Working);
    }

    #[test]
    fn ask_mode_waits_and_automatic_mode_installs() {
        let (mut s, mut st) = fresh();
        apply(&mut s, &mut st, Command::CheckNow, &cond(T0), &slots()).unwrap();
        let ev = finish_check(&s, &mut st, Some(T0), CheckOutcome::Found(ready(101)));
        assert_eq!((ev.kind, ev.release_id), (EventKind::Found, 101));
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::UpdateReady { release_id: 101 }
        );
        // Ask (default): nothing happens by itself, ever.
        assert_eq!(next_action(&s, &st, &cond(T0 + 300 * DAY)), Action::Nothing);
        assert_eq!(next_wake(&s, &st, Some(T0)), None);

        // Automatic: installs, with a recovery point, unless the battery is low.
        apply(
            &mut s,
            &mut st,
            Command::SetInstallMode(InstallMode::Automatic),
            &cond(T0),
            &slots(),
        )
        .unwrap();
        let mut c = cond(T0);
        c.low_battery = true;
        assert_eq!(next_action(&s, &st, &c), Action::Nothing);
        assert_eq!(
            next_action(&s, &st, &cond(T0)),
            Action::InstallInBackground {
                release_id: 101,
                recovery_point: true
            }
        );
        apply(
            &mut s,
            &mut st,
            Command::SetRecoveryPoint(false),
            &cond(T0),
            &slots(),
        )
        .unwrap();
        assert_eq!(
            next_action(&s, &st, &cond(T0)),
            Action::InstallInBackground {
                release_id: 101,
                recovery_point: false
            }
        );
    }

    #[test]
    fn install_now_then_restart_is_never_forced() {
        let (mut s, mut st) = fresh();
        assert_eq!(
            apply(&mut s, &mut st, Command::InstallNow, &cond(T0), &slots()),
            Err(CommandError::NothingToInstall)
        );
        st.ready = Some(ready(101));
        let fx = apply(&mut s, &mut st, Command::InstallNow, &cond(T0), &slots()).unwrap();
        assert_eq!(fx.start_install, Some(101));
        assert!(fx.make_recovery_point);
        assert_eq!(
            apply(&mut s, &mut st, Command::InstallNow, &cond(T0), &slots()),
            Err(CommandError::Busy)
        );
        let ev = finish_install(&mut st, Some(T0), true);
        assert_eq!(
            (ev.kind, ev.release_id, ev.security_version),
            (EventKind::Installed, 101, 6)
        );
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::RestartNeeded { release_id: 101 }
        );
        // Waiting for restart: no actions at all, for as long as it takes.
        s.auto_check = true;
        assert_eq!(next_action(&s, &st, &cond(T0 + 365 * DAY)), Action::Nothing);
        assert_eq!(
            apply(&mut s, &mut st, Command::InstallNow, &cond(T0), &slots()),
            Err(CommandError::RestartPending)
        );
        let ev = finish_restart(
            &mut st,
            Some(T0 + DAY),
            BootOutcome::NewReleaseKept {
                release_id: 101,
                security_version: 6,
            },
        );
        assert_eq!(ev.kind, EventKind::NowRunning);
        assert_eq!(st.restart_pending, None);
    }

    #[test]
    fn failed_install_drops_the_download_and_allows_a_new_check() {
        let (mut s, mut st) = fresh();
        st.ready = Some(ready(101));
        apply(&mut s, &mut st, Command::InstallNow, &cond(T0), &slots()).unwrap();
        let ev = finish_install(&mut st, Some(T0), false);
        assert_eq!((ev.kind, ev.release_id), (EventKind::InstallFailed, 101));
        assert_eq!(st.ready, None);
        assert_eq!(st.restart_pending, None);
        assert!(!st.busy);
    }

    #[test]
    fn pause_stops_automatic_work_but_not_the_owner() {
        let (mut s, mut st) = fresh();
        s.auto_check = true;
        s.install = InstallMode::Automatic;
        for bad in [0u16, 36, 1000] {
            assert_eq!(
                apply(
                    &mut s,
                    &mut st,
                    Command::Pause { days: bad },
                    &cond(T0),
                    &slots()
                ),
                Err(CommandError::BadPauseLength)
            );
        }
        let unknown = Conditions {
            now: None,
            ..cond(0)
        };
        assert_eq!(
            apply(
                &mut s,
                &mut st,
                Command::Pause { days: 7 },
                &unknown,
                &slots()
            ),
            Err(CommandError::ClockUnknown)
        );
        let fx = apply(
            &mut s,
            &mut st,
            Command::Pause { days: 35 },
            &cond(T0),
            &slots(),
        )
        .unwrap();
        assert_eq!(fx.history.map(|e| e.kind), Some(EventKind::Paused));
        let until = T0 + 35 * DAY;
        assert_eq!(page_status(&s, &st, Some(T0)), PageStatus::Paused { until });
        assert_eq!(next_action(&s, &st, &cond(T0)), Action::Nothing);
        assert_eq!(next_wake(&s, &st, Some(T0)), Some(until));
        st.ready = Some(ready(101));
        assert_eq!(next_action(&s, &st, &cond(until - 1)), Action::Nothing);
        // The owner can still install by hand while paused.
        assert!(apply(&mut s, &mut st, Command::InstallNow, &cond(T0), &slots()).is_ok());
        finish_install(&mut st, Some(T0), false);
        // The pause ends by itself.
        assert_eq!(
            next_action(&s, &st, &cond(until)),
            Action::CheckInBackground
        );
        // Resume ends it early.
        apply(
            &mut s,
            &mut st,
            Command::Pause { days: 3 },
            &cond(T0),
            &slots(),
        )
        .unwrap();
        let fx = apply(&mut s, &mut st, Command::Resume, &cond(T0), &slots()).unwrap();
        assert_eq!(fx.history.map(|e| e.kind), Some(EventKind::Resumed));
        assert_eq!(next_action(&s, &st, &cond(T0)), Action::CheckInBackground);
        // A pause also hides the reminder.
        let (mut s2, mut st2) = fresh();
        apply(
            &mut s2,
            &mut st2,
            Command::Pause { days: 35 },
            &cond(T0 + 29 * DAY),
            &slots(),
        )
        .unwrap();
        assert_eq!(
            next_action(&s2, &st2, &cond(T0 + 31 * DAY)),
            Action::Nothing
        );
        assert_eq!(
            next_action(&s2, &st2, &cond(T0 + 64 * DAY)),
            Action::ShowReminder
        );
    }

    #[test]
    fn rollback_rules() {
        let st = UpdateState::default();
        assert_eq!(
            rollback_status(&slots(), &st),
            RollbackStatus::Available { release_id: 90 }
        );

        let mut f = slots();
        f.previous = None;
        assert_eq!(rollback_status(&f, &st), RollbackStatus::NoPreviousRelease);
        let mut f = slots();
        f.previous = Some(PreviousRelease {
            release_id: 90,
            security_version: 5,
            intact: false,
        });
        assert_eq!(rollback_status(&f, &st), RollbackStatus::PreviousDamaged);
        let mut f = slots();
        f.minimum_svn = 6;
        assert_eq!(
            rollback_status(&f, &st),
            RollbackStatus::PreviousHasSecurityHoles
        );
        let mut f = slots();
        f.trial_in_progress = true;
        assert_eq!(rollback_status(&f, &st), RollbackStatus::UpdateInProgress);
        let busy = UpdateState {
            busy: true,
            ..UpdateState::default()
        };
        assert_eq!(
            rollback_status(&slots(), &busy),
            RollbackStatus::UpdateInProgress
        );
    }

    #[test]
    fn rollback_command() {
        let (mut s, mut st) = fresh();
        st.ready = Some(ready(101));
        let fx = apply(&mut s, &mut st, Command::RollBack, &cond(T0), &slots()).unwrap();
        assert_eq!(fx.roll_back_to, Some(90));
        assert!(fx.make_recovery_point);
        assert_eq!(
            fx.history.map(|e| (e.kind, e.release_id)),
            Some((EventKind::RolledBackByOwner, 90))
        );
        // The waiting download is dropped; a restart finishes the roll back.
        assert_eq!(st.ready, None);
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::RestartNeeded { release_id: 90 }
        );
        assert_eq!(
            apply(&mut s, &mut st, Command::RollBack, &cond(T0), &slots()),
            Err(CommandError::CannotRollBack(
                RollbackStatus::UpdateInProgress
            ))
        );
        let ev = finish_restart(
            &mut st,
            Some(T0),
            BootOutcome::RollBackDone { release_id: 90 },
        );
        assert_eq!((ev.kind, ev.release_id), (EventKind::NowRunning, 90));

        let mut f = slots();
        f.minimum_svn = 9;
        assert_eq!(
            apply(&mut s, &mut st, Command::RollBack, &cond(T0), &f),
            Err(CommandError::CannotRollBack(
                RollbackStatus::PreviousHasSecurityHoles
            ))
        );
    }

    #[test]
    fn automatic_rollback_is_recorded() {
        let mut st = UpdateState {
            restart_pending: Some(101),
            ..UpdateState::default()
        };
        let ev = finish_restart(
            &mut st,
            Some(T0),
            BootOutcome::RolledBackAutomatically { release_id: 100 },
        );
        assert_eq!(
            (ev.kind, ev.release_id),
            (EventKind::RolledBackAutomatically, 100)
        );
        assert_eq!(st.restart_pending, None);
    }

    #[test]
    fn page_status_order() {
        let (mut s, mut st) = fresh();
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::ChecksOff { last_checked: 0 }
        );
        s.auto_check = true;
        st.last_check_success = T0 - 5;
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::UpToDate {
                last_checked: T0 - 5
            }
        );
        // An update waiting outranks a pause, so the owner can still see it.
        s.paused_until = T0 + DAY;
        st.ready = Some(ready(101));
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::UpdateReady { release_id: 101 }
        );
        st.ready = None;
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::Paused { until: T0 + DAY }
        );
    }

    #[test]
    fn settings_changes_report_what_to_save() {
        let (mut s, mut st) = fresh();
        for cmd in [
            Command::SetCheckOnMetered(true),
            Command::SetInstallMode(InstallMode::Automatic),
            Command::SetRecoveryPoint(false),
        ] {
            let fx = apply(&mut s, &mut st, cmd, &cond(T0), &slots()).unwrap();
            assert!(fx.save_settings && !fx.start_check && fx.start_install.is_none());
        }
        assert!(s.check_on_metered && !s.recovery_point && s.install == InstallMode::Automatic);
    }

    #[test]
    fn local_media_works_offline_and_while_paused() {
        let (mut s, mut st) = fresh();
        apply(
            &mut s,
            &mut st,
            Command::Pause { days: 10 },
            &cond(T0),
            &slots(),
        )
        .unwrap();
        let ev = found_local_update(&mut st, None, ready(105)).unwrap();
        assert_eq!(
            (ev.kind, ev.release_id, ev.at),
            (EventKind::FoundOnLocalMedia, 105, 0)
        );
        assert_eq!(
            page_status(&s, &st, Some(T0)),
            PageStatus::UpdateReady { release_id: 105 }
        );
        let mut offline = cond(T0);
        offline.network = Network::None;
        let fx = apply(&mut s, &mut st, Command::InstallNow, &offline, &slots()).unwrap();
        assert_eq!(fx.start_install, Some(105));
        assert_eq!(
            found_local_update(&mut st, None, ready(106)),
            Err(CommandError::Busy)
        );
        finish_install(&mut st, Some(T0), true);
        assert_eq!(
            found_local_update(&mut st, None, ready(106)),
            Err(CommandError::RestartPending)
        );
    }

    #[test]
    fn check_with_unknown_clock_keeps_old_times() {
        let mut st = UpdateState {
            last_check_attempt: T0,
            last_check_success: T0,
            ..UpdateState::default()
        };
        begin_check(&mut st, None);
        assert!(st.busy);
        assert_eq!(st.last_check_attempt, T0);
        let s = UpdateSettings::default();
        let ev = finish_check(&s, &mut st, None, CheckOutcome::UpToDate);
        assert_eq!(ev.at, 0);
        assert!(!st.busy);
    }

    #[test]
    fn history_keeps_the_newest_32() {
        let mut h = UpdateHistory::new();
        assert!(h.is_empty());
        assert_eq!(h.newest(0), None);
        for i in 0..40u64 {
            h.record(HistoryEvent::new(T0 + i, EventKind::CheckedUpToDate, i, 0));
        }
        assert_eq!(h.len(), HISTORY_LEN);
        assert_eq!(h.newest(0).unwrap().release_id, 39);
        assert_eq!(h.newest(31).unwrap().release_id, 8);
        assert_eq!(h.newest(32), None);
        let ids: [u64; 3] = {
            let mut it = h.iter_newest_first().map(|e| e.release_id);
            [it.next().unwrap(), it.next().unwrap(), it.next().unwrap()]
        };
        assert_eq!(ids, [39, 38, 37]);
        assert_eq!(h.iter_newest_first().count(), 32);
        h.clear();
        assert!(h.is_empty());
    }

    /// A long simulated life: random owner actions and outcomes, checking
    /// the rules that must always hold.
    #[test]
    fn simulated_years_keep_the_promises() {
        let mut seed: u64 = 0x5eed_1234_abcd_0001;
        let mut rand = move || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };
        let (mut s, mut st) = fresh();
        let mut t = T0;
        let mut release = 100u64;
        let mut checks_without_permission = 0u32;
        for _ in 0..200_000 {
            t += rand() % (6 * HOUR);
            let mut c = cond(t);
            c.network = match rand() % 4 {
                0 => Network::None,
                1 => Network::Metered,
                _ => Network::Unmetered,
            };
            c.low_battery = rand() % 10 == 0;
            refresh(&s, &mut st, Some(t));
            match next_action(&s, &st, &c) {
                Action::CheckInBackground => {
                    if !s.auto_check || s.paused(Some(t)) || c.network == Network::None {
                        checks_without_permission += 1;
                    }
                    if c.network == Network::Metered {
                        assert!(s.check_on_metered);
                    }
                    begin_check(&mut st, Some(t));
                    let outcome = match rand() % 4 {
                        0 => CheckOutcome::Failed,
                        1 => CheckOutcome::Found(ready(release + 1)),
                        _ => CheckOutcome::UpToDate,
                    };
                    finish_check(&s, &mut st, Some(t), outcome);
                }
                Action::InstallInBackground { .. } => {
                    assert_eq!(s.install, InstallMode::Automatic);
                    assert!(!c.low_battery && !s.paused(Some(t)));
                    begin_install(&mut st);
                    finish_install(&mut st, Some(t), rand() % 5 != 0);
                }
                Action::ShowReminder => {
                    assert!(!s.auto_check && !s.paused(Some(t)));
                    let _ = apply(&mut s, &mut st, Command::RemindLater, &c, &slots());
                }
                Action::Nothing => {}
            }
            // The owner does something now and then.
            let cmd = match rand() % 40 {
                0 => Some(Command::SetAutoCheck(rand() % 2 == 0)),
                1 => Some(Command::SetInstallMode(if rand() % 2 == 0 {
                    InstallMode::Ask
                } else {
                    InstallMode::Automatic
                })),
                2 => Some(Command::Pause {
                    days: (rand() % 40) as u16,
                }),
                3 => Some(Command::Resume),
                4 => Some(Command::SetCheckOnMetered(rand() % 2 == 0)),
                _ => None,
            };
            if let Some(cmd) = cmd {
                let _ = apply(&mut s, &mut st, cmd, &c, &slots());
            }
            // Restarts happen; a pending release becomes the running one.
            if rand() % 50 == 0 {
                if let Some(r) = st.restart_pending {
                    release = r;
                    finish_restart(
                        &mut st,
                        Some(t),
                        BootOutcome::NewReleaseKept {
                            release_id: r,
                            security_version: 6,
                        },
                    );
                }
            }
            assert!(!st.busy);
            assert!(s.paused_until == 0 || s.paused_until <= t + u64::from(MAX_PAUSE_DAYS) * DAY);
            if !s.auto_check {
                assert!(st.reminder_due_at <= t + REMINDER_EVERY);
            }
        }
        assert_eq!(checks_without_permission, 0);
        assert!(release > 100);
    }
}
