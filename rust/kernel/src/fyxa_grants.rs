//! Fyxa permission rules ("grants") and the repair-step check.
//!
//! Fyxa's rule is "reading is free, acting is not". This module holds the
//! owner's Fyxa permissions as a typed structure, the rule for changing them
//! ("tighten without a password, loosen only with the password on the trusted
//! path, and never at Fyxa's request"), and the check the deterministic
//! executor runs on each step of a typed repair plan. Design:
//! `docs/security/FIRST_BOOT_SETUP.md` sections 6.2 and 6.3, and
//! `docs/security/SECURITY_DESIGN.md` section 6.2.
//!
//! This module is pure logic. It does no I/O, stores nothing, and draws
//! nothing. Everything is deny by default:
//!
//! - A repair operation that is not in [`RepairOp`] cannot be expressed, and
//!   [`RepairOp::from_code`] returns `None` for any unknown wire code.
//! - "Change a permission" is deliberately not a [`RepairOp`], so no plan,
//!   prompt or model output can widen Fyxa's own access (threat S3).
//! - Any grant change requested by Fyxa itself is refused, even one that
//!   would only tighten.

/// The maximum number of folders the owner can let Fyxa read.
pub const MAX_FOLDERS: usize = 16;

/// An opaque folder handle from the permission service. Never a path.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FolderId(pub u32);

/// The permissions the owner can switch on or off.
///
/// The Confirm, Protected and Never levels are not switches: Confirm always
/// asks, Protected always asks and needs the password, Never is never offered.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Permission {
    /// Read CPU, memory, storage, temperatures, logs and update history.
    ReadSystemHealth,
    /// Show a typed repair plan. A suggestion changes nothing.
    SuggestFixes,
    /// Run Automatic-level steps from a Fyxa plan without asking.
    AutoSafeFixes,
    /// Any network use by Fyxa.
    Network,
    /// Let the local model explain findings in Sentinel recovery.
    RecoveryHelp,
}

/// The owner's Fyxa grants.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FyxaGrants {
    /// The main Fyxa switch. Off revokes every grant at once, but the stored
    /// grants are kept so that turning Fyxa back on restores them.
    pub enabled: bool,
    pub read_system_health: bool,
    pub suggest_fixes: bool,
    pub auto_safe_fixes: bool,
    pub network: bool,
    /// Follows the main switch: effective only while Fyxa is on, and can be
    /// turned off on its own (decision D4).
    pub recovery_help: bool,
    folders: [Option<FolderId>; MAX_FOLDERS],
}

impl FyxaGrants {
    /// The defaults from `etc/starstruckos/setup-defaults.conf`: Fyxa off;
    /// once turned on, it may read system health and suggest fixes, and
    /// nothing else. No folders.
    pub const fn defaults() -> Self {
        Self {
            enabled: false,
            read_system_health: true,
            suggest_fixes: true,
            auto_safe_fixes: false,
            network: false,
            recovery_help: true,
            folders: [None; MAX_FOLDERS],
        }
    }

    fn stored(&self, permission: Permission) -> bool {
        match permission {
            Permission::ReadSystemHealth => self.read_system_health,
            Permission::SuggestFixes => self.suggest_fixes,
            Permission::AutoSafeFixes => self.auto_safe_fixes,
            Permission::Network => self.network,
            Permission::RecoveryHelp => self.recovery_help,
        }
    }

    fn stored_mut(&mut self, permission: Permission) -> &mut bool {
        match permission {
            Permission::ReadSystemHealth => &mut self.read_system_health,
            Permission::SuggestFixes => &mut self.suggest_fixes,
            Permission::AutoSafeFixes => &mut self.auto_safe_fixes,
            Permission::Network => &mut self.network,
            Permission::RecoveryHelp => &mut self.recovery_help,
        }
    }

    /// Whether Fyxa may use `permission` right now. False whenever Fyxa is off.
    pub fn allows(&self, permission: Permission) -> bool {
        self.enabled && self.stored(permission)
    }

    /// Whether Fyxa may read files in `folder` right now.
    pub fn allows_folder(&self, folder: FolderId) -> bool {
        self.enabled && self.has_folder(folder)
    }

    fn has_folder(&self, folder: FolderId) -> bool {
        self.folders.contains(&Some(folder))
    }

    /// The folders the owner has granted, whether or not Fyxa is on.
    pub fn folders(&self) -> impl Iterator<Item = FolderId> + '_ {
        self.folders.iter().flatten().copied()
    }

    /// Whether `new` gives Fyxa any access that `self` does not, counting
    /// stored grants too, since stored grants come back when Fyxa is on.
    fn is_loosened_by(&self, new: &Self) -> bool {
        let permissions = [
            Permission::ReadSystemHealth,
            Permission::SuggestFixes,
            Permission::AutoSafeFixes,
            Permission::Network,
            Permission::RecoveryHelp,
        ];
        (new.enabled && !self.enabled)
            || permissions
                .iter()
                .any(|&p| new.stored(p) && !self.stored(p))
            || new.folders().any(|f| !self.has_folder(f))
    }
}

impl Default for FyxaGrants {
    fn default() -> Self {
        Self::defaults()
    }
}

/// Who asks for a grant change.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Requester {
    /// The owner, through Settings › Fyxa or first-boot setup.
    Owner,
    /// Fyxa itself, or anything acting for it. Always refused.
    Fyxa,
}

/// What proof of the owner came with a grant change.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Authorization {
    /// None. Enough to tighten.
    None,
    /// The owner's password, entered on the trusted path. Needed to loosen.
    PasswordOnTrustedPath,
}

/// A requested change to the grants.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GrantChange {
    /// Turn Fyxa on or off.
    SetEnabled(bool),
    /// Turn one permission on or off.
    Set(Permission, bool),
    /// Let Fyxa read one more folder.
    AddFolder(FolderId),
    /// Stop Fyxa reading a folder.
    RemoveFolder(FolderId),
    /// "Forget my Fyxa settings": back to the defaults, with Fyxa off.
    Forget,
}

/// What a grant change did.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ChangeKind {
    /// Nothing changed.
    NoChange,
    /// Access only went down. The permission service must close the
    /// matching handles at once.
    Tightened,
    /// Access went up somewhere.
    Loosened,
}

/// Why a grant change was refused. A refused change leaves the grants as
/// they were.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GrantError {
    /// Fyxa can never change its own grants.
    RequestedByFyxa,
    /// Loosening needs the owner's password on the trusted path.
    NeedsPassword,
    /// All folder slots are in use.
    TooManyFolders,
}

impl FyxaGrants {
    /// Apply `change`, or refuse it and change nothing.
    pub fn apply(
        &mut self,
        change: GrantChange,
        requester: Requester,
        authorization: Authorization,
    ) -> Result<ChangeKind, GrantError> {
        if requester == Requester::Fyxa {
            return Err(GrantError::RequestedByFyxa);
        }

        let mut new = *self;
        match change {
            GrantChange::SetEnabled(on) => new.enabled = on,
            GrantChange::Set(permission, on) => *new.stored_mut(permission) = on,
            GrantChange::AddFolder(folder) => {
                if !new.has_folder(folder) {
                    let free = new
                        .folders
                        .iter_mut()
                        .find(|slot| slot.is_none())
                        .ok_or(GrantError::TooManyFolders)?;
                    *free = Some(folder);
                }
            }
            GrantChange::RemoveFolder(folder) => {
                for slot in new.folders.iter_mut() {
                    if *slot == Some(folder) {
                        *slot = None;
                    }
                }
            }
            GrantChange::Forget => new = Self::defaults(),
        }

        let kind = if new == *self {
            ChangeKind::NoChange
        } else if self.is_loosened_by(&new) {
            ChangeKind::Loosened
        } else {
            ChangeKind::Tightened
        };

        if kind == ChangeKind::Loosened && authorization != Authorization::PasswordOnTrustedPath {
            return Err(GrantError::NeedsPassword);
        }

        *self = new;
        Ok(kind)
    }
}

/// The authorization level of a repair operation (SECURITY_DESIGN §6.2).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Level {
    Automatic,
    Confirm,
    Protected,
    Never,
}

/// The fixed allowlist of repair operations. Arguments (slot ids, package
/// ids, service names) travel separately and are checked by the executor;
/// no operation takes a free-form path, shell text or a script.
///
/// The wire codes are stable. Codes are never reused.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RepairOp {
    BootPreviousSlot,
    RollbackFailedUpdate,
    RebuildCaches,
    RestoreSystemConfig,
    RevertDriver,
    DisableFailingService,
    RepairFilesystemMetadata,
    BroaderRollback,
    Format,
    Repartition,
    DeleteUserFiles,
    Reinstall,
    ChangeSecureBootKeys,
    ChangeFirmware,
}

impl RepairOp {
    /// Every operation, in wire-code order.
    pub const ALL: [RepairOp; 14] = [
        RepairOp::BootPreviousSlot,
        RepairOp::RollbackFailedUpdate,
        RepairOp::RebuildCaches,
        RepairOp::RestoreSystemConfig,
        RepairOp::RevertDriver,
        RepairOp::DisableFailingService,
        RepairOp::RepairFilesystemMetadata,
        RepairOp::BroaderRollback,
        RepairOp::Format,
        RepairOp::Repartition,
        RepairOp::DeleteUserFiles,
        RepairOp::Reinstall,
        RepairOp::ChangeSecureBootKeys,
        RepairOp::ChangeFirmware,
    ];

    /// The operation's level. Fixed in code; no grant can change it.
    pub const fn level(self) -> Level {
        match self {
            RepairOp::BootPreviousSlot
            | RepairOp::RollbackFailedUpdate
            | RepairOp::RebuildCaches => Level::Automatic,
            RepairOp::RestoreSystemConfig
            | RepairOp::RevertDriver
            | RepairOp::DisableFailingService => Level::Confirm,
            RepairOp::RepairFilesystemMetadata | RepairOp::BroaderRollback => Level::Protected,
            RepairOp::Format
            | RepairOp::Repartition
            | RepairOp::DeleteUserFiles
            | RepairOp::Reinstall
            | RepairOp::ChangeSecureBootKeys
            | RepairOp::ChangeFirmware => Level::Never,
        }
    }

    /// The stable wire code (1-based; 0 is never valid).
    pub const fn code(self) -> u16 {
        match self {
            RepairOp::BootPreviousSlot => 1,
            RepairOp::RollbackFailedUpdate => 2,
            RepairOp::RebuildCaches => 3,
            RepairOp::RestoreSystemConfig => 4,
            RepairOp::RevertDriver => 5,
            RepairOp::DisableFailingService => 6,
            RepairOp::RepairFilesystemMetadata => 7,
            RepairOp::BroaderRollback => 8,
            RepairOp::Format => 9,
            RepairOp::Repartition => 10,
            RepairOp::DeleteUserFiles => 11,
            RepairOp::Reinstall => 12,
            RepairOp::ChangeSecureBootKeys => 13,
            RepairOp::ChangeFirmware => 14,
        }
    }

    /// Decode a wire code from an untrusted plan. Unknown codes are `None`,
    /// and the executor refuses the whole plan.
    pub fn from_code(code: u16) -> Option<RepairOp> {
        RepairOp::ALL.iter().copied().find(|op| op.code() == code)
    }
}

/// Where a repair plan came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PlanSource {
    /// Sentinel's deterministic rules. Works whether Fyxa is on or off.
    Sentinel,
    /// Fyxa's local model. Untrusted: its plans pass the grants too.
    Fyxa,
}

/// Facts the executor has already checked for one step.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct StepContext {
    /// The operation's own preconditions passed.
    pub preconditions_ok: bool,
    /// A recovery point exists to go back to.
    pub recovery_point: bool,
    /// A verified backup of what the step touches exists.
    pub verified_backup: bool,
    /// The owner confirmed this step on the recovery screen.
    pub owner_confirmed: bool,
    /// The owner re-entered their password for this step.
    pub owner_reauthenticated: bool,
    /// A human account exists (so there is a password to re-enter).
    pub has_account: bool,
}

/// What the executor does with one step.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StepDecision {
    /// Run it now.
    Run,
    /// Show the step and ask the owner to confirm it.
    AskConfirmation,
    /// Ask the owner to confirm and re-enter their password.
    AskPassword,
    /// Do not run it.
    Refuse(RefuseReason),
}

/// Why a step is refused.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RefuseReason {
    /// The operation is at the Never level.
    NeverAllowed,
    /// The plan came from Fyxa while Fyxa is off.
    FyxaOff,
    /// The plan came from Fyxa while "Suggest fixes" is off.
    SuggestionsOff,
    PreconditionsFailed,
    NoRecoveryPoint,
    NoVerifiedBackup,
}

/// The check the executor runs on each step before running it.
pub fn check_step(
    grants: &FyxaGrants,
    source: PlanSource,
    op: RepairOp,
    ctx: StepContext,
) -> StepDecision {
    let level = op.level();
    if level == Level::Never {
        return StepDecision::Refuse(RefuseReason::NeverAllowed);
    }
    if source == PlanSource::Fyxa {
        if !grants.enabled {
            return StepDecision::Refuse(RefuseReason::FyxaOff);
        }
        if !grants.suggest_fixes {
            return StepDecision::Refuse(RefuseReason::SuggestionsOff);
        }
    }
    if !ctx.preconditions_ok {
        return StepDecision::Refuse(RefuseReason::PreconditionsFailed);
    }

    match level {
        Level::Automatic => {
            if !ctx.recovery_point {
                return StepDecision::Refuse(RefuseReason::NoRecoveryPoint);
            }
            let asks = source == PlanSource::Fyxa && !grants.allows(Permission::AutoSafeFixes);
            if asks && !ctx.owner_confirmed {
                StepDecision::AskConfirmation
            } else {
                StepDecision::Run
            }
        }
        Level::Confirm => {
            if ctx.owner_confirmed {
                StepDecision::Run
            } else {
                StepDecision::AskConfirmation
            }
        }
        Level::Protected => {
            if !ctx.verified_backup {
                return StepDecision::Refuse(RefuseReason::NoVerifiedBackup);
            }
            let password_done = ctx.owner_reauthenticated || !ctx.has_account;
            if ctx.owner_confirmed && password_done {
                StepDecision::Run
            } else if ctx.has_account {
                StepDecision::AskPassword
            } else {
                StepDecision::AskConfirmation
            }
        }
        Level::Never => StepDecision::Refuse(RefuseReason::NeverAllowed),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const PERMISSIONS: [Permission; 5] = [
        Permission::ReadSystemHealth,
        Permission::SuggestFixes,
        Permission::AutoSafeFixes,
        Permission::Network,
        Permission::RecoveryHelp,
    ];

    fn on() -> FyxaGrants {
        let mut g = FyxaGrants::defaults();
        g.enabled = true;
        g
    }

    fn owner(g: &mut FyxaGrants, c: GrantChange) -> Result<ChangeKind, GrantError> {
        g.apply(c, Requester::Owner, Authorization::None)
    }

    fn owner_pw(g: &mut FyxaGrants, c: GrantChange) -> Result<ChangeKind, GrantError> {
        g.apply(c, Requester::Owner, Authorization::PasswordOnTrustedPath)
    }

    fn all_ok() -> StepContext {
        StepContext {
            preconditions_ok: true,
            recovery_point: true,
            verified_backup: true,
            owner_confirmed: true,
            owner_reauthenticated: true,
            has_account: true,
        }
    }

    #[test]
    fn defaults_match_setup_defaults_file() {
        let g = FyxaGrants::defaults();
        assert!(!g.enabled);
        assert!(g.read_system_health);
        assert!(g.suggest_fixes);
        assert!(!g.auto_safe_fixes);
        assert!(!g.network);
        assert!(g.recovery_help);
        assert_eq!(g.folders().count(), 0);
        assert_eq!(FyxaGrants::default(), g);
    }

    #[test]
    fn nothing_is_allowed_while_fyxa_is_off() {
        let mut g = FyxaGrants::defaults();
        for p in PERMISSIONS {
            *g.stored_mut(p) = true;
        }
        owner_pw(&mut g, GrantChange::AddFolder(FolderId(7))).unwrap();
        for p in PERMISSIONS {
            assert!(!g.allows(p));
        }
        assert!(!g.allows_folder(FolderId(7)));
    }

    #[test]
    fn turning_on_gives_only_reading_and_suggesting() {
        let g = on();
        assert!(g.allows(Permission::ReadSystemHealth));
        assert!(g.allows(Permission::SuggestFixes));
        assert!(g.allows(Permission::RecoveryHelp));
        assert!(!g.allows(Permission::AutoSafeFixes));
        assert!(!g.allows(Permission::Network));
    }

    #[test]
    fn fyxa_can_never_change_its_own_grants() {
        let changes = [
            GrantChange::SetEnabled(true),
            GrantChange::SetEnabled(false),
            GrantChange::Set(Permission::Network, true),
            GrantChange::Set(Permission::ReadSystemHealth, false),
            GrantChange::AddFolder(FolderId(1)),
            GrantChange::RemoveFolder(FolderId(1)),
            GrantChange::Forget,
        ];
        for start in [FyxaGrants::defaults(), on()] {
            for c in changes {
                for auth in [Authorization::None, Authorization::PasswordOnTrustedPath] {
                    let mut g = start;
                    assert_eq!(
                        g.apply(c, Requester::Fyxa, auth),
                        Err(GrantError::RequestedByFyxa)
                    );
                    assert_eq!(g, start);
                }
            }
        }
    }

    #[test]
    fn tightening_needs_no_password() {
        let mut g = on();
        for p in PERMISSIONS {
            *g.stored_mut(p) = true;
        }
        owner_pw(&mut g, GrantChange::AddFolder(FolderId(3))).unwrap();
        for p in PERMISSIONS {
            assert_eq!(
                owner(&mut g, GrantChange::Set(p, false)),
                Ok(ChangeKind::Tightened)
            );
            assert!(!g.allows(p));
        }
        assert_eq!(
            owner(&mut g, GrantChange::RemoveFolder(FolderId(3))),
            Ok(ChangeKind::Tightened)
        );
        assert_eq!(
            owner(&mut g, GrantChange::SetEnabled(false)),
            Ok(ChangeKind::Tightened)
        );
    }

    #[test]
    fn loosening_needs_the_password_and_changes_nothing_without_it() {
        let loosen = [
            GrantChange::SetEnabled(true),
            GrantChange::Set(Permission::AutoSafeFixes, true),
            GrantChange::Set(Permission::Network, true),
            GrantChange::AddFolder(FolderId(9)),
        ];
        for c in loosen {
            let mut g = FyxaGrants::defaults();
            let before = g;
            assert_eq!(owner(&mut g, c), Err(GrantError::NeedsPassword));
            assert_eq!(g, before);
            assert_eq!(owner_pw(&mut g, c), Ok(ChangeKind::Loosened));
        }
    }

    #[test]
    fn no_change_is_reported_as_such() {
        let mut g = FyxaGrants::defaults();
        assert_eq!(
            owner(&mut g, GrantChange::SetEnabled(false)),
            Ok(ChangeKind::NoChange)
        );
        assert_eq!(
            owner(&mut g, GrantChange::Set(Permission::ReadSystemHealth, true)),
            Ok(ChangeKind::NoChange)
        );
        assert_eq!(
            owner(&mut g, GrantChange::RemoveFolder(FolderId(4))),
            Ok(ChangeKind::NoChange)
        );
        assert_eq!(owner(&mut g, GrantChange::Forget), Ok(ChangeKind::NoChange));
    }

    #[test]
    fn turning_off_keeps_grants_and_turning_on_restores_them() {
        let mut g = on();
        owner_pw(&mut g, GrantChange::Set(Permission::AutoSafeFixes, true)).unwrap();
        owner_pw(&mut g, GrantChange::AddFolder(FolderId(5))).unwrap();
        owner(&mut g, GrantChange::SetEnabled(false)).unwrap();
        assert!(!g.allows(Permission::AutoSafeFixes));
        assert!(!g.allows_folder(FolderId(5)));
        assert_eq!(
            owner_pw(&mut g, GrantChange::SetEnabled(true)),
            Ok(ChangeKind::Loosened)
        );
        assert!(g.allows(Permission::AutoSafeFixes));
        assert!(g.allows_folder(FolderId(5)));
    }

    #[test]
    fn forget_returns_to_defaults_and_is_a_loosening_if_it_adds_access() {
        let mut g = on();
        owner_pw(&mut g, GrantChange::AddFolder(FolderId(2))).unwrap();
        assert_eq!(
            owner(&mut g, GrantChange::Forget),
            Ok(ChangeKind::Tightened)
        );
        assert_eq!(g, FyxaGrants::defaults());

        // The owner had turned reading off; defaults turn it back on, so a
        // forget here adds stored access and needs the password.
        let mut g = FyxaGrants::defaults();
        owner(
            &mut g,
            GrantChange::Set(Permission::ReadSystemHealth, false),
        )
        .unwrap();
        assert_eq!(
            owner(&mut g, GrantChange::Forget),
            Err(GrantError::NeedsPassword)
        );
        assert_eq!(
            owner_pw(&mut g, GrantChange::Forget),
            Ok(ChangeKind::Loosened)
        );
    }

    #[test]
    fn folders_are_per_folder_bounded_and_not_duplicated() {
        let mut g = on();
        for i in 0..MAX_FOLDERS as u32 {
            assert_eq!(
                owner_pw(&mut g, GrantChange::AddFolder(FolderId(i))),
                Ok(ChangeKind::Loosened)
            );
        }
        assert_eq!(
            owner_pw(&mut g, GrantChange::AddFolder(FolderId(0))),
            Ok(ChangeKind::NoChange)
        );
        let before = g;
        assert_eq!(
            owner_pw(&mut g, GrantChange::AddFolder(FolderId(999))),
            Err(GrantError::TooManyFolders)
        );
        assert_eq!(g, before);
        assert!(!g.allows_folder(FolderId(999)));
        owner(&mut g, GrantChange::RemoveFolder(FolderId(3))).unwrap();
        assert!(!g.allows_folder(FolderId(3)));
        assert_eq!(
            owner_pw(&mut g, GrantChange::AddFolder(FolderId(999))),
            Ok(ChangeKind::Loosened)
        );
        assert!(g.allows_folder(FolderId(999)));
    }

    #[test]
    fn wire_codes_round_trip_and_unknown_codes_are_refused() {
        for (i, op) in RepairOp::ALL.iter().enumerate() {
            assert_eq!(op.code() as usize, i + 1);
            assert_eq!(RepairOp::from_code(op.code()), Some(*op));
        }
        assert_eq!(RepairOp::from_code(0), None);
        assert_eq!(RepairOp::from_code(15), None);
        assert_eq!(RepairOp::from_code(u16::MAX), None);
    }

    #[test]
    fn never_level_is_refused_whatever_the_grants_or_answers() {
        let mut g = on();
        for p in PERMISSIONS {
            *g.stored_mut(p) = true;
        }
        for op in RepairOp::ALL
            .iter()
            .copied()
            .filter(|op| op.level() == Level::Never)
        {
            for source in [PlanSource::Sentinel, PlanSource::Fyxa] {
                assert_eq!(
                    check_step(&g, source, op, all_ok()),
                    StepDecision::Refuse(RefuseReason::NeverAllowed)
                );
            }
        }
    }

    #[test]
    fn fyxa_plans_need_fyxa_on_and_suggestions_on() {
        let off = FyxaGrants::defaults();
        assert_eq!(
            check_step(&off, PlanSource::Fyxa, RepairOp::RebuildCaches, all_ok()),
            StepDecision::Refuse(RefuseReason::FyxaOff)
        );
        let mut g = on();
        owner(&mut g, GrantChange::Set(Permission::SuggestFixes, false)).unwrap();
        assert_eq!(
            check_step(&g, PlanSource::Fyxa, RepairOp::RebuildCaches, all_ok()),
            StepDecision::Refuse(RefuseReason::SuggestionsOff)
        );
        // Sentinel's own rules work with Fyxa off.
        assert_eq!(
            check_step(
                &off,
                PlanSource::Sentinel,
                RepairOp::RebuildCaches,
                all_ok()
            ),
            StepDecision::Run
        );
    }

    #[test]
    fn automatic_steps() {
        let g = on();
        let unconfirmed = StepContext {
            owner_confirmed: false,
            ..all_ok()
        };
        // Fyxa asks unless "safe fixes without asking" is on.
        assert_eq!(
            check_step(
                &g,
                PlanSource::Fyxa,
                RepairOp::BootPreviousSlot,
                unconfirmed
            ),
            StepDecision::AskConfirmation
        );
        assert_eq!(
            check_step(&g, PlanSource::Fyxa, RepairOp::BootPreviousSlot, all_ok()),
            StepDecision::Run
        );
        let mut auto = g;
        owner_pw(&mut auto, GrantChange::Set(Permission::AutoSafeFixes, true)).unwrap();
        assert_eq!(
            check_step(
                &auto,
                PlanSource::Fyxa,
                RepairOp::BootPreviousSlot,
                unconfirmed
            ),
            StepDecision::Run
        );
        assert_eq!(
            check_step(
                &g,
                PlanSource::Sentinel,
                RepairOp::BootPreviousSlot,
                unconfirmed
            ),
            StepDecision::Run
        );
        let no_point = StepContext {
            recovery_point: false,
            ..all_ok()
        };
        assert_eq!(
            check_step(
                &auto,
                PlanSource::Fyxa,
                RepairOp::RollbackFailedUpdate,
                no_point
            ),
            StepDecision::Refuse(RefuseReason::NoRecoveryPoint)
        );
        let bad = StepContext {
            preconditions_ok: false,
            ..all_ok()
        };
        assert_eq!(
            check_step(&auto, PlanSource::Sentinel, RepairOp::RebuildCaches, bad),
            StepDecision::Refuse(RefuseReason::PreconditionsFailed)
        );
    }

    #[test]
    fn confirm_steps_always_ask_even_with_auto_safe_fixes() {
        let mut g = on();
        owner_pw(&mut g, GrantChange::Set(Permission::AutoSafeFixes, true)).unwrap();
        let unconfirmed = StepContext {
            owner_confirmed: false,
            ..all_ok()
        };
        for op in RepairOp::ALL
            .iter()
            .copied()
            .filter(|op| op.level() == Level::Confirm)
        {
            for source in [PlanSource::Sentinel, PlanSource::Fyxa] {
                assert_eq!(
                    check_step(&g, source, op, unconfirmed),
                    StepDecision::AskConfirmation
                );
                assert_eq!(check_step(&g, source, op, all_ok()), StepDecision::Run);
            }
        }
    }

    #[test]
    fn protected_steps_need_backup_confirmation_and_password() {
        let g = on();
        for op in RepairOp::ALL
            .iter()
            .copied()
            .filter(|op| op.level() == Level::Protected)
        {
            for source in [PlanSource::Sentinel, PlanSource::Fyxa] {
                let no_backup = StepContext {
                    verified_backup: false,
                    ..all_ok()
                };
                assert_eq!(
                    check_step(&g, source, op, no_backup),
                    StepDecision::Refuse(RefuseReason::NoVerifiedBackup)
                );
                let no_pw = StepContext {
                    owner_reauthenticated: false,
                    ..all_ok()
                };
                assert_eq!(check_step(&g, source, op, no_pw), StepDecision::AskPassword);
                let nothing = StepContext {
                    owner_confirmed: false,
                    owner_reauthenticated: false,
                    ..all_ok()
                };
                assert_eq!(
                    check_step(&g, source, op, nothing),
                    StepDecision::AskPassword
                );
                assert_eq!(check_step(&g, source, op, all_ok()), StepDecision::Run);
                // With no account there is no password; confirmation is enough.
                let no_account = StepContext {
                    has_account: false,
                    owner_reauthenticated: false,
                    owner_confirmed: false,
                    ..all_ok()
                };
                assert_eq!(
                    check_step(&g, source, op, no_account),
                    StepDecision::AskConfirmation
                );
                let no_account_ok = StepContext {
                    owner_confirmed: true,
                    ..no_account
                };
                assert_eq!(check_step(&g, source, op, no_account_ok), StepDecision::Run);
            }
        }
    }

    #[test]
    fn no_grant_combination_lets_fyxa_skip_confirm_or_protected() {
        // Try every combination of the five switches with Fyxa on.
        for bits in 0u8..32 {
            let mut g = on();
            for (i, p) in PERMISSIONS.iter().enumerate() {
                *g.stored_mut(*p) = bits & (1 << i) != 0;
            }
            let unconfirmed = StepContext {
                owner_confirmed: false,
                owner_reauthenticated: false,
                ..all_ok()
            };
            for op in RepairOp::ALL {
                let d = check_step(&g, PlanSource::Fyxa, op, unconfirmed);
                match op.level() {
                    Level::Confirm | Level::Protected | Level::Never => {
                        assert_ne!(d, StepDecision::Run, "{op:?} ran with grants {bits:05b}");
                    }
                    Level::Automatic => {
                        let may_run = g.suggest_fixes && g.auto_safe_fixes;
                        assert_eq!(d == StepDecision::Run, may_run);
                    }
                }
            }
        }
    }
}
