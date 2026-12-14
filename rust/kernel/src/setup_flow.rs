//! First-boot setup flow: screen order and navigation rules.
//!
//! Pure logic for which screen comes next, what Back, Next, Skip, Change and
//! Finish do, which screens must be completed, and when the password is
//! hashed or wiped. Design: `docs/security/FIRST_BOOT_SETUP.md` sections 3,
//! 4.1 and 5.3. This module draws nothing and stores nothing; it returns
//! [`Effects`] that the setup program carries out (write the in-progress
//! record, hash or wipe the password buffer, reset a skipped screen, commit).
//!
//! Rules:
//!
//! - Screens run in a fixed order, 1 to 8. Welcome, Account and Review are
//!   required; the rest can be skipped. Skip puts that screen back to its
//!   defaults.
//! - Next moves on only when the screen's own checks pass (`ready`).
//! - Back keeps what was entered, except the typed password: leaving the
//!   Account screen backwards wipes it, and leaving forwards hashes it and
//!   then wipes the typed copy. Only the hash survives outside the screen.
//! - From Review, Change jumps to one screen; Next or Skip there returns to
//!   Review.
//! - Finish works only on Review, once Welcome and Account are complete and
//!   the password has been hashed. After Finish nothing else is accepted.

/// The setup screens, in order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Screen {
    Welcome,
    RegionTime,
    Network,
    Account,
    Privacy,
    Fyxa,
    UpdatesRecovery,
    Review,
}

impl Screen {
    /// Every screen, in order.
    pub const ALL: [Screen; 8] = [
        Screen::Welcome,
        Screen::RegionTime,
        Screen::Network,
        Screen::Account,
        Screen::Privacy,
        Screen::Fyxa,
        Screen::UpdatesRecovery,
        Screen::Review,
    ];

    /// The screen number shown to the owner, 1 to 8.
    pub const fn number(self) -> u8 {
        match self {
            Screen::Welcome => 1,
            Screen::RegionTime => 2,
            Screen::Network => 3,
            Screen::Account => 4,
            Screen::Privacy => 5,
            Screen::Fyxa => 6,
            Screen::UpdatesRecovery => 7,
            Screen::Review => 8,
        }
    }

    /// Whether the screen must be completed (it has no Skip).
    pub const fn required(self) -> bool {
        matches!(self, Screen::Welcome | Screen::Account | Screen::Review)
    }

    fn bit(self) -> u8 {
        1 << (self.number() - 1)
    }

    fn next(self) -> Option<Screen> {
        Screen::ALL.get(self.number() as usize).copied()
    }

    fn previous(self) -> Option<Screen> {
        match self.number() {
            1 => None,
            n => Screen::ALL.get(n as usize - 2).copied(),
        }
    }
}

/// What the owner pressed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Action {
    Next,
    Back,
    Skip,
    /// A Change link on Review, back to one screen.
    Change(Screen),
    Finish,
}

/// Why an action was refused. A refused action changes nothing.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FlowError {
    /// The screen's own checks have not passed.
    NotReady,
    /// The account screen has no password yet.
    PasswordMissing,
    /// This screen is required and has no Skip.
    NotSkippable,
    /// The first screen has no Back.
    NoBack,
    /// Next is not used on Review; Finish is.
    UseFinish,
    /// Change and Finish only work on Review.
    NotOnReview,
    /// Change cannot point at Review itself.
    BadChangeTarget,
    /// A required screen is not complete.
    Incomplete(Screen),
    /// Setup has already finished.
    Finished,
}

/// What the setup program must do after an action. Several can be set.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Effects {
    /// Write the setup-state record as IN_PROGRESS (once, on first input).
    pub write_in_progress: bool,
    /// Hash the typed password with Argon2id, then zero the typed buffer.
    pub hash_password: bool,
    /// Zero the typed password buffer without hashing it.
    pub wipe_typed_password: bool,
    /// Put this skipped screen's values back to their defaults.
    pub reset_to_defaults: Option<Screen>,
    /// Call `setup.commit` with every choice.
    pub commit: bool,
}

/// The state of a setup run.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SetupFlow {
    screen: Screen,
    completed: u8,
    skipped: u8,
    return_to_review: bool,
    password_typed: bool,
    password_hashed: bool,
    in_progress_written: bool,
    finished: bool,
}

impl Default for SetupFlow {
    fn default() -> Self {
        Self::new()
    }
}

impl SetupFlow {
    /// A fresh run, on the Welcome screen.
    pub const fn new() -> Self {
        Self {
            screen: Screen::Welcome,
            completed: 0,
            skipped: 0,
            return_to_review: false,
            password_typed: false,
            password_hashed: false,
            in_progress_written: false,
            finished: false,
        }
    }

    pub fn screen(&self) -> Screen {
        self.screen
    }

    pub fn is_finished(&self) -> bool {
        self.finished
    }

    /// Whether the screen was completed with Next.
    pub fn is_completed(&self, screen: Screen) -> bool {
        self.completed & screen.bit() != 0
    }

    /// Whether the screen was skipped and so keeps its defaults.
    pub fn is_skipped(&self, screen: Screen) -> bool {
        self.skipped & screen.bit() != 0
    }

    /// Whether Back is shown on the current screen.
    pub fn can_go_back(&self) -> bool {
        !self.finished && self.screen.previous().is_some()
    }

    /// Whether Skip is shown on the current screen.
    pub fn can_skip(&self) -> bool {
        !self.finished && !self.screen.required()
    }

    /// The owner typed or pressed something. The first time, the in-progress
    /// record is written; nothing else is written while screens are shown.
    pub fn note_input(&mut self) -> Effects {
        if self.finished || self.in_progress_written {
            return Effects::default();
        }
        self.in_progress_written = true;
        Effects {
            write_in_progress: true,
            ..Effects::default()
        }
    }

    /// The owner typed a password and its confirmation on the Account screen.
    /// Ignored on any other screen, so the buffer can never fill elsewhere.
    pub fn note_password_typed(&mut self) {
        if !self.finished && self.screen == Screen::Account {
            self.password_typed = true;
        }
    }

    /// Whether a typed (not yet hashed) password is in memory.
    pub fn typed_password_in_memory(&self) -> bool {
        self.password_typed
    }

    /// Apply an action. `ready` says whether the current screen's own checks
    /// pass; it only matters for Next and Finish.
    pub fn handle(&mut self, action: Action, ready: bool) -> Result<Effects, FlowError> {
        if self.finished {
            return Err(FlowError::Finished);
        }
        let mut fx = Effects::default();
        match action {
            Action::Next => {
                if self.screen == Screen::Review {
                    return Err(FlowError::UseFinish);
                }
                if !ready {
                    return Err(FlowError::NotReady);
                }
                if self.screen == Screen::Account && !self.password_typed && !self.password_hashed {
                    return Err(FlowError::PasswordMissing);
                }
                self.leave_account_forward(&mut fx);
                self.completed |= self.screen.bit();
                self.skipped &= !self.screen.bit();
                self.screen = self.forward_target();
            }
            Action::Skip => {
                if self.screen.required() {
                    return Err(FlowError::NotSkippable);
                }
                self.skipped |= self.screen.bit();
                self.completed &= !self.screen.bit();
                fx.reset_to_defaults = Some(self.screen);
                self.screen = self.forward_target();
            }
            Action::Back => {
                let previous = self.screen.previous().ok_or(FlowError::NoBack)?;
                if self.screen == Screen::Account && self.password_typed {
                    self.password_typed = false;
                    fx.wipe_typed_password = true;
                }
                self.return_to_review = false;
                self.screen = previous;
            }
            Action::Change(target) => {
                if self.screen != Screen::Review {
                    return Err(FlowError::NotOnReview);
                }
                if target == Screen::Review {
                    return Err(FlowError::BadChangeTarget);
                }
                self.return_to_review = true;
                self.screen = target;
            }
            Action::Finish => {
                if self.screen != Screen::Review {
                    return Err(FlowError::NotOnReview);
                }
                for screen in [Screen::Welcome, Screen::Account] {
                    if !self.is_completed(screen) {
                        return Err(FlowError::Incomplete(screen));
                    }
                }
                if !self.password_hashed {
                    return Err(FlowError::PasswordMissing);
                }
                if !ready {
                    return Err(FlowError::NotReady);
                }
                self.completed |= Screen::Review.bit();
                self.finished = true;
                fx.commit = true;
            }
        }
        Ok(fx)
    }

    fn leave_account_forward(&mut self, fx: &mut Effects) {
        if self.screen == Screen::Account && self.password_typed {
            self.password_typed = false;
            self.password_hashed = true;
            fx.hash_password = true;
        }
    }

    fn forward_target(&mut self) -> Screen {
        if self.return_to_review {
            self.return_to_review = false;
            return Screen::Review;
        }
        // Only Review has no next screen, and Next/Skip are refused there.
        self.screen.next().unwrap_or(Screen::Review)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn next(f: &mut SetupFlow) -> Effects {
        f.handle(Action::Next, true).unwrap()
    }

    /// Walk to Review the plain way: Next on every screen, password typed.
    fn walk_to_review() -> SetupFlow {
        let mut f = SetupFlow::new();
        f.note_input();
        while f.screen() != Screen::Review {
            if f.screen() == Screen::Account {
                f.note_password_typed();
            }
            next(&mut f);
        }
        f
    }

    #[test]
    fn screen_order_numbers_and_required_set() {
        for (i, s) in Screen::ALL.iter().enumerate() {
            assert_eq!(s.number() as usize, i + 1);
        }
        let required: [Screen; 3] = [Screen::Welcome, Screen::Account, Screen::Review];
        for s in Screen::ALL {
            assert_eq!(s.required(), required.contains(&s));
        }
        assert_eq!(Screen::Welcome.previous(), None);
        assert_eq!(Screen::Review.next(), None);
    }

    #[test]
    fn plain_walk_visits_every_screen_in_order_and_finishes() {
        let mut f = SetupFlow::new();
        assert_eq!(f.screen(), Screen::Welcome);
        assert!(!f.can_go_back());
        f.note_input();
        for expected in &Screen::ALL[1..] {
            if f.screen() == Screen::Account {
                f.note_password_typed();
            }
            next(&mut f);
            assert_eq!(f.screen(), *expected);
        }
        let fx = f.handle(Action::Finish, true).unwrap();
        assert!(fx.commit);
        assert!(f.is_finished());
        assert!(!f.typed_password_in_memory());
    }

    #[test]
    fn in_progress_is_written_once_on_first_input() {
        let mut f = SetupFlow::new();
        assert!(f.note_input().write_in_progress);
        assert!(!f.note_input().write_in_progress);
        next(&mut f);
        assert!(!f.note_input().write_in_progress);
    }

    #[test]
    fn next_needs_ready_and_refusal_changes_nothing() {
        let mut f = SetupFlow::new();
        let before = f;
        assert_eq!(f.handle(Action::Next, false), Err(FlowError::NotReady));
        assert_eq!(f, before);
    }

    #[test]
    fn required_screens_cannot_be_skipped() {
        let mut f = SetupFlow::new();
        assert!(!f.can_skip());
        assert_eq!(f.handle(Action::Skip, true), Err(FlowError::NotSkippable));
        next(&mut f);
        next(&mut f);
        next(&mut f);
        assert_eq!(f.screen(), Screen::Account);
        assert_eq!(f.handle(Action::Skip, true), Err(FlowError::NotSkippable));
        let mut r = walk_to_review();
        assert_eq!(r.handle(Action::Skip, true), Err(FlowError::NotSkippable));
    }

    #[test]
    fn skip_resets_the_screen_to_defaults_and_moves_on() {
        let mut f = SetupFlow::new();
        next(&mut f);
        assert_eq!(f.screen(), Screen::RegionTime);
        assert!(f.can_skip());
        let fx = f.handle(Action::Skip, false).unwrap();
        assert_eq!(fx.reset_to_defaults, Some(Screen::RegionTime));
        assert_eq!(f.screen(), Screen::Network);
        assert!(f.is_skipped(Screen::RegionTime));
        assert!(!f.is_completed(Screen::RegionTime));
        // Going back and pressing Next later counts as completed again.
        f.handle(Action::Back, true).unwrap();
        next(&mut f);
        assert!(f.is_completed(Screen::RegionTime));
        assert!(!f.is_skipped(Screen::RegionTime));
    }

    #[test]
    fn account_needs_a_password() {
        let mut f = SetupFlow::new();
        next(&mut f);
        next(&mut f);
        next(&mut f);
        assert_eq!(
            f.handle(Action::Next, true),
            Err(FlowError::PasswordMissing)
        );
        f.note_password_typed();
        let fx = next(&mut f);
        assert!(fx.hash_password);
        assert!(!f.typed_password_in_memory());
        assert_eq!(f.screen(), Screen::Privacy);
    }

    #[test]
    fn password_can_only_be_typed_on_the_account_screen() {
        let mut f = SetupFlow::new();
        f.note_password_typed();
        assert!(!f.typed_password_in_memory());
    }

    #[test]
    fn back_from_account_wipes_the_typed_password() {
        let mut f = SetupFlow::new();
        next(&mut f);
        next(&mut f);
        next(&mut f);
        f.note_password_typed();
        let fx = f.handle(Action::Back, true).unwrap();
        assert!(fx.wipe_typed_password);
        assert!(!f.typed_password_in_memory());
        assert_eq!(f.screen(), Screen::Network);
        next(&mut f);
        // Asked again: Next is refused until it is typed again.
        assert_eq!(
            f.handle(Action::Next, true),
            Err(FlowError::PasswordMissing)
        );
    }

    #[test]
    fn back_keeps_completed_screens_and_a_hashed_password() {
        let mut f = SetupFlow::new();
        next(&mut f);
        next(&mut f);
        next(&mut f);
        f.note_password_typed();
        next(&mut f);
        assert_eq!(f.screen(), Screen::Privacy);
        f.handle(Action::Back, true).unwrap();
        assert_eq!(f.screen(), Screen::Account);
        assert!(f.is_completed(Screen::Account));
        // The hash is kept, so Next needs no new password and hashes nothing.
        let fx = next(&mut f);
        assert!(!fx.hash_password);
        assert_eq!(f.screen(), Screen::Privacy);
    }

    #[test]
    fn no_back_on_the_first_screen() {
        let mut f = SetupFlow::new();
        assert_eq!(f.handle(Action::Back, true), Err(FlowError::NoBack));
    }

    #[test]
    fn change_from_review_returns_to_review() {
        let mut f = walk_to_review();
        f.handle(Action::Change(Screen::Privacy), true).unwrap();
        assert_eq!(f.screen(), Screen::Privacy);
        next(&mut f);
        assert_eq!(f.screen(), Screen::Review);
        // Skip also returns to Review.
        f.handle(Action::Change(Screen::Fyxa), true).unwrap();
        assert_eq!(
            f.handle(Action::Skip, true).unwrap().reset_to_defaults,
            Some(Screen::Fyxa)
        );
        assert_eq!(f.screen(), Screen::Review);
        // Back cancels the return and walks normally.
        f.handle(Action::Change(Screen::Network), true).unwrap();
        f.handle(Action::Back, true).unwrap();
        assert_eq!(f.screen(), Screen::RegionTime);
        next(&mut f);
        next(&mut f);
        assert_eq!(f.screen(), Screen::Account);
    }

    #[test]
    fn change_new_password_from_review_hashes_it_again() {
        let mut f = walk_to_review();
        f.handle(Action::Change(Screen::Account), true).unwrap();
        f.note_password_typed();
        let fx = next(&mut f);
        assert!(fx.hash_password);
        assert_eq!(f.screen(), Screen::Review);
        assert!(f.handle(Action::Finish, true).unwrap().commit);
    }

    #[test]
    fn change_and_finish_only_on_review() {
        let mut f = SetupFlow::new();
        assert_eq!(
            f.handle(Action::Change(Screen::Fyxa), true),
            Err(FlowError::NotOnReview)
        );
        assert_eq!(f.handle(Action::Finish, true), Err(FlowError::NotOnReview));
        let mut r = walk_to_review();
        assert_eq!(
            r.handle(Action::Change(Screen::Review), true),
            Err(FlowError::BadChangeTarget)
        );
        assert_eq!(r.handle(Action::Next, true), Err(FlowError::UseFinish));
    }

    #[test]
    fn finish_needs_ready() {
        let mut f = walk_to_review();
        let before = f;
        assert_eq!(f.handle(Action::Finish, false), Err(FlowError::NotReady));
        assert_eq!(f, before);
    }

    #[test]
    fn nothing_is_accepted_after_finish() {
        let mut f = walk_to_review();
        f.handle(Action::Finish, true).unwrap();
        for a in [
            Action::Next,
            Action::Back,
            Action::Skip,
            Action::Change(Screen::Fyxa),
            Action::Finish,
        ] {
            assert_eq!(f.handle(a, true), Err(FlowError::Finished));
        }
        assert_eq!(f.note_input(), Effects::default());
        assert!(!f.can_go_back());
        assert!(!f.can_skip());
    }

    /// Drive the flow with many pseudo-random action sequences and check that
    /// it only commits with Welcome and Account completed and a hashed
    /// password, never holds a typed password off the Account screen, and
    /// that a refused action changes nothing.
    #[test]
    fn random_walks_keep_the_invariants() {
        const ACTIONS: [Action; 7] = [
            Action::Next,
            Action::Back,
            Action::Skip,
            Action::Change(Screen::Welcome),
            Action::Change(Screen::Account),
            Action::Change(Screen::Privacy),
            Action::Finish,
        ];
        let mut seed: u64 = 0x5eed_5e70_u64;
        let mut finishes = 0;
        for _walk in 0..20_000 {
            let mut f = SetupFlow::new();
            for _step in 0..40 {
                seed = seed
                    .wrapping_mul(6364136223846793005)
                    .wrapping_add(1442695040888963407);
                let pick = (seed >> 33) as usize % (ACTIONS.len() + 2);
                let ready = (seed >> 20) & 3 != 0;
                let before = f;
                let result = match pick {
                    p if p < ACTIONS.len() => f.handle(ACTIONS[p], ready),
                    p if p == ACTIONS.len() => {
                        f.note_password_typed();
                        Ok(Effects::default())
                    }
                    _ => Ok(f.note_input()),
                };
                if f.typed_password_in_memory() {
                    assert_eq!(f.screen(), Screen::Account);
                }
                match result {
                    Ok(fx) if fx.commit => {
                        finishes += 1;
                        assert!(f.is_finished());
                        assert!(f.is_completed(Screen::Welcome));
                        assert!(f.is_completed(Screen::Account));
                        assert!(f.password_hashed);
                        assert!(!f.typed_password_in_memory());
                    }
                    Ok(_) => {}
                    Err(_) => assert_eq!(f, before, "a refused action changed the state"),
                }
            }
        }
        assert!(finishes > 0, "no walk reached Finish");
    }
}
