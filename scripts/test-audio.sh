#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
STAGE=${AUDIO_BUILD_DIR:-"$ROOT/build/audio-root"}
THEME="$STAGE/usr/share/sounds/starstruckos"
STEREO="$THEME/stereo"
[ -s "$THEME/index.theme" ]
[ -s "$THEME/startup/starstruckos-startup.wav" ]
[ -s "$THEME/startup/starstruckos-startup.ogg" ]
[ -s "$THEME/startup/starstruckos-startup.flac" ]
for event in \
  system-bootup desktop-login desktop-logout system-shutdown \
  device-added device-removed device-added-failure \
  dialog-error dialog-warning dialog-information message-new-instant \
  complete battery-low audio-volume-change screen-capture trash-empty bell
do
  file="$STEREO/$event.oga"
  [ -s "$file" ] || { echo "Missing audio event: $event" >&2; exit 1; }
  details=$(ffprobe -v error -select_streams a:0 -show_entries stream=sample_rate,channels -of csv=p=0 "$file")
  [ "$details" = "48000,2" ] || { echo "Unexpected audio format for $event: $details" >&2; exit 1; }
done
for script in "$ROOT/scripts/build-audio.sh" "$ROOT/scripts/install-audio.sh" \
  "$ROOT/usr/bin/starstruckos-startup-sound" "$ROOT/usr/lib/starstruckos/play-startup-sound"
do
  sh -n "$script"
done
duration=$(ffprobe -v error -show_entries format=duration -of default=nw=1:nk=1 "$THEME/startup/starstruckos-startup.ogg")
awk -v d="$duration" 'BEGIN { exit !(d >= 4.9 && d <= 5.1) }' || {
  echo "Official startup sound must be approximately five seconds (got $duration)." >&2
  exit 1
}
# The kernel's small copy of the startup theme (audio/boot/startup.ssbs).
# When it no longer matches the theme, print its new contents so it can be
# updated without installing the audio tools.
python3 "$ROOT/scripts/encode-boot-sound.py" "$THEME/startup/starstruckos-startup.wav" \
  "$ROOT/build/boot-sound.ssbs"
if ! cmp -s "$ROOT/build/boot-sound.ssbs" "$ROOT/audio/boot/startup.ssbs"; then
  echo "::warning::audio/boot/startup.ssbs does not match the startup theme. Its new contents follow as base64 between the BOOT SOUND lines; decode them with base64 -d into audio/boot/startup.ssbs."
  echo "BEGIN BOOT SOUND BASE64"
  base64 "$ROOT/build/boot-sound.ssbs"
  echo "END BOOT SOUND BASE64"
fi
echo "StarstruckOS audio generation, event inventory, formats, and scripts passed."
