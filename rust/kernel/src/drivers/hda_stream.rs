//! Intel High Definition Audio: playing sound through an output stream.
//!
//! Step 4 of `docs/architecture/audio.md`. A stream descriptor is the
//! controller's DMA engine for one stream: it walks a buffer descriptor list
//! (BDL) of sample buffers in a loop and sends the samples, tagged with a
//! stream number, to every converter that listens for that number. This
//! module sets up one output stream, plays from it until enough sound has
//! gone out (measured by the controller's own position counter), and stops
//! and resets it again.
//!
//! As in the rest of the driver, nothing waits on an interrupt and every
//! wait has a limit: a stream that does not move means a short silence,
//! never a stuck boot.

use crate::audio::surround::{CHANNELS_7_1, Surround};
use crate::drivers::hda_controller::HdaHardware;

/// Stream descriptors start here, 0x20 bytes each: input streams first,
/// then output streams, then bidirectional ones.
pub const STREAM_BASE: u16 = 0x80;
pub const STREAM_STRIDE: u16 = 0x20;

// Offsets inside one stream descriptor.
pub const SD_CTL: u16 = 0x00;
pub const SD_STS: u16 = 0x03;
pub const SD_LPIB: u16 = 0x04;
pub const SD_CBL: u16 = 0x08;
pub const SD_LVI: u16 = 0x0C;
pub const SD_FMT: u16 = 0x12;
pub const SD_BDPL: u16 = 0x18;
pub const SD_BDPU: u16 = 0x1C;

pub const CTL_RESET: u32 = 1 << 0;
pub const CTL_RUN: u32 = 1 << 1;
pub const CTL_TAG_SHIFT: u32 = 20;
/// Stream status bits (write 1 to clear): buffer done, FIFO error,
/// descriptor error.
pub const STS_CLEAR: u8 = 0x1C;

/// 48 kHz, 16 bits, 2 channels, in the HD Audio stream format layout.
pub const FORMAT_48K_16BIT_STEREO: u16 = 0x0011;
pub const BYTES_PER_SECOND_48K_16BIT_STEREO: u32 = 48_000 * 4;

/// Where the BDL sits in the controller's DMA page (after both command
/// rings). It must be 128-byte aligned.
pub const BDL_OFFSET: u64 = 3072;
/// The sample buffer is one page, played as two halves (the specification
/// asks for at least two BDL entries).
pub const SAMPLE_BYTES: u32 = 4096;
pub const BDL_ENTRIES: u8 = 2;

/// Poll budget for a stream reset bit to show and clear.
pub const STREAM_RESET_POLLS: u32 = 100_000;
/// Polls with no change in the clock before the clock counts as stopped.
pub const CLOCK_STALL_POLLS: u32 = 1_000_000;

/// Register offset of output stream `index`, given the input stream count.
pub const fn output_stream(input_streams: u8, index: u8) -> u16 {
    STREAM_BASE + (input_streams as u16 + index as u16) * STREAM_STRIDE
}

/// A quarter of a sine wave in 16 steps, peak 4096 (about -18 dB below full
/// scale, so it is quiet). Values are `round(4096 * sin(2 pi k / 64))`.
const QUARTER_SINE: [i16; 17] = [
    0, 401, 799, 1189, 1567, 1931, 2276, 2598, 2896, 3166, 3406, 3612, 3784, 3920, 4017, 4076, 4096,
];

/// Frames in one cycle of the test tone: 48000 / 64 = 750 Hz. The sample
/// page holds 1024 frames, exactly 16 cycles, so it loops without a click.
pub const TONE_FRAMES_PER_CYCLE: usize = 64;
pub const TONE_HZ: u32 = 48_000 / TONE_FRAMES_PER_CYCLE as u32;

/// One sample of the test tone, for frame `frame` (both channels the same).
pub fn tone_sample(frame: usize) -> i16 {
    let k = frame % TONE_FRAMES_PER_CYCLE;
    match k {
        0..=16 => QUARTER_SINE[k],
        17..=32 => QUARTER_SINE[32 - k],
        33..=48 => -QUARTER_SINE[k - 32],
        _ => -QUARTER_SINE[64 - k],
    }
}

/// The 7.1 channel the test tone is played from: side left. Going through
/// StarstruckOS virtual surround, it reaches both ears, the left one louder
/// (about 1.5 times), so the QEMU recording shows surround on a real stream.
pub const TONE_CHANNEL: usize = 6;
/// Frames run through surround at a time while filling the page.
const TONE_BLOCK_FRAMES: usize = 64;

/// Fills the sample page with the test tone and the BDL with two entries,
/// one per half page. The tone comes from the side-left virtual speaker
/// through virtual surround. The page is run through surround twice and the
/// second pass is kept, so the filters have settled and the loop is smooth.
pub fn prepare_tone(hw: &mut impl HdaHardware, sample_physical: u64) {
    let frames = SAMPLE_BYTES as usize / 4;
    let mut surround = Surround::new();
    let mut input = [0i16; TONE_BLOCK_FRAMES * CHANNELS_7_1];
    let mut output = [0i16; TONE_BLOCK_FRAMES * 2];
    for pass in 0..2 {
        for start in (0..frames).step_by(TONE_BLOCK_FRAMES) {
            for (n, frame) in input
                .as_chunks_mut::<CHANNELS_7_1>()
                .0
                .iter_mut()
                .enumerate()
            {
                frame[TONE_CHANNEL] = tone_sample(start + n);
            }
            if surround.process(&input, CHANNELS_7_1, &mut output).is_err() {
                return;
            }
            if pass == 1 {
                for (index, &value) in output.iter().enumerate() {
                    hw.sample_write(start * 2 + index, value);
                }
            }
        }
    }
    write_bdl(hw, sample_physical);
}

/// Points the BDL at the sample page, one entry per half page.
fn write_bdl(hw: &mut impl HdaHardware, sample_physical: u64) {
    let half = SAMPLE_BYTES / BDL_ENTRIES as u32;
    for entry in 0..BDL_ENTRIES {
        hw.bdl_write(
            entry,
            sample_physical + (entry as u64) * half as u64,
            half,
            0,
        );
    }
}

/// Register offset of input stream `index`: input streams come first.
pub const fn input_stream(index: u8) -> u16 {
    STREAM_BASE + index as u16 * STREAM_STRIDE
}

/// Fills the sample page with silence. Used before and after recording, so
/// nothing a microphone heard stays in memory.
pub fn wipe_samples(hw: &mut impl HdaHardware) {
    for index in 0..SAMPLE_BYTES as usize / 2 {
        hw.sample_write(index, 0);
    }
}

/// Wipes the sample page and points the BDL at it, for recording.
pub fn prepare_capture(hw: &mut impl HdaHardware, sample_physical: u64) {
    wipe_samples(hw);
    write_bdl(hw, sample_physical);
}

/// Records into the sample page on input stream `sd`: the same loop as
/// [`play`], with the controller writing into the page instead of reading
/// from it. The page is a ring, so only the last page of sound is kept.
pub fn record(
    hw: &mut impl HdaHardware,
    sd: u16,
    tag: u8,
    format: u16,
    target_bytes: u32,
    timeout_micros: u64,
) -> Result<Playback, StreamError> {
    play(hw, sd, tag, format, target_bytes, timeout_micros)
}

fn wait_ctl(hw: &mut impl HdaHardware, sd: u16, bit: u32, want_set: bool) -> bool {
    for _ in 0..STREAM_RESET_POLLS {
        if (hw.read32(sd + SD_CTL) & bit != 0) == want_set {
            return true;
        }
        hw.pause();
    }
    false
}

/// Stops the stream's DMA. False if it would not stop.
pub fn stop_stream(hw: &mut impl HdaHardware, sd: u16) -> bool {
    let ctl = hw.read32(sd + SD_CTL);
    hw.write32(sd + SD_CTL, ctl & !CTL_RUN);
    wait_ctl(hw, sd, CTL_RUN, false)
}

/// Puts the stream through reset, which clears its position and settings.
/// The stream must be stopped. False if the reset bit would not clear.
pub fn reset_stream(hw: &mut impl HdaHardware, sd: u16) -> bool {
    let ctl = hw.read32(sd + SD_CTL) & !CTL_RUN;
    hw.write32(sd + SD_CTL, ctl | CTL_RESET);
    // The bit should read back set first; some controllers skip that.
    let _ = wait_ctl(hw, sd, CTL_RESET, true);
    let ctl = hw.read32(sd + SD_CTL);
    hw.write32(sd + SD_CTL, ctl & !(CTL_RESET | CTL_RUN));
    wait_ctl(hw, sd, CTL_RESET, false)
}

/// Sets stream `sd` up from a clean reset and starts it: stream tag `tag`,
/// sample `format`, the BDL at `bdl_physical` with entries 0 to `last_entry`
/// covering `cyclic_bytes` in all. The controller then loops over that
/// buffer until the stream is stopped.
pub fn start_stream(
    hw: &mut impl HdaHardware,
    sd: u16,
    tag: u8,
    format: u16,
    bdl_physical: u64,
    cyclic_bytes: u32,
    last_entry: u8,
) -> Result<(), StreamError> {
    if !stop_stream(hw, sd) {
        return Err(StreamError::StopFailed);
    }
    if !reset_stream(hw, sd) {
        return Err(StreamError::ResetStuck);
    }
    let ctl = (tag as u32 & 0xF) << CTL_TAG_SHIFT;
    hw.write32(sd + SD_CTL, ctl);
    hw.write8(sd + SD_STS, STS_CLEAR);
    hw.write32(sd + SD_CBL, cyclic_bytes);
    hw.write16(sd + SD_LVI, last_entry as u16);
    hw.write16(sd + SD_FMT, format);
    hw.write32(sd + SD_BDPL, bdl_physical as u32);
    hw.write32(sd + SD_BDPU, (bdl_physical >> 32) as u32);
    hw.write32(sd + SD_CTL, ctl | CTL_RUN);
    Ok(())
}

/// Stops stream `sd`, resets it and clears its tag, so it is as it was
/// before [`start_stream`]. An error means its DMA may still be live.
pub fn finish_stream(hw: &mut impl HdaHardware, sd: u16) -> Result<(), StreamError> {
    if !stop_stream(hw, sd) {
        return Err(StreamError::StopFailed);
    }
    let _ = reset_stream(hw, sd);
    let ctl = hw.read32(sd + SD_CTL);
    hw.write32(sd + SD_CTL, ctl & !(0xF << CTL_TAG_SHIFT));
    hw.write8(sd + SD_STS, STS_CLEAR);
    Ok(())
}

/// Why playing stopped early.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum StreamError {
    /// The stream did not come out of reset.
    ResetStuck,
    /// The stream would not stop: its DMA may still be live.
    StopFailed,
}

/// How a playback went.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Playback {
    /// Bytes the controller sent, as its position counter shows.
    pub bytes: u32,
    pub micros: u64,
    /// The target was reached (false: the time limit or a stopped clock).
    pub finished: bool,
    /// The clock stopped moving, so the time limit could not be kept.
    pub clock_stalled: bool,
}

/// Plays the BDL already in the DMA page on output stream `sd` with stream
/// tag `tag`, until `target_bytes` have gone out or `timeout_micros` pass.
/// The stream is stopped and reset afterwards, in every case.
pub fn play(
    hw: &mut impl HdaHardware,
    sd: u16,
    tag: u8,
    format: u16,
    target_bytes: u32,
    timeout_micros: u64,
) -> Result<Playback, StreamError> {
    let bdl = hw.dma_physical() + BDL_OFFSET;
    start_stream(hw, sd, tag, format, bdl, SAMPLE_BYTES, BDL_ENTRIES - 1)?;

    let mut result = Playback::default();
    let start = hw.now_micros();
    let mut last_time = start;
    let mut same_time = 0u32;
    let mut last_position = 0u32;
    loop {
        let position = hw.read32(sd + SD_LPIB);
        if position < SAMPLE_BYTES {
            let moved = if position >= last_position {
                position - last_position
            } else {
                SAMPLE_BYTES - last_position + position
            };
            result.bytes = result.bytes.saturating_add(moved);
            last_position = position;
        }
        let now = hw.now_micros();
        result.micros = now.saturating_sub(start);
        if result.bytes >= target_bytes {
            result.finished = true;
            break;
        }
        if result.micros >= timeout_micros {
            break;
        }
        if now == last_time {
            same_time += 1;
            if same_time >= CLOCK_STALL_POLLS {
                result.clock_stalled = true;
                break;
            }
        } else {
            same_time = 0;
            last_time = now;
        }
        hw.pause();
    }

    finish_stream(hw, sd)?;
    Ok(result)
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;

    #[test]
    fn tone_is_a_sine() {
        for frame in 0..TONE_FRAMES_PER_CYCLE * 2 {
            let angle = 2.0 * core::f64::consts::PI * frame as f64 / 64.0;
            let want = 4096.0 * angle.sin();
            let got = tone_sample(frame) as f64;
            assert!((got - want).abs() <= 1.0, "frame {frame}: {got} vs {want}");
        }
        assert_eq!(TONE_HZ, 750);
        // The page holds whole cycles, so the loop is seamless.
        assert_eq!((SAMPLE_BYTES as usize / 4) % TONE_FRAMES_PER_CYCLE, 0);
        assert_eq!((SAMPLE_BYTES as usize / 4) % TONE_BLOCK_FRAMES, 0);
    }

    #[test]
    fn finds_output_streams_after_input_streams() {
        assert_eq!(output_stream(4, 0), 0x100);
        assert_eq!(input_stream(0), 0x80);
        assert_eq!(input_stream(1), 0xA0);
        assert_eq!(output_stream(0, 1), 0xA0);
    }
}
