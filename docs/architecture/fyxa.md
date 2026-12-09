# Fyxa integration plan

Fyxa is planned as a native StarstruckOS assistant. It is not part of the normal bootloader or kernel and must not run with unrestricted kernel privileges. The separate emergency integration is documented in [Fyxa Sentinel](fyxa-sentinel.md): Sentinel runs in an independently booted recovery environment, not inside a failed kernel.

## Intended architecture

- **Fyxa client:** desktop panel, launcher, and conversational interface.
- **Fyxa service:** user-space process that coordinates model inference and OS integrations.
- **Inference backend:** initially an optional local Ollama-compatible endpoint; remote providers may be added behind the same interface.
- **OS capability broker:** a system service that exposes a small set of typed operations after checking user permissions.
- **Audit and consent layer:** visible approvals for sensitive actions, with a history of actions requested and executed.

## Security requirements

1. Never place model inference, prompt parsing, or AI policy logic in the kernel.
2. Fyxa must not receive ambient root or administrator access.
3. File access must be scoped and permissioned.
4. Destructive actions require explicit user confirmation.
5. Network access and external model providers must be configurable.
6. The OS must remain fully usable when Fyxa is stopped, unavailable, or unconfigured.
7. Tool calls must be validated by the OS service; model output is untrusted input.
8. Keep a user-visible audit trail for privileged operations.

## Integration sequence

Fyxa integration begins only after StarstruckOS has user-space processes, IPC, a permission model, storage, and networking. Before that point, the project should define interfaces and threat models, not bolt AI code into the kernel.
