//! Intel High Definition Audio: playing a long sound, such as the startup
//! theme, on the output kept on for the volume slider.
//!
//! Step 8 of `docs/architecture/audio.md`. The test tone loops one page;
//! a five-second theme needs much more. Decoded it would take about 1 MB,
//! so it is never decoded whole. The player keeps a ring of 16 pages
//! (64 KiB, about a third of a second) that the controller loops over, and
//! refills each page from the decoder after the controller has played it.
//! The kernel calls [`Player::pump`] from its idle loop, which wakes 100
//! times a second, so the ring never runs dry while the desktop is idle.
//!
//! Every sample goes through the shared playback path
//! ([`Playback::render`]), so the menu's surround switch, volume and mute
//! apply to it like to any other sound.
//!
//! When the sound is over, or anything goes wrong, the stream is stopped
//! and reset and the converter's stream tag goes back to 0. The kernel then
//! turns bus mastering off and frees the ring. Nothing is recorded and no
//! input is touched: the microphone stays off.

use crate::audio::boot_sound::{BootSound, STARTUP_THEME};
use crate::audio::engine::AudioEngine;
use crate::audio::playback::Playback;
use crate::drivers::hda_codec::{
    CodecBus, VERB_SET_CHANNEL_STREAMID, VERB4_SET_STREAM_FORMAT, command, command16,
};
use crate::drivers::hda_controller::{HdaHardware, Immediate, Mmio};
use crate::drivers::hda_stream::{self, SD_LPIB, StreamError};

/// Pages in the ring the controller loops over.
pub const RING_PAGES: usize = 16;
pub const PAGE_BYTES: u32 = 4096;
pub const RING_BYTES: u32 = RING_PAGES as u32 * PAGE_BYTES;
/// 48 kHz, 16-bit stereo: bytes per millisecond.
pub const BYTES_PER_MS: u64 = hda_stream::BYTES_PER_SECOND_48K_16BIT_STEREO as u64 / 1000;
/// Stream tag the player uses. Output streams have their own tag numbers,
/// and the test tone is long over by the time the player starts.
pub const PLAYER_STREAM_TAG: u8 = 1;
/// No progress for this long: the stream is stuck, so it is stopped.
pub const STALL_MS: u64 = 500;
/// How much longer than the sound itself playing may take.
pub const SLACK_MS: u64 = 3000;
/// Frames decoded and rendered at a time (1 KiB of samples each way).
const CHUNK_FRAMES: usize = 256;

// What the player is doing. Shared with C (`hda_probe.h`).
pub const PLAYER_IDLE: u32 = 0;
pub const PLAYER_PLAYING: u32 = 1;
pub const PLAYER_FINISHED: u32 = 2;
pub const PLAYER_FAILED: u32 = 3;

// Why it failed. Shared with C (`hda_probe.h`).
pub const REASON_NONE: u32 = 0;
pub const REASON_BAD_ARGUMENT: u32 = 1;
/// The sound file could not be read.
pub const REASON_BAD_SOUND: u32 = 2;
pub const REASON_CODEC_FAILED: u32 = 3;
/// The stream did not come out of reset.
pub const REASON_STREAM_STUCK: u32 = 4;
/// The controller stopped moving through the ring.
pub const REASON_STALLED: u32 = 5;
/// It moved, but too slowly to finish in time.
pub const REASON_TOO_SLOW: u32 = 6;
/// The stream would not stop: its DMA may still be live, so the kernel must
/// keep the ring out of circulation.
pub const REASON_STOP_FAILED: u32 = 7;

/// Where the player's memory is and which output to use.
/// Shared with C as `struct starstruck_hda_player_config` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct PlayerConfig {
    /// Virtual address of the register window, still mapped.
    pub registers: u64,
    /// One zeroed page for the BDL, virtual and physical.
    pub bdl_virtual: u64,
    pub bdl_physical: u64,
    /// Virtual address of the first of [`RING_PAGES`] consecutive pages.
    pub ring_virtual: u64,
    /// Physical address of each ring page (they need not be consecutive).
    pub ring_physical: [u64; RING_PAGES],
    /// The output kept on (`report.live`).
    pub codec: u8,
    pub converter: u8,
    /// From the start-up report: output streams follow input streams.
    pub input_streams: u8,
    pub output_streams: u8,
    pub reserved: u32,
}

const _: () = assert!(core::mem::size_of::<PlayerConfig>() == 168);

/// Writes samples into the ring's pages; provided by the kernel or tests.
pub trait Ring {
    /// Writes 16-bit sample `index` (0 to 2047) of ring page `page`.
    fn write(&mut self, page: usize, index: usize, value: i16);
}

/// What one [`Player::pump`] found.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Step {
    Playing,
    Finished,
    /// One of the `REASON_*` values. The stream is stopped unless it is
    /// [`REASON_STOP_FAILED`].
    Failed(u32),
}

/// One playing sound.
#[derive(Clone, Debug)]
pub struct Player<'a> {
    sound: BootSound<'a>,
    playback: Playback,
    ring_physical: [u64; RING_PAGES],
    codec: u8,
    converter: u8,
    sd: u16,
    /// Bytes put into the ring so far, always whole pages.
    written: u64,
    /// Bytes the controller has played, counting every lap of the ring.
    played: u64,
    /// Where in [`Self::written`] the sound ends, once the decoder is done.
    end: Option<u64>,
    last_position: u32,
    start_ms: u64,
    last_ms: u64,
    progress_ms: u64,
    sound_ms: u64,
    /// Sound frames put into the ring.
    pub frames_written: u32,
    /// Times the controller caught up with the refill.
    pub underruns: u32,
}

impl<'a> Player<'a> {
    /// Fills the ring, points the converter at the stream and starts it.
    /// On an error nothing is left running.
    pub fn start(
        hw: &mut impl HdaHardware,
        ring: &mut impl Ring,
        engine: &AudioEngine,
        sound: BootSound<'a>,
        config: &PlayerConfig,
        now_ms: u64,
    ) -> Result<Self, u32> {
        if config.output_streams == 0 {
            return Err(REASON_BAD_ARGUMENT);
        }
        let frames = sound.output_frames();
        let mut player = Self {
            sound,
            playback: Playback::new(),
            ring_physical: config.ring_physical,
            codec: config.codec,
            converter: config.converter,
            sd: hda_stream::output_stream(config.input_streams, 0),
            written: 0,
            played: 0,
            end: None,
            last_position: 0,
            start_ms: now_ms,
            last_ms: now_ms,
            progress_ms: now_ms,
            sound_ms: frames as u64 * 1000 / 48_000,
            frames_written: 0,
            underruns: 0,
        };
        for (entry, &address) in player.ring_physical.iter().enumerate() {
            hw.bdl_write(entry as u8, address, PAGE_BYTES, 0);
        }
        while player.room() {
            player.fill_next_page(ring, engine);
        }
        let tagged = player.tag_converter(hw, PLAYER_STREAM_TAG);
        if !tagged {
            let _ = player.tag_converter(hw, 0);
            return Err(REASON_CODEC_FAILED);
        }
        let bdl = hw.dma_physical() + hda_stream::BDL_OFFSET;
        match hda_stream::start_stream(
            hw,
            player.sd,
            PLAYER_STREAM_TAG,
            hda_stream::FORMAT_48K_16BIT_STEREO,
            bdl,
            RING_BYTES,
            RING_PAGES as u8 - 1,
        ) {
            Ok(()) => Ok(player),
            Err(error) => {
                let reason = player.stop(hw).err().unwrap_or(match error {
                    StreamError::ResetStuck => REASON_STREAM_STUCK,
                    StreamError::StopFailed => REASON_STOP_FAILED,
                });
                Err(reason)
            }
        }
    }

    /// Follows the controller through the ring and refills what it has
    /// played. Call it often: at least every 300 ms keeps the sound
    /// smooth. After anything but [`Step::Playing`] the player is done.
    pub fn pump(
        &mut self,
        hw: &mut impl HdaHardware,
        ring: &mut impl Ring,
        engine: &AudioEngine,
        now_ms: u64,
    ) -> Step {
        let position = hw.read32(self.sd + SD_LPIB);
        let elapsed = now_ms.saturating_sub(self.last_ms);
        self.last_ms = now_ms;
        if position < RING_BYTES {
            let moved = (position + RING_BYTES - self.last_position) % RING_BYTES;
            if moved > 0 {
                self.progress_ms = now_ms;
            }
            self.played += moved as u64;
            self.last_position = position;
        }
        // The position only says where in the ring the controller is. After
        // nearly a lap without a pump it may have gone round unseen, so the
        // ring's contents can no longer be trusted.
        let may_have_lapped = elapsed * BYTES_PER_MS >= (RING_BYTES - PAGE_BYTES) as u64;

        if let Some(end) = self.end
            && self.played >= end
        {
            return match self.stop(hw) {
                Ok(()) => Step::Finished,
                Err(reason) => Step::Failed(reason),
            };
        }
        if now_ms.saturating_sub(self.progress_ms) > STALL_MS {
            return self.fail(hw, REASON_STALLED);
        }
        if now_ms.saturating_sub(self.start_ms) > self.sound_ms + SLACK_MS {
            return self.fail(hw, REASON_TOO_SLOW);
        }
        if self.played >= self.written || may_have_lapped {
            // The controller is (or may be) playing a page that was not
            // refilled. Start again just past it: a short glitch, then the
            // sound carries on.
            self.underruns += 1;
            self.written = self.played - self.played % PAGE_BYTES as u64 + PAGE_BYTES as u64;
        }
        while self.room() {
            self.fill_next_page(ring, engine);
        }
        Step::Playing
    }

    /// How long playing has taken so far.
    pub fn elapsed_ms(&self) -> u64 {
        self.last_ms.saturating_sub(self.start_ms)
    }

    /// Whether the next page is free: the controller is not inside it.
    fn room(&self) -> bool {
        let playing_page = self.played - self.played % PAGE_BYTES as u64;
        self.written + PAGE_BYTES as u64 - playing_page <= RING_BYTES as u64
    }

    /// Decodes the next page of sound into the ring, silence once the sound
    /// is over.
    fn fill_next_page(&mut self, ring: &mut impl Ring, engine: &AudioEngine) {
        let page = (self.written / PAGE_BYTES as u64) as usize % RING_PAGES;
        let frames_per_page = PAGE_BYTES as usize / 4;
        let mut decoded = [0i16; CHUNK_FRAMES * 2];
        let mut rendered = [0i16; CHUNK_FRAMES * 2];
        for chunk in 0..frames_per_page / CHUNK_FRAMES {
            let frames = if self.end.is_some() {
                0
            } else {
                self.sound.fill(&mut decoded)
            };
            if frames < CHUNK_FRAMES && self.end.is_none() {
                self.end = Some(self.written + ((chunk * CHUNK_FRAMES + frames) * 4) as u64);
            }
            let rendered_frames = self
                .playback
                .render(engine, &decoded[..frames * 2], 2, &mut rendered)
                .unwrap_or(0);
            rendered[rendered_frames * 2..].fill(0);
            for (index, &value) in rendered.iter().enumerate() {
                ring.write(page, chunk * CHUNK_FRAMES * 2 + index, value);
            }
            self.frames_written += frames as u32;
        }
        self.written += PAGE_BYTES as u64;
    }

    /// Sets the converter's stream tag (0: no stream) and the format.
    fn tag_converter(&self, hw: &mut impl HdaHardware, tag: u8) -> bool {
        let mut bus = Immediate { hw };
        bus.command(command16(
            self.codec,
            self.converter,
            VERB4_SET_STREAM_FORMAT,
            hda_stream::FORMAT_48K_16BIT_STEREO as u32,
        ))
        .is_some()
            && bus
                .command(command(
                    self.codec,
                    self.converter,
                    VERB_SET_CHANNEL_STREAMID,
                    (tag as u32 & 0xF) << 4,
                ))
                .is_some()
    }

    /// Stops and resets the stream and untags the converter.
    fn stop(&mut self, hw: &mut impl HdaHardware) -> Result<(), u32> {
        let finished = hda_stream::finish_stream(hw, self.sd);
        let _ = self.tag_converter(hw, 0);
        finished.map_err(|_| REASON_STOP_FAILED)
    }

    fn fail(&mut self, hw: &mut impl HdaHardware, reason: u32) -> Step {
        match self.stop(hw) {
            Ok(()) => Step::Failed(reason),
            Err(stop) => Step::Failed(stop),
        }
    }
}

/// Words of storage the kernel keeps for the player's own state.
pub const PLAYER_STORAGE_WORDS: usize = 192;

/// The player as the kernel keeps it: what C reads, then storage only Rust
/// uses. Shared with C as `struct starstruck_hda_player` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct HdaPlayer {
    /// One of the `PLAYER_*` values.
    pub status: u32,
    /// One of the `REASON_*` values when it failed.
    pub reason: u32,
    /// Sound frames sent to the ring, and the sound's length in frames.
    pub frames_written: u32,
    pub total_frames: u32,
    pub underruns: u32,
    /// How long playing took.
    pub ms: u32,
    pub storage: [u64; PLAYER_STORAGE_WORDS],
}

const _: () = assert!(core::mem::size_of::<HdaPlayer>() == 24 + PLAYER_STORAGE_WORDS * 8);

/// What lives in [`HdaPlayer::storage`] while playing.
struct Stored {
    config: PlayerConfig,
    player: Player<'static>,
}

const _: () = assert!(core::mem::size_of::<Stored>() <= PLAYER_STORAGE_WORDS * 8);
const _: () = assert!(core::mem::align_of::<Stored>() <= 8);

/// The ring as the kernel maps it: [`RING_PAGES`] consecutive virtual pages.
struct MappedRing {
    base: *mut u8,
}

impl Ring for MappedRing {
    fn write(&mut self, page: usize, index: usize, value: i16) {
        if page >= RING_PAGES || index >= PAGE_BYTES as usize / 2 {
            return;
        }
        let at = page * PAGE_BYTES as usize + index * 2;
        // SAFETY: inside the mapped ring, checked just above.
        unsafe { core::ptr::write_volatile(self.base.add(at) as *mut i16, value.to_le()) }
    }
}

fn config_is_usable(config: &PlayerConfig) -> bool {
    let page = |address: u64| address != 0 && address.is_multiple_of(PAGE_BYTES as u64);
    config.registers != 0
        && page(config.bdl_virtual)
        && page(config.bdl_physical)
        && page(config.ring_virtual)
        && config.ring_physical.iter().all(|&address| page(address))
}

fn hardware(config: &PlayerConfig) -> (Mmio, MappedRing) {
    (
        Mmio::with_bdl_page(config.registers, config.bdl_virtual, config.bdl_physical),
        MappedRing {
            base: config.ring_virtual as *mut u8,
        },
    )
}

fn record(out: &mut HdaPlayer, player: &Player<'_>) {
    out.frames_written = player.frames_written;
    out.underruns = player.underruns;
    out.ms = player.elapsed_ms().min(u32::MAX as u64) as u32;
}

/// C entry point: starts playing the startup theme on the output kept on
/// (`report.live`). Returns the player's status: `PLAYER_PLAYING`, or
/// `PLAYER_FAILED` with nothing left running (see `reason`; with
/// `REASON_STOP_FAILED` the ring must stay out of circulation).
///
/// # Safety
///
/// `player` must be null or valid for writes; it must not move or be
/// touched by C, other than reading its first six fields, while playing.
/// `config` must be null or describe mapped pages the controller may read,
/// with bus mastering on, and a register window that stays mapped.
/// `engine` must be null or an initialised audio engine.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_hda_player_start(
    player: *mut HdaPlayer,
    config: *const PlayerConfig,
    engine: *const AudioEngine,
    now_ms: u64,
) -> u32 {
    // SAFETY: forwarded caller contract.
    let Some(out) = (unsafe { player.as_mut() }) else {
        return PLAYER_FAILED;
    };
    out.status = PLAYER_FAILED;
    out.reason = REASON_BAD_ARGUMENT;
    out.frames_written = 0;
    out.total_frames = 0;
    out.underruns = 0;
    out.ms = 0;
    // SAFETY: forwarded caller contract.
    let (Some(config), Some(engine)) = (unsafe { config.as_ref() }, unsafe { engine.as_ref() })
    else {
        return PLAYER_FAILED;
    };
    if !config_is_usable(config) {
        return PLAYER_FAILED;
    }
    let Ok(sound) = BootSound::new(STARTUP_THEME) else {
        out.reason = REASON_BAD_SOUND;
        return PLAYER_FAILED;
    };
    out.total_frames = sound.output_frames();
    let (mut hw, mut ring) = hardware(config);
    match Player::start(&mut hw, &mut ring, engine, sound, config, now_ms) {
        Ok(started) => {
            record(out, &started);
            let stored = Stored {
                config: *config,
                player: started,
            };
            // SAFETY: the storage is big and aligned enough (asserted above)
            // and only Rust touches it.
            unsafe { (out.storage.as_mut_ptr() as *mut Stored).write(stored) };
            out.status = PLAYER_PLAYING;
            out.reason = REASON_NONE;
        }
        Err(reason) => out.reason = reason,
    }
    out.status
}

/// C entry point: keeps the player going (see [`Player::pump`]). Call it
/// from the idle loop while it returns `PLAYER_PLAYING`. Afterwards the
/// stream is stopped (unless `reason` is `REASON_STOP_FAILED`) and the
/// kernel may turn bus mastering off and free the ring and BDL pages.
///
/// # Safety
///
/// Same as [`starstruck_rust_hda_player_start`], on a player it started.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_rust_hda_player_pump(
    player: *mut HdaPlayer,
    engine: *const AudioEngine,
    now_ms: u64,
) -> u32 {
    // SAFETY: forwarded caller contract.
    let (Some(out), Some(engine)) = (unsafe { player.as_mut() }, unsafe { engine.as_ref() }) else {
        return PLAYER_FAILED;
    };
    if out.status != PLAYER_PLAYING {
        return out.status;
    }
    // SAFETY: status is PLAYING only after start wrote a `Stored` there.
    let stored = unsafe { &mut *(out.storage.as_mut_ptr() as *mut Stored) };
    let (mut hw, mut ring) = hardware(&stored.config);
    let step = stored.player.pump(&mut hw, &mut ring, engine, now_ms);
    record(out, &stored.player);
    match step {
        Step::Playing => {}
        Step::Finished => out.status = PLAYER_FINISHED,
        Step::Failed(reason) => {
            out.status = PLAYER_FAILED;
            out.reason = reason;
        }
    }
    out.status
}

#[cfg(test)]
mod tests {
    extern crate std;
    use std::vec;
    use std::vec::Vec;

    use super::*;
    use crate::drivers::hda_controller::{REG_ICIS, REG_ICOI};
    use crate::drivers::hda_stream::{CTL_RESET, CTL_RUN, SD_CBL, SD_CTL, SD_FMT, SD_LVI};

    const SD: u16 = 0x80 + 4 * 0x20;

    /// Registers, an immediate-command codec that answers everything, and a
    /// stream position the test moves by hand.
    struct Fake {
        registers: Vec<u8>,
        commands: Vec<u32>,
        bdl: Vec<(u8, u64, u32)>,
        position: u32,
        stop_ignored: bool,
    }

    impl Fake {
        fn new() -> Self {
            let mut registers = vec![0u8; 0x400];
            registers[0] = 0x00;
            Self {
                registers,
                commands: Vec::new(),
                bdl: Vec::new(),
                position: 0,
                stop_ignored: false,
            }
        }
        fn get32(&self, offset: u16) -> u32 {
            let at = offset as usize;
            u32::from_le_bytes(self.registers[at..at + 4].try_into().unwrap())
        }
        fn set32(&mut self, offset: u16, value: u32) {
            let at = offset as usize;
            self.registers[at..at + 4].copy_from_slice(&value.to_le_bytes());
        }
        fn running(&self) -> bool {
            self.get32(SD + SD_CTL) & CTL_RUN != 0
        }
    }

    impl HdaHardware for Fake {
        fn read8(&mut self, offset: u16) -> u8 {
            self.registers[offset as usize]
        }
        fn read16(&mut self, offset: u16) -> u16 {
            let at = offset as usize;
            u16::from_le_bytes([self.registers[at], self.registers[at + 1]])
        }
        fn read32(&mut self, offset: u16) -> u32 {
            if offset == SD + SD_LPIB {
                return self.position;
            }
            self.get32(offset)
        }
        fn write8(&mut self, offset: u16, value: u8) {
            self.registers[offset as usize] = value;
        }
        fn write16(&mut self, offset: u16, value: u16) {
            if offset == REG_ICIS {
                // Every command is answered at once.
                if value & 1 != 0 {
                    let command = self.get32(REG_ICOI);
                    self.commands.push(command);
                    self.registers[REG_ICIS as usize] = 0x2;
                    self.registers[REG_ICIS as usize + 1] = 0;
                }
                return;
            }
            let at = offset as usize;
            self.registers[at..at + 2].copy_from_slice(&value.to_le_bytes());
        }
        fn write32(&mut self, offset: u16, value: u32) {
            if offset == SD + SD_CTL && self.stop_ignored && self.running() {
                return;
            }
            if offset == SD + SD_CTL && value & CTL_RESET != 0 {
                self.position = 0;
            }
            self.set32(offset, value);
        }
        fn corb_write(&mut self, _index: u8, _command: u32) {}
        fn rirb_read(&mut self, _index: u8) -> (u32, u32) {
            (0, 0)
        }
        fn dma_physical(&self) -> u64 {
            0x10_0000
        }
        fn bdl_write(&mut self, entry: u8, address: u64, length: u32, _flags: u32) {
            self.bdl.push((entry, address, length));
        }
        fn sample_physical(&self) -> Option<u64> {
            None
        }
        fn sample_write(&mut self, _index: usize, _value: i16) {}
        fn now_micros(&mut self) -> u64 {
            0
        }
    }

    struct FakeRing(Vec<Vec<i16>>);

    impl FakeRing {
        fn new() -> Self {
            Self(vec![vec![0x5555; PAGE_BYTES as usize / 2]; RING_PAGES])
        }
    }

    impl Ring for FakeRing {
        fn write(&mut self, page: usize, index: usize, value: i16) {
            self.0[page][index] = value;
        }
    }

    fn config() -> PlayerConfig {
        let mut config = PlayerConfig {
            codec: 0,
            converter: 2,
            input_streams: 4,
            output_streams: 4,
            ..PlayerConfig::default()
        };
        for (n, address) in config.ring_physical.iter_mut().enumerate() {
            *address = 0x20_0000 + n as u64 * 0x3000;
        }
        config
    }

    /// The whole theme as the player should send it: decoded and through
    /// the playback path, in the same chunks.
    fn expected(engine: &AudioEngine) -> Vec<i16> {
        let mut sound = BootSound::new(STARTUP_THEME).unwrap();
        let mut playback = Playback::new();
        let mut out = Vec::new();
        let mut decoded = [0i16; CHUNK_FRAMES * 2];
        let mut rendered = [0i16; CHUNK_FRAMES * 2];
        loop {
            let frames = sound.fill(&mut decoded);
            let n = playback
                .render(engine, &decoded[..frames * 2], 2, &mut rendered)
                .unwrap();
            out.extend_from_slice(&rendered[..n * 2]);
            if frames < CHUNK_FRAMES {
                return out;
            }
        }
    }

    fn theme() -> BootSound<'static> {
        BootSound::new(STARTUP_THEME).unwrap()
    }

    #[test]
    fn starts_with_a_full_ring_and_the_stream_running() {
        let (mut hw, mut ring, engine) = (Fake::new(), FakeRing::new(), AudioEngine::new());
        let player = Player::start(&mut hw, &mut ring, &engine, theme(), &config(), 0).unwrap();
        assert_eq!(hw.bdl.len(), RING_PAGES);
        for (n, &(entry, address, length)) in hw.bdl.iter().enumerate() {
            assert_eq!(
                (entry as usize, address, length),
                (n, config().ring_physical[n], 4096)
            );
        }
        assert_eq!(hw.get32(SD + SD_CBL), RING_BYTES);
        assert_eq!(hw.read16(SD + SD_LVI), 15);
        assert_eq!(hw.read16(SD + SD_FMT), hda_stream::FORMAT_48K_16BIT_STEREO);
        let ctl = hw.get32(SD + SD_CTL);
        assert!(ctl & CTL_RUN != 0);
        assert_eq!(ctl >> 20 & 0xF, PLAYER_STREAM_TAG as u32);
        // Format, then stream tag 1 on the converter (node 2).
        assert_eq!(hw.commands, [0x0022_0011, 0x0027_0610]);
        let want = expected(&engine);
        let got: Vec<i16> = ring.0.concat();
        assert_eq!(got, want[..got.len()]);
        assert_eq!(player.frames_written, RING_BYTES / 4);
        assert_eq!(player.underruns, 0);
    }

    #[test]
    fn plays_the_whole_theme_through_the_ring_then_stops() {
        let (mut hw, mut ring, engine) = (Fake::new(), FakeRing::new(), AudioEngine::new());
        let mut player = Player::start(&mut hw, &mut ring, &engine, theme(), &config(), 0).unwrap();
        let want = expected(&engine);
        let mut heard: Vec<i16> = Vec::new();
        let mut now = 0u64;
        let mut finished = false;
        // The controller plays half a page at a time (about 10.7 ms);
        // the kernel pumps after every other half.
        for step in 0..2000u32 {
            let page = (hw.position / PAGE_BYTES) as usize;
            let start = (hw.position % PAGE_BYTES / 2) as usize;
            heard.extend_from_slice(&ring.0[page][start..start + 1024]);
            hw.position = (hw.position + PAGE_BYTES / 2) % RING_BYTES;
            now += 11;
            if step % 2 == 1 {
                match player.pump(&mut hw, &mut ring, &engine, now) {
                    Step::Playing => {}
                    Step::Finished => {
                        finished = true;
                        break;
                    }
                    Step::Failed(reason) => panic!("failed: {reason}"),
                }
            }
        }
        assert!(finished);
        assert_eq!(heard[..want.len()], want[..]);
        assert!(
            heard[want.len()..].iter().all(|&s| s == 0),
            "silence after the end"
        );
        assert_eq!(player.frames_written as usize, want.len() / 2);
        assert_eq!(player.underruns, 0);
        assert!(!hw.running());
        assert_eq!(hw.get32(SD + SD_CTL) >> 20 & 0xF, 0);
        assert_eq!(hw.commands.last(), Some(&0x0027_0600));
    }

    #[test]
    fn stops_a_stream_that_stands_still() {
        let (mut hw, mut ring, engine) = (Fake::new(), FakeRing::new(), AudioEngine::new());
        let mut player = Player::start(&mut hw, &mut ring, &engine, theme(), &config(), 0).unwrap();
        assert_eq!(player.pump(&mut hw, &mut ring, &engine, 400), Step::Playing);
        assert_eq!(
            player.pump(&mut hw, &mut ring, &engine, 600),
            Step::Failed(REASON_STALLED)
        );
        assert!(!hw.running());
        assert_eq!(hw.commands.last(), Some(&0x0027_0600));
    }

    #[test]
    fn a_long_busy_spell_counts_as_an_underrun_and_the_sound_carries_on() {
        let (mut hw, mut ring, engine) = (Fake::new(), FakeRing::new(), AudioEngine::new());
        let mut player = Player::start(&mut hw, &mut ring, &engine, theme(), &config(), 0).unwrap();
        // The kernel was busy for about 1.5 laps of the ring (512 ms).
        hw.position = RING_BYTES / 2;
        assert_eq!(player.pump(&mut hw, &mut ring, &engine, 512), Step::Playing);
        assert_eq!(player.underruns, 1);
        // Refilled from the page after the one being played, a lap ahead.
        let played = RING_BYTES as u64 / 2;
        assert_eq!(player.written, played + RING_BYTES as u64);
        // 16 pages at the start, then the 15 the controller is not inside.
        assert_eq!(player.frames_written, (RING_BYTES * 2 - PAGE_BYTES) / 4);
    }

    #[test]
    fn a_stream_that_will_not_stop_is_reported() {
        let (mut hw, mut ring, engine) = (Fake::new(), FakeRing::new(), AudioEngine::new());
        let mut player = Player::start(&mut hw, &mut ring, &engine, theme(), &config(), 0).unwrap();
        hw.stop_ignored = true;
        assert_eq!(
            player.pump(&mut hw, &mut ring, &engine, 1000),
            Step::Failed(REASON_STOP_FAILED)
        );
    }

    #[test]
    fn refuses_a_card_with_no_output_stream() {
        let (mut hw, mut ring, engine) = (Fake::new(), FakeRing::new(), AudioEngine::new());
        let config = PlayerConfig {
            output_streams: 0,
            ..config()
        };
        let result = Player::start(&mut hw, &mut ring, &engine, theme(), &config, 0);
        assert_eq!(result.err(), Some(REASON_BAD_ARGUMENT));
        assert!(hw.commands.is_empty());
    }

    #[test]
    fn c_entry_points_check_their_arguments() {
        let engine = AudioEngine::new();
        let mut player = HdaPlayer {
            status: 99,
            reason: 0,
            frames_written: 0,
            total_frames: 0,
            underruns: 0,
            ms: 0,
            storage: [0; PLAYER_STORAGE_WORDS],
        };
        let bad = config();
        // SAFETY: valid pointers; the config is refused before any access.
        let status = unsafe { starstruck_rust_hda_player_start(&mut player, &bad, &engine, 0) };
        assert_eq!(
            (status, player.status, player.reason),
            (PLAYER_FAILED, PLAYER_FAILED, REASON_BAD_ARGUMENT)
        );
        // SAFETY: null pointers are refused.
        unsafe {
            assert_eq!(
                starstruck_rust_hda_player_start(core::ptr::null_mut(), &bad, &engine, 0),
                PLAYER_FAILED
            );
            assert_eq!(
                starstruck_rust_hda_player_pump(&mut player, core::ptr::null(), 0),
                PLAYER_FAILED
            );
            // Not playing: the pump does nothing.
            assert_eq!(
                starstruck_rust_hda_player_pump(&mut player, &engine, 0),
                PLAYER_FAILED
            );
        }
    }
}
