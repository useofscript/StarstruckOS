# Repair plan format (SSRP)

A repair plan is the only thing that can ask Fyxa Sentinel's repair executor
to change the system. Both Sentinel's own rules and Fyxa's local model write
plans in this format. The model is untrusted (it reads logs and file names an
attacker may have written), so the format is built to carry nothing dangerous.

Code: `rust/kernel/src/repair_plan.rs`. Tests: `cargo test -p starstruck-kernel
--lib repair_plan` (runs in the `rust-kernel` CI check).

Rules this follows: [SECURITY_DESIGN.md](SECURITY_DESIGN.md) section 6.2 and
[fyxa-sentinel.md](../architecture/fyxa-sentinel.md) section 7.

## In short

- Fixed-size binary. No text at all, so no paths, shell commands, scripts or
  file names can ride along.
- Each step is one operation from a fixed list, with number targets (a slot,
  a cache id, a service id). The executor looks each target up in its own
  list of known things. A target is never used as a path.
- The six forbidden operations (format, repartition, delete user files,
  reinstall, change Secure Boot keys, change firmware) cannot be written as a
  step. A plan that asks for one is refused whole.
- Decoding only proves the plan is well formed. Every step still goes through
  the grant check in `rust/kernel/src/fyxa_grants.rs` (`check_step`): Fyxa's
  permissions, preconditions, a recovery point, and the owner's confirmation
  or password where the level needs it.

## Layout

All numbers are little-endian. Every reserved byte must be zero.

### Header (16 bytes)

| Offset | Size | Field | Value |
|---|---|---|---|
| 0 | 4 | magic | `SSRP` |
| 4 | 2 | version | 1 |
| 6 | 2 | header size | 16 |
| 8 | 2 | step count | 1 to 16 |
| 10 | 1 | source | 1 = Sentinel rules, 2 = Fyxa model |
| 11 | 5 | reserved | 0 |

The plan must be exactly `16 + 16 × step count` bytes (at most 272).

### Step (16 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | operation code (the stable `RepairOp` code) |
| 2 | 2 | reserved, 0 |
| 4 | 4 | target |
| 8 | 4 | extra |
| 12 | 4 | reserved, 0 |

### Operations

| Code | Operation | Level | Target | Extra |
|---|---|---|---|---|
| 1 | Start the previous slot | Automatic | slot: 0 = A, 1 = B | 0 |
| 2 | Roll back the failing update | Automatic | 0 | 0 |
| 3 | Rebuild a cache | Automatic | cache id, not 0 | 0 |
| 4 | Restore a system settings file | Confirm | settings file id, not 0 | 0 |
| 5 | Revert a driver | Confirm | driver package id, not 0 | version to go back to, not 0 |
| 6 | Turn off a failing service | Confirm | service id, not 0 | 0 |
| 7 | Repair file system records | Protected | volume id, not 0 | 0 |
| 8 | Roll back to a recovery point | Protected | recovery point id, not 0 | 0 |
| 9 to 14 | Format, repartition, delete user files, reinstall, Secure Boot keys, firmware | Never | refused | refused |

Any other code is refused. Codes are never reused.

## Plan rules

A plan is refused whole, and nothing runs, if any of these fail:

- Size, magic, version, header size, step count and source are as above.
- No reserved byte is set.
- Every operation is allowed (codes 1 to 8) and its target and extra are
  valid for it.
- No step repeats the same operation on the same target. Two versions of one
  driver count as the same target.
- At most one step changes which system starts next (codes 1, 2 and 8), and
  it is the last step. The executor restarts after it, so nothing may come
  after it.

Then the executor calls `check_targets` with its inventory, and
`sentinel_findings::check_plan` with Sentinel's findings: every step must be
backed by a finding ([SENTINEL_FINDINGS.md](SENTINEL_FINDINGS.md)). Each target must
exist and fit its kind: a slot that holds a working system, a cache Sentinel
knows how to rebuild, a settings file with a checked copy, a driver version
with a checked copy, a service that startup does not need, a known volume, or
a known recovery point. One unknown target refuses the whole plan.

A decoded plan always encodes back to the same bytes, so a plan has exactly
one meaning.

## Choices made (and why)

- **Binary, not text.** Text would need a parser for names and quoting, which
  is where injected instructions hide. Fixed fields have nothing to inject
  into.
- **Number targets resolved by the executor.** The model never names a file.
  If it guesses an id that does not exist, the plan is refused.
- **Never-level operations have no step type.** They are refused while
  decoding, and again by `check_step`, so two separate checks would both have
  to fail.
- **Boot change last and alone.** Starting another slot or rolling back
  restarts the machine, so steps after it would never run, and two of them
  would contradict each other.
- **Levels come from `fyxa_grants.rs`,** which follows SECURITY_DESIGN §6.2.
  Restoring a settings file, reverting a driver and turning off a service ask
  the owner first, which is stricter than fyxa-sentinel.md §7.

## Still to do

- ~~The repair journal record and what to do after a power cut~~: done,
  see [REPAIR_JOURNAL.md](REPAIR_JOURNAL.md).
- The executor itself. It needs the recovery runtime and Storage's protected
  area ([STORAGE_NEEDS.md](STORAGE_NEEDS.md)).
