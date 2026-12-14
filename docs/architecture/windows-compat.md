# Windows application compatibility

**Status:** design only, written 2026-12-14. Nothing in this document is
implemented. StarstruckOS cannot run any Windows `.exe` today.

## Goal

Let ordinary Windows programs (`.exe` files and the `.dll` files they ship
with) run on StarstruckOS as unprivileged applications, next to native
StarstruckOS applications, without a Windows installation and without
Microsoft's own system files.

The chosen direction is **native support built into StarstruckOS**: a Rust PE
loader plus StarstruckOS's own implementation of the Windows NT and Win32 APIs.
Running Wine on top of a Linux compatibility layer was considered and is kept
below as the alternative; it is not the plan.

This is one of the largest pieces of work in the whole project. Other projects
that reimplement the Windows API have spent decades on it. Expect StarstruckOS
to run a small number of simple programs for a long time before it runs
everyday applications or games.

## What a Windows program expects

A Windows program is a PE32+ (64-bit) or PE32 (32-bit) image. To run it, the OS
has to provide:

- **An image loader:** parse the DOS/PE headers, section table and data
  directories; map each section with the right permissions; apply base
  relocations when the preferred address is not available; resolve imports
  from other DLLs; run TLS callbacks and `DllMain` in the right order.
- **The system DLLs the program imports:** `ntdll.dll`, `kernel32.dll` /
  `kernelbase.dll`, the C runtime (`ucrtbase.dll`, older `msvcrt.dll`),
  `user32.dll`, `gdi32.dll`, `advapi32.dll`, `ws2_32.dll`, the Direct3D DLLs,
  and the `api-ms-win-*` "API set" names that map onto them. StarstruckOS must
  write its own versions; Microsoft's system DLLs cannot be redistributed.
  Runtime DLLs that Microsoft lets applications ship with themselves (for
  example the Visual C++ redistributable) are loaded from the application's
  folder like any other DLL.
- **Windows process and thread state:** a TEB (thread block) and PEB (process
  block) reached through the `GS` segment base on x86-64, a command line,
  environment, current directory and standard handles.
- **The Microsoft x64 calling convention:** arguments in RCX, RDX, R8, R9,
  32 bytes of caller-reserved shadow space, and XMM6–XMM15 preserved. This
  differs from the System V convention used elsewhere in the kernel build. The
  Rust implementations of exported functions must use `extern "system"` (or
  `"win64"`) so the boundary is correct.
- **Structured exception handling:** CPU faults (bad memory access, divide by
  zero) and software exceptions are delivered back to the program, which
  unwinds its stack with the table-based unwind data in its `.pdata`/`.xdata`
  sections. Today the kernel terminates a task that faults in ring 3
  (`user-mode-readiness.md`); Windows programs need the fault delivered to
  user mode instead, through a validated, bounded path.
- **NT object semantics:** handles to files, threads, events, mutexes,
  semaphores and other objects; waiting on one or many of them with timeouts;
  virtual memory that is first *reserved* and later *committed*; named
  objects; asynchronous procedure calls.
- **Windows file rules:** drive letters, `\` separators, case-insensitive
  names, UTF-16 strings, long file names, share modes and file locking.
- **A registry:** a persistent, transactional key/value store that many
  programs read at startup.
- **Windowing, input, graphics, audio and networking:** `user32` windows and
  message loops, GDI drawing, Direct3D, WASAPI/XAudio2 audio, and Winsock.

## Architecture

The Windows layer is a **personality that lives mostly in user space**, in the
spirit of Windows NT's own subsystems. The kernel gains general primitives that
native StarstruckOS programs can use too; it does not grow a second, Windows-
shaped system-call table.

```
  Windows .exe + its own DLLs                (unprivileged process)
        │ calls
  StarstruckOS ntdll / kernel32 / user32 …   (Rust, in the same process)
        │ native StarstruckOS system calls
  StarstruckOS kernel                        (processes, memory, handles, waits)
        │ IPC for shared state
  Windows subsystem service                  (unprivileged: registry, named
                                              objects, window ↔ desktop bridge)
```

### Relation to the existing system-call ABI

The current native ABI (`syscall-abi.md`) is a DPL3 `int 0x80` gate with three
calls (`exit`, `write`, `yield`). Windows programs do not call it directly. On
real Windows, programs call `ntdll.dll`, which enters the kernel with
`syscall` and Windows' own call numbers; those numbers change between Windows
builds, so ordinary programs never depend on them. StarstruckOS's `ntdll`
replacement therefore translates NT calls into native StarstruckOS system
calls. Programs that issue Windows system calls directly (mostly anti-cheat
and copy protection) are out of scope.

What the native ABI and kernel need to grow, all of which is also general P3
work:

- general process creation from an executable on persistent storage (P1, P3);
- multiple threads per process, each with its own saved `GS` base (the kernel
  does not save or restore a user `GS` base yet);
- reserve/commit/protect/free virtual memory calls, with W^X enforced by
  default and an explicit, audited opt-in for programs that generate code
  (just-in-time compilers);
- kernel handle tables, waitable objects and multi-object waits with timeouts;
- user-mode delivery of CPU faults for exception handling;
- file, directory and IPC calls with bounded, validated user copies.

## Stages

Each stage is several small PRs and keeps the rules in `docs/ROADMAP.md`:
Rust by default, host tests for every parser, QEMU-only integration tests, no
claims beyond what the tests show.

### W1 — PE parsing and validation (Rust, host tests)

A `no_std` PE32+/PE32 reader in `rust/kernel` (or a user-space crate once one
exists): headers, sections, data directories, imports, exports and forwarders,
base relocations, TLS directory, exception (`.pdata`) data. Every offset,
size and RVA is bounds-checked; overlapping or truncated structures are
rejected. Host tests use small programs built in CI with a MinGW-w64 cross
compiler or Rust's `x86_64-pc-windows-gnu` target, plus hand-made malformed
images.

This stage reads files only and touches no live kernel state, so it can be
done before the dependencies below are ready, like the FAT and ext2 readers.
It does not run anything.

### W2 — Console `.exe`

Load a 64-bit console program from the disposable QEMU disk into a fresh
process: map sections with their permissions, apply relocations, set up the
TEB/PEB and `GS` base, and resolve imports against a tiny built-in `ntdll` and
`kernel32` (`GetStdHandle`, `WriteFile`, `GetCommandLineW`, `ExitProcess`,
heap allocation). Exit criterion: a MinGW-built "hello" program prints through
the StarstruckOS terminal in the UEFI boot test and exits with its status code.

Needs: P1 file reads at boot, the P3 general process loader, per-thread `GS`
base.

### W3 — DLLs, imports and the C runtime

Load DLLs from the application folder and from the StarstruckOS system DLL
set; exports by name and ordinal, forwarders, API sets, delay-load imports,
`DllMain` and TLS callback ordering, `LoadLibrary`/`GetProcAddress`. Provide
enough of `ucrtbase`/`msvcrt` for ordinary C and C++ programs. Add structured
exception handling and stack unwinding.

### W4 — NT core behaviour

Threads, synchronization objects and waits, reserve/commit memory, Windows
file and path rules over the StarstruckOS filesystem (with drive-letter
mapping and case-insensitive lookup), a persistent registry stored through
the storage layer, environment and process creation (`CreateProcess`).

Needs: P1 persistent writes (including long file names), P3 IPC and handles.

### W5 — Windows GUI

`user32` windows, message queues and input mapped onto the StarstruckOS desktop
and window manager; `gdi32` drawing through the existing software renderer
first. Common dialogs and controls follow.

Needs: P3 services and IPC, P6 compositor work.

### W6 — Graphics, audio and networking

- **Graphics:** Direct3D 9–11 and 12 through Vulkan. DXVK (zlib licence) and
  VKD3D-Proton (LGPL-2.1) are themselves Windows DLLs that turn Direct3D calls
  into Vulkan calls, so StarstruckOS can ship them unmodified once it provides
  a `vulkan-1.dll` that forwards to a native Vulkan driver. That native Vulkan
  driver is the hard part: StarstruckOS has no GPU driver path yet. A software
  Vulkan implementation would be a slow first step; real GPU drivers belong to
  P4/P6 and are a large project of their own.
- **Audio:** WASAPI/XAudio2 onto the planned user-space audio service (P6).
- **Networking:** Winsock onto the P4 network stack.

### W7 — Wider compatibility

32-bit programs (a WoW64-style layer with a 32-bit code segment), installers
(MSI), more of the Win32 API surface, and a public list of tested programs
with their results. Kernel-mode drivers (`.sys`), kernel anti-cheat and
copy protection that inspects the OS are not planned.

## Security and privacy

Windows programs run as ordinary unprivileged processes under the same
isolation, credentials and resource limits as native applications (P3). They
get no administrator rights; requests that would need them go through the
default-deny privileged broker or fail. The Windows layer sends no telemetry.
Fyxa is not involved.

## Alternative considered: Wine (and Proton) on a Linux compatibility layer

Wine runs Windows programs by reimplementing the Windows API in user space on
top of a POSIX system; Proton is Valve's gaming-focused Wine distribution with
DXVK and VKD3D-Proton built in. To use them, StarstruckOS would add a
Linux-compatible system-call layer and ELF loader (Linux uses the `syscall`
instruction with its own numbering, so it would be a second ABI next to
`int 0x80`), plus threads, `mmap`, signals, Unix sockets with descriptor
passing, a C library, an X11 or Wayland display path, and a Linux-style DRM
interface for Mesa's Vulkan drivers.

Its strength is reuse: Wine carries about thirty years of compatibility work,
so this route would likely run more programs sooner.

It was not chosen because:

- Script wants Windows formats supported by StarstruckOS itself, not by a
  second operating system's interface layered underneath.
- A Linux compatibility layer is a whole extra OS interface to build, secure
  and maintain, and much of the user space would become Linux-shaped.
- Proton in particular expects a Linux system and Valve's runtime around it.

Parts of this route still carry over: DXVK and VKD3D-Proton are Windows DLLs
and fit the native design directly.

## Licences

StarstruckOS has no licence file yet; choosing one should happen before any
outside code is brought in.

- Reading Microsoft's public documentation, and the documentation and test
  results of Wine and ReactOS, to learn how an API behaves is fine.
- Wine is LGPL-2.1-or-later and ReactOS is mostly GPL-2.0. Copying their code
  would put that code under their licence terms. Do not copy it without
  deciding that deliberately.
- Never use leaked or otherwise non-public Microsoft source code.
- DXVK (zlib) and VKD3D-Proton (LGPL-2.1) can be shipped as separate,
  unmodified DLLs; changes to LGPL components must be published under the
  LGPL.
