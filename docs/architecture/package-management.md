# Native Package Management Architecture

## Decision

Build a small native package manager for StarstruckOS, using the familiar command model of pacman rather than porting DNF or depending on RPM. The planned command-line tool is `spm` (Starstruck Package Manager).

DNF is designed around RPM and a comparatively large dependency and repository ecosystem. Pacman's compact repository-oriented workflow is a better user-facing model for a new OS. StarstruckOS should nevertheless own its package format, metadata, trust model, and installation transaction instead of claiming compatibility with Arch Linux packages.

This is an architectural decision, not an implemented package installer.

## User experience

The planned CLI should provide a small, predictable command set:

- `spm search <query>` — search configured repositories.
- `spm info <package>` — show version, publisher, dependencies, permissions, and installed size.
- `spm install <package>` — resolve, verify, and install a package through the privileged broker.
- `spm remove <package>` — remove package-owned files after ownership and shared-file checks.
- `spm update` — refresh signed repository metadata.
- `spm upgrade` — calculate and apply a system update transaction.
- `spm list` — list installed packages.
- `spm verify <package>` — verify installed files against the package manifest.
- `spm history` and `spm rollback <transaction>` — inspect and revert supported transactions.

The App Store is a graphical frontend to this same package service. It must not maintain a separate installation mechanism or bypass the broker.

## Package and repository model

- Use a Starstruck-owned archive format with a versioned, machine-readable manifest. Do not reuse an existing format until compatibility and security requirements are deliberately specified.
- Record package name, version, architecture, ABI requirements, publisher, license, dependencies, conflicts, provided capabilities, file list, file modes, and cryptographic hashes.
- Use a compressed archive such as zstd only after the decompression implementation is bounded and fuzz-tested.
- Sign repository metadata and package manifests with Ed25519 using a maintained cryptographic implementation. Verify signatures and content hashes before extraction.
- Pin trusted repository keys in protected system configuration. Key rotation must support overlap and revocation; an unsigned mirror or transport connection is never a trust root.
- Repository metadata must include freshness information and support rollback/freeze detection. HTTPS is useful transport security but does not replace signatures.
- Keep package names and versions deterministic. Reject duplicate paths, traversal, absolute paths, device nodes, unexpected hard links, and writes outside the installation root.

## Installation safety

- Package installation and removal run as typed operations through the privileged broker, not by running package-provided scripts as root.
- The initial package format must not support arbitrary pre-install, post-install, or removal scripts. Required setup is expressed as declarative service, user, cache, and configuration actions handled by trusted OS code.
- Resolve dependencies and conflicts before changing the system. Show the complete transaction and disk-space estimate to the user.
- Stage downloads and extraction in a temporary location; verify all content before activation.
- Apply changes transactionally using an atomic deployment or filesystem snapshot mechanism. Preserve the last known-good bootable system and provide rollback after interrupted updates.
- Track exact file ownership and configuration-file changes. Never overwrite a user-modified configuration silently.
- Do not allow ordinary packages to replace the bootloader, kernel, privileged broker, trust roots, or recovery environment. Those components use a separate signed base-system update path.
- Package installation requires explicit user approval. Automatic updates, if added, must have separate opt-in and scheduling controls.

## Application isolation

- Packages do not receive ambient access to user files, devices, credentials, or the network.
- Applications declare permissions and run under unprivileged identities with capability-scoped access.
- A package signature proves publisher/integrity, not that an application is safe. Permissions, sandboxing, and review remain necessary.
- The App Store must show publisher identity, signature status, requested permissions, package size, version, and update source before installation.

## Rollout dependencies

A production package manager depends on capabilities that are not yet present:

1. Persistent, crash-consistent storage and a filesystem with safe ownership and mode semantics.
2. User mode, process isolation, syscall enforcement, and authenticated local IPC.
3. A privileged broker and typed package-install authorization.
4. A network stack and secure repository transport.
5. Maintained cryptographic primitives, trusted key provisioning, and signed metadata verification.
6. Atomic system deployment or snapshots, boot health confirmation, and rollback.
7. A userland executable format, ABI policy, and application sandbox.

Implementing a package command before these foundations would create a misleading interface without a secure installation path.

## Initial implementation milestones

- **SPM-1:** Define and test package-manifest parsing, version comparison, dependency graph resolution, and path validation using host-side tests only.
- **SPM-2:** Add signature verification and repository metadata freshness checks using a maintained crypto library.
- **SPM-3:** Add a read-only package catalog and connect it to the App Store.
- **SPM-4:** Add verified downloads and staged extraction to disposable test volumes.
- **SPM-5:** Integrate transactional installation/removal with the privileged broker and rollback-capable persistent storage.
- **SPM-6:** Enable third-party application execution only after sandbox and permission enforcement are available.

## Acceptance criteria

No package may be installed unless repository metadata and package content are authenticated, all paths and dependencies are validated, the user approves the transaction, and the privileged broker authorizes it. Failed or interrupted transactions must leave the last known-good system bootable.
