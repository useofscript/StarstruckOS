# StarstruckOS Server edition

**Status:** design only, written 2026-12-21 against `main` at `8c7c284`.
Nothing in this document is implemented. StarstruckOS cannot run server
software today, and it has never booted on a Dell PowerEdge R740 or any other
server.

## Goal

A headless build of StarstruckOS for rack servers, starting with the owner's
Dell PowerEdge R740 machines, that can run network services such as the
Guts & Bolts servers next to native StarstruckOS services. It keeps the same
vision as the desktop: small, fast, private and secure.

- **Small:** no desktop, no compositor and no screen back buffer. The system
  should leave almost all of a server's RAM to the services it runs.
- **Fast:** use every core of both CPUs, keep memory close to the CPU that uses
  it, and prove throughput and latency with published measurements (rule 3).
- **Private:** no telemetry, no account, and no outbound connection that the
  owner did not configure. Updates are fetched only when the owner asks or
  opts in.
- **Secure:** nothing listens on the network by default, services run
  isolated with only the access they are given, and every update is signed and
  can be rolled back.

The Server edition is the same kernel and the same base system as the desktop,
built with a different profile. It is not a fork.

## Where the project stands today

Being honest about the starting point matters more here than anywhere else,
because a server is expected to run for months without anyone at it.

| Needed by a server | State on `main` today |
|---|---|
| More than one CPU core | **Missing.** One CPU, cooperative scheduling, no timer preemption, no APIC/IOAPIC, no SMP locks or TLB shootdowns (`cooperative-scheduler.md`, `address-spaces.md`). |
| NUMA (two sockets) | **Missing.** No ACPI SRAT/SLIT parsing, one global frame allocator. |
| Large RAM | **Partly.** The frame allocator handles discontiguous ranges and its metadata scales at about 0.1% of RAM, but CI only boots with 256 MiB and 2 GiB. Several fixed limits are desktop-sized (below). |
| ECC and machine checks | **Missing.** No machine-check handler; a memory or CPU hardware error is not reported or contained. |
| Networking | **Missing.** No network driver and no TCP/IP stack (P4). The Browser is offline. |
| Serial console | **Missing on real hardware.** The x86-64 kernel writes its log to QEMU's debug port (`0xE9`), which real machines do not have. There is no 16550 UART driver. |
| Keyboard on the iDRAC virtual console | **Missing.** The iDRAC's virtual keyboard is a USB device, and there is no USB stack. Only PS/2 input exists. |
| Persistent, writable storage | **Partly.** FAT writes work on a disposable QEMU disk; ext2 writes are host-tested (P1). No journaled filesystem, no RAID, no NVMe driver. |
| Processes and isolation | **Partly.** Ring-3 programs, handle tables, `close`/`duplicate` and message channels work in the boot test (P3). There is no general launch call, no threads per process, no credentials, no service manager. |
| Programs written for Linux | **Missing.** No libc, no POSIX API, no BSD sockets. |
| Signed updates with rollback | **Partly.** The A/B slot decision logic and update manifest format exist with host tests (`docs/security/UPDATE_SLOTS.md`, `UPDATE_MANIFEST.md`), not wired to storage or a network. |
| Remote administration | **Missing.** |

Desktop-sized limits that a server will outgrow (each needs a deliberate
change, not just a bigger number, so the desktop's RAM budget stays honest):

- a user ELF image may be at most 16 MiB (`user_elf.h`);
- the early kernel heap is 64 pages (`heap_memory.h`);
- the loader's page-table pool is 4,096 pages (`x64_paging.h`);
- a handle table has 32 slots, and the channel pool holds 8 channels
  (`handles.md`, `ipc-channels.md`);
- frame metadata counters are 16-bit (65,535 mappings or pins of one frame);
- the per-task extended state area is 1 KiB, so AVX-512 stays off. The R740's
  Xeon Scalable CPUs have AVX-512; programs will run without it, but code that
  wants it needs a larger per-task area first (`xstate-context.md`).

## What Guts & Bolts actually needs

Looked at in the `guts-bolts/guts-bolts` repository on 2026-12-21:

- **The website and main API run on Cloudflare** (`wrangler.jsonc`,
  `worker/*.js`: Cloudflare Workers and Durable Objects), with accounts and
  data in Supabase (Postgres). They do not need a home server at all. Moving
  them onto the R740s would need a JavaScript runtime such as Node.js or
  Cloudflare's `workerd`, plus Postgres, which is the hardest part of this
  plan (stage S9).
- **`GutsAndBoltsServer`** (`src/server/*.cpp`) is a C++ program that already
  builds on a bare Linux box with `cmake -DGB_SERVER_ONLY=ON`. It needs only
  the C++ standard library with threads, nlohmann/json and Monocypher. It uses
  BSD sockets (`socket`, `bind`, `listen`, `accept`, `getaddrinfo`), `poll` and
  `select`, `std::thread` and ordinary files.
- **`GutsAndBoltsGameServer`** (`src/gameserver/main.cpp`) runs online games
  with no window or graphics card. It links the engine library: Lua, zstd,
  Draco, Opus and mbedTLS (it makes its own `https://` and `wss://`
  connections). It needs the same POSIX pieces plus outbound TLS, which it
  brings itself.
- Neither server needs `fork`/`exec` for serving (the only use in `Socket.cpp`
  opens a URL in the user's browser) or a GPU.

So the realistic first target is: **build Guts & Bolts' C++ servers from
source for StarstruckOS and run them as isolated services.** That needs SMP,
networking, storage, a POSIX layer and a service manager, in roughly that order.

## Decisions

### Linux programs: a native POSIX layer, not Linux binary emulation

**Chosen:** a POSIX personality that lives in user space on top of
StarstruckOS's own system calls, the same shape as the Windows layer (P7). In
practice that is a port of a small, permissively licensed C library (musl,
MIT) and a C++ standard library (libc++ or libstdc++) to StarstruckOS system
calls, plus a toolchain target, so programs are **rebuilt from source** for
StarstruckOS.

Why:

1. **It fits what needs to run.** Guts & Bolts' servers are portable C++ that
   already build for Windows, macOS and Linux with CMake. A recompile is cheap;
   the missing piece is the API underneath, not the binary format.
2. **It keeps the system-call surface small.** Running unmodified Linux
   binaries means matching several hundred Linux system calls, `clone` flags,
   `futex`, `epoll`, `io_uring`, signals, `/proc` and `/sys` closely enough
   that real programs do not notice, and keeping up as Linux changes. Each of
   those is kernel attack surface and kernel RAM, against the vision.
3. **It reuses one design.** The kernel gains general primitives (threads,
   wait queues, sockets as handles, memory mapping) that native programs, the
   POSIX layer and the Windows layer all share, instead of a second,
   Linux-shaped system-call table.
4. **Licences are simple.** musl is MIT. Linux kernel code is not copied.

What it costs: ready-made Linux binaries, distro packages and Docker/OCI images
will not run. Everything must be rebuilt, and programs that depend on
Linux-only interfaces (`epoll` directly, `/proc`, `inotify`) need either a
small emulation in the POSIX layer or a patch.

**Alternative kept for later:** a Linux binary-compatibility layer (like
WSL 1 or FreeBSD's Linuxulator). Revisit only if the POSIX layer works and
there is a concrete program that cannot be rebuilt. **Second alternative:** make
StarstruckOS a hypervisor host (VT-x with EPT) that runs ordinary Linux in
virtual machines. That runs everything, but it is a project the size of the
rest of the Server edition, and the services inside would get none of
StarstruckOS's isolation or low-RAM benefits. Not planned.

### Isolation: native service sandboxes, not Docker

Services run as ordinary StarstruckOS processes under a **service manager**,
each in its own sandbox built from P3's primitives:

- no ambient authority: a service sees only the handles it is started with
  (its own directory, the ports it may listen on, the outbound destinations it
  may reach);
- its own unprivileged credential, never root;
- per-service memory and CPU budgets, enforced by the kernel, with the RAM
  figures shown in the admin tools;
- a restart policy (restart on crash, with back-off) and a log kept on the
  machine.

A service is declared in a small, signed manifest in the same format family as
packages (`package-management.md`): program, arguments, the handles it gets,
its budgets. No setup scripts run as an administrator.

This gives what containers are used for (one service cannot see or break
another) without a container runtime. OCI image compatibility would need the
Linux binary layer and is not planned.

### Networking: a layered Rust stack, in the kernel at first

A bounded, separately testable stack in `no_std` Rust (P4): network driver
contract, Ethernet and ARP, IPv4 and IPv6 (with neighbour discovery), ICMP,
UDP, TCP (retransmission, window scaling, SACK, a standard congestion control),
a DHCP client and static configuration, and a stub DNS resolver. Programs reach
it through socket handles; the POSIX layer turns those into BSD sockets and
`poll`.

- TLS stays in user space. Programs bring their own (Guts & Bolts already
  ships mbedTLS); system services use one maintained library chosen under
  `docs/security/CRYPTO_DECISION.md`.
- An existing `no_std` stack such as smoltcp (0BSD) may be evaluated for the
  QEMU bring-up. Whether it, a fork of it, or a new stack can handle a server's
  load (many connections, multi-queue network cards, one queue per core) is
  decided in its own design note before the stack is relied on.
- Whether the stack later moves into a user-space network service is decided
  after measurements, not up front.

### Remote administration and updates

- **First console is serial.** The R740's iDRAC offers Serial-over-LAN, which
  is reached through the iDRAC's own management network and needs no
  StarstruckOS network code. The loader already draws through UEFI's console,
  which the firmware can redirect to serial; the kernel needs a 16550 UART
  driver, with the port taken from the ACPI SPCR table. The admin console on
  serial must work even when the network stack is broken.
- **Network admin is SSH-compatible.** A small SSH server (protocol version 2,
  public-key login only, no passwords) whose sessions run admin commands
  through the default-deny privileged broker (`privilege-management.md`). The
  implementation is a separate decision; OpenSSH is the reference to compare
  against, not a requirement. Listening for SSH is off until the owner turns
  it on and adds a key.
- **Firewall default deny inbound.** Only ports a service manifest declares,
  and the owner approves, are open.
- **Updates use the existing design:** signed update manifests and A/B slots
  with a trial boot and automatic return to the old slot
  (`UPDATE_MANIFEST.md`, `UPDATE_SLOTS.md`). A server adds two things: an
  update can be started remotely by the owner, and the health checkpoint
  includes "the configured services started". Unattended automatic updates
  stay opt-in.
- **No remote management service from the project.** The OS never phones home.
  The owner's own tools (for example Guts & Bolts' outbound-only server agent,
  `docs/operations/remote-home-server.md` in that repository) are ordinary
  services.

### Desktop

None by default. The Server edition boots to the serial admin console and the
service manager. A small local web admin page served on the management network
is an optional later piece; it is not needed for any stage below.

## The R740 hardware

A Dell PowerEdge R740 is a 2U, two-socket server with 1st or 2nd generation
Intel Xeon Scalable CPUs (Skylake-SP or Cascade Lake), up to 24 DDR4 ECC
memory slots, an iDRAC9 management controller and UEFI firmware. The exact
network cards, RAID controller and disks vary per machine; read them from each
machine's iDRAC hardware inventory before driver work starts. Common parts:

| Part | Common options | Plan |
|---|---|---|
| Network | Broadcom BCM5720 (1 GbE), Broadcom 57412/57416 (10 GbE), Intel I350 (1 GbE), Intel X710 / X550 (10 GbE) | virtio-net in QEMU first; then one real card, chosen from what the machines have |
| RAID / disks | PERC H330, H730P, H740P (Broadcom MegaRAID), HBA330 (pass-through) | Prefer pass-through (HBA330, or a PERC set to HBA/non-RAID mode) and software redundancy in StarstruckOS's storage, so one simpler driver is needed and the filesystem can check its own data |
| NVMe | NVMe drives on the backplane or PCIe cards | Standard NVMe driver; the best first real storage target |
| Management | iDRAC9 | Serial-over-LAN for the console; IPMI from the OS (KCS) is optional, for sensors and a hardware watchdog |
| Display | Matrox G200-family video built into the iDRAC | Not needed; the UEFI framebuffer may show boot messages |

## Stages

Each stage lists what must exist before it starts. QEMU comes first for every
stage. Rule 6 still applies: automated tests never touch a host disk, and real
R740 testing only ever uses a spare machine and disks that hold nothing of value.

**S0 — This plan.** Done when merged.

**S1 — Headless boot in QEMU.** A `server` build profile that skips the
desktop, compositor and screen back buffer; a 16550 UART driver with the
port from ACPI SPCR; parsing the ACPI tables the server stages need (MADT,
SPCR, SRAT, SLIT); a serial admin prompt; and a second performance-budget
reference machine (`q35`, two sockets, several cores per socket, two NUMA
nodes, as much RAM as CI runners can hold) with its own RAM and boot budgets
that do not loosen the desktop's.
*Needs:* nothing new; it can start now.

**S2 — Many CPUs.** Local APIC, IOAPIC and x2APIC; starting the other cores;
per-CPU data; locks with a written lock order; a dedicated PMM lock (and
per-CPU page caches); TLB shootdowns; timer preemption and per-CPU run queues;
MSI and MSI-X interrupts; per-CPU XSAVE checks.
*Needs:* S1's ACPI parsing; P3's process lifecycle settled, so scheduling
rules are not rewritten twice.

**S3 — NUMA and large RAM.** Per-node frame pools from SRAT, memory taken from
the node of the requesting CPU, scheduler awareness of nodes, large pages for
the kernel's mapping of RAM, and the desktop-sized limits above made
configurable. A machine-check handler that logs corrected ECC errors and stops
cleanly on uncorrected ones.
*Needs:* S2.

**S4 — Network in QEMU.** virtio-net driver, the TCP/IP stack, socket
handles, DHCP and DNS, and a firewall that denies inbound by default; a boot
test that serves and fetches over TCP with fault injection (dropped, reordered
and corrupted packets).
*Needs:* S2 (MSI-X, preemption), P3 launch call and channels.

**S5 — Server storage.** A writable, journaled filesystem; the NVMe driver;
software mirroring (RAID 1) and checks; disks of several terabytes in tests.
*Needs:* P1's exit criteria met (write, reboot, read back, interrupted-write
tests).

**S6 — POSIX layer and the first real program.** Threads within a process,
memory mapping, file descriptors over handles, the C library and C++ standard
library ports, a cross-compiler target; then `GutsAndBoltsServer`
(`GB_SERVER_ONLY`) and `GutsAndBoltsGameServer` built from source and running
in the QEMU boot test.
*Needs:* S2, S4, S5, P3 credentials.

**S7 — Services, remote admin and updates.** The service manager and sandboxes,
per-service budgets, the SSH-compatible admin service, remote signed A/B
updates with the service health checkpoint.
*Needs:* S6, P3 privileged broker, P5 update path wired to storage.

**S8 — First real R740.** Drivers for the machine's actual network card and
disk controller (or HBA pass-through), USB keyboard for the iDRAC virtual
console, IPMI watchdog, and a written hardware test procedure. Real-hardware
performance results are published as rule 3 and P6 require.
*Needs:* S1 to S7 passing in QEMU.

**S9 — JavaScript and databases (long term).** A JavaScript runtime (Node.js
or `workerd`: V8's JIT needs memory that can switch between writable and
executable under W^X rules, and libuv needs an event backend) and Postgres.
Only then could the Guts & Bolts website and data move off Cloudflare and
Supabase onto StarstruckOS. This may never be worth it compared with keeping
those on Cloudflare.
*Needs:* S6 and S7, plus a JIT memory policy reviewed by Security & recovery.

## What each area must supply

**Kernel core**
- Server build profile without the desktop; ACPI table parsing (MADT, SPCR,
  SRAT, SLIT); 16550 serial console driver (shared with Drivers if they prefer).
- SMP: APIC/x2APIC/IOAPIC, core start-up, per-CPU data, locks and lock order,
  PMM lock, TLB shootdowns, preemptive per-CPU scheduling, MSI/MSI-X routing.
- NUMA-aware frame allocation and scheduling; large pages; configurable limits
  for ELF size, heap, handle tables and channels.
- Machine-check and ECC error handling.
- Threads, wait queues, memory mapping, and socket objects as handles, for the
  POSIX layer.
- Per-service memory and CPU budgets enforced by the kernel.
- The server performance-budget reference machine and its CI check.
- The POSIX C library and C++ library ports and toolchain target (with help
  from whoever owns the toolchain).

**Drivers**
- virtio-net first; then the R740's real network cards (Broadcom BCM5720 or
  57412/57416, or Intel I350 or X710/X550, whichever the machines have), with
  multi-queue support.
- NVMe.
- The PERC in HBA/non-RAID mode or the HBA330 (Broadcom SAS3 pass-through);
  a full MegaRAID RAID driver only if pass-through is not possible.
- USB host controller (xHCI) and USB keyboard, for the iDRAC virtual console.
- IPMI (KCS) for sensors and the watchdog; iDRAC itself needs no driver.

**Storage**
- A writable, journaled filesystem suitable for multi-terabyte disks, with
  crash-consistency tests.
- Software mirroring (RAID 1) with checks, scrubbing and a clear failed-disk
  report.
- Per-service data directories that can be handed out as handles.

**Security & recovery**
- Default-deny inbound firewall.
- SSH-compatible admin service, public-key only, off by default, running
  admin commands through the privileged broker.
- Remote, signed A/B updates with a "services started" health checkpoint.
- Service sandbox rules and signed service manifests.
- A JIT memory policy before any JavaScript runtime (S9).
- Recovery that works over the serial console.

**Desktop**
- A build switch that leaves the desktop, compositor and back buffer out of
  the Server edition.
- Optionally, later, a small local web admin page.

## What the owner can do now

StarstruckOS will not be able to run Guts & Bolts for a long time. The R740s
can be useful straight away:

1. **Run a mainstream Linux server distribution on them** (for example Debian,
   Ubuntu Server LTS or Rocky Linux). `GutsAndBoltsServer` and
   `GutsAndBoltsGameServer` already build and run on Linux.
2. **Set up the iDRAC first:** update the firmware, change the default
   password, put the iDRAC on its own management network, and never expose it
   to the internet. Turn on Serial-over-LAN; StarstruckOS will need it later.
3. **Keep one machine, or a virtual machine on one of them, for StarstruckOS
   testing later,** with its own disks. Never test an OS build on disks that
   hold Guts & Bolts data.
4. **Note each machine's exact parts** from the iDRAC hardware inventory
   (network cards, RAID controller, disks, CPUs, RAM). The Drivers work in S8
   depends on it.
5. **Keep the Guts & Bolts website and main API on Cloudflare.** The home
   servers fit best as extra game servers, and Guts & Bolts' own guide for a
   home game server uses an outbound-only connection with no port forwarding,
   which is the safer setup.

## Security and privacy

- Nothing listens on the network until the owner turns it on.
- No telemetry, crash uploads or update checks unless the owner opts in
  (`privacy.md`).
- Services never run with administrator rights; administration goes through
  the privileged broker with typed, logged operations.
- The serial console is the recovery path and does not depend on the network.
- Updates are signed and can be rolled back; a failed update returns to the old
  slot by itself.
