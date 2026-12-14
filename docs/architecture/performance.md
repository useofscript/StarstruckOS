# StarstruckOS performance engineering policy

## Objective

StarstruckOS is performance-first. The objective is to extract the highest sustainable performance from supported hardware while preserving correctness, reliability, security, and predictable latency. "110%" is a design ambition, not a claim that software can exceed physical hardware limits.

Performance is an architectural constraint from the beginning. It is not permission to trade correctness for fragile micro-optimizations.

## Platform direction

The current 32-bit BIOS loader is a bootstrap experiment, not the final platform target.

- Target x86-64 long mode as the primary architecture.
- Support UEFI boot as the primary modern boot path; retain legacy BIOS only as a development/compatibility path where practical.
- Design for multicore CPUs, modern cache hierarchies, hardware virtualization, NVMe storage, and modern graphics hardware.
- Keep hardware-specific optimizations behind detected CPU feature flags and tested fallbacks.
- Do not assume one machine's CPU features or clock speed are available on every supported system.

## Kernel principles

- Keep the privileged kernel small; avoid unnecessary layers, allocations, copies, and mode transitions.
- Use explicit, stable interfaces between kernel subsystems.
- Prefer efficient data structures, cache locality, per-CPU state, and low-contention synchronization.
- Avoid global locks on hot paths. Use lock-free or wait-free algorithms only when their correctness and measured benefit justify their complexity.
- Minimize interrupt-disabled regions and interrupt handling work.
- Use interrupt moderation, batching, and deferred work where they reduce total overhead without harming latency.
- Keep fast paths simple and predictable; move rare/error paths out of hot code.
- Never put Fyxa inference, prompt processing, or general policy logic in ring 0.

## Compiler and build policy

- Start with optimized, freestanding builds and strict warnings.
- Benchmark `-O2`, `-O3`, link-time optimization, and profile-guided optimization on representative workloads; do not assume one flag set is universally fastest.
- Use CPU-specific code generation only for explicitly selected hardware targets. Keep a safe baseline and runtime feature dispatch where binaries must be portable.
- Inspect generated assembly for critical routines when measurements justify it.
- Use sanitizers, static analysis, assertions, and debug builds during development. Release performance must not eliminate required safety checks.
- Keep reproducible build settings and record compiler/toolchain versions for benchmark comparisons.

## Memory and scheduling

- Implement physical page allocation, virtual memory, and a kernel heap only after a usable memory map and exception handling exist.
- Design allocators for low fragmentation, locality, and low contention; benchmark per-CPU caches against simpler allocators.
- Use huge pages when alignment, workload, and fragmentation tradeoffs make them beneficial.
- Build a multicore scheduler with per-CPU run queues and affinity support. Measure throughput and tail latency, not just average context-switch time.
- Avoid busy waiting for general-purpose synchronization. Use adaptive spinning only for short, measured critical sections.
- Treat power management and thermal throttling as performance constraints, not afterthoughts.

## I/O and services

- Prefer asynchronous, batched I/O and minimize unnecessary data copies.
- Design storage paths for NVMe queue depth, parallelism, caching, and durable-write semantics.
- Design networking around efficient packet paths, batching, and zero-copy where safe and practical.
- Keep the base service set small. Services should start on demand where possible, sleep efficiently when idle, and avoid polling loops.
- Use a consistent IPC design with low overhead, explicit ownership, bounded queues, and backpressure.
- Keep optional services isolated so their failure or load cannot destabilize the kernel.

## Graphics and applications

- Use hardware-accelerated graphics and GPU-backed compositing rather than software rendering for normal desktop workloads.
- Avoid redundant frame copies and synchronization. Measure input-to-photon latency, frame pacing, and GPU utilization.
- Keep the compositor and shell separate from the kernel.
- Native applications should use a documented system ABI and efficient runtime libraries. Avoid mandatory heavyweight compatibility layers in the core experience.

## Fyxa performance and isolation

- Fyxa is a user-space service, never a kernel subsystem.
- Keep the OS responsive when Fyxa is idle, stopped, downloading a model, or running inference.
- Support local inference through an adapter interface, with optional GPU acceleration and CPU fallback.
- Use asynchronous IPC, streaming responses, bounded resource budgets, cancellation, and backpressure.
- Apply CPU, memory, GPU, storage, and network limits so AI workloads cannot starve interactive system work.
- Do not make a large model or remote service a boot dependency. Core OS functions must work without Fyxa.

## Measurement gates

The first enforced gate is the low-end performance budget (`make test-perf-budget`, see `performance-budget.md`): idle RAM and boot time on a Celeron-class QEMU machine, checked in CI.

Every performance-sensitive subsystem needs a reproducible benchmark before optimization and after changes. Track at least:

| Area | Measurements |
|---|---|
| Boot | Firmware-to-kernel and kernel-to-shell time |
| Scheduling | Context-switch cost, wake latency, throughput, p50/p95/p99 latency |
| System calls and IPC | Round-trip latency, throughput, queue saturation |
| Memory | Allocation/free latency, page-fault cost, fragmentation, bandwidth |
| Storage | Sequential and random throughput, IOPS, tail latency, fsync durability |
| Networking | Throughput, packet rate, CPU cost per packet, latency under load |
| Graphics | Frame time, dropped frames, input-to-photon latency |
| Services | Idle CPU use, wakeups, resident memory, startup time |
| Fyxa | Time to first token, tokens/second, GPU memory, impact on foreground workloads |

- Record hardware, firmware, compiler, build flags, workload, and test conditions.
- Compare against a defined baseline and relevant reference systems.
- Use repeated runs and report distributions; do not rely on a single best result.
- Reject optimizations that cause correctness regressions, security weaknesses, instability, or unacceptable power/thermal behavior.
- Require a measurable improvement for added hot-path complexity. Revert changes that do not produce a repeatable benefit.

## Development rule

Correctness first, measurement second, optimization third, regression testing always. No claim that StarstruckOS is "fastest" should be made without published, reproducible benchmark evidence against clearly named systems and equivalent hardware.
