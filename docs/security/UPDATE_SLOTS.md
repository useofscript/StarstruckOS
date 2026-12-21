# A/B release slots and trial boot

**Status:** decision logic in `boot/state/update_slots.{h,c}` with host tests (`make test-update-slots`, part of `make test`). Not wired in yet: it needs the storage pieces listed under [What this needs from Storage](#what-this-needs-from-storage) and a health checkpoint in the kernel. Design: [SECURITY_DESIGN.md §5.3](SECURITY_DESIGN.md).

## The idea in one paragraph

The computer keeps two copies of the system, **slot A** and **slot B**. One is the *default*. An update is written into the other slot, never over the one that is running. The next boot *tries* the new slot. If the new system reaches its health checkpoint, it becomes the default. If it does not get there after a few tries (2 by default), the loader goes back to the old slot by itself and marks the new one as bad. A power cut at any moment leaves a system that still boots.

## Rules the logic enforces

- The updater can never clear or write the default slot (`ERR_DEFAULT_SLOT`).
- Before writing a release, the updater **clears** the slot. A half-written slot is therefore marked empty and is never booted.
- A release can become a trial only after it is fully written and checked again from disk (`stage_trial`), and only if its security version (SVN) is not below the minimum (`ERR_ROLLBACK`).
- The loader **counts a trial attempt before booting it**. If it cannot save that count, it boots the old release instead, so a broken update can never run more than its allowed number of times, even if saving keeps failing.
- After the allowed attempts, the trial is marked **bad** and the loader boots the default again. A bad slot is never booted, not even as a fallback.
- When a trial reaches the health checkpoint it becomes the default and the minimum SVN rises to its SVN. If the new release fixed a security bug (higher SVN), the old release is then too old to boot; otherwise it stays as a fallback.
- If the default slot cannot be booted (damaged, or below the minimum SVN), the loader boots the other slot if that one is fine. If neither can be booted, it starts Sentinel recovery.
- Booting the normal release writes nothing, so everyday boots do not wear the disk.
- The user (or updater) can cancel a pending trial. A cancelled update is never tried or used as a fallback.
- **Roll back** (the owner's button in Settings › Updates, `stage_rollback`): the release in the other slot is booted as a trial, exactly like an update. If it reaches the health checkpoint it becomes the default again (event "roll back done"); if it no longer starts, the loader returns to the current release by itself and marks the old one bad. The current release is not touched, so the owner can go forward again the same way. Roll back is refused while a trial is pending (`ERR_TRIAL_PENDING`), when the other slot is empty (`ERR_NO_PREVIOUS`) or bad (`ERR_PREVIOUS_BAD`), and when the old release's SVN is below the minimum (`ERR_ROLLBACK`), because going back would reopen security holes fixed since. Cancelling a roll back keeps the old release, since it ran well before.

## Stored record (64 bytes, little-endian)

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `0x53555353` ("SSUS") |
| 4 | 2 | version 1 |
| 6 | 2 | size 64 |
| 8 | 8 | sequence, +1 on every change |
| 16 | 1 | default slot (0 = A, 1 = B) |
| 17 | 1 | trial slot (0, 1, or 0xFF for none) |
| 18 | 1 | trial attempts started |
| 19 | 1 | allowed trial attempts (1 to 8) |
| 20 | 4 | last event (installed, slot cleared, trial staged, started, healthy, rolled back, cancelled, roll back staged, roll back done) |
| 24 | 4 | minimum SVN |
| 28 | 8 | SVN of slot A, slot B |
| 36 | 8 | flags of slot A, slot B (1 = valid release, 2 = bad) |
| 44 | 16 | release id of slot A, slot B |
| 60 | 4 | CRC-32 of bytes 0 to 59 (same CRC as `boot_state.h`) |

The record is decoded byte by byte and checked for consistency, not only the CRC: for example, a trial slot that equals the default, an empty slot with release details, or a trial below the minimum SVN is refused.

Two copies are stored. `starstruck_update_state_load` picks the newer valid copy (wrap-safe sequence compare). The next write always goes to the **other** copy, so a write cut short by a power loss only damages the copy that was out of date anyway.

## How each part uses it

1. **Loader, every boot:** load both copies, `choose_boot`. If `write_needed`, save `next_state` and boot `slot` only if the save worked, else boot `slot_if_write_fails`. Pass the booted slot to the kernel in the boot information. If no copy is valid, start recovery.
2. **Running system, after the health checkpoint:** `mark_healthy(state, booted_slot)`; save the result when it returns OK.
3. **Updater:** verify the whole update bundle first, then `clear_slot` and save, write the release into that slot, flush, read it back and verify it, then `stage_trial` and save. Reboot when the user chooses.
4. **Settings › Updates, "Roll back":** `stage_rollback` and save; the old release is used at the next restart the owner chooses. The page maps the refusals to the reasons in [UPDATE_SETTINGS.md](UPDATE_SETTINGS.md#roll-back).
5. **First install:** `starstruck_update_initial` with the installed release in slot A.

## What this needs from Storage

Everything security and recovery need from Storage, this included, is collected in [STORAGE_NEEDS.md](STORAGE_NEEDS.md). The Storage area owns disk layout. This logic only needs the following, which Storage can provide in whatever way fits the disk layout:

1. **Two release slots, A and B.** Each holds one whole release: its boot manifest and the kernel (later initrd). The loader must be able to open each slot's files from UEFI. One simple way: `\EFI\STARSTRUCK\A\` and `\EFI\STARSTRUCK\B\` on the EFI System Partition. Larger later parts of the system may live in matching A/B partitions.
2. **A small protected state area** holding the two 64-byte copies of this record, each in its own sector (or block), so writing one copy never touches the other.
3. **Write rules for that area:** a write of one copy must be followed by a flush before the caller is told it succeeded. A torn write may leave that one copy damaged; the other copy must stay untouched.
4. **Access from two places:** read and write from the UEFI loader (through Block I/O), and from the running system (through the kernel's block layer), for the health checkpoint and the updater.
5. **Ordinary programs must not be able to write the slots or the state area.** Only the updater and the boot path may.

The loader also needs a **health checkpoint** from the kernel side: one place that calls `mark_healthy` once the system is really up (service manager or desktop running), not at kernel entry.
