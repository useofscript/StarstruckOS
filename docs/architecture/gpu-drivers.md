# GPU drivers and vendor GPU support

**Status (Dec 16, 2026):** a Rust display-driver contract, a QEMU virtio-gpu 2D driver, and a desktop output path through that virtual GPU are implemented and tested under QEMU. The software renderer remains the fallback. This is not a physical GPU driver: real Intel, AMD and Nvidia support remains future work, and everything in this document has only been exercised in QEMU.

## The question

The owner asked that "stuff like the Nvidia app can be downloaded and opened
and the drivers actually work". That is two separate things:

1. **A real GPU driver** for Nvidia (and AMD and Intel) cards, so the GPU
   draws the desktop, runs games through Vulkan and Direct3D, and does
   compute work, instead of the CPU doing everything.
2. **The Nvidia app**, Nvidia's Windows program for driver updates, game
   settings, recording and overlays. It is a Windows `.exe`.

This document covers the routes to both, what each costs, what cannot be done,
and the order that best fits the project's goals: low memory, top performance,
privacy (no driver or system part sends data anywhere) and security.

## Background: what a GPU driver is made of

A modern GPU driver has three layers:

- **Kernel driver:** finds the card, loads its firmware, sets display modes,
  manages GPU memory, queues command buffers, handles interrupts and power.
  On Linux this is a DRM driver (`amdgpu`, `i915`/`xe`, `nouveau`, `nova`,
  or Nvidia's `nvidia.ko`). On Windows it is a WDDM kernel-mode driver
  (`.sys`) that plugs into Microsoft's `dxgkrnl`.
- **Firmware:** code that runs on the GPU's own processors. Recent Nvidia
  cards (Turing and newer) move most of the driver's hardware work into the
  GSP (GPU System Processor) firmware, a large closed blob the kernel driver
  must upload at start.
- **User-space driver:** the libraries programs actually call: Vulkan,
  OpenGL, Direct3D, CUDA, video encode/decode. These build command buffers
  and hand them to the kernel driver. On Linux, Mesa provides open ones
  (RADV for AMD, ANV for Intel, NVK for Nvidia). Nvidia's own user-space
  libraries are closed.

A driver is only as portable as the interfaces it was written against. Every
real GPU driver today was written against either the Linux kernel's interfaces
or the Windows kernel's interfaces. StarstruckOS has neither, so every route
below is either "rewrite the driver" or "pretend to be Linux or Windows to it".

## Route 1: virtio-gpu in QEMU (first testable step)

QEMU offers a paravirtual GPU, `virtio-gpu`. Its 2D mode is simple: the guest
creates a buffer, attaches pages of its own memory to it, tells QEMU which
part changed, and QEMU shows it. Later, `virtio-gpu` can carry 3D work to the
host GPU (virgl for OpenGL, Venus for Vulkan).

- **Why first:** it is the only GPU StarstruckOS can test today (QEMU only).
  It reuses the virtio PCI discovery, transport handshake and virtqueue code
  that already exist in `rust/kernel/src/virtio` for virtio-blk. It forces the
  project to design a real display-driver interface (modes, buffers, "this
  rectangle changed", page flips) instead of writing straight into the GOP
  framebuffer, and that interface is what every later driver plugs into.
- **Size:** small. Discovery is a few dozen lines on top of existing code; a
  polled 2D driver (one control queue, one scanout, damage flushes) is roughly
  1,000–2,000 lines of Rust with host tests.
- **Limits:** it does nothing on a real PC. It proves the driver interface,
  not real hardware support.

## Route 2: open drivers (AMD, Intel, and Nvidia through nouveau/Nova and NVK)

AMD and Intel publish their Linux kernel drivers under permissive (mostly MIT)
licences, and their Vulkan drivers (RADV, ANV) live in Mesa, also MIT. For
Nvidia, the open stack is the `nouveau` and newer Rust `nova` kernel drivers in
Linux plus Mesa's NVK Vulkan driver; on Turing and newer cards they use
Nvidia's GSP firmware.

There are two ways to use these drivers:

- **Port through a Linux kernel interface shim.** FreeBSD already does this:
  its LinuxKPI layer implements the parts of the Linux kernel API that DRM
  drivers use, and its `drm-kmod` package builds Linux's `amdgpu` and `i915`
  on top. StarstruckOS would write its own shim (in Rust, with C entry points)
  for memory allocation, locks, wait queues, workqueues, timers, PCI, DMA
  mapping, interrupts and the DRM core, then build the vendor driver against
  it. Mesa's user-space drivers then need a DRM-style `ioctl` interface and a
  window-system path for the desktop.
- **Rewrite natively.** Write a StarstruckOS driver directly, using the Linux
  driver and public documentation as a reference. Cleaner and smaller per
  driver, but every GPU generation then needs its own work, forever.

- **Size:** large. The shim is tens of thousands of lines and must track
  Linux changes. The drivers themselves are huge: `amdgpu` is millions of
  lines, mostly generated register headers. Realistic only as a multi-year,
  one-vendor-at-a-time effort.
- **Licensing:** AMD and Intel kernel drivers and Mesa are permissively
  licensed and can be used. `nouveau` and `nova` are GPL-2.0. This repository
  has no licence file yet; until the project picks a licence, GPL-2.0 kernel
  code must not be built into the StarstruckOS kernel. NVK itself (Mesa) is
  MIT.
- **Performance:** RADV and ANV are fast and widely used for gaming on Linux.
  The open Nvidia stack (nouveau/NVK) is improving quickly but has generally
  trailed Nvidia's own driver in performance and features.

## Route 3: Nvidia's own Linux driver (open kernel modules + closed user space)

Since 2022 Nvidia publishes its Linux kernel modules as open source
(dual MIT/GPL-2.0) and, for current GPU generations, uses them by default. They
work only on Turing and newer cards and require the closed GSP firmware. The
user-space half (Vulkan, OpenGL, CUDA, video, `nvidia-smi`) stays closed and
is shipped as Linux ELF libraries.

- **What it would take:** the same kind of Linux kernel shim as Route 2 for
  the open kernel modules (Nvidia's code keeps most hardware logic in an
  OS-independent core with a thin OS layer, which is why it also runs on
  FreeBSD), the GSP firmware, and a way to run the closed Linux user-space
  libraries. Those libraries expect a Linux process: the Linux system-call
  ABI, glibc, the `/dev/nvidia*` device files and their `ioctl`s.
  `windows-compat.md` deliberately chose not to build a general Linux
  compatibility layer, so this route would need at least a narrow one just
  for these libraries.
- **What it gets:** Nvidia's real, full-speed driver with Vulkan, CUDA and
  video, the best chance of "the drivers actually work" on Nvidia hardware.
- **Licensing:** the kernel modules can be used under their MIT licence. The
  GSP firmware and the closed user-space libraries come under Nvidia's driver
  licence, which limits redistribution. The project must get legal review
  before shipping them in an image; the safe default is that the user
  downloads Nvidia's package themselves and StarstruckOS installs it locally
  after checking Nvidia's signature or published checksum.
- **Size:** very large, and it depends on the Linux shim from Route 2 plus a
  partial Linux user-space ABI. Multi-year.

## Route 4: a Windows driver-model (WDDM) compatibility layer

The idea: load Nvidia's Windows kernel-mode driver (`.sys`) and its user-mode
Direct3D and Vulkan DLLs as they are, by pretending to be the Windows kernel.

- **What it would take:** a reimplementation of the parts of the Windows
  kernel a display driver calls: `dxgkrnl`'s driver interface (the
  `DxgkDdi*` callbacks and the callbacks the driver expects back), plus large
  parts of `ntoskrnl` and the HAL (memory descriptor lists, IRQL and DPCs,
  Plug and Play, power management, registry access, WMI, ETW, timers, locks).
  This is Windows kernel internals, much of it undocumented. Other projects
  that reimplement Windows have worked toward running unmodified WDDM drivers
  for many years without finishing.
- **Security:** it means running a large closed binary in ring 0 of the
  StarstruckOS kernel with full access to all memory. That works against the
  security goal and against `windows-compat.md`, which already rules out
  loading Windows kernel-mode drivers (`.sys`).
- **Licensing:** Nvidia's Windows driver is licensed for Windows. Running it
  on a reimplementation of Windows is untested legal ground; it needs legal
  review before anyone even tries.
- **Size:** the largest of all routes, with the least certain result.
- **Decision:** not planned. Windows programs still get GPU acceleration a
  different way (below).

## The Nvidia app

The Nvidia app is a Windows program. Under the planned Windows compatibility
layer (`windows-compat.md`, P7) it could in time be downloaded and started like
any other Windows `.exe`. What it can do once open is limited by what it
expects underneath:

- **Driver install and updates:** the app downloads Nvidia's Windows driver
  and installs it into Windows, including the `.sys` kernel driver. That cannot
  work on StarstruckOS, because Windows kernel drivers are not loaded (Route 4
  is not planned). Drivers on StarstruckOS arrive through StarstruckOS's own
  signed updates instead.
- **Game settings, overlays, performance stats:** these use NVAPI
  (`nvapi64.dll`) and other interfaces that talk to Nvidia's Windows driver.
  The open-source `dxvk-nvapi` project already implements much of NVAPI on top
  of Vulkan (used by Proton on Linux for features such as DLSS). StarstruckOS
  could ship it as `nvapi64.dll` in the Windows layer once a native Vulkan
  driver exists, so games that ask for NVAPI work. Whether the Nvidia app
  accepts that, or refuses because it does not find its own Windows driver,
  is unknown until it can be tested. This document does not promise that the
  app's features will work.
- **Telemetry:** the Nvidia app collects usage data and talks to Nvidia's
  servers. On StarstruckOS, applications get no network access unless the
  owner grants it (`privacy.md`), so the app's telemetry is blocked by
  default. If the owner grants it network access for a feature, the system
  network view must show each destination, and Nvidia's telemetry endpoints
  stay blocked unless the owner turns them on separately. No StarstruckOS
  driver, Windows layer DLL or GPU service sends data anywhere.

The useful parts of the Nvidia app (driver version, updates, display and
performance settings, a frame-rate overlay) are better delivered as a small,
native **Graphics** page in StarstruckOS Settings that works for every GPU
vendor, with no account and no network access.

## What cannot be done

- **No WDDM driver loading.** Nvidia's Windows kernel driver will not run on
  StarstruckOS (security, size, licence).
- **No shipping Nvidia's closed files without legal review.** The GSP
  firmware and closed user-space libraries are not redistributed in an image
  until the licence is reviewed; the default is a user-initiated download.
- **No GPL-2.0 code in the kernel before a project licence is chosen.**
  This affects `nouveau` and `nova`.
- **No real hardware claims yet.** Every test so far is QEMU. A GPU driver is
  not "supported" until it runs on named, physical cards in a published
  hardware matrix.
- **Pre-Turing Nvidia cards** (GTX 10-series and older) are not supported by
  Nvidia's open kernel modules and are a low priority.

## Chosen route and order

1. **Display driver interface (now).** A small Rust interface for a display
   device: its mode, its scanout buffer, and "this rectangle changed". The
   GOP framebuffer is the first implementation, so the desktop can move onto
   the interface without any visible change. Host-tested. This is the
   contract the Desktop channel draws through.
2. **virtio-gpu in QEMU.** Discovery first (the PCI scan reports the device),
   then a polled 2D driver behind the same interface: create a scanout buffer,
   flush only changed rectangles. This also tests damage-based drawing,
   which the performance budget already names as the biggest boot-time win.
3. **A native GPU memory and command interface** in StarstruckOS
   (buffer objects, command submission, fences, mode setting), designed so a
   driver can run as an isolated user-space driver process where the hardware
   allows (IOMMU), keeping closed or very large driver code out of the
   kernel's own memory.
4. **One open real-hardware driver through a Linux kernel interface shim**,
   starting with Intel (`xe`) or AMD (`amdgpu`) because their licences allow
   it and Mesa's Vulkan drivers for them are fast. This brings Vulkan, and
   through DXVK and VKD3D-Proton, Direct3D for Windows programs.
5. **Nvidia through its open kernel modules + GSP firmware on the same shim**,
   with Nvidia's closed user-space libraries after legal review, or NVK if
   the licence choice allows the open Nvidia stack. Turing and newer only.
6. **The Nvidia app under the Windows layer** once P7 can run ordinary
   programs, with `dxvk-nvapi` providing NVAPI and telemetry blocked by
   default. Driver installs stay with StarstruckOS's own updates.

Steps 1 and 2 are small and can happen now. Steps 3 to 6 are each large and
depend on P3 (processes, IPC), the IOMMU and interrupt work in P4, and, for
step 6, P7.

## Memory and performance rules for every GPU driver

- Report GPU driver memory separately (kernel, driver process, GPU-visible
  buffers), as roadmap rule 4 requires, and keep it inside the performance
  budget.
- Prefer flushing changed rectangles over full redraws; never copy a full
  frame when only part changed.
- Keep firmware and large tables out of kernel memory after they are uploaded
  to the GPU.
- Every wait on a device is bounded; a hung GPU must not hang the kernel.
- Missing or failed GPU drivers must fall back to the GOP framebuffer so the
  system always boots to a usable desktop.

## Sources

- Nvidia open GPU kernel modules README:
  https://download.nvidia.com/XFree86/Linux-x86_64/560.35.03/README/kernel_open.html
- Nvidia, "NVIDIA Transitions Fully Towards Open-Source GPU Kernel Modules":
  https://developer.nvidia.com/blog/nvidia-transitions-fully-towards-open-source-gpu-kernel-modules/
- Rust for Linux, Nova GPU driver: https://rust-for-linux.com/nova-gpu-driver
- Virtio specification, GPU device (section 5.7):
  https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html
