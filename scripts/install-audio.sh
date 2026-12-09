#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
STAGE=\${AUDIO_BUILD_DIR:-"$ROOT/build/audio-root"}
DEST=\${DESTDIR:-/}
[ -d "$STAGE/usr/share/sounds/starstruckos" ] || {
  echo "Audio assets are missing. Run 'make audio-assets' first." >&2
  exit 1
}
install -d "$DEST"
cp -a "$STAGE/." "$DEST/"
printf 'Installed StarstruckOS audio files under %s\n' "$DEST"
