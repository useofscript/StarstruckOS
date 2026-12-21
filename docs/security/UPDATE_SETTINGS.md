# Settings › Updates

The rules behind the update settings page, and what the page shows and does. The rules are in `rust/kernel/src/update_settings.rs` as pure logic with host tests. The Desktop channel builds the page in its own style; this file describes behaviour only, not looks.

Related: [SECURITY_DESIGN.md §5](SECURITY_DESIGN.md#5-base-system-updates), [UPDATE_MANIFEST.md](UPDATE_MANIFEST.md) (what an update is and how it is checked), [UPDATE_SLOTS.md](UPDATE_SLOTS.md) (the two release slots and rolling back), [FIRST_BOOT_SETUP.md](FIRST_BOOT_SETUP.md) (screen 7 sets the first values).

## The promises

1. **No network unless the owner turns it on.** Automatic checks are off by default, because even a plain "what is the latest version?" request tells a server that a StarstruckOS machine exists.
2. **A reminder, not silence.** While automatic checks are off, a local reminder appears every 30 days. It uses no network.
3. **Never restarts by itself.** Installing only writes the new release to the spare slot. It is used at the next restart the owner chooses.
4. **Never rolls back into known holes.** "Roll back" is offered only to a previous release that is intact and has no security holes fixed since.
5. **Offline always works.** An update on a USB stick or in a file is checked the same way and can be installed with no network, even while updates are paused.

## Settings

Defaults match `etc/starstruckos/setup-defaults.conf`. The update service stores them in the protected system store that only the broker can write ([FIRST_BOOT_SETUP.md](FIRST_BOOT_SETUP.md)).

| Setting | Default | What it does |
|---|---|---|
| Check for updates automatically | **Off** | On: checks about once a day; after a failed check it tries again in 4 hours. |
| Check on metered connections | **Off** | Lets automatic checks run on a pay-per-use connection (phone hotspot). "Check now" ignores this, because the owner asked. |
| When to install | **Ask me** | "Ask me": shows "Update ready" and waits. "Automatically": writes it to the spare slot in the background, except on low battery. Either way, the new release starts at the next restart. |
| Make a recovery point first | **On** | Takes a recovery point before each install and before a roll back. |
| Pause updates | Not paused | 1 to 35 days. Stops automatic checks, automatic installs and the reminder. "Check now", "Install now" and local updates still work. |

## What the page shows

### Top line

From `page_status`, in this order (first match wins):

| Status | Suggested words | Buttons |
|---|---|---|
| `Working` | Checking for updates… / Installing… | none (disabled) |
| `RestartNeeded { release_id }` | Restart to finish updating to *release* | Restart now, Later |
| `UpdateReady { release_id }` | *Release* is ready to install | Install now |
| `ClockUnknown` | The clock isn't set, so update times can't be shown | Check now |
| `Paused { until }` | Updates paused until *date* | Resume |
| `UpToDate { last_checked }` | You're up to date. Last checked *time* (or "not yet") | Check now |
| `ChecksOff { last_checked }` | Automatic checks are off. Last checked *time* (or "never") | Check now |

"Restart now" is an ordinary restart request to the session manager; the update logic never asks for one itself.

### Roll back

From `rollback_status`. Show "Roll back to the previous version" only for `Available`; otherwise show it disabled with the reason:

| Status | Reason to show |
|---|---|
| `Available { release_id }` | Goes back to *release* at the next restart. |
| `NoPreviousRelease` | Only one version is installed. |
| `PreviousDamaged` | The previous version is damaged and can't start. |
| `PreviousHasSecurityHoles` | The previous version has security holes that were fixed since, so going back isn't safe. |
| `UpdateInProgress` | Finish the current update first. |

Ask once before rolling back ("Go back to *release* at the next restart?"). The page needs the slot facts (`SlotFacts`) from the slot record. The switch itself is `starstruck_update_stage_rollback` in [UPDATE_SLOTS.md](UPDATE_SLOTS.md); its refusals match the reasons above: `ERR_TRIAL_PENDING` → `UpdateInProgress`, `ERR_NO_PREVIOUS` → `NoPreviousRelease`, `ERR_PREVIOUS_BAD` → `PreviousDamaged`, `ERR_ROLLBACK` → `PreviousHasSecurityHoles`. The old release starts as a trial, so if it no longer boots the computer comes back to the current release by itself (history: `RolledBackAutomatically`).

### Update from a file or USB stick

A button "Update from a file…" opens the file picker. The update service checks the bundle with the full update manifest check, then calls `found_local_update`. On success the top line becomes "Update ready". Plain reasons for a refused bundle come from the signing tool's checker (`update_result_name`).

### History

From `UpdateHistory`, newest first, last 32 entries. Each line: time (or "time unknown" when `at` is 0), what happened, and the release when there is one. "Clear history" removes the list only; it changes nothing that is installed.

| Event | Suggested words |
|---|---|
| `CheckedUpToDate` | Checked: up to date |
| `Found` | Found *release* |
| `FoundOnLocalMedia` | Opened *release* from a file or USB stick |
| `CheckFailed` | Couldn't reach the update server |
| `Refused` | Refused a download that failed its safety checks |
| `Installed` | Installed *release*; restart to use it |
| `InstallFailed` | Couldn't install *release*; nothing changed |
| `NowRunning` | Now running *release* |
| `RolledBackByOwner` | You rolled back to *release* |
| `RolledBackAutomatically` | *Release* failed to start, so the previous version came back |
| `Paused` / `Resumed` | Updates paused / resumed |

## The reminder

Shown when `next_action` returns `ShowReminder`: automatic checks off, not paused, and 30 days since setup, the last good check, or turning checks off. It is a local notification with three buttons:

| Button | Command | Effect |
|---|---|---|
| Check now | `CheckNow` | One check now; a good check restarts the 30 days. Offline: say so and offer "Update from a file…". |
| Turn on automatic checks | `SetAutoCheck(true)` | No more reminders. |
| Remind me later | `RemindLater` | Asks again in 7 days. |

If the clock moves backwards (dead clock battery, then fixed), the count restarts from the new time instead of waiting years.

## How the service uses it

```text
on start, and when the clock becomes known:  refresh(settings, state, now)
loop:
    match next_action(settings, state, conditions):
        CheckInBackground           -> begin_check, fetch signed index, finish_check
        InstallInBackground{..}     -> begin_install, (recovery point), write spare slot, finish_install
        ShowReminder                -> local notification
        Nothing                     -> sleep until next_wake(...) or something changes
on a page command:  apply(...) -> Effects (what to start, what to save, history line)
after a restart:    finish_restart(state, now, outcome from the slot record)
```

`Effects` tells the service which records to save (`save_settings`, `save_state`) and which history line to add. Settings and state are saved by the broker; this module never writes storage.

## Choices made (and why)

- **Daily checks, 4-hour retry.** Often enough for security fixes, rare enough to be cheap and quiet.
- **"Remind me later" is 7 days.** Long enough not to nag, short enough that a forgotten reminder comes back within a week.
- **35-day pause limit.** Long enough for a trip or a busy month; short enough that a machine is not left without fixes by accident.
- **A refused download counts as a failed check.** The bad download is deleted and the next try is in 4 hours, not a day.
- **No automatic checks or reminders with an unknown clock.** Without a trusted time the service can't tell when a check is due.

## Still to do

- Storage encoding for settings, state and history (waits on the protected store; Storage channel).
- The update service itself: fetching the signed index, writing the spare slot (waits on Storage slots).
- The page (Desktop channel).
