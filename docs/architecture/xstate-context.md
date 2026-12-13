# Per-task extended processor state

## Runtime policy

The x86-64 entry path calls `starstruck_x64_xstate_initialize` before
constructing any task context. It verifies FXSR and SSE, configures CR0/CR4,
and selects one of two modes:

- **XSAVE:** when CPUID advertises XSAVE and x87/SSE state support, the kernel
  enables CR4.OSXSAVE and sets XCR0 to x87+SSE. AVX is added only when CPUID
  advertises AVX and the AVX state component is present with a bounded layout.
- **FXSAVE fallback:** when XSAVE is unavailable or its reported area cannot
  fit the kernel's fixed per-task state buffer, the kernel retains legacy
  x87/SSE save and restore.

The kernel does not enable AVX-512 or any other extended component. The XCR0
policy is deliberately limited to bits 0, 1, and optionally 2.

## Per-task state

Each task context owns a 4096-byte, 64-byte-aligned state area. The context
switch assembly saves the outgoing state with `XSAVE64` and restores the
incoming state with `XRSTOR64` using the single validated XCR0 mask. On CPUs
without XSAVE, it uses `FXSAVE64` and `FXRSTOR64`.

New XSAVE contexts start with a zeroed XSAVE header and state area. XRSTOR
therefore initializes absent components to their architectural initial state.
The FXSAVE fallback explicitly seeds the x87 control word and MXCSR defaults.
The context structure's assembly offsets, size, and alignment are compile-time
asserted.

The host context test exercises XMM isolation on the fallback path and, when
the host OS has enabled AVX in XCR0, tests the full YMM register across task
switches. The UEFI boot smoke path also creates and switches kernel tasks after
the runtime processor-state policy is initialized.

## Safety boundaries

- All kernel C is compiled with `-mno-sse -mno-mmx -mno-80387`; interrupt and
  exception handlers therefore remain GPR-only and cannot implicitly touch
  x87, MMX, or SIMD state. Context-switch assembly owns task extended-state
  save and restore.
- The fixed area is bounded at 4096 bytes. The selected XCR0 mask and CPUID
  enabled-area size are validated before task contexts can be created.
- Only one bootstrap CPU initializes the policy. SMP requires per-CPU feature
  validation and compatible XCR0 configuration before it can be enabled.
- Interrupt/exception handlers must remain GPR-only. If a future handler needs
  FP/SIMD, add explicit interrupt-context save/restore and a nested-event policy
  before enabling it.
- This does not enable ring-3 execution, syscalls, timer preemption, or SMP.
