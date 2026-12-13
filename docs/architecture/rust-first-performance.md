# Rust-first implementation and low-memory performance policy

## Decision

Rust is the default implementation language for new StarstruckOS kernel subsystems, system services, privileged brokers, native utilities, package-management components, and desktop applications.

The objective is not to maximize the percentage of Rust for its own sake. The objective is a small, predictable, memory-efficient system with strong safety properties and performance that can be demonstrated through repeatable measurements.

Rust is not inherently faster than C or C++. Optimized Rust and optimized C can produce comparable machine code. The deciding factors are algorithms, data layout, allocation behavior, synchronization, compiler output, and workload. Rust is selected as the primary language because it combines low-level control and zero-cost abstractions with compile-time memory-safety guarantees.

## Language boundaries

| Component | Default |
|---|---|
| Kernel subsystems and kernel-side policy | Rust, `no_std` |
| Physical/virtual memory management, scheduler, process model | Rust, `no_std` |
| Syscall validation and privileged-operation broker | Rust, `no_std` in kernel; Rust user-space client/service |
| Native package manager (`spm`) and system utilities | Rust |
| Desktop shell, compositor support, and native applications | Rust |
| UEFI boot application | Rust where the firmware ABI and toolchain permit; retain a small C/EFI shim during migration if necessary |
| CPU entry, interrupt stubs, context switching, port I/O and other exact instruction sequences | Small x86-64 assembly routines with documented Rust interfaces |
| Existing C implementation | Keep working code until a tested Rust replacement is ready; C is a compatibility boundary, not the default for new subsystems |

Do not rewrite stable code merely to change its language. Migrate one subsystem at a time, preserve its externally visible ABI, and run the same regression tests against the replacement. Keep C only where a mature firmware interface, external library, or hardware ABI makes it the lower-risk option. Avoid broad C/Rust FFI surfaces; keep each boundary small, typed, and documented.

## Rust kernel constraints

- Kernel crates use `#![no_std]` and do not depend on an operating-system host runtime.
- Avoid heap allocation during early boot. Use bounded buffers and explicit ownership until the kernel heap is initialized.
- Introduce `alloc` only after a validated allocator exists; document allocation failure behavior for every kernel path.
- Use `panic = "abort"` for kernel targets. Kernel panic handling must be deterministic and must not unwind through interrupt or assembly frames.
- Keep unsafe Rust limited to narrow hardware, page-table, DMA, interrupt, and FFI modules. Every unsafe block must document its invariants.
- Do not use third-party crates in ring 0 without reviewing their dependency tree, allocation behavior, panic behavior, licensing, and maintenance status.
- Do not permit floating-point or SIMD use in interrupt context unless the entry path explicitly preserves the relevant processor state.
- Keep interrupt handlers bounded and defer noncritical work to schedulable context.
- Use explicit integer widths, checked arithmetic for untrusted sizes and addresses, and typed wrappers for physical addresses, virtual addresses, frame counts, and permissions.
- Keep architecture-specific assembly small, audited, and covered by host-side contract tests where possible.

## Migration sequence

1. **Toolchain foundation:** add a pinned Rust toolchain, target configuration, formatting/lint checks, and a minimal freestanding build that does not alter the current boot path.
2. **Leaf components:** port isolated pure logic and bounded parsers first. Compare output and error behavior against existing C tests.
3. **Boot and hardware interfaces:** introduce narrow Rust interfaces around UEFI services, boot information, CPU feature detection, and architecture assembly. Keep a known-good C shim until the Rust path is independently boot-tested.
4. **Kernel services:** migrate drivers and low-level subsystems in dependency order, beginning with components that have explicit ownership and test seams.
5. **Core memory and execution:** migrate allocators, address-space management, task/process lifecycle, and syscall validation only with invariant-focused tests and QEMU/OVMF coverage.
6. **User space:** implement the native service and application runtime in Rust. Keep the syscall ABI language-neutral so applications are not forced to use Rust.
7. **Retirement:** remove a C implementation only after the Rust replacement passes equivalent tests, boot smoke tests, and failure-path checks on the supported configurations.

Do not attempt a one-shot rewrite of the kernel. A mixed-language transition is expected and acceptable.

## Compiler and code-generation policy

- Pin the Rust toolchain and target specification so CI and local builds are reproducible.
- Use a generic x86-64 baseline for portable binaries. Gate newer instruction sets behind runtime CPU feature detection and tested fallback implementations.
- Do not use `target-cpu=native` for distributable system binaries.
- Compare optimized build profiles on real workloads. Measure `opt-level=2`, `opt-level=3`, size-oriented builds, thin/full LTO, and codegen-unit settings rather than assuming one configuration wins everywhere.
- Use release panic-abort behavior for kernel artifacts. Keep overflow checks enabled in development and in security-sensitive code unless a measured, reviewed proof justifies a narrower exception.
- Inspect assembly and binary size for measured hot paths. Do not hand-optimize code based only on source-level intuition.
- Keep debug symbols available in separate artifacts and retain symbols for crash diagnostics.
- Require correctness, latency, memory, and binary-size measurements before accepting a performance optimization.

## Memory-efficiency targets

These are engineering targets for the base operating system, not measured claims or guarantees for every workload.

| Configuration | Initial target |
|---|---:|
| Minimal booted kernel and essential services | under 128 MiB resident |
| Idle desktop session, basic shell and compositor | under 512 MiB resident |
| Comfortable supported desktop baseline | 4 GiB system RAM |
| Recommended desktop configuration | 8 GiB system RAM |

Measure resident memory after boot stabilization, with the same display resolution, drivers, services, and test workload. Report kernel memory, user-space resident memory, graphics allocations, file cache, and reclaimable cache separately. Do not disguise memory use by excluding the compositor, drivers, or required services.

Design rules:

- Start optional services on demand; do not keep unused services resident.
- No mandatory cloud connection, telemetry daemon, AI model, indexing service, or advertising component.
- Fyxa must be optional, resource-limited, and unable to starve input, graphics, storage, or core system work.
- Use demand paging, reclaimable caches, bounded queues, and explicit memory budgets.
- Avoid duplicate copies of file, image, and graphics data. Use zero-copy or shared buffers only where ownership and isolation remain clear.
- Prefer compact data structures and avoid per-object heap allocation in hot paths.
- Support reduced-effects desktop operation under memory pressure without making the system unusable.
- Expose memory pressure and service usage in system diagnostics; do not silently kill user work to preserve a benchmark score.

Four gigabytes should be a practical target for the full base desktop, and eight gigabytes should provide a comfortable general-purpose baseline. More than eight gigabytes is not universally overkill: browsers, games, development tools, virtual machines, creative applications, and local AI can use substantially more. The claim should be that StarstruckOS does not require large amounts of RAM for its own core operation, not that users never benefit from additional memory.

## Performance and public claims

The project may describe its goal as a **Rust-first, lightweight, performance-focused operating system** while it is under development. It must not claim to be the fastest operating system until reproducible independent benchmarks support that statement.

Publish test conditions and results for:
- cold boot and time to interactive desktop;
- idle and loaded resident memory;
- input-to-response latency and frame pacing;
- scheduler wake latency and context-switch cost;
- syscall and IPC latency;
- storage throughput and tail latency;
- CPU utilization, power consumption, and thermal behavior.

Compare against named operating systems on equivalent hardware, with equivalent drivers, display settings, and workloads. Publish median and tail distributions across repeated runs. Include test scripts, build identifiers, compiler versions, and raw results. Do not select only favorable workloads or omit services needed for ordinary use.

## Acceptance rule

Correctness and security come first. A Rust migration is accepted only when it preserves behavior, improves or maintains the measured performance envelope, and does not increase memory use without a justified tradeoff. The language choice is a means to a fast, responsive, dependable system—not a substitute for measurement.
