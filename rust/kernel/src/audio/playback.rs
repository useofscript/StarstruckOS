//! The playback path: what every sound goes through between a program and
//! the sound card's driver. Design: `docs/architecture/audio.md`, 3 and 6.
//!
//! It turns stereo or 7.1 sound into the two channels the driver plays:
//!
//! - through StarstruckOS virtual surround when the menu has it on (only for
//!   headphones, see [`AudioEngine::surround_active`]);
//! - otherwise stereo passes through unchanged and 7.1 is mixed down to
//!   stereo, each channel at the same level surround gives it, so turning
//!   surround on or off does not jump the volume;
//! - then the menu's volume and mute, in software, when the sound card has
//!   no volume control of its own that the engine drives (with one, the card
//!   does it and the samples are left alone).
//!
//! Whole-number math, no heap, about 600 bytes per output stream.

use core::mem::size_of;

use crate::audio::engine::{AudioEngine, OUTPUT};
use crate::audio::surround::{
    CHANNELS_7_1, CHANNELS_STEREO, GAIN_SHIFT, GAINS_7_1, Surround, SurroundError, saturate,
};

/// Which ear each 7.1 channel goes to in the plain mix-down: 0 left,
/// 1 right, 2 both (centre and bass).
const DOWNMIX_EAR: [u8; CHANNELS_7_1] = [0, 1, 2, 2, 0, 1, 0, 1];

/// Software volume is Q16: 65 536 is full volume.
const VOLUME_SHIFT: u32 = 16;

/// The menu's volume as a Q16 gain: percent cubed, the same curve the sound
/// card's own volume control follows (60 * log10(percent / 100) dB).
pub fn volume_gain(percent: u8, muted: bool) -> u32 {
    if muted {
        return 0;
    }
    let p = u64::from(percent.min(100));
    ((p * p * p * (1 << VOLUME_SHIFT)) / 1_000_000) as u32
}

/// One output stream's playback state. Keep one per stream.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Playback {
    surround: Surround,
    /// Whether the last block went through surround; when surround is
    /// turned on again, its filters start from silence, not old sound.
    surround_was_on: bool,
}

const _: () = assert!(size_of::<Playback>() < 1024);

impl Default for Playback {
    fn default() -> Self {
        Self::new()
    }
}

impl Playback {
    pub const fn new() -> Self {
        Self {
            surround: Surround::new(),
            surround_was_on: false,
        }
    }

    /// Turns whole frames of interleaved 16-bit `input` with `channels`
    /// channels (2 or 8) into interleaved stereo `output`, following the
    /// engine's surround switch, volume and mute. Returns the number of
    /// frames written. A trailing partial frame is ignored.
    pub fn render(
        &mut self,
        engine: &AudioEngine,
        input: &[i16],
        channels: usize,
        output: &mut [i16],
    ) -> Result<usize, SurroundError> {
        if channels != CHANNELS_STEREO && channels != CHANNELS_7_1 {
            return Err(SurroundError::UnsupportedChannels);
        }
        let frames = input.len() / channels;
        if output.len() < frames * 2 {
            return Err(SurroundError::OutputTooSmall);
        }
        if engine.surround_active() {
            if !self.surround_was_on {
                self.surround.reset();
                self.surround_was_on = true;
            }
            self.surround.process(input, channels, output)?;
        } else {
            self.surround_was_on = false;
            mix_down(input, channels, &mut output[..frames * 2]);
        }
        if engine.output_control().is_none() {
            let snapshot = engine.snapshot();
            let gain = volume_gain(snapshot.volume[OUTPUT], snapshot.muted[OUTPUT] != 0);
            if gain != 1 << VOLUME_SHIFT {
                for sample in &mut output[..frames * 2] {
                    *sample = ((i32::from(*sample) * gain as i32) >> VOLUME_SHIFT) as i16;
                }
            }
        }
        Ok(frames)
    }
}

/// Stereo is copied; 7.1 is mixed down. `output` holds exactly the frames.
fn mix_down(input: &[i16], channels: usize, output: &mut [i16]) {
    if channels == CHANNELS_STEREO {
        output.copy_from_slice(&input[..output.len()]);
        return;
    }
    for (frame, out) in input
        .as_chunks::<CHANNELS_7_1>()
        .0
        .iter()
        .zip(output.as_chunks_mut::<2>().0.iter_mut())
    {
        let mut ears = [0i64; 2];
        for (channel, &sample) in frame.iter().enumerate() {
            let part = i64::from(sample) * i64::from(GAINS_7_1[channel]);
            match DOWNMIX_EAR[channel] {
                0 => ears[0] += part,
                1 => ears[1] += part,
                _ => {
                    ears[0] += part;
                    ears[1] += part;
                }
            }
        }
        out[0] = saturate(ears[0] >> GAIN_SHIFT);
        out[1] = saturate(ears[1] >> GAIN_SHIFT);
    }
}

#[cfg(test)]
mod tests {
    extern crate std;
    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::audio::engine::{DRIVER_WORKING, KIND_HEADPHONES, KIND_SPEAKERS, NewDevice};

    fn engine_with(kind: u8) -> AudioEngine {
        let mut engine = AudioEngine::new();
        engine
            .add_device(&NewDevice {
                direction: OUTPUT,
                kind,
                channels: 2,
                name: b"OUT",
                driver: b"Test",
                version: b"0.1",
                bus: b"PCI",
                vendor_id: 0,
                device_id: 0,
                sample_rate: 48_000,
                bits: 16,
                status: DRIVER_WORKING,
            })
            .unwrap();
        engine
    }

    fn tone(channels: usize, channel: usize, frames: usize) -> Vec<i16> {
        let mut input = vec![0i16; frames * channels];
        for n in 0..frames {
            input[n * channels + channel] = crate::drivers::hda_stream::tone_sample(n);
        }
        input
    }

    fn render(engine: &AudioEngine, input: &[i16], channels: usize) -> Vec<i16> {
        let mut output = vec![0i16; input.len() / channels * 2];
        let frames = Playback::new()
            .render(engine, input, channels, &mut output)
            .unwrap();
        assert_eq!(frames, input.len() / channels);
        output
    }

    #[test]
    fn volume_follows_the_cards_curve() {
        assert_eq!(volume_gain(100, false), 65_536);
        assert_eq!(volume_gain(50, false), 8_192); // 18 dB down
        assert_eq!(volume_gain(0, false), 0);
        assert_eq!(volume_gain(100, true), 0);
        assert_eq!(volume_gain(200, false), 65_536);
    }

    #[test]
    fn stereo_passes_through_at_full_volume() {
        let mut engine = engine_with(KIND_SPEAKERS);
        engine.set_volume(OUTPUT, 100).unwrap();
        let input = tone(2, 0, 256);
        assert_eq!(render(&engine, &input, 2), input);
    }

    #[test]
    fn software_volume_and_mute_when_the_card_has_none() {
        let mut engine = engine_with(KIND_SPEAKERS);
        engine.set_volume(OUTPUT, 50).unwrap();
        let input = vec![16_000i16; 64];
        let output = render(&engine, &input, 2);
        assert!(output.iter().all(|&s| s == 2_000));
        engine.set_mute(OUTPUT, 1).unwrap();
        assert!(render(&engine, &input, 2).iter().all(|&s| s == 0));
    }

    #[test]
    fn seven_one_mixes_down_by_side() {
        let mut engine = engine_with(KIND_SPEAKERS);
        engine.set_volume(OUTPUT, 100).unwrap();
        // Back left only: all in the left channel, at surround's level.
        let output = render(&engine, &tone(8, 4, 256), 8);
        assert!(output.chunks_exact(2).all(|f| f[1] == 0));
        let peak = output.iter().map(|s| s.unsigned_abs()).max().unwrap();
        // The negative peak rounds down, so it is one step bigger.
        assert_eq!(
            peak,
            ((-4096 * GAINS_7_1[4]) >> GAIN_SHIFT).unsigned_abs() as u16
        );
        // Centre: the same in both.
        let output = render(&engine, &tone(8, 2, 256), 8);
        assert!(output.chunks_exact(2).all(|f| f[0] == f[1]));
        // Everything at full scale at once saturates instead of wrapping.
        let output = render(&engine, &vec![i16::MAX; 8 * 16], 8);
        assert!(output.iter().all(|&s| s == i16::MAX));
    }

    #[test]
    fn headphones_with_surround_on_go_through_surround() {
        let mut engine = engine_with(KIND_HEADPHONES);
        engine.set_volume(OUTPUT, 100).unwrap();
        let input = tone(8, 6, 1024);
        let plain = render(&engine, &input, 8);
        engine.set_surround(1).unwrap();
        let output = render(&engine, &input, 8);
        assert_ne!(output, plain);
        let mut surround = Surround::new();
        let mut want = vec![0i16; output.len()];
        surround.process(&input, 8, &mut want).unwrap();
        assert_eq!(output, want);
        // Both ears hear a side-left sound, the left one louder.
        let level = |ear: usize| -> i64 {
            output[1024..]
                .chunks_exact(2)
                .map(|f| i64::from(f[ear]).abs())
                .sum()
        };
        assert!(level(1) > 0);
        assert!(level(0) * 2 > level(1) * 3);
    }

    #[test]
    fn surround_starts_clean_each_time_it_is_turned_on() {
        let mut engine = engine_with(KIND_HEADPHONES);
        engine.set_volume(OUTPUT, 100).unwrap();
        engine.set_surround(1).unwrap();
        let mut playback = Playback::new();
        let loud = vec![12_000i16; 64 * 8];
        let mut output = vec![0i16; 128];
        playback.render(&engine, &loud, 8, &mut output).unwrap();
        engine.set_surround(0).unwrap();
        playback.render(&engine, &loud, 8, &mut output).unwrap();
        engine.set_surround(1).unwrap();
        let silence = vec![0i16; 64 * 8];
        playback.render(&engine, &silence, 8, &mut output).unwrap();
        assert!(output.iter().all(|&s| s == 0), "no old sound leaks in");
    }

    #[test]
    fn rejects_bad_shapes() {
        let engine = engine_with(KIND_SPEAKERS);
        let mut playback = Playback::new();
        let mut output = [0i16; 4];
        assert_eq!(
            playback.render(&engine, &[0; 6], 3, &mut output),
            Err(SurroundError::UnsupportedChannels)
        );
        assert_eq!(
            playback.render(&engine, &[0; 6], 2, &mut output),
            Err(SurroundError::OutputTooSmall)
        );
    }
}
