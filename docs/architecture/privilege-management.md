# Privilege and Administrative Access Architecture

## Objective

StarstruckOS must support ordinary accounts, administrative elevation, and tightly scoped privileged operations without making the desktop or applications run as root. Privilege separation is a security boundary, not a cosmetic confirmation dialog.

The kernel now has ring-3 entry, private address-space/process groundwork, per-process handle tables and bounded channel IPC with a two-program QEMU smoke test. It does not yet implement a complete credentials/UID model, persistent accounts, authenticated IPC, a default-deny privileged broker or a functional `sudo` client. This document defines the target architecture, not a claim that administrative elevation is currently usable.

## Account and identity model

- Use numeric user IDs (UIDs) and group IDs (GIDs); reserve UID 0 for the system administrator.
- Create a non-root account during first-run setup. The desktop, terminal, browser, and ordinary applications run under that account.
- Disable direct interactive root login by default. Administrative access is obtained through an explicit elevation request.
- Use named groups for coarse membership (for example, `wheel` or `admin`), but never treat group membership alone as permission to perform every privileged operation.
- Keep system accounts non-interactive and give services dedicated identities with only the access they require.
- Store account and group databases in protected system storage. Changes require an authenticated privileged service.

## Elevation model

Provide a familiar `sudo` command backed by a small privileged broker. The command-line client is unprivileged; it sends a structured request to the broker over authenticated local IPC. The broker validates the caller's identity, policy, requested operation, and arguments before executing a narrowly defined operation.

The broker must:

- Authenticate the invoking user before elevation. The default policy requires the user's password; no-password elevation is disabled by default.
- Verify the caller's UID and session identity using kernel-provided credentials, never caller-supplied UID fields.
- Match exact command identities and validated argument schemas. Do not authorize arbitrary shell strings, substring matches, or wildcard command paths.
- Sanitize the environment, reset privileged working directories, close unintended file descriptors, and avoid inheriting unsafe loader or shell variables.
- Use a short-lived authentication timestamp (target: five minutes), scoped to the same user and session, with explicit invalidation and no cross-user reuse.
- Rate-limit failed authentication and avoid revealing whether a username or password was correct.
- Record successful and denied administrative actions in a protected local audit log. Never log passwords, authentication tokens, or secret command arguments.
- Return structured exit status and error information to the client; do not pass untrusted text to a root shell.

## Policy and capabilities

- Default-deny all privileged operations.
- Use typed capabilities for specific actions such as installing signed packages, managing system services, changing network configuration, or updating boot entries.
- Separate authorization to install packages from authorization to load kernel modules, alter boot policy, manage users, or change security settings.
- Require re-authentication for high-impact operations such as changing account credentials, modifying privilege policy, disabling security controls, or replacing boot components.
- Provide a clear confirmation summary for destructive or system-wide changes, including affected paths and rollback availability.
- Keep policy files owned by UID 0 and writable only by the privileged policy-management path. Reject symlinks and unsafe path traversal while loading policy.
- Do not provide a general `NOPASSWD` rule in the initial release. If delegated automation is introduced later, it must use narrow operation capabilities rather than blanket passwordless shell access.

## Credential handling

- Never store plaintext passwords or reversible password material.
- Use a maintained password-hashing implementation with per-account salts and a memory-hard password hashing scheme (Argon2id is the preferred target); do not implement cryptography in-house.
- Keep authentication secrets out of process arguments, environment variables, crash dumps, and routine logs.
- Support password change, account lockout recovery, and revocation through a separate authenticated account-management workflow.
- Hardware-backed authentication may be added as an optional second factor, not a mandatory boot dependency.

## Implementation order

1. Establish x86-64 user-mode transitions, per-process address spaces, syscall validation, and kernel-enforced identity.
2. Implement process credentials and protected account/group storage.
3. Add authenticated local IPC and a minimal privileged broker.
4. Implement the `sudo` client, strict policy evaluation, password verification, rate limits, and audit logging.
5. Add typed privileged operations one subsystem at a time. Package installation is one operation family, not a blanket root shell.
6. Add adversarial tests for spoofed identities, malformed IPC, environment injection, path traversal, symlink races, replayed authentication, and policy bypass.

## Non-goals

- No root desktop session.
- No arbitrary command execution through a shell string.
- No blanket administrative rights merely because a user belongs to an administrator group.
- No implementation of cryptographic primitives or password hashing from scratch.
- No claim that sudo works until the kernel identity boundary, broker, authentication, policy, and IPC tests are all in place.

## Acceptance criteria

The feature is ready for general use only when unprivileged processes cannot forge identity, bypass broker policy, or access privileged IPC; every privileged operation is default-deny and independently authorized; authentication is rate-limited; audit records are protected; and security tests run under the emulator.
