# Audio: drivers, mixer, virtual surround and driver management

Status: design (Dec 15, 2026). Owned by the device-drivers work. The screens
(the volume flyout, the audio menu, Settings > Sound and the device list) are
built by the Desktop work; this page defines what sits under them and the calls
those screens make. Section 5 is written for that work.

## 1. What we are building

Clicking the volume icon should open an audio menu where a person can:

- move the volume slider and mute;
- pick which output (speakers, headphones) and which input (microphone) to use;
- turn on StarstruckOS virtual surround for headphones;
- open advanced settings, like Windows' Sound control panel and Device
  Manager, to see each device, its format, which driver runs it, and turn a
  device off or on where that is safe.

Everything runs on the computer. No driver, mixer or settings page sends any
data anywhere, asks a server for device names, or records what is played.

## 2. Rules every audio part follows

1. **Missing audio never blocks boot.** No sound card, a broken codec or a
   driver error leaves the system running with an empty device list. Every
   driver step has a time limit and gives up quietly, with one line in the
   debug log.
2. **Small and fixed.** No heap. Every table has a fixed size (4 audio
   devices each way, as the menu's interface allows). The audio engine is
   1248 bytes; the surround engine under 4 KiB.
3. **Cheap at run time.** Mixing and surround use whole-number (fixed-point)
   math, which is fast in the kernel and gives the same result on every
   machine. Surround costs about 16 small filters per sample at 48 kHz.
4. **Private.** Nothing leaves the machine. Device names come from a table
   built into the OS, not from the internet.
5. **One way in.** The screens only use the calls in section 5. They never
   touch hardware registers or driver tables.
6. **QEMU first.** Drivers are tested in QEMU with OVMF. Real hardware comes
   later, with a published list of what has been tested.

## 3. The layers

```
Desktop: volume flyout, audio menu, Settings > Sound, Devices page
                |  calls in section 5 (C ABI, fixed-size structs)
Audio core (Rust, no heap): mixer, device list, virtual surround
                |
Audio drivers (Rust): Intel HD Audio first, virtio-sound later
                |
PCI (existing code: kernel/x86_64/pci.c, rust/kernel/src/virtio/pci.rs)
```

- **Drivers** find the hardware, start it, and turn a stream of samples into
  sound. They report each output and input they find to the audio core.
- **Audio core** keeps the device list, the default output and input, each
  device's volume and mute, and the surround setting. It applies volume and
  surround to the samples before the driver plays them.
- Today the audio core is a library inside the kernel, because processes and
  messages between them (roadmap P3) do not exist yet. When they do, it moves
  into the user-space audio service (roadmap P6). The calls in section 5 keep
  the same shape then, so the screens do not need to change much.

Code:

| Part | File |
| --- | --- |
| The menu's interface (Desktop work) | `kernel/x86_64/audio_source.h`, plan in `builtin-apps.md` 3.3 |
| Audio engine: the real backend behind that interface | `rust/kernel/src/audio/engine.rs`, C header `kernel/x86_64/audio_engine.h` |
| Virtual surround | `rust/kernel/src/audio/surround.rs`, table made by `scripts/surround-coefficients.py` |
| Playback path: surround or mix-down, then software volume | `rust/kernel/src/audio/playback.rs` |
| Intel HD Audio driver | `rust/kernel/src/drivers/hda.rs` (finding it), `hda_controller.rs` (starting it), `hda_codec.rs` (reading its jacks, routing a converter to a jack), `hda_stream.rs` (playing a stream); PIT clock in `pic_pit.rs`; C header `kernel/x86_64/hda_probe.h` |
| Whole-system device list | `rust/kernel/src/drivers/device_list.rs`, C header `kernel/x86_64/device_list.h`; plan in `device-list.md` |

## 4. Drivers

### 4.1 Intel High Definition Audio (first)

HD Audio is what almost every PC since 2004 uses for its built-in sound, and
QEMU emulates it (`-device ich9-intel-hda -device hda-output`). It is a PCI
device with class 0x04, subclass 0x03.

Steps, each its own small change:

1. **Find it.** During the PCI scan, note class 0x0403 functions. Read only.
2. **Start it.** Map its registers, reset the controller, and read which
   codecs answered. Give up after a time limit; never stop boot.
3. **Learn the codec.** Send codec commands through the command ring
   (CORB/RIRB) to find the output converters (DACs), input converters (ADCs)
   and the pins they connect to (speaker, headphone jack, line out,
   microphone). Each usable pin becomes one device in the audio core.
4. **Play.** Set up one output stream at 48 kHz, 16-bit stereo, with a small
   ring of buffers (two 4 KiB halves, about 21 ms each). In QEMU the test
   records what was played to a WAV file and checks it is not silent.
5. **Record.** The same for one input stream (see "Recording" below).

Interrupts are not needed at first: the driver checks the stream position
when the mixer asks for more samples.

How start-up works today (steps 2 and 3, Dec 15, 2026): after the PCI scan,
the kernel maps the first controller's 16 KiB register window and lends it
one 4 KiB page for the two command rings (commands at offset 0, answers at
offset 1 KiB). Rust takes the controller out of reset, asks each codec that
answered for its jacks using only "get" commands, then stops the rings and
puts the controller back into reset; the kernel turns bus mastering off and
takes the page back. Every wait has a fixed polling budget, so a broken
controller costs at most a fraction of a second of boot and only means no
sound. If the rings refuse to stop, the page is kept out of use for good.
The jack list is at most 8 entries (28 bytes each); nothing stays in memory
once start-up is done. Two habits of QEMU's controller shape the code: it
only raises the "answer ready" flag when the answer ring's response-flag bit
is on, and it sends the next answer only after that flag is cleared. So the
driver turns the bit on (no CPU interrupt follows, since the controller's
global interrupt enable stays off) and clears the flag after every answer.

**Boot self-checks run only in the QEMU test run (Dec 21, 2026).** The test
tone and the microphone check below run only when the automated test run
starts QEMU with `-fw_cfg name=opt/starstruck/selftest,string=1`
(`rust/kernel/src/drivers/qemu_fw_cfg.rs`; QEMU's fw_cfg ports are only
touched when the CPU reports QEMU's or KVM's hypervisor). A normal boot, in
QEMU or on a real PC, plays no test tone and never opens the microphone; the
log says "HD Audio boot self-checks off".

**Startup theme (step 9, Dec 21, 2026).** Once the desktop is first idle,
the kernel plays the StarstruckOS startup theme on the output kept on for
the volume slider. The theme is built into the kernel image as
`audio/boot/startup.ssbs`: five seconds at 24 kHz stereo in 4-bit IMA
ADPCM, 117 KB (`scripts/encode-boot-sound.py` makes it from the full theme;
`audio/boot/README.md` says how to refresh it). Decoded whole it would be
about 1 MB, so it never is. `rust/kernel/src/audio/boot_sound.rs` decodes
it bit by bit back to 48 kHz, and `rust/kernel/src/drivers/hda_player.rs`
keeps a ring of 16 pages (64 KiB, about a third of a second) that the
controller loops over. The kernel's idle loop, which wakes 100 times a
second, calls the player, and it refills each page after the controller
has played it. The samples go through the playback path (section 3), so
surround, volume and mute apply. When the theme is over, or if the stream
stalls, runs too slowly or will not start, the stream is stopped and reset,
the converter's tag goes back to 0, bus mastering goes off and all 17 pages
(68 KiB with the buffer list) are freed. It starts after the idle report,
so boot time and the idle memory figure are measured without it. Only
QEMU's virtual codec keeps an output on, so real sound cards stay silent
until they are tested. No input is touched.

Test tone (step 4, Dec 15, 2026): when the codec is QEMU's virtual one
(vendor 0x1AF4), the kernel also lends a 4 KiB sample page and Rust plays a
quiet 750 Hz tone (peak about -18 dB below full scale) for a quarter of a
second before stopping the rings. The page holds exactly 16 cycles, so it
loops without a click; the buffer list (two 2 KiB halves) sits at offset
3 KiB of the ring page. The codec route is found by following the jack's
connection list to a converter (straight, or through one mixer or
selector); the converter is given stream tag 1 and the format, amps go to
0 dB (no boost), and the jack is switched on. Progress is the controller's
own position counter; time comes from reading the PIT's counter, so no
interrupt is needed. The wait stops after 1 second even if the stream does
not move, and stops at once if the PIT clock stops. Afterwards the jack is
switched off, the converter muted and detached, and the stream reset. A
real sound card never plays the tone (no beep at start-up); if a stream
refuses to stop, both pages are kept out of use for good.

Recording (step 5, Dec 21, 2026): the route from an input jack to an input
converter (ADC) is found the same way, backwards: an ADC whose connection
list holds the jack, straight or through one mixer or selector. Opening it
switches the jack's input on, sets the amps on the way to 0 dB (no boost)
and gives the ADC stream tag 1 on input stream 0, which fills the sample
page as a ring. Closing it switches the jack off, takes the ADC off the
stream and mutes it. The microphone is off unless something asks for it:
listing a jack never switches it on.

In the QEMU test run only, on QEMU's virtual codec, the driver checks
recording once:
it picks the first microphone (or else the first other input), wipes the
sample page, records a tenth of a second, switches the input off and wipes
the page again before handing it back. Nothing recorded is kept, looked at
or sent anywhere. A real sound card's microphone is never switched on at
start-up. QEMU's WAV sound backend cannot feed a microphone, so the test
machine has a second codec on the silent `none` backend (section 9) and the
check records silence from it; what it shows is that sound comes in.

### 4.2 virtio-sound (later)

QEMU also offers virtio-sound. It reuses the virtio queue code the storage
work already has. HD Audio comes first because real PCs have it; virtio-sound
is a cheap second driver for virtual machines.

### 4.3 Other hardware

USB audio (headsets, USB DACs) needs the USB stack first. HDMI and
DisplayPort audio come through the GPU's own HD Audio function and will show
up through the same driver once the GPU work exists.

## 5. For the Desktop and Settings work

The Desktop work already defined what the screens need
(`builtin-apps.md` section 3.3) and the interface they call:
`struct starstruck_audio_backend` in `kernel/x86_64/audio_source.h`, a table
of function pointers with a placeholder that shows sample devices. The
drivers work does not add a second interface. It provides the real backend
for that same table.

### 5.1 Switching from the placeholder to real sound

```c
#include "audio_engine.h"

static struct starstruck_audio_engine audio_engine;

starstruck_audio_engine_init(&audio_engine);
starstruck_audio_engine_attach(&audio_engine, &audio_backend);
```

`audio_backend` is the `struct starstruck_audio_backend` the menu already
uses. After the attach call every menu call goes to the engine. Until a
driver finds hardware the device lists are empty and `sample_data` is 0, so
the menu shows "no sound devices" rather than sample ones.

`kernel.c` does this (Dec 15, 2026): it sets the engine up before the PCI
scan, the HD Audio driver adds the jacks it found
(`starstruck_rust_hda_add_to_engine` in `hda_probe.h`), and the desktop
attaches the engine where it used to install the placeholder. In QEMU the
menu lists LINE OUT, SPEAKERS, LINE IN and MICROPHONE (the test machine has
two codecs, see section 9); with no sound card it shows "no sound
devices". The placeholder stays in `audio_source.c` for the screens' host
tests.

Volume and mute reach the sound card (step 5b, Dec 15, 2026). On QEMU's
codec the driver leaves the first output switched on after start-up (muted,
no stream), keeps the controller out of reset and the register window
mapped, and turns bus mastering off. The engine then calls the driver
whenever the volume, mute or default output changes, and the driver sets the
output's amp with one immediate command (no rings, no DMA): 100% is 0 dB,
lower settings follow the same curve as playback (50% is 18 dB down), and
mute uses the amp's mute switch. A jack that is not the default output is
muted. If the card stops answering, Settings shows the device as failed with
"Sound card stopped answering". At start-up the kernel checks it once (100%,
50%, mute, then back) and logs what the card held. A real sound card still
goes back into reset after start-up, so its slider only changes software
gain for now; switching real cards on waits for real-hardware testing.

### 5.2 How the engine answers each call

All calls return 1 for done and 0 for refused, as `audio_source.h` says.

| Call | What the engine does | Refused when |
| --- | --- | --- |
| `snapshot` | Copies its state. `generation` goes up on every change, including a device being plugged in or removed by a driver. | Null pointer. |
| `set_volume` | Stores 0 to 100 for output or input. Playback turns it into loudness on a curve (percent cubed), so 50% sounds about half as loud. | Above 100, bad direction. |
| `set_mute` | Stores mute for output or input. | Bad direction. |
| `set_default` | Makes that device the one used. Exactly one default per direction while any device is turned on. | Unknown id, id of the other direction, device turned off. |
| `set_surround` | Turns virtual surround on or off. `surround_supported` is 1 only while the default output is headphones; choosing speakers turns surround off. | Turning on while not supported. |
| `driver_info` | Fills driver name, version, bus, vendor and device ids, sample rate, bits, status, and the failure reason. | Unknown id. |
| `set_enabled` | Turns a device off or on. If the default is turned off, the next device that is on becomes the default. | Unknown id; turning on a device whose driver failed. |
| `restart_driver` | Starts the device's driver again. For the HD Audio output whose volume follows the menu (QEMU's codec): resets the controller, switches the output back on and puts the menu's volume on it; the device shows as working and turned on. | Devices whose driver cannot restart (inputs, real sound cards for now); a restart that does not work leaves the device off with "Restart did not work". |

Device names are uppercase plain ASCII, as the menu's font needs; the
engine converts what drivers report.

### 5.3 Memory

The engine is 1248 bytes of kernel memory, reserved by the kernel. The menu's
own copy of a snapshot is 336 bytes.

## 6. StarstruckOS virtual surround

Razer's 7.1 surround is closed, so StarstruckOS has its own. It makes sound
in ordinary stereo headphones seem to come from speakers placed around you.

**How it works.** Each of the eight 7.1 channels is treated as a speaker at a
fixed angle (front left 30 degrees, centre 0, front right 30, side 90 each
way, rear 135 each way, and the bass channel mixed into the front). For each
ear, each speaker's sound gets:

- a small delay, because sound reaches the far ear later (up to about 0.7 ms);
- a head-shadow filter, because the head blocks high sounds from the far
  side more than low ones;
- a gain, so the near ear hears it louder.

This is the "spherical head" model (Brown and Duda, *A Structural Model for
Binaural Sound Synthesis*, IEEE 1998). It is described in published papers,
needs no measured data, and so has no licence question. It costs a few small
filters per sample.

Stereo music and games that only send two channels are placed on the two
front speakers, with a little of each fed to the rear pair for space.

**Where it runs.** Every sound goes through the playback path
(`playback.rs`) on its way to the driver. With surround on (headphones
only), stereo or 7.1 goes through the surround engine. With it off, stereo
passes through unchanged and 7.1 is mixed down to stereo, each channel at
the level surround gives it, so switching surround does not jump the
volume. Turning surround back on starts its filters from silence. Then,
when the sound card has no volume control that the engine drives (real
cards for now), the menu's volume and mute are applied to the samples with
the same curve the card's own control uses. About 600 bytes per stream.

Programs cannot play sound yet (that waits for processes, roadmap P3), so
today the one real stream is the boot test tone in QEMU. It is played from
the side-left virtual speaker through surround, and the QEMU test checks
the recording: the left channel must be louder than the right (about 1.5
times), which shows surround reaching the card.

**Later option.** Measured head responses can make placement sharper. If we
add them, we use a set with a clear open licence and cite it here (for
example the SADIE II database from the University of York, Apache 2.0). Not
needed for the first version.

**Limits we are honest about.** Virtual surround is a trick on the ear; it
works best with headphones and varies by person. It is off by default.

## 7. Driver management (like Device Manager)

The read-only list is built (Dec 21, 2026): see `device-list.md`. Turning
devices off, described below, is not built.

For sound devices, the menu's interface already covers this: `driver_info`,
`set_enabled` and `restart_driver` (section 5). A later page can list all
hardware, not only sound, the way Windows' Device Manager does. It would be
one read-only snapshot plus one action, offered to the Desktop work first:

- each entry: category (audio, display, input, storage, USB, network,
  bridge, other), where it sits (PCI bus, device and function, or built in),
  vendor and device numbers, a short name from a table built into the OS,
  the driver bound to it (or none), its state (running, turned off, no
  driver, error), and whether it may be turned off;
- one action: turn a device off or on.

**Safety rules for turning a device off** (sound devices follow them too):

- Never the disk the system started from, the display in use, the interrupt
  and timer controllers, or the last working keyboard or pointer. These show
  the reason instead of the button.
- Sound, USB and network devices may be turned off and back on.
- Turning a device off stops its driver and turns off its access to memory
  (bus mastering) before the change is reported as done.
- Once the privileged broker exists (roadmap P3), the change goes through it
  and checks that the owner asked.
- The choice lasts for this session; keeping it across restarts waits for
  persistent settings (roadmap P6).

Installing or replacing drivers is not offered: drivers are part of the OS
and come with signed updates.

## 8. Order of work

| Step | What | Status |
| --- | --- | --- |
| 1 | This page, the audio engine behind the menu's interface, roadmap items | Done (Dec 15, 2026) |
| 2 | Find HD Audio controllers in the PCI scan; QEMU test adds one | Done (Dec 15, 2026) |
| 3 | Reset the controller, read the codecs, list outputs and inputs | Done (Dec 15, 2026) |
| 4 | Play a test tone in QEMU, checked from a recorded WAV file | Done (Dec 15, 2026) |
| 5a | The sound menu lists the jacks the HD Audio driver found | Done (Dec 15, 2026) |
| 5b | Apply volume and mute to the sound card | Done (Dec 15, 2026), QEMU's codec only |
| 5c | "Restart driver" for the HD Audio output, checked at every QEMU boot | Done (Dec 16, 2026), QEMU's codec only |
| 6 | Virtual surround engine with host tests | Done (Dec 15, 2026) |
| 6b | Playback path (surround, mix-down, software volume); the QEMU test tone goes through surround | Done (Dec 21, 2026) |
| 7 | Whole-system device list (read-only), see `device-list.md` | Done (Dec 21, 2026) |
| 8a | Microphone recording through HD Audio, checked once at boot in QEMU | Done (Dec 21, 2026), QEMU's codec only |
| 9 | Startup theme at boot, streamed through a 16-page ring | Done (Dec 21, 2026), QEMU's codec only |
| 8b | Programs recording through the engine, virtio-sound | Later |

## 9. Tests

- Rust unit tests for every rule in the engine and surround code
  (`cargo test -p starstruck-kernel`), including the backend table itself.
- Once the menu's interface is on `main`, a C test that attaches the engine
  to a `struct starstruck_audio_backend` and drives it through the
  `audio_source.h` wrappers.
- QEMU boot test (`make test-uefi`): with an HD Audio controller and a
  `hda-duplex` codec (codec 0, its line out recorded to a WAV file) and an
  `hda-micro` codec (codec 1, speakers and a microphone, on QEMU's silent
  `none` sound backend, which unlike the WAV backend can also feed a
  microphone), the log shows it found, started, and all four jacks listed, and the test tone played; QEMU records the line out to
  `build/hda-tone.wav` and the test checks that the recording is not
  silent and that its left channel is louder than its right (the tone
  comes from the side-left virtual speaker through surround). The log also
  shows the microphone check: bytes recorded from codec 1's microphone,
  the recording wiped, and the microphone off. Then the startup theme:
the log shows it playing and finished (240 000 frames, pages freed,
microphone untouched), and the WAV file holds more than 4.5 seconds of
sound with the theme in it. The tone's left-louder check looks only at the
first 8000 frames, which are the tone. Without a sound card, boot finishes
the same as before and the log says the startup sound was skipped.
