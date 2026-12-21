# Sentinel findings

A finding is what Fyxa Sentinel recovery found: which problem area, which part
of the system, how sure it is, and the evidence behind it. Findings are what
the owner sees on the recovery screen, and what every repair must rest on.

Code: `rust/kernel/src/sentinel_findings.rs`. Tests: `cargo test -p
starstruck-kernel --lib sentinel_findings` (runs in the `rust-kernel` CI
check).

Rules this follows: [fyxa-sentinel.md](../architecture/fyxa-sentinel.md)
section 6 ("A model-generated explanation is not evidence by itself") and
[SECURITY_DESIGN.md](SECURITY_DESIGN.md) section 6.

## In short

- **Confidence is earned.** How sure a finding may say it is depends only on
  its evidence. The local model's opinion is shown to the owner but never
  counts.
- **No repair without a finding.** Every step of a repair plan
  ([REPAIR_PLAN.md](REPAIR_PLAN.md)) must be backed by a finding about the
  same part of the system, in an area that step can fix, and sure enough for
  the step's level. One unbacked step refuses the whole plan.
- **Hardware problems get reported, not "repaired".** Storage health and
  memory findings can't back any software fix.

## Evidence

Each piece of evidence is a source plus a reference number (a journal entry,
a record's sequence number, a log position). No text.

| Source | Strength |
|---|---|
| Signature or signed-manifest hash check failed | Proof |
| Boot-state or A/B slot record shows failed starts | Proof |
| File system refused to mount or failed its own check | Proof |
| Kernel crash record | Signal |
| Driver load failure report | Signal |
| Service start failure report | Signal |
| Recent change in update or package history | Signal |
| Storage device health data | Signal |
| Memory test or platform memory error | Signal |
| The local model | Opinion (never counts) |

## Confidence

Only different sources count: three service reports are still one signal.

| Confidence | Needs |
|---|---|
| Possible | anything, including the model alone |
| Likely | one proof, or two different signals |
| Confirmed | one proof plus one more different source |

A finding that claims more than its evidence allows is refused.

## What each repair needs

| Step level | Needs a finding that is at least |
|---|---|
| Automatic (runs without asking) | Confirmed |
| Confirm (owner says yes on the recovery screen) | Likely |
| Protected (owner yes, verified backup, password) | Confirmed |
| Never | can't be backed by anything |

And the finding must match the step:

| Step | Problem areas it can fix |
|---|---|
| Start the previous slot | boot image, repeated failed starts, kernel crash, failed update, system file mismatch |
| Roll back the failing update | failed update, repeated failed starts, kernel crash, boot image |
| Rebuild a cache | damaged cache |
| Restore a system settings file | system settings, system file mismatch |
| Revert a driver | driver |
| Turn off a failing service | service |
| Repair file system records | file system |
| Roll back to a recovery point | boot image, repeated failed starts, kernel crash, file system, system file mismatch |

The finding's target (for example service 9, or slot B) must be the step's
target too.

## Choices made (and why)

- **The model never counts.** It reads logs and file names that an attacker
  could have written, so its opinion can explain but can't prove.
- **Different sources, not more of the same.** Ten copies of one log line
  are one signal; a crash record agreeing with a boot record is two.
- **Automatic steps need Confirmed.** Nobody is asked, so the ground must be
  solid. Confirm steps can act on Likely, because the owner sees the finding
  and decides.
- **Hardware findings back no fix.** Software can't repair failing storage or
  memory, and pretending to could make things worse. Sentinel says so plainly
  instead.

## Still to do

- The diagnostics that produce findings (reading boot records, crash
  records, logs). They need the recovery runtime and Storage.
- Showing findings on the recovery screen (Desktop).
