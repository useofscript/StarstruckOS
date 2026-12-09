#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=\${AUDIO_BUILD_DIR:-"$ROOT/build/audio-root"}
TMP="$ROOT/build/audio-tmp"
SRC="$ROOT/audio/source"
THEME="$OUT/usr/share/sounds/starstruckos"
STARTUP="$THEME/startup"
STEREO="$THEME/stereo"
MASTERS="$THEME/masters"
VARIATIONS="$STARTUP/variations"
command -v python3 >/dev/null 2>&1 || { echo "python3 is required" >&2; exit 1; }
command -v ffmpeg >/dev/null 2>&1 || { echo "ffmpeg is required" >&2; exit 1; }
python3 -c 'import numpy, scipy' >/dev/null 2>&1 || {
  echo "Python packages numpy and scipy are required (python3-numpy, python3-scipy)." >&2
  exit 1
}
rm -rf "$TMP" "$OUT"
mkdir -p "$TMP/startup" "$TMP/events" "$STARTUP" "$STEREO" "$MASTERS" "$VARIATIONS"
python3 "$SRC/compose3.py" "$TMP/startup"
python3 "$SRC/sounds.py" "$TMP/events"
ffmpeg -nostdin -hide_banner -loglevel error -y -i "$TMP/startup/ps2-style-5s-raw.wav" \
  -af "loudnorm=I=-18:TP=-1.5:LRA=11" -ar 48000 -ac 2 -c:a pcm_s24le "$STARTUP/starstruckos-startup.wav"
ffmpeg -nostdin -hide_banner -loglevel error -y -i "$STARTUP/starstruckos-startup.wav" \
  -c:a libvorbis -q:a 6 "$STARTUP/starstruckos-startup.ogg"
ffmpeg -nostdin -hide_banner -loglevel error -y -i "$STARTUP/starstruckos-startup.wav" \
  -c:a flac -compression_level 8 "$STARTUP/starstruckos-startup.flac"
for variant in ps2-style-8s-full ps2-style-dark; do
  ffmpeg -nostdin -hide_banner -loglevel error -y -i "$TMP/startup/$variant-raw.wav" \
    -af "loudnorm=I=-18:TP=-1.5:LRA=11" -ar 48000 -ac 2 -c:a pcm_s24le \
    "$VARIATIONS/starstruckos-startup-$variant.wav"
done
for raw in "$TMP"/events/*.wav; do
  name=$(basename "$raw" .wav)
  ffmpeg -nostdin -hide_banner -loglevel error -y -i "$raw" \
    -af "loudnorm=I=-22:TP=-2:LRA=11" -ar 48000 -ac 2 -c:a pcm_s24le "$MASTERS/$name.wav"
  ffmpeg -nostdin -hide_banner -loglevel error -y -i "$MASTERS/$name.wav" \
    -c:a libvorbis -q:a 5 "$STEREO/$name.oga"
done
cp "$STARTUP/starstruckos-startup.ogg" "$STEREO/system-bootup.oga"
cp "$STARTUP/starstruckos-startup.ogg" "$STEREO/desktop-login.oga"
cp "$STEREO/desktop-logout.oga" "$STEREO/system-shutdown.oga"
cat > "$THEME/index.theme" <<'THEME'
[Sound Theme]
Name=StarstruckOS
Comment=Original electric-guitar system sounds for StarstruckOS
Directories=stereo

[stereo]
OutputProfile=stereo
THEME
install -d "$OUT/etc/starstruckos" "$OUT/usr/bin" "$OUT/usr/lib/starstruckos" "$OUT/usr/lib/systemd/user"
install -m 0644 "$ROOT/etc/starstruckos/startup-sound.conf" "$OUT/etc/starstruckos/startup-sound.conf"
install -m 0755 "$ROOT/usr/bin/starstruckos-startup-sound" "$OUT/usr/bin/starstruckos-startup-sound"
install -m 0755 "$ROOT/usr/lib/starstruckos/play-startup-sound" "$OUT/usr/lib/starstruckos/play-startup-sound"
install -m 0644 "$ROOT/usr/lib/systemd/user/starstruckos-startup-sound.service" "$OUT/usr/lib/systemd/user/starstruckos-startup-sound.service"
rm -rf "$TMP"
printf 'Generated StarstruckOS audio theme at %s\n' "$OUT"
