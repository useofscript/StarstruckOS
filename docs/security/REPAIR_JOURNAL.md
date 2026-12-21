# Repair journal (SSRJ)

The repair journal is Fyxa Sentinel's record of every repair it runs. It
answers two questions: "what did recovery change?" (for the owner and for
later checks) and "a power cut hit halfway through a repair, what now?".

Code: `rust/kernel/src/repair_journal.rs`. Tests: `cargo test -p
starstruck-kernel --lib repair_journal` (runs in the `rust-kernel` CI check).

Rules this follows: [SECURITY_DESIGN.md](SECURITY_DESIGN.md) section 6.4 and
[fyxa-sentinel.md](../architecture/fyxa-sentinel.md) section 8. Plans come
from [REPAIR_PLAN.md](REPAIR_PLAN.md).

## In short

- Every entry is 64 bytes of numbers: the operation, its number targets, the
  backup it can be undone from, and a few flags. No passwords, keys, file
  names or file contents can be stored, because there is nowhere to put them.
- Each step is written as **started** before it changes anything, then
  **succeeded** or **failed**. A failed step is undone from its backup and
  written as **rolled back** (or **roll back failed**). Then the plan stops.
- After a restart, Sentinel reads the journal and gets one clear next action
  (see [After a power cut](#after-a-power-cut)).
- Every new entry is checked against the rules before it is written, and the
  whole journal is checked again when it is read.

## How a plan is recorded

```text
PlanStarted (step count)
  StepStarted 0 -> StepSucceeded 0
  StepStarted 1 -> StepSucceeded 1
  ...
  StepStarted k -> StepFailed k -> RolledBack k   (or RollbackFailed k)
PlanFinished
```

Each step is its own small transaction: run it, check the result, undo it if
the check fails. Steps that already succeeded stay, because each was checked.
After a failure, no more steps from that plan run, not even a retry of the
failed one. Sentinel looks again and makes a fresh plan.

## Entry layout (64 bytes)

All numbers are little-endian. Bytes 45 to 59 are reserved and must be zero.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `SSRJ` |
| 4 | 2 | version, 1 |
| 6 | 2 | entry size, 64 |
| 8 | 8 | sequence number (one more than the last entry) |
| 16 | 8 | plan number (grows with each plan, never 0) |
| 24 | 1 | kind: 1 plan started, 2 step started, 3 step succeeded, 4 step failed, 5 rolled back, 6 roll back failed, 7 plan finished |
| 25 | 1 | step number from 0 |
| 26 | 2 | operation code (from [REPAIR_PLAN.md](REPAIR_PLAN.md#operations)) |
| 28 | 4 | target (for "plan started": the step count, 1 to 16) |
| 32 | 4 | extra (for example a driver version) |
| 36 | 8 | backup or recovery point the step can be undone from |
| 44 | 1 | flags: 1 preconditions passed, 2 owner confirmed, 4 owner re-entered password |
| 45 | 15 | reserved, 0 |
| 60 | 4 | CRC-32 of bytes 0 to 59 |

The CRC only catches accidental damage. It is not a signature: the journal is
protected by living in Storage's protected area, which only Sentinel recovery
can write.

## Rules each entry must follow

- The sequence number is exactly one more than the last entry's.
- A plan starts only when no plan is open, with a larger plan number than
  the last plan, and with 1 to 16 steps.
- Steps start in order, one at a time, never past the step count, and never
  after a failure in the same plan.
- A step's operation is allowed (not unknown, not Never level).
- A step has a backup to be undone from.
- The flags show its preconditions passed, and for Confirm and Protected
  steps that the owner confirmed. (The grant check in `fyxa_grants.rs` decides
  this before the step runs; the journal makes it visible afterwards.)
- A step's end matches its start exactly (same step, operation, target,
  extra, backup and flags), and follows from its last state: succeeded or
  failed after started; rolled back or roll back failed after failed, or
  straight after started when a power cut cut the step off.
- A plan finishes only when no step is still running or failed.

## After a power cut

`read` checks the stored journal and `Journal::resume` gives the next action:

| What the journal shows | Next action |
|---|---|
| No open plan | **Idle**: a new plan may start. |
| A step started or failed, with no end written | **Roll back that step** from its backup, write rolled back or roll back failed, then finish the plan. |
| A plan open with nothing running | **Finish the plan**. The rest of its steps do not run: the machine restarted since the owner saw the plan, so Sentinel checks again. If a step in it could not be undone, stay in recovery and tell the owner. |

The end of the stored area can hold a half-written last entry, or unused
space (all zero). Both simply end the journal. Damage anywhere **before** the
last entry is different: the journal is not trusted, nothing runs, and
Sentinel tells the owner.

If the last entry itself was damaged by the cut, it is dropped. The worst
case is that a step that had in fact succeeded gets undone from its backup,
which is safe.

## What this needs from Storage

One append-only area of 64-byte entries in the protected area (64 KiB is
plenty), where each entry is flushed before the next step goes on. Listed in
[STORAGE_NEEDS.md](STORAGE_NEEDS.md).

## Choices made (and why)

- **One step at a time, each undone on its own.** Undoing a whole plan would
  need every step to be reversible together, which today's storage can't
  promise. A checked step is already a good state.
- **No retry after a failure or a restart.** The owner approved the plan for
  the system as it was. After a failure or a restart the system is different,
  so Sentinel looks again instead of carrying on blind.
- **Numbers only, fixed size.** Nothing private can be written, and a cut-off
  write is easy to spot.
- **CRC-32, not a signature.** Signing needs a key on the machine that
  malware could also use. Storage's protected area is the real guard; the CRC
  is for flipped bits and torn writes.

## Still to do

- The executor that writes this journal and runs plan steps. It needs the
  recovery runtime and Storage's protected area.
- Showing the journal to the owner in recovery and in Settings (Desktop).
