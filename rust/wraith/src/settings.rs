//! Protection settings: the five protections, turning them off (with an
//! "Are you sure?" warning and the password) and on (no questions), timed
//! pauses, the status card and the stored record.
//!
//! Design: `docs/security/WRAITH_PROTECTIONS.md` §2 and §6. Pure logic: the
//! WRAITH service owns a [`ProtectionSettings`], the Desktop Protection
//! screen draws from it and sends the owner's choices back. No clock is
//! read here; callers pass `now`, in seconds of monotonic time since boot.

use crate::quarantine::crc32;

/// One protection the owner can turn on or off.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Protection {
    /// Checks apps and files against known threats when they start or open.
    RealTime,
    /// Also catches potentially unwanted programs (detections named `PUP.`).
    UnwantedApps,
    /// Stops programs that act like ransomware, hide, or change system areas.
    Behavior,
    /// Asks before a program from outside runs for the first time.
    CheckApps,
    /// Scans files from outside as soon as they arrive.
    CheckDownloads,
}

/// Every protection, in the order the screen lists them.
pub const ALL: [Protection; 5] = [
    Protection::RealTime,
    Protection::UnwantedApps,
    Protection::Behavior,
    Protection::CheckApps,
    Protection::CheckDownloads,
];

impl Protection {
    const fn index(self) -> usize {
        match self {
            Protection::RealTime => 0,
            Protection::UnwantedApps => 1,
            Protection::Behavior => 2,
            Protection::CheckApps => 3,
            Protection::CheckDownloads => 4,
        }
    }

    /// The setting's id, as used over IPC and in the plan's tables.
    pub const fn id(self) -> &'static str {
        match self {
            Protection::RealTime => "RealTime",
            Protection::UnwantedApps => "UnwantedApps",
            Protection::Behavior => "Behavior",
            Protection::CheckApps => "CheckApps",
            Protection::CheckDownloads => "CheckDownloads",
        }
    }

    /// Name shown on the toggle.
    pub const fn name(self) -> &'static str {
        match self {
            Protection::RealTime => "Real-time protection",
            Protection::UnwantedApps => "Unwanted app blocking",
            Protection::Behavior => "Behavior monitoring",
            Protection::CheckApps => "Check apps and files",
            Protection::CheckDownloads => "Check downloads",
        }
    }

    /// Description shown under the toggle.
    pub const fn description(self) -> &'static str {
        match self {
            Protection::RealTime => {
                "Checks apps and files when they start or open, and blocks known threats."
            }
            Protection::UnwantedApps => {
                "Catches adware, toolbars, hidden coin miners and other apps you probably \
                 didn't mean to install. Asks before removing anything."
            }
            Protection::Behavior => {
                "Stops apps that act like ransomware, change system files, hide themselves \
                 or add themselves to startup."
            }
            Protection::CheckApps => {
                "Asks you before an app from the internet, a USB drive or another computer \
                 runs for the first time."
            }
            Protection::CheckDownloads => {
                "Scans new downloads and copied files as soon as they arrive, before you \
                 open them."
            }
        }
    }

    /// Title of the "Are you sure?" warning.
    pub const fn warning_title(self) -> &'static str {
        match self {
            Protection::RealTime => "Turn off Real-time protection?",
            Protection::UnwantedApps => "Turn off Unwanted app blocking?",
            Protection::Behavior => "Turn off Behavior monitoring?",
            Protection::CheckApps => "Turn off Check apps and files?",
            Protection::CheckDownloads => "Turn off Check downloads?",
        }
    }

    /// What the owner loses, shown in the warning.
    pub const fn warning_text(self) -> &'static str {
        match self {
            Protection::RealTime => {
                "Your PC won't check apps and files for known threats when they start or \
                 open. Malware could run without being stopped."
            }
            Protection::UnwantedApps => {
                "Adware, toolbars, hidden coin miners and bundled offers won't be caught. \
                 They can slow your PC, show ads or change your browser."
            }
            Protection::Behavior => {
                "Your PC won't stop apps that start encrypting your files, change system \
                 files, hide themselves or add themselves to startup. New threats that \
                 aren't on the list yet could do damage."
            }
            Protection::CheckApps => {
                "Apps from the internet, USB drives and other computers will run without \
                 asking you first."
            }
            Protection::CheckDownloads => {
                "New downloads and copied files won't be checked until you open them."
            }
        }
    }

    /// How long this protection may be turned off for.
    pub const fn off_choices(self) -> &'static [OffFor] {
        match self {
            Protection::RealTime => &[OffFor::OneHour, OffFor::UntilRestart, OffFor::UntilTurnedOn],
            _ => &[OffFor::UntilTurnedOn],
        }
    }
}

/// The safe button in every warning. It is the default.
pub const KEEP_BUTTON: &str = "Keep it on";
/// The other button in every warning. The password prompt follows it.
pub const TURN_OFF_BUTTON: &str = "Turn off";

/// Seconds in the "for 1 hour" pause.
pub const ONE_HOUR: u64 = 3_600;

/// How long a protection is turned off for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OffFor {
    /// Comes back on by itself after an hour (or at restart, if sooner).
    OneHour,
    /// Comes back on by itself at the next restart.
    UntilRestart,
    /// Stays off until the owner turns it on.
    UntilTurnedOn,
}

impl OffFor {
    /// Label of the choice in the real-time warning.
    pub const fn label(self) -> &'static str {
        match self {
            OffFor::OneHour => "For 1 hour",
            OffFor::UntilRestart => "Until restart",
            OffFor::UntilTurnedOn => "Until I turn it back on",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum State {
    On,
    /// Off until this monotonic time (seconds since boot), or restart.
    OffUntil(u64),
    OffUntilRestart,
    Off,
}

/// How a protection stands right now, for drawing its toggle.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Standing {
    On,
    /// Comes back on by itself in this many seconds.
    OffForSeconds(u64),
    OffUntilRestart,
    OffUntilTurnedOn,
}

/// Why a request was refused. Nothing changed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SettingsError {
    /// The protection is already off.
    AlreadyOff,
    /// That length of time is not offered for this protection.
    NotOffered,
    /// Settings changed since the warning was shown; show it again.
    StaleWarning,
    /// The owner's password was not confirmed.
    PasswordNeeded,
}

/// The "Are you sure?" warning for turning one protection off. Tied to the
/// settings as they were when it was made, so a late confirmation of an
/// old warning does nothing.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TurnOffWarning {
    pub protection: Protection,
    pub off_for: OffFor,
    pub title: &'static str,
    pub text: &'static str,
    pub keep_button: &'static str,
    pub turn_off_button: &'static str,
    generation: u32,
}

/// The status card: protected, or which protections are off.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Status {
    off: [bool; 5],
}

impl Status {
    /// True when every protection is on ("You're protected").
    pub fn is_protected(&self) -> bool {
        !self.off.iter().any(|&o| o)
    }

    /// The protections that are off, in screen order ("Needs attention").
    pub fn off(&self) -> impl Iterator<Item = Protection> + '_ {
        ALL.iter().copied().filter(|p| self.off[p.index()])
    }
}

/// What the owner chose. [`Default`] is everything on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ProtectionSettings {
    states: [State; 5],
    /// Changes every time a setting changes, to spot stale warnings.
    generation: u32,
}

impl Default for ProtectionSettings {
    fn default() -> Self {
        Self {
            states: [State::On; 5],
            generation: 0,
        }
    }
}

impl ProtectionSettings {
    fn state(&self, p: Protection, now: u64) -> State {
        match self.states[p.index()] {
            State::OffUntil(until) if now >= until => State::On,
            s => s,
        }
    }

    fn set(&mut self, p: Protection, s: State) {
        self.states[p.index()] = s;
        self.generation = self.generation.wrapping_add(1);
    }

    /// Whether the protection is working right now.
    pub fn is_on(&self, p: Protection, now: u64) -> bool {
        self.state(p, now) == State::On
    }

    /// How the protection stands, for its toggle.
    pub fn standing(&self, p: Protection, now: u64) -> Standing {
        match self.state(p, now) {
            State::On => Standing::On,
            State::OffUntil(until) => Standing::OffForSeconds(until - now),
            State::OffUntilRestart => Standing::OffUntilRestart,
            State::Off => Standing::OffUntilTurnedOn,
        }
    }

    /// Makes the warning to show before turning `p` off.
    pub fn request_turn_off(
        &self,
        p: Protection,
        off_for: OffFor,
        now: u64,
    ) -> Result<TurnOffWarning, SettingsError> {
        if !p.off_choices().contains(&off_for) {
            return Err(SettingsError::NotOffered);
        }
        if !self.is_on(p, now) {
            return Err(SettingsError::AlreadyOff);
        }
        Ok(TurnOffWarning {
            protection: p,
            off_for,
            title: p.warning_title(),
            text: p.warning_text(),
            keep_button: KEEP_BUTTON,
            turn_off_button: TURN_OFF_BUTTON,
            generation: self.generation,
        })
    }

    /// The owner pressed *Turn off* on `warning` and the password prompt
    /// came back with `password_ok`.
    pub fn confirm_turn_off(
        &mut self,
        warning: &TurnOffWarning,
        password_ok: bool,
        now: u64,
    ) -> Result<(), SettingsError> {
        if warning.generation != self.generation {
            return Err(SettingsError::StaleWarning);
        }
        let p = warning.protection;
        if !self.is_on(p, now) {
            return Err(SettingsError::AlreadyOff);
        }
        if !password_ok {
            return Err(SettingsError::PasswordNeeded);
        }
        let state = match warning.off_for {
            OffFor::OneHour => State::OffUntil(now.saturating_add(ONE_HOUR)),
            OffFor::UntilRestart => State::OffUntilRestart,
            OffFor::UntilTurnedOn => State::Off,
        };
        self.set(p, state);
        Ok(())
    }

    /// Turns `p` on. No warning, no password. Returns whether it was off.
    pub fn turn_on(&mut self, p: Protection, now: u64) -> bool {
        let was_off = !self.is_on(p, now);
        if self.states[p.index()] != State::On {
            self.set(p, State::On);
        }
        was_off
    }

    /// Ends pauses whose hour is up. Call when a timer the service set
    /// for [`Self::next_wake`] fires, or on any event. Returns whether
    /// anything came back on.
    pub fn tick(&mut self, now: u64) -> bool {
        let mut changed = false;
        for p in ALL {
            if let State::OffUntil(until) = self.states[p.index()]
                && now >= until
            {
                self.set(p, State::On);
                changed = true;
            }
        }
        changed
    }

    /// The earliest time a pause ends, for the service's one timer.
    pub fn next_wake(&self) -> Option<u64> {
        self.states
            .iter()
            .filter_map(|s| match *s {
                State::OffUntil(until) => Some(until),
                _ => None,
            })
            .min()
    }

    /// After a restart: hour and until-restart pauses are over.
    pub fn restarted(&mut self) {
        for p in ALL {
            if matches!(
                self.states[p.index()],
                State::OffUntil(_) | State::OffUntilRestart
            ) {
                self.set(p, State::On);
            }
        }
    }

    /// The status card.
    pub fn status(&self, now: u64) -> Status {
        let mut off = [false; 5];
        for p in ALL {
            off[p.index()] = !self.is_on(p, now);
        }
        Status { off }
    }

    /// The stored record. Only "until I turn it back on" is kept: pauses
    /// end at restart anyway.
    pub fn encode(&self) -> [u8; RECORD_SIZE] {
        let mut mask = 0u8;
        for p in ALL {
            if self.states[p.index()] == State::Off {
                mask |= 1 << p.index();
            }
        }
        let mut out = [0u8; RECORD_SIZE];
        out[0..4].copy_from_slice(&RECORD_MAGIC);
        out[4] = RECORD_VERSION;
        out[5] = mask;
        let crc = crc32(&out[..12]);
        out[12..16].copy_from_slice(&crc.to_le_bytes());
        out
    }

    /// Reads the stored record. A missing, damaged or unknown record gives
    /// all protections on, never off.
    pub fn decode(bytes: &[u8]) -> (Self, RecordStatus) {
        let damaged = (Self::default(), RecordStatus::Damaged);
        if bytes.is_empty() {
            return (Self::default(), RecordStatus::Missing);
        }
        if bytes.len() != RECORD_SIZE
            || bytes[0..4] != RECORD_MAGIC
            || bytes[4] != RECORD_VERSION
            || bytes[6..12].iter().any(|&b| b != 0)
            || bytes[5] & !ALL_BITS != 0
        {
            return damaged;
        }
        let crc = u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]);
        if crc != crc32(&bytes[..12]) {
            return damaged;
        }
        let mut s = Self::default();
        for p in ALL {
            if bytes[5] & (1 << p.index()) != 0 {
                s.states[p.index()] = State::Off;
            }
        }
        (s, RecordStatus::Ok)
    }
}

/// Size of the stored record.
pub const RECORD_SIZE: usize = 16;
const RECORD_MAGIC: [u8; 4] = *b"SSWS";
const RECORD_VERSION: u8 = 1;
const ALL_BITS: u8 = 0b1_1111;

/// What [`ProtectionSettings::decode`] found.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RecordStatus {
    Ok,
    /// No record yet (first boot).
    Missing,
    /// Unreadable; all protections were turned on.
    Damaged,
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::vec::Vec;

    fn turn_off(s: &mut ProtectionSettings, p: Protection, how: OffFor, now: u64) {
        let w = s.request_turn_off(p, how, now).unwrap();
        s.confirm_turn_off(&w, true, now).unwrap();
    }

    #[test]
    fn everything_is_on_by_default() {
        let s = ProtectionSettings::default();
        for p in ALL {
            assert!(s.is_on(p, 0));
            assert_eq!(s.standing(p, 0), Standing::On);
        }
        assert!(s.status(0).is_protected());
        assert_eq!(s.next_wake(), None);
    }

    #[test]
    fn turning_off_warns_then_needs_the_password() {
        let mut s = ProtectionSettings::default();
        let w = s
            .request_turn_off(Protection::Behavior, OffFor::UntilTurnedOn, 10)
            .unwrap();
        assert_eq!(w.title, "Turn off Behavior monitoring?");
        assert_eq!(w.text, Protection::Behavior.warning_text());
        assert_eq!(w.keep_button, "Keep it on");
        assert_eq!(w.turn_off_button, "Turn off");
        // Asking for the warning changes nothing.
        assert!(s.is_on(Protection::Behavior, 10));

        assert_eq!(
            s.confirm_turn_off(&w, false, 10),
            Err(SettingsError::PasswordNeeded)
        );
        assert!(s.is_on(Protection::Behavior, 10));

        s.confirm_turn_off(&w, true, 10).unwrap();
        assert!(!s.is_on(Protection::Behavior, 10));
        assert_eq!(
            s.standing(Protection::Behavior, 10),
            Standing::OffUntilTurnedOn
        );
        let status = s.status(10);
        assert!(!status.is_protected());
        assert_eq!(status.off().collect::<Vec<_>>(), [Protection::Behavior]);
    }

    #[test]
    fn turning_on_never_asks() {
        let mut s = ProtectionSettings::default();
        turn_off(&mut s, Protection::CheckApps, OffFor::UntilTurnedOn, 0);
        assert!(s.turn_on(Protection::CheckApps, 5));
        assert!(s.is_on(Protection::CheckApps, 5));
        assert!(!s.turn_on(Protection::CheckApps, 5));
        assert!(s.status(5).is_protected());
    }

    #[test]
    fn an_old_warning_cannot_be_confirmed_later() {
        let mut s = ProtectionSettings::default();
        let old = s
            .request_turn_off(Protection::RealTime, OffFor::UntilTurnedOn, 0)
            .unwrap();
        // Something else changed in between.
        turn_off(&mut s, Protection::CheckDownloads, OffFor::UntilTurnedOn, 0);
        assert_eq!(
            s.confirm_turn_off(&old, true, 0),
            Err(SettingsError::StaleWarning)
        );
        assert!(s.is_on(Protection::RealTime, 0));

        // A warning can only be used once.
        let w = s
            .request_turn_off(Protection::RealTime, OffFor::UntilTurnedOn, 0)
            .unwrap();
        s.confirm_turn_off(&w, true, 0).unwrap();
        s.turn_on(Protection::RealTime, 0);
        assert_eq!(
            s.confirm_turn_off(&w, true, 0),
            Err(SettingsError::StaleWarning)
        );
        assert!(s.is_on(Protection::RealTime, 0));
    }

    #[test]
    fn only_real_time_protection_can_be_paused() {
        let s = ProtectionSettings::default();
        for p in ALL {
            for how in [OffFor::OneHour, OffFor::UntilRestart] {
                let r = s.request_turn_off(p, how, 0);
                if p == Protection::RealTime {
                    assert!(r.is_ok());
                } else {
                    assert_eq!(r, Err(SettingsError::NotOffered));
                }
            }
            assert!(s.request_turn_off(p, OffFor::UntilTurnedOn, 0).is_ok());
        }
    }

    #[test]
    fn already_off_is_refused() {
        let mut s = ProtectionSettings::default();
        turn_off(&mut s, Protection::UnwantedApps, OffFor::UntilTurnedOn, 0);
        assert_eq!(
            s.request_turn_off(Protection::UnwantedApps, OffFor::UntilTurnedOn, 0),
            Err(SettingsError::AlreadyOff)
        );
    }

    #[test]
    fn a_one_hour_pause_comes_back_by_itself() {
        let mut s = ProtectionSettings::default();
        turn_off(&mut s, Protection::RealTime, OffFor::OneHour, 100);
        assert_eq!(
            s.standing(Protection::RealTime, 100),
            Standing::OffForSeconds(3_600)
        );
        assert_eq!(
            s.standing(Protection::RealTime, 3_000),
            Standing::OffForSeconds(700)
        );
        assert_eq!(s.next_wake(), Some(3_700));
        assert!(!s.is_on(Protection::RealTime, 3_699));
        // Back on at the hour even before tick runs.
        assert!(s.is_on(Protection::RealTime, 3_700));
        assert!(s.status(3_700).is_protected());
        assert!(!s.tick(3_699));
        assert!(s.tick(3_700));
        assert_eq!(s.next_wake(), None);
    }

    #[test]
    fn restart_ends_pauses_but_not_off() {
        let mut s = ProtectionSettings::default();
        turn_off(&mut s, Protection::RealTime, OffFor::UntilRestart, 0);
        turn_off(&mut s, Protection::Behavior, OffFor::UntilTurnedOn, 0);
        assert!(!s.is_on(Protection::RealTime, 1_000_000));
        s.restarted();
        assert!(s.is_on(Protection::RealTime, 0));
        assert!(!s.is_on(Protection::Behavior, 0));

        let mut s = ProtectionSettings::default();
        turn_off(&mut s, Protection::RealTime, OffFor::OneHour, 0);
        s.restarted();
        assert!(s.is_on(Protection::RealTime, 0));
    }

    #[test]
    fn texts_are_set_for_every_protection() {
        for p in ALL {
            assert!(!p.name().is_empty());
            assert!(p.description().ends_with('.'));
            assert!(p.warning_text().ends_with('.'));
            assert!(p.warning_title().contains(p.name()));
            assert!(p.warning_title().ends_with('?'));
            assert!(!p.id().contains(' '));
            assert!(p.off_choices().contains(&OffFor::UntilTurnedOn));
            // No double spaces from line continuations.
            for t in [p.description(), p.warning_text()] {
                assert!(!t.contains("  "), "{t}");
            }
        }
        assert_eq!(OffFor::OneHour.label(), "For 1 hour");
    }

    #[test]
    fn record_keeps_off_and_drops_pauses() {
        let mut s = ProtectionSettings::default();
        turn_off(&mut s, Protection::RealTime, OffFor::OneHour, 0);
        turn_off(&mut s, Protection::CheckApps, OffFor::UntilTurnedOn, 0);
        turn_off(&mut s, Protection::CheckDownloads, OffFor::UntilTurnedOn, 0);
        let (back, status) = ProtectionSettings::decode(&s.encode());
        assert_eq!(status, RecordStatus::Ok);
        assert!(back.is_on(Protection::RealTime, 0));
        assert!(!back.is_on(Protection::CheckApps, 0));
        assert!(!back.is_on(Protection::CheckDownloads, 0));
        assert!(back.is_on(Protection::Behavior, 0));

        let (fresh, status) = ProtectionSettings::decode(&ProtectionSettings::default().encode());
        assert_eq!(status, RecordStatus::Ok);
        assert!(fresh.status(0).is_protected());
    }

    #[test]
    fn damaged_or_missing_record_means_all_on() {
        let (s, status) = ProtectionSettings::decode(&[]);
        assert_eq!(status, RecordStatus::Missing);
        assert!(s.status(0).is_protected());

        let mut all_off = ProtectionSettings::default();
        for p in ALL {
            turn_off(&mut all_off, p, OffFor::UntilTurnedOn, 0);
        }
        let good = all_off.encode();
        for byte in 0..RECORD_SIZE {
            for bit in 0..8 {
                let mut bad = good;
                bad[byte] ^= 1 << bit;
                let (s, status) = ProtectionSettings::decode(&bad);
                assert_eq!(status, RecordStatus::Damaged, "byte {byte} bit {bit}");
                assert!(s.status(0).is_protected());
            }
        }
        assert_eq!(
            ProtectionSettings::decode(&good[..15]).1,
            RecordStatus::Damaged
        );
        let mut long = [0u8; 17];
        long[..16].copy_from_slice(&good);
        assert_eq!(ProtectionSettings::decode(&long).1, RecordStatus::Damaged);

        // An unknown protection bit, even with a valid checksum, is refused.
        let mut unknown = good;
        unknown[5] |= 0b10_0000;
        let crc = crc32(&unknown[..12]);
        unknown[12..16].copy_from_slice(&crc.to_le_bytes());
        assert_eq!(
            ProtectionSettings::decode(&unknown).1,
            RecordStatus::Damaged
        );
    }

    #[test]
    fn random_owner_actions_keep_the_rules() {
        let mut x: u64 = 0x1234_5678_9abc_def1;
        let mut next = move |n: u64| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            x % n
        };
        let mut s = ProtectionSettings::default();
        let mut now = 0u64;
        let mut pending: Option<TurnOffWarning> = None;
        for _ in 0..20_000 {
            now += next(900);
            let p = ALL[next(5) as usize];
            match next(6) {
                0 | 1 => {
                    let how = [OffFor::OneHour, OffFor::UntilRestart, OffFor::UntilTurnedOn]
                        [next(3) as usize];
                    if let Ok(w) = s.request_turn_off(p, how, now) {
                        pending = Some(w);
                    }
                }
                2 => {
                    if let Some(w) = pending {
                        let was_on = s.is_on(w.protection, now);
                        let password = next(4) != 0;
                        let r = s.confirm_turn_off(&w, password, now);
                        if r.is_ok() {
                            assert!(was_on && password);
                            assert!(!s.is_on(w.protection, now));
                        } else {
                            assert_eq!(s.is_on(w.protection, now), was_on);
                        }
                    }
                }
                3 => {
                    s.turn_on(p, now);
                    assert!(s.is_on(p, now));
                }
                4 => {
                    s.tick(now);
                    if let Some(wake) = s.next_wake() {
                        assert!(wake > now);
                    }
                }
                _ => {
                    if next(10) == 0 {
                        s.restarted();
                        now = 0;
                        for q in ALL {
                            assert!(matches!(
                                s.standing(q, now),
                                Standing::On | Standing::OffUntilTurnedOn
                            ));
                        }
                    }
                }
            }
            // Round trip through the record never turns anything off that
            // was on, and keeps everything that is off for good.
            let (back, status) = ProtectionSettings::decode(&s.encode());
            assert_eq!(status, RecordStatus::Ok);
            for q in ALL {
                let off_for_good = s.standing(q, now) == Standing::OffUntilTurnedOn;
                assert_eq!(!back.is_on(q, now), off_for_good);
            }
        }
    }
}
