# StarstruckOS system audio

StarstruckOS has an original electric-guitar sound identity, using the selected
eight-second PS2-style startup composition and a coordinated set of system event sounds.
The startup riff is original and takes only broad atmospheric inspiration from
classic console startup audio; it does not sample or reproduce another product's
sound.

## Included events

| Event | Purpose |
|---|---|
| system-bootup / desktop-login | Startup and session login |
| desktop-logout / system-shutdown | Logout and shutdown |
| device-added / device-removed | USB and other device connect/disconnect |
| device-added-failure | Device initialization failure |
| dialog-error / dialog-warning | Error and warning feedback |
| dialog-information | General information |
| message-new-instant | New message |
| complete | Task or operation completed |
| battery-low | Low battery warning |
| audio-volume-change | Volume adjustment feedback |
| screen-capture | Screenshot feedback |
| trash-empty | Empty trash |
| bell | Generic system or terminal bell |

All event sounds are generated from the same guitar synthesis engine and musical
palette. Standard sound-theme event names allow compatible desktop environments
and sound-event frameworks to discover the assets.

## Formats and generated files

The official startup master is the full eight-second PS2-style take, encoded as
48 kHz, stereo, 24-bit PCM WAV, with Ogg Vorbis and FLAC playback/distribution
formats. The five-second and darker five-second takes are retained as WAVs under
startup/variations/.

System events are installed as 48 kHz stereo Ogg Vorbis files in
/usr/share/sounds/starstruckos/stereo/; lossless event masters are retained
under masters/. The freedesktop sound-theme descriptor is
/usr/share/sounds/starstruckos/index.theme.

The generated audio is not checked into Git as opaque binaries. Its complete
composition source is kept in audio/source/, and the build script recreates
the selected audio assets.

## Build dependencies

On Debian/Ubuntu:

    sudo apt-get install -y python3-numpy python3-scipy ffmpeg

Generate and validate the theme:

    make audio-assets
    make test-audio

Stage it into a target root filesystem:

    make install-audio DESTDIR=/tmp/starstruckos-root

Omit DESTDIR only when intentionally installing into the current system root.
The build does not enable services or change desktop settings.

## Startup playback controls

The optional command is:

    starstruckos-startup-sound status
    starstruckos-startup-sound disable
    starstruckos-startup-sound enable
    starstruckos-startup-sound test

System defaults live in /etc/starstruckos/startup-sound.conf. Per-user
settings in ~/.config/starstruckos/startup-sound.conf override system defaults.
The desktop-login startup event is supplied by the sound theme and plays when
the desktop's event-sound setting is enabled. The optional fallback user service
is not enabled automatically. Its ENABLED setting defaults to 1; the CLI toggle
controls that fallback service, not the desktop's own login event. Playback is
best-effort and non-blocking. If the audio server, player, or output device is
unavailable, startup continues silently.

The optional starstruckos-startup-sound.service is a systemd user service.
It is not enabled automatically. Use it only when the desktop does not already
play the desktop-login event; enabling both mechanisms can play the riff
twice. To enable the fallback for the current user, run:

    systemctl --user enable starstruckos-startup-sound.service

To enable it for all user accounts in a system image, use:

    systemctl --global enable starstruckos-startup-sound.service

Disable it with the corresponding systemctl disable command. The service starts
after the graphical session and does not participate in kernel or bootloader
initialization.

## Selecting the theme

Select starstruckos as the sound theme and enable event sounds in the desktop
environment. Example commands:

    # GNOME-compatible settings
    gsettings set org.gnome.desktop.sound theme-name 'starstruckos'
    gsettings set org.gnome.desktop.sound event-sounds true

    # KDE Plasma
    kwriteconfig6 --file kdeglobals --group Sounds --key Theme starstruckos

USB connect/disconnect events should be emitted by the desktop's device manager
or event framework. The sound theme supplies the event assets; it does not
install a privileged udev rule or attempt to play audio from kernel space.

## Current OS limitation

The current StarstruckOS milestone is a BIOS kernel experiment plus an
x86-64 UEFI application foundation. It does not yet have an audio driver,
audio server, graphical session, or user-session manager. This change adds the
sound assets, reproducible generator, packaging/install targets, and optional
user-session playback integration. Actual audible playback becomes available
when the user-space audio stack and desktop session are implemented.

Audio is never a boot prerequisite. The kernel and bootloader do not load
sound files, initialize an audio device, or wait for playback.
