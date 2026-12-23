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
| Personalization | Glass level, accent colour, wallpaper | Built as a screen: Glass picks Normal or Low power (the render tiers in desktop-glass.md 3.4; Full glass waits for a graphics driver) and takes effect with desktop-glass.md step 8. Accent colour has six choices and Settings already uses it; the rest of the desktop can read it next. Wallpaper shows the built-in night aurora; picture files wait for an image decoder |
| Privacy | Telemetry (none, fixed), crash report upload, location, network time, local diagnostic history and how many days it is kept | Shows the defaults; with a user data disk the switches and history days are saved and kept after restart (storage.md, "User data store"), otherwise they last until restart |
| Fyxa | Fyxa on or off, and what it may do | Shows the defaults; the permission rules exist (`fyxa_grants.rs`), the screen waits for a settings store |
| Updates | Current version, last check, check for updates, install, restore point before installing | Screen only, placeholder data (see 3.2) |
| Security | Secure boot state, recovery (Sentinel) ready or not, last problem found, make a recovery point | Screen only, placeholder data (see 3.2) |
| Protection | Fyxa WRAITH: a status card ("You're protected" or "Needs attention: ... is off" with Turn on) and the five protections (WRAITH_PROTECTIONS.md 6) | Built as a screen (`protection_page.c`): every rule and text comes from `rust/wraith/src/settings.rs` through `rust/kernel/src/wraith_ffi.rs`. Turning one off shows its "Are you sure?" warning (Keep it on is the default; real-time protection offers For 1 hour, Until restart, Until I turn it back on), then the password step; turning on never asks. Nothing keeps the owner's password yet, so the password step says so and nothing is turned off; the WRAITH service (scans, definitions, quarantine) and the trusted path are not built yet, and the choices are not saved |
| Accounts | Your local account name, password required, recovery code, computer name | Built as a screen: the account name (as in the start menu and lock screen: the name from first-boot setup, or the one saved on the user data disk, read at desktop start with `starstruck_user_data_account_load`; the display name, else the user name, else "User"), the "ask for a password" switch (on, as in setup defaults), recovery code (none yet) and the computer name (starstruck). Sign-in, passwords and recovery codes come with user accounts (P3); the page says so |
| Time and language | Time zone (UTC default), network time (off), keyboard layout, the date and time | Built: pick from 18 fixed zones (no summer time yet); network time is the same switch as on Privacy; keyboard shows English (US) until the keyboard driver has more layouts. The date and time wait for the kernel to read the PC's clock (3.1 item 8). Choices last until restart |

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

Built: File Explorer looks and works like Windows Explorer
(`kernel/x86_64/explorer_app.c`). Quick access on the left lists This PC
and the folders at the top of the disk, and marks where you are. A
toolbar has Up, New folder, New file, Rename and Delete; buttons that
cannot be used right now are greyed out. The path shows in a white bar.
Items have folder and file icons, a type (Folder, Text file, File) and a
size. One click selects, a second click on the same item opens it (a
folder opens, a text file opens in Notepad); Enter and Backspace work
too. New folder and New file make "New-folder" / "New-file.txt" (then
"-2" and so on: names cannot hold spaces yet) and start renaming it at
once. Delete asks first: press Delete again or Enter. The status bar
shows how many items there are, the last message, and Prev / "Page 1 of
2" / Next only when there is more than one page.

A right click on an item selects it and offers Open, Rename and Delete; on
empty space it offers New folder and New file. The menu stays inside the
window; a click elsewhere or any key closes it.

Next, in small steps: Back and Forward, and a breadcrumb path. Search waits for storage indexing to
exist. Names with spaces and bigger files wait for Storage.

### 2.4 Updates and Security screens

These are pages of Settings (2.1), listed separately because they depend on
the Security and recovery work. They stay thin: they ask that code for its
state and show it, and they send the person's choice back. They never touch
update slots, signatures or Sentinel rules themselves.

**Updates (built).** `kernel/x86_64/updates_page.c` draws what
`docs/security/UPDATE_SETTINGS.md` describes: the top line from
`page_status` with its one button (Check now, Install now, Restart now or
Resume; none while an update runs), the version, three switches (check
automatically, install without asking, recovery point first), and roll
back, greyed out with the reason unless `rollback_status` says it is safe;
when it is, the first press asks and the second sends. The page talks only
to `kernel/x86_64/update_source.h`, a plain C copy of the Rust
`PageStatus`, `RollbackStatus`, `Command` and `CommandError`. Until the
update service is connected, a placeholder shows a development build with
the setup defaults, remembers the switches until restart, answers every
action with "not connected yet", and the page says "SAMPLE DATA". Pause,
"Update from a file" and the history list come in later steps.

**Security (built).** `kernel/x86_64/security_page.c` shows five rows, each
a coloured dot, a name, a one-word state and one plain line: Secure Boot,
the startup files check (did this start match the signed boot manifest),
recovery (Fyxa Sentinel ready, missing or damaged), the last problem in the
crash and boot records, and the virus and threat check, which says "not
built yet" because there is none. Under them a recovery points card has
"Make one" and "Open recovery" (restart into Sentinel; offered only while
recovery is ready, and the first press asks, the second sends). The page
talks only to `kernel/x86_64/security_source.h`. Until Security and
recovery fill it, a placeholder reports every fact as unknown, never as on,
answers both buttons with "not connected yet", and the page says "SAMPLE
DATA". The boot-info `SECURE_BOOT` flag is not read: the loader never sets
it yet, so it would wrongly say "off" on every machine.

### 2.5 Other must-haves that fit the vision

| App | Why | Waits for |
| --- | --- | --- |
| Notepad (Text Editor) | Everyone expects one; Explorer already has an editor inside it, so this frees it into its own window (built) | Saved notes are kept after restart when a user data disk is attached; bigger notes wait for a bigger VFS |
| Calculator | Small, expected, zero RAM to speak of (built: 48 bytes of state) | Nothing |
| About this PC | One page: version, memory, CPU, screen; the same data as Settings > System | Nothing |
| Storage (disk usage) | Shows what fills the disk | P1 persistent storage |
| Recovery | Friendly front end for Sentinel: make or restore a recovery point | Security and recovery's interface |
| Screenshot tool | Expected by switchers; saves locally only | Persistent storage |
| Sound | Now its own section: 2.6 | Drivers' audio interface (3.3) |
| Network | Wi-Fi and wired, off until turned on | P4 networking |

**Calculator (built).** `kernel/x86_64/calculator_app.c`, opened from the
third link in the start menu's right column. It works like the Windows
standard calculator: each sign works out what came before it (2 + 3 x 4 =
gives 20), pressing = again repeats the last step, and CE clears only the
number being typed. The kernel has no floating point, so numbers are whole
numbers counted in millionths: up to 12 digits before the point and 6 after.
Anything bigger shows "Too big" rather than a wrong answer, and dividing by
zero says so. The keyboard works too: digits, + - * / = Enter, Backspace,
Esc to start over and Delete to clear the number being typed.

**Notepad (built).** `kernel/x86_64/notepad_app.c`, opened from the fourth
link in the start menu's right column. It has New and Save buttons, the
note's name (with a * while there are unsaved changes), a character count,
and a status line with the cursor's line and column. Text wraps at the
window's edge and uses the terminal's fixed-width font so columns line up.
Keys: arrows, Home and End (with Ctrl for the whole note), Backspace,
Delete, Enter, Ctrl+S to save and Ctrl+N for a new note. New asks twice
before it throws away unsaved text. Save writes the note to the in-memory
file system as /note1.txt, /note2.txt and so on, so it shows in Explorer.
Two limits come from Storage, and the window says so plainly: a note holds
256 characters (the file system's file size today) and notes are kept only
until restart. Both lift when P1 persistent storage lands; Notepad needs
no change beyond raising its capacity constant.

### 2.6 Sound: the audio menu and Settings > Sound

Asked for on Dec 15, 2026: a proper audio menu behind the taskbar volume
control, like the one switchers know from Windows, with surround sound and a
way into advanced device and driver settings.

**The audio menu** (a glass pop-up that opens from a speaker button at the
right end of the taskbar, the way the start menu opens from the orb):

- **Volume:** a slider from 0 to 100 with the number beside it, and the
  speaker icon as a mute button. The taskbar speaker shows the level with
  one to three waves, and a cross when muted.
- **Output:** the device sound plays on (speakers, headphones, a monitor
  over HDMI, a USB headset). One tap picks it.
- **Input:** the microphone in use, picked the same way, with its own mute.
- **Virtual surround:** one switch, "VIRTUAL SURROUND", with the line
  "7.1 SOUND IN HEADPHONES" under it. This is StarstruckOS's own
  feature: the sound engine mixes surround channels down to two ears so
  games and films sound like they come from around you. It is not anyone
  else's product and the screen names no other brand. Off by default,
  and greyed out when the output device can't use it.
- **Advanced sound settings:** a link at the bottom that opens Settings at
  the Sound page.
- Clicking outside, pressing Esc or pressing the speaker again closes it.
- The menu reads the sound state when it opens and after each change. It
  does not check on a timer, so it costs nothing while closed. When Drivers
  adds a change signal (a headset plugged in), that signal will wake the
  desktop to redraw the speaker.

**Settings > Sound** (the "advanced" screen, like Windows' Sound control
panel and Device Manager in one page):

- Every output and input device in a list, the default one marked.
- For the selected device: its driver's name and version, how it is
  connected (PCI, USB, HDMI, virtio), its sample rate and bit depth, and
  whether the driver is working.
- Buttons: "MAKE DEFAULT", "TURN OFF" / "TURN ON" and
  "RESTART" (restarts the driver). Choosing a different driver for a device comes later,
  once signed driver packages exist (Drivers with Security and recovery);
  until then the page says so instead of offering a button that can't work.

**How it is built.** The screens read and change sound through one small
interface, `kernel/x86_64/audio_source.h` (3.3). Until Drivers provide it,
a placeholder fills it with sample devices that do nothing, and both
screens say "SAMPLE DEVICES - NO SOUND DRIVER YET" so nobody is fooled.
The menu keeps its state in one fixed-size struct (well under 1 KiB) and
reads the device list only when it opens or when the interface says the
list changed; it costs nothing while closed.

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
8. **The PC's clock** (the real-time clock chip, read at boot and kept
   up by the timer), as UTC seconds, so Settings > Time and language and a
   taskbar clock can show the date and time in the chosen zone. Network
   time stays off unless the owner turns it on.

### 3.2 From Security and recovery (for the Updates and Security pages)

For Updates, the update service fills `struct starstruck_update_view`
from `page_status`, `rollback_status` and the owner's settings, and passes
the page's commands to `apply` (`kernel/x86_64/update_source.h`).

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
   The Security page reads these through `struct starstruck_security_view`
   and sends "make a recovery point" and "restart into recovery" as
   commands (`kernel/x86_64/security_source.h`); it also needs Secure Boot
   and the manifest check result from the loader.
4. **Settings store:** where the owner's choices (privacy switches, Fyxa
   permissions, update reminder) are saved and read back, with the same
   checks as `check-setup-defaults.py`. Until then Settings changes last
   only until restart, and the screen says so.

### 3.3 From Drivers (for the audio menu and Settings > Sound)

There is no audio driver or sound engine yet (ROADMAP: Audio). The desktop
needs one read call and a few small change calls. Everything is fixed size,
copied out, and safe to call from the desktop task about once a second;
none of it may block.

1. **A snapshot of the sound state**, filled into a struct the caller owns:
   - up to 4 output and 4 input devices, each with a stable id, a short
     name (up to 31 characters, plain ASCII), its kind (speakers,
     headphones, HDMI or DisplayPort, USB, built-in microphone, line in),
     its channel count, and whether it is the default and whether it is
     enabled;
   - output volume and input volume (0 to 100) and each one's mute;
   - whether virtual surround is supported on the current output and
     whether it is on;
   - a change counter that goes up whenever any of the above changes
     (a headset plugged in, the volume changed by a keyboard key), so the
     menu redraws only then.
2. **Set the volume** of output or input (0 to 100).
3. **Mute or unmute** output or input.
4. **Pick the default device** for output or input by id.
5. **Turn virtual surround on or off.** The mixing itself (surround down to
   two ears) lives in the sound engine, not in the desktop.
6. **Driver info for one device:** driver name, driver version, bus (PCI,
   USB, HDMI, virtio), PCI or USB vendor and device ids, sample rate, bit
   depth, and a status (working, not started, failed with a short reason).
7. **Enable or disable a device, and restart its driver.** These change the
   system, so once the privileged broker exists they must go through it
   and check that the owner asked.

Each call returns 1 for done or 0 for refused, so the screen can show
"COULD NOT CHANGE THIS" instead of guessing. The desktop reaches them
through a table of function pointers, so the placeholder can be swapped for
the real thing in one line of `kernel.c`.

## 4. Order of work

1. Done: this plan and the roadmap entry.
2. Done (#261): Settings window with the System and Privacy pages, opened
   from the fifth taskbar icon; the other pages say what they will hold.
   Then (#263): apps stay open when you switch, and the taskbar marks each.
3. Done: Task Manager with both tabs, using today's kernel data;
   Ctrl+Shift+Esc opens it from anywhere. CPU use waits for idle ticks
   from Kernel core (3.1). A start menu link follows separately.
4. Done: Updates and Security pages, on clearly marked placeholder data.
5. Accounts, Fyxa, Time and language pages. Time and language, Accounts and Personalization: done.
6. Calculator and Notepad: done.
7. File Explorer improvements, one at a time.
8. Sound (2.6): the audio interface with the placeholder and the audio
   menu's own code; then the taskbar speaker button and the pop-up wired
   in; then Settings > Sound. Each is its own pull request.

Each step is one pull request with host tests and a picture of the new
screen.
