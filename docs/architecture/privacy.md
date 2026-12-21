# StarstruckOS Privacy Architecture

## Objective

StarstruckOS is privacy-first by default. The operating system must remain useful without an account, cloud service, remote AI model, advertising identifier, or telemetry endpoint. Local operation is the baseline; network-connected features are explicit additions.

Privacy is an architectural property, not a marketing setting.

## Default guarantees

- No mandatory account, sign-in, cloud backup, or online activation.
- No advertising identifiers, cross-app tracking, or behavioral profiling.
- No analytics or diagnostic uploads by default.
- No remote AI inference by default. Fyxa must support local inference and must remain optional.
- No user content, prompts, files, or model interactions used for training unless the user separately opts in with clear, revocable consent.
- No hidden background network services. Every network-capable system component must have a documented purpose and visible control.
- Core boot, login, file access, settings, and recovery functions must work offline.
- No silent collection of hardware inventory beyond what is required for local device operation.

## Data minimization and ownership

- Collect only the information required for a requested feature.
- Prefer transient processing over persistent logs.
- Keep diagnostic history local, off until the owner turns it on, and provide retention controls. No privacy setting defaults to on (checked by `make test-setup-defaults`).
- Clearly identify what data is stored, where it is stored, and which component can access it.
- Give users practical export and deletion controls for application and OS data.
- Do not expose file contents, process command lines, credentials, private keys, or personal identifiers in routine diagnostic logs.
- Separate security audit records from optional performance telemetry.

## Local AI and Fyxa

- Fyxa should run locally whenever supported and must not require an external provider.
- Model downloads and updates require user awareness; verify signatures and hashes before activation.
- Prompts, conversation history, retrieved files, and generated outputs remain local unless a user explicitly invokes a network feature.
- Fyxa's system optimization service receives only the hardware and performance measurements needed for the requested analysis.
- Provide a clear indicator when a task uses remote processing, and identify the provider and data categories before sending.
- Model training, feedback submission, and diagnostic sharing are separate opt-in actions.
- The OS must remain fully operable if Fyxa is disabled or removed.

## Permissions and isolation

- Applications receive no ambient access to the user's files, microphone, camera, location, contacts, or network.
- Use capability-based permissions with clear scopes, revocation, and audit history.
- Keep privileged services small and expose narrow, typed IPC interfaces.
- Isolate third-party applications and Fyxa from kernel memory and unrelated user data.
- Require explicit elevation for administrative actions; do not equate an AI recommendation with user authorization.
- Protect secrets with OS-managed credential storage and hardware-backed protection when available.

## Updates and supply chain

- Updates must be authenticated and integrity-checked before installation.
- Publish release provenance and reproducible-build goals.
- Do not silently install optional drivers, firmware, models, or third-party services.
- Security updates should explain scope and restart requirements; users retain control over non-emergency scheduling.
- Recovery images and trusted boot components must be independently verifiable.

## Network behavior

- Network access is disabled for components that do not need it.
- Provide a system-wide network activity view showing service, destination, purpose, and permission.
- DNS, update, time synchronization, and remote support must be separately identifiable.
- Do not silently fall back from local processing to cloud processing.
- Any remote support session requires explicit, time-limited authorization and a visible session indicator.

## Verification

Privacy claims must be testable. The project should add automated checks for unexpected network access, permission boundary violations, sensitive-data leakage in logs, and update-signature failures. Publish a data-flow inventory before declaring the OS privacy-preserving.

The initial implementation is not yet a certified privacy or security product. These requirements define the target architecture and must be verified subsystem by subsystem.
