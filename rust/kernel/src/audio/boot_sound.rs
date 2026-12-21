//! The StarstruckOS startup theme, as the kernel carries and plays it.
//!
//! The theme is composed in `audio/source` and built by
//! `scripts/build-audio.sh` (48 kHz stereo). `scripts/encode-boot-sound.py`
//! turns it into `audio/boot/startup.ssbs`: 24 kHz stereo, 4-bit IMA ADPCM,
//! about 120 KB for five seconds. This module decodes that file and doubles
//! the rate back to 48 kHz (4-point cubic interpolation) a block at a time,
//! so playing it needs no buffer beyond the driver's ring. Whole-number
//! math, no heap.

/// The theme, built into the kernel image.
pub static STARTUP_THEME: &[u8] = include_bytes!("../../../../audio/boot/startup.ssbs");

pub const MAGIC: &[u8; 4] = b"SSBS";
pub const HEADER_BYTES: usize = 24;
pub const VERSION: u16 = 1;
pub const CHANNELS: usize = 2;
/// The rate the file holds; playback is twice this.
pub const FILE_RATE: u32 = 24_000;
pub const OUTPUT_RATE: u32 = 48_000;

const STEPS: [i32; 89] = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
    2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
    10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
];
const INDEX_CHANGE: [i32; 8] = [-1, -1, -1, -1, 2, 4, 6, 8];

/// One channel's ADPCM decoder.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct Adpcm {
    predictor: i32,
    index: i32,
}

impl Adpcm {
    fn decode(&mut self, nibble: u8) -> i16 {
        let step = STEPS[self.index as usize];
        let mut delta = step >> 3;
        if nibble & 4 != 0 {
            delta += step;
        }
        if nibble & 2 != 0 {
            delta += step >> 1;
        }
        if nibble & 1 != 0 {
            delta += step >> 2;
        }
        self.predictor = if nibble & 8 != 0 {
            self.predictor - delta
        } else {
            self.predictor + delta
        }
        .clamp(i16::MIN as i32, i16::MAX as i32);
        self.index = (self.index + INDEX_CHANGE[(nibble & 7) as usize]).clamp(0, 88);
        self.predictor as i16
    }
}

/// Why a file was not accepted.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BootSoundError {
    TooShort,
    BadMagic,
    Unsupported,
    Truncated,
}

/// A decoder over one `.ssbs` file, giving 48 kHz stereo frames.
#[derive(Clone, Debug)]
pub struct BootSound<'a> {
    data: &'a [u8],
    /// File frames, and the next one to decode.
    frames: u32,
    next: u32,
    channels: [Adpcm; CHANNELS],
    /// Per channel, the last four decoded samples: x[n-1], x[n], x[n+1],
    /// x[n+2], the window the interpolation needs.
    window: [[i32; 4]; CHANNELS],
    /// Output frames still to give from the current window: 2, 1 or 0.
    pending: u8,
    /// File frames moved past `x[n]` so far.
    centre: u32,
}

impl<'a> BootSound<'a> {
    pub fn new(data: &'a [u8]) -> Result<Self, BootSoundError> {
        if data.len() < HEADER_BYTES {
            return Err(BootSoundError::TooShort);
        }
        if &data[..4] != MAGIC {
            return Err(BootSoundError::BadMagic);
        }
        let u16_at = |at: usize| u16::from_le_bytes([data[at], data[at + 1]]);
        let u32_at =
            |at: usize| u32::from_le_bytes([data[at], data[at + 1], data[at + 2], data[at + 3]]);
        if u16_at(4) != VERSION || u16_at(6) as usize != CHANNELS || u32_at(8) != FILE_RATE {
            return Err(BootSoundError::Unsupported);
        }
        let frames = u32_at(12);
        if data.len() - HEADER_BYTES < frames as usize {
            return Err(BootSoundError::Truncated);
        }
        let mut sound = Self {
            data,
            frames,
            next: 0,
            channels: [
                Adpcm {
                    predictor: i16::from_le_bytes([data[16], data[17]]) as i32,
                    index: (data[20] as i32).min(88),
                },
                Adpcm {
                    predictor: i16::from_le_bytes([data[18], data[19]]) as i32,
                    index: (data[21] as i32).min(88),
                },
            ],
            window: [[0; 4]; CHANNELS],
            pending: 0,
            centre: 0,
        };
        // Prime the window with x[0], x[0], x[1], x[2].
        let first = sound.decode_next();
        for (ch, &value) in first.iter().enumerate() {
            sound.window[ch] = [value, value, 0, 0];
        }
        for slot in 2..4 {
            let value = sound.decode_next();
            for ch in 0..CHANNELS {
                sound.window[ch][slot] = value[ch];
            }
        }
        sound.pending = if frames == 0 { 0 } else { 2 };
        Ok(sound)
    }

    /// The next file frame, or silence past the end.
    fn decode_next(&mut self) -> [i32; CHANNELS] {
        if self.next >= self.frames {
            return [0; CHANNELS];
        }
        let byte = self.data[HEADER_BYTES + self.next as usize];
        self.next += 1;
        [
            self.channels[0].decode(byte & 0xF) as i32,
            self.channels[1].decode(byte >> 4) as i32,
        ]
    }

    /// Output frames this sound gives in all: twice the file's.
    pub fn output_frames(&self) -> u32 {
        self.frames.saturating_mul(2)
    }

    /// Writes up to `out.len() / 2` interleaved 48 kHz stereo frames.
    /// Returns how many; 0 once the sound is over.
    pub fn fill(&mut self, out: &mut [i16]) -> usize {
        let mut written = 0;
        for frame in out.as_chunks_mut::<2>().0.iter_mut() {
            if self.pending == 0 {
                self.centre += 1;
                if self.centre >= self.frames {
                    break;
                }
                let value = self.decode_next();
                for (ch, window) in self.window.iter_mut().enumerate() {
                    window.rotate_left(1);
                    window[3] = value[ch];
                }
                self.pending = 2;
            }
            for (ch, sample) in frame.iter_mut().enumerate() {
                let [a, b, c, d] = self.window[ch];
                *sample = if self.pending == 2 {
                    b as i16
                } else {
                    // Halfway between x[n] and x[n+1].
                    ((9 * (b + c) - (a + d)) >> 4).clamp(i16::MIN as i32, i16::MAX as i32) as i16
                };
            }
            self.pending -= 1;
            written += 1;
        }
        written
    }
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;
    use std::vec;
    use std::vec::Vec;

    /// The encoder, as `scripts/encode-boot-sound.py` writes it.
    fn encode(samples: &[[i16; 2]]) -> Vec<u8> {
        let mut out = Vec::new();
        out.extend_from_slice(MAGIC);
        out.extend_from_slice(&VERSION.to_le_bytes());
        out.extend_from_slice(&2u16.to_le_bytes());
        out.extend_from_slice(&FILE_RATE.to_le_bytes());
        out.extend_from_slice(&(samples.len() as u32).to_le_bytes());
        let first = samples.first().copied().unwrap_or([0, 0]);
        out.extend_from_slice(&first[0].to_le_bytes());
        out.extend_from_slice(&first[1].to_le_bytes());
        out.extend_from_slice(&[0, 0, 0, 0]);
        let mut state = [(first[0] as i32, 0i32), (first[1] as i32, 0i32)];
        for frame in samples {
            let mut byte = 0u8;
            for ch in 0..2 {
                let (predictor, index) = &mut state[ch];
                let mut diff = frame[ch] as i32 - *predictor;
                let mut nibble = 0u8;
                if diff < 0 {
                    nibble = 8;
                    diff = -diff;
                }
                let mut step = STEPS[*index as usize];
                let mut delta = step >> 3;
                for bit in [4u8, 2, 1] {
                    if diff >= step {
                        nibble |= bit;
                        diff -= step;
                        delta += step;
                    }
                    step >>= 1;
                }
                *predictor = if nibble & 8 != 0 {
                    *predictor - delta
                } else {
                    *predictor + delta
                }
                .clamp(-32768, 32767);
                *index = (*index + INDEX_CHANGE[(nibble & 7) as usize]).clamp(0, 88);
                byte |= nibble << (4 * ch);
            }
            out.push(byte);
        }
        out
    }

    fn sine(frames: usize, hz: f64, rate: f64, amplitude: f64) -> Vec<[i16; 2]> {
        (0..frames)
            .map(|i| {
                let v =
                    (amplitude * (2.0 * core::f64::consts::PI * hz * i as f64 / rate).sin()) as i16;
                [v, -v]
            })
            .collect()
    }

    fn play_all(sound: &mut BootSound) -> Vec<i16> {
        let mut out = Vec::new();
        let mut block = [0i16; 300];
        loop {
            let n = sound.fill(&mut block);
            if n == 0 {
                break;
            }
            out.extend_from_slice(&block[..n * 2]);
        }
        out
    }

    #[test]
    fn decodes_what_the_encoder_wrote_at_twice_the_rate() {
        let input = sine(2400, 440.0, 24_000.0, 12_000.0);
        let file = encode(&input);
        let mut sound = BootSound::new(&file).unwrap();
        assert_eq!(sound.output_frames(), 4800);
        let out = play_all(&mut sound);
        assert_eq!(out.len(), 4800 * 2);
        // Every even output frame is a decoded file frame; ADPCM is close.
        let worst = input
            .iter()
            .zip(out.chunks(4))
            .skip(16)
            .map(|(want, got)| (want[0] as i32 - got[0] as i32).abs())
            .max()
            .unwrap();
        assert!(worst < 600, "error {worst}");
        // Right is the left's mirror, as in the input.
        assert!(
            out.chunks(2)
                .skip(64)
                .all(|f| (f[0] as i32 + f[1] as i32).abs() < 1200)
        );
        // The in-between frames lie between their neighbours (smooth).
        let lefts: Vec<i32> = out.chunks(2).map(|f| f[0] as i32).collect();
        for w in lefts[64..].windows(3).step_by(2) {
            let (lo, hi) = (w[0].min(w[2]), w[0].max(w[2]));
            assert!(w[1] >= lo - 200 && w[1] <= hi + 200);
        }
    }

    #[test]
    fn silence_stays_silent_and_ends_cleanly() {
        let file = encode(&vec![[0, 0]; 100]);
        let mut sound = BootSound::new(&file).unwrap();
        let out = play_all(&mut sound);
        assert_eq!(out.len(), 200 * 2);
        assert!(out.iter().all(|&s| s.abs() <= 1));
        let mut block = [7i16; 8];
        assert_eq!(sound.fill(&mut block), 0);
    }

    #[test]
    fn refuses_files_it_cannot_play() {
        let file = encode(&sine(10, 100.0, 24_000.0, 1000.0));
        assert_eq!(
            BootSound::new(&file[..10]).err(),
            Some(BootSoundError::TooShort)
        );
        let mut bad = file.clone();
        bad[0] = b'X';
        assert_eq!(BootSound::new(&bad).err(), Some(BootSoundError::BadMagic));
        let mut bad = file.clone();
        bad[8] = 0x80;
        assert_eq!(
            BootSound::new(&bad).err(),
            Some(BootSoundError::Unsupported)
        );
        assert_eq!(
            BootSound::new(&file[..file.len() - 1]).err(),
            Some(BootSoundError::Truncated)
        );
        assert!(BootSound::new(&encode(&[])).is_ok_and(|s| s.output_frames() == 0));
    }

    #[test]
    fn the_built_in_theme_is_about_five_seconds_and_not_silent() {
        let mut sound = BootSound::new(STARTUP_THEME).unwrap();
        let seconds = sound.output_frames() as f64 / OUTPUT_RATE as f64;
        assert!((4.5..=5.5).contains(&seconds), "{seconds} s");
        let out = play_all(&mut sound);
        let peak = out.iter().map(|s| s.unsigned_abs()).max().unwrap();
        assert!(peak > 3000, "peak {peak}");
        assert!(STARTUP_THEME.len() < 140 * 1024);
    }
}
