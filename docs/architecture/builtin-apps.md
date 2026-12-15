# Built-in apps: Settings, Task Manager and the other must-haves

Status: plan (Dec 15, 2026). Nothing in this document is built yet unless a
line says "Done".

StarstruckOS is meant for people coming from Windows or Linux who want an
easy desktop that costs very little RAM, runs fast and keeps everything on
their own machine. Those people expect a few apps to be there from the first
boot: a place to change settings, a way to see and stop what is running, a
file manager, and somewhere to check updates and security. This document
lists those apps, says what each one shows, and records what each still
needs from other parts of the system.

## 1. Rules every built-in app follows

- **Familiar first.** Names, layouts and shortcuts follow what Windows and
  common Linux desktops already taught people: "Settings" with a list of
  pages on the left, "Task Manager" opened with Ctrl+Shift+Esc, "End task"
  on the selected row.
- **Tiny.** Each app keeps all of its state in one fixed-size C struct with
  no heap allocation. Budget: under 4 KiB of state per app, and no app may
  push the kernel past the limits in `docs/performance-budget.md`. An app
  costs nothing while it is closed except that struct.
- **Fast.** An app redraws only when something it shows changed. Task
  Manager refreshes its numbers once a second and only while its window is
  on screen.
- **Private.** No built-in app sends anything off the machine. Privacy,
  network and Fyxa settings start off, matching
  `etc/starstruckos/setup-defaults.conf`, and no screen may turn one on
  without the owner pressing it. Telemetry has no switch at all because
  there is no telemetry.
- **Glass look.** Apps use the glass window from `desktop-glass.md`
  (blurred title bar, caption buttons) and draw their body on the light
  panel, with the same navy text and blue accents as the start menu.
- **Thin over the real logic.** A screen never holds the logic it shows.
  Update slots, Sentinel recovery and first-boot setup belong to the
  Security and recovery work; process and memory facts belong to Kernel
  core. Where that interface does not exist yet, the screen reads from a
  clearly named placeholder and says on screen that the feature is not
  ready, instead of pretending.
- **Testable on the host.** Each app is its own pair of files with pure
  functions (draw into a renderer, handle a click or key, return whether to
  redraw) and a host test in `kernel/tests/`. `kernel.c` only wires them in.
  When native user-space apps exist (P3), the same code moves out of the
  kernel.

## 2. The apps

In build order. Each line is one or more small pull requests.

### 2.1 Settings (the control panel)

One window, a list of pages on the left, the chosen page on the right.

| Page | What it shows | Works today? |
| --- | --- | --- |
| System | OS name and version, memory installed and in use, screen size, uptime | Yes, from the kernel's memory counters and boot info |
| Personalization | Glass effects (Full, Light, Plain), accent colour, wallpaper | Plain/Light/Full maps to the render tiers (desktop-glass.md step 8); the switch is shown, the tier change comes with step 8 |
| Privacy | Telemetry (none, fixed), crash report upload, location, network time, local diagnostic history and how many days it is kept | Shows the defaults; changes last until restart until settings can be saved (P1 storage) |
| Fyxa | Fyxa on or off, and what it may do | Shows the defaults; the permission rules exist (`fyxa_grants.rs`), the screen waits for a settings store |
| Updates | Current version, last check, check for updates, install, restore point before installing | Screen only, placeholder data (see 3.2) |
| Security | Secure boot state, recovery (Sentinel) ready or not, last problem found, make a recovery point | Screen only, placeholder data (see 3.2) |
| Accounts | Your local account name, password required, recovery code | Screen only until credentials exist (P3) |
| Time and language | Time zone (UTC default), network time (off), keyboard layout | Shows the defaults |

Opened from the fifth taskbar icon (the grey one) and, once it has links,
the start menu's right column.

### 2.2 Task Manager

Two tabs, like the Windows one most people know.

- **Apps and processes:** a row for each open app window and each system
  task, with its state (running, waiting, ready) and, once the kernel can
  say it, CPU and memory use. "End task" closes an open app. System tasks
  are shown but cannot be ended from here until the privileged broker (P3)
  can check that the person is allowed to.
- **Performance:** memory in use and free, as numbers and as a small graph
  of the last 60 seconds; CPU use once the kernel counts idle time; uptime.

Opened with Ctrl+Shift+Esc and from the start menu's right column.

### 2.3 File Explorer improvements

The current Explorer lists folders, opens a small text editor and makes
files and folders. Next, in small steps: a left pane of places (Home,
Documents, Downloads, Pictures), size and type columns, Back and Forward,
breadcrumb path, and a status bar with the item count. Search waits for
storage indexing to exist.

### 2.4 Updates and Security screens

These are pages of Settings (2.1), listed separately because they depend on
the Security and recovery work. They stay thin: they ask that code for its
state and show it, and they send the person's choice back. They never touch
update slots, signatures or Sentinel rules themselves.

### 2.5 Other must-haves that fit the vision

| App | Why | Waits for |
| --- | --- | --- |
| Notepad (Text Editor) | Everyone expects one; Explorer already has an editor inside it, so this frees it into its own window | Nothing |
| Calculator | Small, expected, zero RAM to speak of | Nothing |
| About this PC | One page: version, memory, CPU, screen; the same data as Settings > System | Nothing |
| Storage (disk usage) | Shows what fills the disk | P1 persistent storage |
| Recovery | Friendly front end for Sentinel: make or restore a recovery point | Security and recovery's interface |
| Screenshot tool | Expected by switchers; saves locally only | Persistent storage |
| Sound | Volume and output device | The user-space audio service (P6) |
| Network | Wi-Fi and wired, off until turned on | P4 networking |

## 3. What the apps need from other parts of the system

### 3.1 From Kernel core (for Task Manager and Settings > System)

What the kernel already offers that the apps use now:

- Physical memory counters in `struct starstruck_pmm`: `managed_pages`,
  `free_pages`, `allocated_pages` (4 KiB pages).
- The task registry (`task_manager.h`, `task_runtime.h`): each task's id and
  state (ready, running, blocked, zombie).
- `starstruck_timer_ticks` in `kernel.c`, counted by the timer interrupt,
  for uptime.

What is still missing, to pass to Kernel core:

1. **A name for each task** (for example "desktop", "terminal", or the
   program's file name), so Task Manager can show something better than a
   number. A short fixed-size string in the task record is enough.
2. **CPU time per task:** timer ticks counted while each task is the current
   one, plus ticks spent idle, so Task Manager can show CPU use per task and
   overall.
3. **Memory per task:** pages owned by each task's address space (or user
   process), so the memory column is real.
4. **A safe way to end a task** that checks who is asking. Until the
   privileged broker exists, Task Manager can only close app windows.
5. **One read-only snapshot call** that fills a fixed-size struct with all
   of the above in one go, so the app never walks kernel tables itself.
6. **Kernel heap counters** (bytes in use and free) for the memory graph.
7. **A build identity string** (version and build id) for Settings >
   System, the same one the crash record uses.

### 3.2 From Security and recovery (for the Updates and Security pages)

1. **Update status:** which slot is running, its release id and version,
   whether a trial boot is pending, whether the other slot holds a valid
   release, and the time of the last check. `boot/state/update_slots.h`
   has this in the boot loader; the kernel needs it handed over at boot
   (boot info) or through a read-only call.
2. **Update actions:** "check now", "install", "cancel", each returning
   a result the screen can show. Nothing happens unless the owner presses
   the button, and `UPDATE_AUTO_INSTALL=0` stays the default.
3. **Sentinel status:** recovery image present and verified, last crash
   record summary (code and time only, no memory contents), and the list
   of recovery points.
4. **Settings store:** where the owner's choices (privacy switches, Fyxa
   permissions, update reminder) are saved and read back, with the same
   checks as `check-setup-defaults.py`. Until then Settings changes last
   only until restart, and the screen says so.

## 4. Order of work

1. Done: this plan and the roadmap entry.
2. Done (#261): Settings window with the System and Privacy pages, opened
   from the fifth taskbar icon; the other pages say what they will hold.
   Then (#263): apps stay open when you switch, and the taskbar marks each.
3. Done: Task Manager with both tabs, using today's kernel data;
   Ctrl+Shift+Esc opens it from anywhere. CPU use waits for idle ticks
   from Kernel core (3.1). A start menu link follows separately.
4. Updates and Security pages, on clearly marked placeholder data.
5. Accounts, Fyxa, Time and language pages.
6. Notepad and Calculator as their own windows.
7. File Explorer improvements, one at a time.

Each step is one pull request with host tests and a picture of the new
screen.
