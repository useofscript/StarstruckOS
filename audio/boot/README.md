# Boot sound

`startup.ssbs` is the StarstruckOS startup theme as the kernel carries it:
24 kHz stereo, 4-bit IMA ADPCM, about 120 KB for five seconds. The kernel
builds it into its image and plays it once the desktop is up
(`rust/kernel/src/audio/boot_sound.rs`).

It is made from the full theme (`audio/source`, built by
`scripts/build-audio.sh`) with `scripts/encode-boot-sound.py`. Do not edit
it by hand. When the theme changes, the audio CI job (`make test-audio`)
warns that this file is out of date and prints its new contents as base64
between the `BEGIN BOOT SOUND BASE64` and `END BOOT SOUND BASE64` lines.
Decode those lines with `base64 -d` into this file, or run the encoder
yourself if you have the audio tools.
