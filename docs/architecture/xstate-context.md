# Per-task x87 and SSE state

## Implemented baseline

The cooperative x86-64 context now owns a 512-byte, 16-byte-aligned FXSAVE
area. Every context switch performs `FXSAVE64` for the outgoing context and
`FXRSTOR64` for the incoming context before resuming its instruction stream.
This preserves the legacy x87, MMX, MXCSR, and XMM register state across task
switches, including switches to and from the bootstrap context.

New task contexts start with a deterministic architectural baseline:
- x87 control word: `0x037F`
- MXCSR: `0x1F80`
- MXCSR mask: `0xFFBF`
- Remaining saved register state: zero, with the x87 register stack empty

The context structure and embedded save area are both 16-byte aligned. The
assembly offsets and total structure size are compile-time asserted in
`task_context.c`.

## CPU prerequisites

The x86-64 entry path checks CPUID leaf 1 for FXSR and SSE support before
enabling this path. It then:
- Sets CR0.MP and CR0.NE.
- Clears CR0.EM and CR0.TS.
- Sets CR4.OSFXSR and CR4.OSXMMEXCPT.

If the required CPUID features are absent, boot halts with a diagnostic rather
than executing FXSAVE/FXRSTOR on unsupported hardware.

The kernel is still compiled with `-mno-sse -mno-mmx`; the kernel does not
implicitly use these registers in ordinary C code. The explicit assembly
context-switch path owns the save/restore operations.

## Deliberate limits

This is the legacy FXSAVE baseline, not full XSAVE management. It preserves
x87/MMX/SSE state, but does not preserve AVX YMM upper halves, AVX-512 state,
or later XSAVE-managed components. The CPUID XSAVE capability parser added
separately is not yet used to enable CR4.OSXSAVE or write XCR0.

Before user mode or AVX-capable user applications are enabled, the kernel
must add a validated XSAVE policy, calculate the enabled state size from
CPUID leaf 0xD, allocate correctly aligned per-task areas, initialize each
enabled component, and use XSAVE/XRSTOR with a task-specific XCR0 policy.
Unsupported components must remain disabled. Interrupt and exception paths
must also avoid corrupting a task's extended state.

This change does not enable ring-3 execution, syscall entry, timer preemption,
or SMP scheduling.
