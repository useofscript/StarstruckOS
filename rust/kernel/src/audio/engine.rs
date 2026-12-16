//! Audio engine: the real sound backend behind the Desktop's audio menu.
//!
//! The Desktop reaches sound only through `struct starstruck_audio_backend`
//! in `kernel/x86_64/audio_source.h` (docs/architecture/builtin-apps.md,
//! section 3.3). This module is the real implementation of that table: it
//! keeps the device list, the default output and input, volume, mute and the
//! virtual-surround switch, and drivers report the devices they find to it.
//! The structures below mirror `audio_source.h` byte for byte; the layout
//! asserts here must stay in step with that header.
//!
//! The kernel owns the [`AudioEngine`] storage (`kernel/x86_64/audio_engine.h`
//! declares it as an opaque block of the same size), so there is no global
//! state and no heap. Nothing here touches hardware. Design:
//! `docs/architecture/audio.md`.

use core::ffi::{c_int, c_void};
use core::mem::{align_of, offset_of, size_of};

/// Devices per direction, as in `STARSTRUCK_AUDIO_MAX_DEVICES`.
pub const MAX_DEVICES: usize = 4;
/// Bytes in a name, including the closing zero byte.
pub const NAME_MAX: usize = 32;

/// `enum starstruck_audio_direction`.
pub const OUTPUT: usize = 0;
pub const INPUT: usize = 1;
pub const DIRECTIONS: usize = 2;

/// `enum starstruck_audio_kind`.
pub const KIND_SPEAKERS: u8 = 0;
pub const KIND_HEADPHONES: u8 = 1;
/// A monitor or TV over HDMI or DisplayPort.
pub const KIND_DISPLAY: u8 = 2;
pub const KIND_USB: u8 = 3;
pub const KIND_MICROPHONE: u8 = 4;
pub const KIND_LINE_IN: u8 = 5;

/// `enum starstruck_audio_driver_status`.
pub const DRIVER_WORKING: u8 = 0;
pub const DRIVER_NOT_STARTED: u8 = 1;
pub const DRIVER_FAILED: u8 = 2;

/// Volume given to each direction when the engine starts.
pub const DEFAULT_VOLUME_PERCENT: u8 = 50;
/// Full-scale gain in Q15 (1.0).
pub const GAIN_UNITY_Q15: u16 = 32_767;

/// Every backend call returns 1 for done and 0 for refused.
const DONE: c_int = 1;
const REFUSED: c_int = 0;

/// Mirrors `struct starstruck_audio_device`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct AudioDevice {
    /// Never 0 for a listed device; stays the same while it is plugged in.
    pub id: u32,
    pub kind: u8,
    pub channels: u8,
    pub is_default: u8,
    pub enabled: u8,
    /// Plain uppercase ASCII, zero-terminated.
    pub name: [u8; NAME_MAX],
}

/// Mirrors `struct starstruck_audio_snapshot`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Snapshot {
    pub generation: u32,
    pub sample_data: u8,
    pub surround_supported: u8,
    pub surround_on: u8,
    pub reserved: u8,
    pub count: [u8; DIRECTIONS],
    pub volume: [u8; DIRECTIONS],
    pub muted: [u8; DIRECTIONS],
    pub devices: [[AudioDevice; MAX_DEVICES]; DIRECTIONS],
}

/// Mirrors `struct starstruck_audio_driver_info`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct DriverInfo {
    pub driver: [u8; NAME_MAX],
    pub version: [u8; 16],
    pub bus: [u8; 16],
    pub vendor_id: u16,
    pub device_id: u16,
    pub sample_rate: u32,
    pub bits: u8,
    pub status: u8,
    pub reserved: [u8; 2],
    pub reason: [u8; NAME_MAX],
}

type SnapshotFn = unsafe extern "C" fn(*mut c_void, *mut Snapshot) -> c_int;
type DirectionValueFn = unsafe extern "C" fn(*mut c_void, u32, u32) -> c_int;
type SurroundFn = unsafe extern "C" fn(*mut c_void, u32) -> c_int;
type DriverInfoFn = unsafe extern "C" fn(*mut c_void, u32, *mut DriverInfo) -> c_int;
type DeviceFn = unsafe extern "C" fn(*mut c_void, u32) -> c_int;

/// Mirrors `struct starstruck_audio_backend`.
#[repr(C)]
pub struct Backend {
    pub context: *mut c_void,
    pub snapshot: Option<SnapshotFn>,
    pub set_volume: Option<DirectionValueFn>,
    pub set_mute: Option<DirectionValueFn>,
    pub set_default: Option<DirectionValueFn>,
    pub set_surround: Option<SurroundFn>,
    pub driver_info: Option<DriverInfoFn>,
    pub set_enabled: Option<DirectionValueFn>,
    pub restart_driver: Option<DeviceFn>,
}

/// One device's private record, beside its public entry in the snapshot.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct DeviceRecord {
    pub info: DriverInfo,
}

/// A driver's hook that puts the output volume on its hardware: `percent`
/// (0 to 100) and `muted`. `context` and `param` are the values the driver
/// gave [`AudioEngine::set_output_control`]. Returns false when the hardware
/// did not take it.
pub type ApplyVolumeFn = fn(context: u64, param: u64, percent: u8, muted: bool) -> bool;

/// A driver's hook that starts its hardware again from scratch (the
/// Settings page's "restart driver"). Same `context` and `param` as
/// [`ApplyVolumeFn`]. Returns false when the hardware did not come back.
pub type RestartFn = fn(context: u64, param: u64) -> bool;

/// One output device whose hardware volume follows the menu.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct OutputControl {
    pub apply: Option<ApplyVolumeFn>,
    pub restart: Option<RestartFn>,
    pub context: u64,
    pub param: u64,
    pub device_id: u32,
    /// 1 after the hardware stopped answering, until a restart works.
    pub failed: u32,
}

impl PartialEq for OutputControl {
    fn eq(&self, other: &Self) -> bool {
        // Hooks compare by address.
        self.apply.map(|f| f as usize) == other.apply.map(|f| f as usize)
            && self.restart.map(|f| f as usize) == other.restart.map(|f| f as usize)
            && self.context == other.context
            && self.param == other.param
            && self.device_id == other.device_id
            && self.failed == other.failed
    }
}

impl Eq for OutputControl {}

/// Why a device's hardware volume stopped working, as Settings shows it.
pub const REASON_VOLUME_FAILED: &[u8] = b"Sound card stopped answering";
/// Why a device is still off after "restart driver".
pub const REASON_RESTART_FAILED: &[u8] = b"Restart did not work";

/// The engine. Kernel-owned; see `kernel/x86_64/audio_engine.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct AudioEngine {
    state: Snapshot,
    records: [[DeviceRecord; MAX_DEVICES]; DIRECTIONS],
    next_id: u32,
    reserved: u32,
    output: OutputControl,
}

/// Size and alignment that `audio_engine.h` reserves for the engine.
pub const ENGINE_BYTES: usize = 1248;
pub const ENGINE_ALIGN: usize = 8;

const _: () = {
    assert!(offset_of!(AudioDevice, kind) == 4);
    assert!(offset_of!(AudioDevice, enabled) == 7);
    assert!(offset_of!(AudioDevice, name) == 8);
    assert!(size_of::<AudioDevice>() == 40);
    assert!(offset_of!(Snapshot, sample_data) == 4);
    assert!(offset_of!(Snapshot, surround_on) == 6);
    assert!(offset_of!(Snapshot, count) == 8);
    assert!(offset_of!(Snapshot, volume) == 10);
    assert!(offset_of!(Snapshot, muted) == 12);
    assert!(offset_of!(Snapshot, devices) == 16);
    assert!(size_of::<Snapshot>() == 16 + 40 * MAX_DEVICES * DIRECTIONS);
    assert!(offset_of!(DriverInfo, version) == 32);
    assert!(offset_of!(DriverInfo, bus) == 48);
    assert!(offset_of!(DriverInfo, vendor_id) == 64);
    assert!(offset_of!(DriverInfo, sample_rate) == 68);
    assert!(offset_of!(DriverInfo, bits) == 72);
    assert!(offset_of!(DriverInfo, status) == 73);
    assert!(offset_of!(DriverInfo, reason) == 76);
    assert!(size_of::<DriverInfo>() == 108);
    assert!(size_of::<Backend>() == 9 * size_of::<usize>());
    assert!(size_of::<OutputControl>() == 40);
    assert!(size_of::<AudioEngine>() <= ENGINE_BYTES);
    assert!(align_of::<AudioEngine>() <= ENGINE_ALIGN);
};

/// What a driver reports for a device it found.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct NewDevice<'a> {
    pub direction: usize,
    pub kind: u8,
    pub channels: u8,
    pub name: &'a [u8],
    pub driver: &'a [u8],
    pub version: &'a [u8],
    pub bus: &'a [u8],
    pub vendor_id: u16,
    pub device_id: u16,
    pub sample_rate: u32,
    pub bits: u8,
    pub status: u8,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum EngineError {
    /// A value outside what the interface allows.
    OutOfRange,
    /// No device has that id.
    UnknownDevice,
    /// The device is turned off.
    Disabled,
    /// The direction's list is full.
    Full,
}

const fn kind_fits(direction: usize, kind: u8) -> bool {
    match direction {
        OUTPUT => matches!(
            kind,
            KIND_SPEAKERS | KIND_HEADPHONES | KIND_DISPLAY | KIND_USB
        ),
        INPUT => matches!(kind, KIND_MICROPHONE | KIND_LINE_IN | KIND_USB),
        _ => false,
    }
}

/// Copies `source` up to its first zero byte into a zero-padded field,
/// keeping the last byte zero. With `upper`, letters become uppercase and
/// anything that is not printable ASCII becomes `?`, as the menu's font
/// only has those characters.
fn copy_text<const N: usize>(source: &[u8], upper: bool) -> [u8; N] {
    let mut out = [0u8; N];
    for (slot, &byte) in out
        .iter_mut()
        .take(N - 1)
        .zip(source.iter().take_while(|&&b| b != 0))
    {
        *slot = if !upper {
            byte
        } else if byte.is_ascii_graphic() || byte == b' ' {
            byte.to_ascii_uppercase()
        } else {
            b'?'
        };
    }
    out
}

/// Loudness curve: percent cubed, scaled to Q15. 0% is silence, 100% is
/// unity, 50% is about 1/8 of full amplitude (about 18 dB down), which
/// sounds roughly half as loud.
pub const fn volume_to_gain_q15(percent: u8) -> u16 {
    let p = if percent > 100 { 100 } else { percent } as u64;
    ((p * p * p * GAIN_UNITY_Q15 as u64) / 1_000_000) as u16
}

impl AudioEngine {
    pub const fn new() -> Self {
        const DEVICE: AudioDevice = AudioDevice {
            id: 0,
            kind: 0,
            channels: 0,
            is_default: 0,
            enabled: 0,
            name: [0; NAME_MAX],
        };
        const RECORD: DeviceRecord = DeviceRecord {
            info: DriverInfo {
                driver: [0; NAME_MAX],
                version: [0; 16],
                bus: [0; 16],
                vendor_id: 0,
                device_id: 0,
                sample_rate: 0,
                bits: 0,
                status: 0,
                reserved: [0; 2],
                reason: [0; NAME_MAX],
            },
        };
        Self {
            state: Snapshot {
                generation: 0,
                sample_data: 0,
                surround_supported: 0,
                surround_on: 0,
                reserved: 0,
                count: [0; DIRECTIONS],
                volume: [DEFAULT_VOLUME_PERCENT; DIRECTIONS],
                muted: [0; DIRECTIONS],
                devices: [[DEVICE; MAX_DEVICES]; DIRECTIONS],
            },
            records: [[RECORD; MAX_DEVICES]; DIRECTIONS],
            next_id: 1,
            reserved: 0,
            output: OutputControl {
                apply: None,
                restart: None,
                context: 0,
                param: 0,
                device_id: 0,
                failed: 0,
            },
        }
    }

    pub fn snapshot(&self) -> Snapshot {
        self.state
    }

    fn count(&self, direction: usize) -> usize {
        usize::from(self.state.count[direction]).min(MAX_DEVICES)
    }

    pub fn devices(&self, direction: usize) -> &[AudioDevice] {
        &self.state.devices[direction][..self.count(direction)]
    }

    fn find(&self, id: u32) -> Option<(usize, usize)> {
        if id == 0 {
            return None;
        }
        (0..DIRECTIONS).find_map(|direction| {
            self.devices(direction)
                .iter()
                .position(|device| device.id == id)
                .map(|index| (direction, index))
        })
    }

    pub fn device(&self, id: u32) -> Option<&AudioDevice> {
        self.find(id)
            .map(|(direction, index)| &self.state.devices[direction][index])
    }

    /// The default device of `direction`, if there is one.
    pub fn default_device(&self, direction: usize) -> Option<&AudioDevice> {
        if direction >= DIRECTIONS {
            return None;
        }
        self.devices(direction)
            .iter()
            .find(|device| device.is_default != 0)
    }

    /// Every change ends here: the menu sees a new generation and the
    /// hardware volume is brought in line.
    fn changed(&mut self) {
        self.state.generation = self.state.generation.wrapping_add(1);
        self.apply_output();
    }

    /// Puts volume and mute on the device that has a hardware volume. Its
    /// sound follows the menu while it is the default output and is muted
    /// otherwise. If the hardware stops taking it, the device is reported
    /// as failed and left alone until "restart driver" works.
    fn apply_output(&mut self) {
        let control = self.output;
        let Some(apply) = control.apply else {
            return;
        };
        if control.failed != 0 {
            return;
        }
        let Some(device) = self.device(control.device_id).copied() else {
            // The device was removed.
            self.output = OutputControl::default();
            return;
        };
        let playing = device.is_default != 0 && device.enabled != 0;
        let muted = self.state.muted[OUTPUT] != 0 || !playing;
        if !apply(
            control.context,
            control.param,
            self.state.volume[OUTPUT],
            muted,
        ) {
            // Marked first, so reporting the failure does not call it again.
            self.output.failed = 1;
            let _ = self.report_failure(control.device_id, REASON_VOLUME_FAILED);
        }
    }

    /// For drivers: the hardware volume of output device `id` follows the
    /// menu's volume and mute from now on, starting with the current ones.
    /// One device at a time; a later call replaces an earlier one.
    /// `restart`, if given, is what "restart driver" runs for this device.
    pub fn set_output_control(
        &mut self,
        id: u32,
        apply: ApplyVolumeFn,
        restart: Option<RestartFn>,
        context: u64,
        param: u64,
    ) -> Result<(), EngineError> {
        let (direction, _) = self.find(id).ok_or(EngineError::UnknownDevice)?;
        if direction != OUTPUT {
            return Err(EngineError::OutOfRange);
        }
        self.output = OutputControl {
            apply: Some(apply),
            restart,
            context,
            param,
            device_id: id,
            failed: 0,
        };
        self.apply_output();
        Ok(())
    }

    /// The device whose hardware volume follows the menu, if any and if its
    /// hardware still answers.
    pub fn output_control(&self) -> Option<OutputControl> {
        (self.output.apply.is_some() && self.output.failed == 0).then_some(self.output)
    }

    /// The Settings page's "restart driver": starts the device's hardware
    /// again. When that works the device is listed as working, turned on,
    /// and given the menu's volume again. Refused for a device whose driver
    /// cannot restart; when the restart itself fails the device stays off
    /// with the reason.
    pub fn restart_driver(&mut self, id: u32) -> Result<(), EngineError> {
        let (direction, index) = self.find(id).ok_or(EngineError::UnknownDevice)?;
        let control = self.output;
        let restart = match control.restart {
            Some(restart) if control.apply.is_some() && control.device_id == id => restart,
            _ => return Err(EngineError::Disabled),
        };
        if !restart(control.context, control.param) {
            self.output.failed = 1;
            let _ = self.report_failure(id, REASON_RESTART_FAILED);
            return Err(EngineError::Disabled);
        }
        self.output.failed = 0;
        let info = &mut self.records[direction][index].info;
        info.status = DRIVER_WORKING;
        info.reason = [0; NAME_MAX];
        self.state.devices[direction][index].enabled = 1;
        self.settle();
        self.changed();
        Ok(())
    }

    /// Keeps exactly one enabled default per direction when any device is
    /// enabled, and keeps the surround flags true to the default output.
    fn settle(&mut self) {
        for direction in 0..DIRECTIONS {
            let count = self.count(direction);
            let devices = &mut self.state.devices[direction][..count];
            let keep = devices
                .iter()
                .position(|device| device.is_default != 0 && device.enabled != 0)
                .or_else(|| devices.iter().position(|device| device.enabled != 0));
            for (index, device) in devices.iter_mut().enumerate() {
                device.is_default = u8::from(Some(index) == keep);
            }
        }
        let headphones = self
            .default_device(OUTPUT)
            .is_some_and(|device| device.kind == KIND_HEADPHONES);
        self.state.surround_supported = u8::from(headphones);
        if !headphones {
            // Surround mixes down to two ears; it switches off with speakers.
            self.state.surround_on = 0;
        }
    }

    /// For drivers: lists a device they found. Returns its id.
    pub fn add_device(&mut self, new: &NewDevice<'_>) -> Result<u32, EngineError> {
        if !kind_fits(new.direction, new.kind) || new.status > DRIVER_FAILED || new.channels == 0 {
            return Err(EngineError::OutOfRange);
        }
        let count = self.count(new.direction);
        if count == MAX_DEVICES || self.next_id == 0 {
            return Err(EngineError::Full);
        }
        let id = self.next_id;
        self.next_id = self.next_id.wrapping_add(1);
        self.state.devices[new.direction][count] = AudioDevice {
            id,
            kind: new.kind,
            channels: new.channels,
            is_default: 0,
            enabled: u8::from(new.status == DRIVER_WORKING),
            name: copy_text(new.name, true),
        };
        self.records[new.direction][count] = DeviceRecord {
            info: DriverInfo {
                driver: copy_text(new.driver, false),
                version: copy_text(new.version, false),
                bus: copy_text(new.bus, false),
                vendor_id: new.vendor_id,
                device_id: new.device_id,
                sample_rate: new.sample_rate,
                bits: new.bits,
                status: new.status,
                reserved: [0; 2],
                reason: [0; NAME_MAX],
            },
        };
        self.state.count[new.direction] = (count + 1) as u8;
        self.settle();
        self.changed();
        Ok(id)
    }

    /// For drivers: the device was unplugged or its hardware went away.
    pub fn remove_device(&mut self, id: u32) -> Result<(), EngineError> {
        let (direction, index) = self.find(id).ok_or(EngineError::UnknownDevice)?;
        let count = self.count(direction);
        self.state.devices[direction].copy_within(index + 1..count, index);
        self.records[direction].copy_within(index + 1..count, index);
        self.state.devices[direction][count - 1] = AudioDevice::default();
        self.records[direction][count - 1] = DeviceRecord::default();
        self.state.count[direction] = (count - 1) as u8;
        self.settle();
        self.changed();
        Ok(())
    }

    /// For drivers: the driver failed. The device stays listed, turned off,
    /// with the reason the Settings page shows.
    pub fn report_failure(&mut self, id: u32, reason: &[u8]) -> Result<(), EngineError> {
        let (direction, index) = self.find(id).ok_or(EngineError::UnknownDevice)?;
        let info = &mut self.records[direction][index].info;
        info.status = DRIVER_FAILED;
        info.reason = copy_text(reason, false);
        self.state.devices[direction][index].enabled = 0;
        self.settle();
        self.changed();
        Ok(())
    }

    pub fn set_volume(&mut self, direction: usize, percent: u32) -> Result<(), EngineError> {
        if direction >= DIRECTIONS || percent > 100 {
            return Err(EngineError::OutOfRange);
        }
        self.state.volume[direction] = percent as u8;
        self.changed();
        Ok(())
    }

    pub fn set_mute(&mut self, direction: usize, muted: u32) -> Result<(), EngineError> {
        if direction >= DIRECTIONS || muted > 1 {
            return Err(EngineError::OutOfRange);
        }
        self.state.muted[direction] = muted as u8;
        self.changed();
        Ok(())
    }

    pub fn set_default(&mut self, direction: usize, id: u32) -> Result<(), EngineError> {
        if direction >= DIRECTIONS {
            return Err(EngineError::OutOfRange);
        }
        let (found, index) = self.find(id).ok_or(EngineError::UnknownDevice)?;
        if found != direction {
            return Err(EngineError::UnknownDevice);
        }
        if self.state.devices[direction][index].enabled == 0 {
            return Err(EngineError::Disabled);
        }
        for (other, device) in self.state.devices[direction].iter_mut().enumerate() {
            device.is_default = u8::from(other == index);
        }
        self.settle();
        self.changed();
        Ok(())
    }

    /// Refused unless the default output is a pair of headphones.
    pub fn set_surround(&mut self, on: u32) -> Result<(), EngineError> {
        if on > 1 {
            return Err(EngineError::OutOfRange);
        }
        if on == 1 && self.state.surround_supported == 0 {
            return Err(EngineError::Disabled);
        }
        self.state.surround_on = on as u8;
        self.changed();
        Ok(())
    }

    /// Turns a device off or back on. A device whose driver failed cannot be
    /// turned on until the driver is restarted.
    pub fn set_enabled(&mut self, id: u32, enabled: u32) -> Result<(), EngineError> {
        if enabled > 1 {
            return Err(EngineError::OutOfRange);
        }
        let (direction, index) = self.find(id).ok_or(EngineError::UnknownDevice)?;
        if enabled == 1 && self.records[direction][index].info.status != DRIVER_WORKING {
            return Err(EngineError::Disabled);
        }
        self.state.devices[direction][index].enabled = enabled as u8;
        self.settle();
        self.changed();
        Ok(())
    }

    pub fn driver_info(&self, id: u32) -> Option<DriverInfo> {
        self.find(id)
            .map(|(direction, index)| self.records[direction][index].info)
    }

    /// Gain for samples sent to the default output: 0 when muted.
    pub fn output_gain_q15(&self) -> u16 {
        if self.state.muted[OUTPUT] != 0 {
            0
        } else {
            volume_to_gain_q15(self.state.volume[OUTPUT])
        }
    }

    /// True when what is played now should go through virtual surround.
    pub fn surround_active(&self) -> bool {
        self.state.surround_on != 0 && self.state.surround_supported != 0
    }

    /// Fills the Desktop's backend table so the menu talks to this engine.
    pub fn attach(&mut self, backend: &mut Backend) {
        *backend = Backend {
            context: (self as *mut Self).cast(),
            snapshot: Some(op_snapshot),
            set_volume: Some(op_set_volume),
            set_mute: Some(op_set_mute),
            set_default: Some(op_set_default),
            set_surround: Some(op_set_surround),
            driver_info: Some(op_driver_info),
            set_enabled: Some(op_set_enabled),
            restart_driver: Some(op_restart_driver),
        };
    }
}

impl Default for AudioEngine {
    fn default() -> Self {
        Self::new()
    }
}

fn verdict<T>(result: Result<T, EngineError>) -> c_int {
    if result.is_ok() { DONE } else { REFUSED }
}

/// # Safety
/// `context` must be null or the engine `attach` stored, valid and not
/// otherwise borrowed for the duration of the call.
unsafe fn engine<'a>(context: *mut c_void) -> Option<&'a mut AudioEngine> {
    // SAFETY: forwarded caller contract.
    unsafe { context.cast::<AudioEngine>().as_mut() }
}

unsafe extern "C" fn op_snapshot(context: *mut c_void, out: *mut Snapshot) -> c_int {
    // SAFETY: the backend contract: context from `attach`, `out` valid.
    match unsafe { (engine(context), out.as_mut()) } {
        (Some(engine), Some(out)) => {
            *out = engine.snapshot();
            DONE
        }
        _ => REFUSED,
    }
}

unsafe extern "C" fn op_set_volume(context: *mut c_void, direction: u32, percent: u32) -> c_int {
    // SAFETY: the backend contract.
    unsafe { engine(context) }.map_or(REFUSED, |engine| {
        verdict(engine.set_volume(direction as usize, percent))
    })
}

unsafe extern "C" fn op_set_mute(context: *mut c_void, direction: u32, muted: u32) -> c_int {
    // SAFETY: the backend contract.
    unsafe { engine(context) }.map_or(REFUSED, |engine| {
        verdict(engine.set_mute(direction as usize, muted))
    })
}

unsafe extern "C" fn op_set_default(context: *mut c_void, direction: u32, id: u32) -> c_int {
    // SAFETY: the backend contract.
    unsafe { engine(context) }.map_or(REFUSED, |engine| {
        verdict(engine.set_default(direction as usize, id))
    })
}

unsafe extern "C" fn op_set_surround(context: *mut c_void, on: u32) -> c_int {
    // SAFETY: the backend contract.
    unsafe { engine(context) }.map_or(REFUSED, |engine| verdict(engine.set_surround(on)))
}

unsafe extern "C" fn op_driver_info(context: *mut c_void, id: u32, out: *mut DriverInfo) -> c_int {
    // SAFETY: the backend contract: context from `attach`, `out` valid.
    match unsafe { (engine(context), out.as_mut()) } {
        (Some(engine), Some(out)) => match engine.driver_info(id) {
            Some(info) => {
                *out = info;
                DONE
            }
            None => REFUSED,
        },
        _ => REFUSED,
    }
}

unsafe extern "C" fn op_set_enabled(context: *mut c_void, id: u32, enabled: u32) -> c_int {
    // SAFETY: the backend contract.
    unsafe { engine(context) }.map_or(REFUSED, |engine| verdict(engine.set_enabled(id, enabled)))
}

/// Refused for devices whose driver cannot restart (the menu shows
/// "COULD NOT CHANGE THIS").
unsafe extern "C" fn op_restart_driver(context: *mut c_void, id: u32) -> c_int {
    // SAFETY: the backend contract.
    unsafe { engine(context) }.map_or(REFUSED, |engine| verdict(engine.restart_driver(id)))
}

/// Sets up the kernel's engine storage.
///
/// # Safety
/// `engine` must be null or valid for writes of `ENGINE_BYTES` bytes and
/// aligned to `ENGINE_ALIGN`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_audio_engine_init(engine: *mut AudioEngine) -> c_int {
    // SAFETY: forwarded caller contract.
    match unsafe { engine.as_mut() } {
        Some(engine) => {
            *engine = AudioEngine::new();
            DONE
        }
        None => REFUSED,
    }
}

/// Points the Desktop's backend table at the engine. After this the audio
/// menu shows real devices (none until a driver reports one).
///
/// # Safety
/// `engine` must be null or an initialized engine that outlives every use of
/// `backend`; `backend` must be null or valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn starstruck_audio_engine_attach(
    engine: *mut AudioEngine,
    backend: *mut Backend,
) -> c_int {
    // SAFETY: forwarded caller contract.
    match unsafe { (engine.as_mut(), backend.as_mut()) } {
        (Some(engine), Some(backend)) => {
            engine.attach(backend);
            DONE
        }
        _ => REFUSED,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn device(direction: usize, kind: u8, name: &[u8]) -> NewDevice<'_> {
        NewDevice {
            direction,
            kind,
            channels: 2,
            name,
            driver: b"Intel HD Audio",
            version: b"0.1",
            bus: b"PCI",
            vendor_id: 0x8086,
            device_id: 0x293E,
            sample_rate: 48_000,
            bits: 16,
            status: DRIVER_WORKING,
        }
    }

    fn name(device: &AudioDevice) -> &[u8] {
        let end = device.name.iter().position(|&b| b == 0).unwrap();
        &device.name[..end]
    }

    #[test]
    fn starts_empty_and_real() {
        let engine = AudioEngine::new();
        let state = engine.snapshot();
        assert_eq!(state.count, [0, 0]);
        assert_eq!(state.sample_data, 0);
        assert_eq!(state.volume, [DEFAULT_VOLUME_PERCENT; 2]);
        assert!(engine.default_device(OUTPUT).is_none());
        assert!(!engine.surround_active());
    }

    #[test]
    fn first_enabled_device_becomes_default_and_names_are_uppercase() {
        let mut engine = AudioEngine::new();
        let speakers = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"Speakers"))
            .unwrap();
        let mic = engine
            .add_device(&device(INPUT, KIND_MICROPHONE, b"Mic \xC3\xA9"))
            .unwrap();
        engine
            .add_device(&device(OUTPUT, KIND_HEADPHONES, b"Headphones"))
            .unwrap();
        assert_eq!(engine.default_device(OUTPUT).unwrap().id, speakers);
        assert_eq!(engine.default_device(INPUT).unwrap().id, mic);
        assert_eq!(name(engine.device(speakers).unwrap()), b"SPEAKERS");
        assert_eq!(name(engine.device(mic).unwrap()), b"MIC ??");
        assert_eq!(engine.snapshot().count, [2, 1]);
    }

    #[test]
    fn generation_goes_up_on_every_change() {
        let mut engine = AudioEngine::new();
        let mut last = engine.snapshot().generation;
        let mut check = |engine: &AudioEngine| {
            let now = engine.snapshot().generation;
            assert_ne!(now, last);
            last = now;
        };
        let id = engine
            .add_device(&device(OUTPUT, KIND_HEADPHONES, b"H"))
            .unwrap();
        check(&engine);
        engine.set_volume(OUTPUT, 70).unwrap();
        check(&engine);
        engine.set_mute(OUTPUT, 1).unwrap();
        check(&engine);
        engine.set_surround(1).unwrap();
        check(&engine);
        engine.set_enabled(id, 0).unwrap();
        check(&engine);
        engine.remove_device(id).unwrap();
        check(&engine);
    }

    #[test]
    fn default_moves_when_device_is_turned_off_or_removed() {
        let mut engine = AudioEngine::new();
        let a = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"A"))
            .unwrap();
        let b = engine.add_device(&device(OUTPUT, KIND_USB, b"B")).unwrap();
        engine.set_default(OUTPUT, b).unwrap();
        engine.set_enabled(b, 0).unwrap();
        assert_eq!(engine.default_device(OUTPUT).unwrap().id, a);
        assert_eq!(engine.set_default(OUTPUT, b), Err(EngineError::Disabled));
        engine.set_enabled(b, 1).unwrap();
        engine.set_default(OUTPUT, b).unwrap();
        engine.remove_device(b).unwrap();
        assert_eq!(engine.default_device(OUTPUT).unwrap().id, a);
        engine.remove_device(a).unwrap();
        assert!(engine.default_device(OUTPUT).is_none());
        // Exactly one default at any time.
        let c = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"C"))
            .unwrap();
        let d = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"D"))
            .unwrap();
        engine.set_default(OUTPUT, d).unwrap();
        let defaults = engine
            .devices(OUTPUT)
            .iter()
            .filter(|x| x.is_default != 0)
            .count();
        assert_eq!(defaults, 1);
        assert_ne!(engine.default_device(OUTPUT).unwrap().id, c);
    }

    #[test]
    fn set_default_checks_direction_and_id() {
        let mut engine = AudioEngine::new();
        let mic = engine
            .add_device(&device(INPUT, KIND_MICROPHONE, b"Mic"))
            .unwrap();
        assert_eq!(
            engine.set_default(OUTPUT, mic),
            Err(EngineError::UnknownDevice)
        );
        assert_eq!(
            engine.set_default(INPUT, 0),
            Err(EngineError::UnknownDevice)
        );
        assert_eq!(engine.set_default(5, mic), Err(EngineError::OutOfRange));
        engine.set_default(INPUT, mic).unwrap();
    }

    #[test]
    fn surround_only_on_headphones_and_off_with_speakers() {
        let mut engine = AudioEngine::new();
        let speakers = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"S"))
            .unwrap();
        let phones = engine
            .add_device(&device(OUTPUT, KIND_HEADPHONES, b"H"))
            .unwrap();
        assert_eq!(engine.snapshot().surround_supported, 0);
        assert_eq!(engine.set_surround(1), Err(EngineError::Disabled));
        engine.set_default(OUTPUT, phones).unwrap();
        assert_eq!(engine.snapshot().surround_supported, 1);
        engine.set_surround(1).unwrap();
        assert!(engine.surround_active());
        engine.set_default(OUTPUT, speakers).unwrap();
        assert_eq!(engine.snapshot().surround_on, 0);
        assert!(!engine.surround_active());
        assert_eq!(engine.set_surround(2), Err(EngineError::OutOfRange));
    }

    #[test]
    fn volume_mute_and_gain() {
        let mut engine = AudioEngine::new();
        assert_eq!(engine.set_volume(OUTPUT, 101), Err(EngineError::OutOfRange));
        assert_eq!(engine.set_volume(2, 10), Err(EngineError::OutOfRange));
        engine.set_volume(OUTPUT, 100).unwrap();
        assert_eq!(engine.output_gain_q15(), GAIN_UNITY_Q15);
        engine.set_mute(OUTPUT, 1).unwrap();
        assert_eq!(engine.output_gain_q15(), 0);
        assert_eq!(engine.set_mute(OUTPUT, 3), Err(EngineError::OutOfRange));
        engine.set_mute(OUTPUT, 0).unwrap();
        engine.set_volume(OUTPUT, 0).unwrap();
        assert_eq!(engine.output_gain_q15(), 0);
    }

    #[test]
    fn volume_curve_is_monotonic_and_perceptual() {
        assert_eq!(volume_to_gain_q15(0), 0);
        assert_eq!(volume_to_gain_q15(100), GAIN_UNITY_Q15);
        assert_eq!(volume_to_gain_q15(200), GAIN_UNITY_Q15);
        assert_eq!(volume_to_gain_q15(50), 4095);
        let mut last = 0;
        for percent in 1..=100 {
            let gain = volume_to_gain_q15(percent);
            assert!(gain >= last);
            last = gain;
        }
    }

    #[test]
    fn failed_driver_shows_reason_and_cannot_be_turned_on() {
        let mut engine = AudioEngine::new();
        let id = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"S"))
            .unwrap();
        engine.report_failure(id, b"codec did not answer").unwrap();
        let info = engine.driver_info(id).unwrap();
        assert_eq!(info.status, DRIVER_FAILED);
        assert_eq!(&info.reason[..20], b"codec did not answer");
        assert_eq!(engine.device(id).unwrap().enabled, 0);
        assert_eq!(engine.set_enabled(id, 1), Err(EngineError::Disabled));
        assert!(engine.default_device(OUTPUT).is_none());
    }

    #[test]
    fn rejects_bad_devices_and_full_lists() {
        let mut engine = AudioEngine::new();
        assert_eq!(
            engine.add_device(&device(OUTPUT, KIND_MICROPHONE, b"x")),
            Err(EngineError::OutOfRange)
        );
        assert_eq!(
            engine.add_device(&device(INPUT, KIND_SPEAKERS, b"x")),
            Err(EngineError::OutOfRange)
        );
        assert_eq!(
            engine.add_device(&NewDevice {
                channels: 0,
                ..device(OUTPUT, KIND_SPEAKERS, b"x")
            }),
            Err(EngineError::OutOfRange)
        );
        for _ in 0..MAX_DEVICES {
            engine
                .add_device(&device(OUTPUT, KIND_SPEAKERS, b"x"))
                .unwrap();
        }
        assert_eq!(
            engine.add_device(&device(OUTPUT, KIND_SPEAKERS, b"x")),
            Err(EngineError::Full)
        );
        // Inputs have their own list.
        engine
            .add_device(&device(INPUT, KIND_LINE_IN, b"x"))
            .unwrap();
    }

    #[test]
    fn long_names_are_cut_and_terminated() {
        let mut engine = AudioEngine::new();
        let id = engine
            .add_device(&device(
                OUTPUT,
                KIND_SPEAKERS,
                b"A very long speaker name that keeps on going",
            ))
            .unwrap();
        let device = engine.device(id).unwrap();
        assert_eq!(device.name[NAME_MAX - 1], 0);
        assert_eq!(&device.name[..9], b"A VERY LO");
    }

    /// A pretend sound card: what the hook last set, and whether it answers.
    #[derive(Default)]
    struct FakeCard {
        calls: u32,
        percent: u8,
        muted: bool,
        dead: bool,
        restarts: u32,
        restart_works: bool,
    }

    fn fake_restart(context: u64, param: u64) -> bool {
        // SAFETY: the tests pass a pointer to a live `FakeCard`.
        let card = unsafe { &mut *(context as *mut FakeCard) };
        assert_eq!(param, 0x1234);
        card.restarts += 1;
        if card.restart_works {
            card.dead = false;
        }
        card.restart_works
    }

    fn fake_apply(context: u64, param: u64, percent: u8, muted: bool) -> bool {
        // SAFETY: the tests pass a pointer to a live `FakeCard`.
        let card = unsafe { &mut *(context as *mut FakeCard) };
        assert_eq!(param, 0x1234);
        card.calls += 1;
        card.percent = percent;
        card.muted = muted;
        !card.dead
    }

    #[test]
    fn hardware_volume_follows_the_menu() {
        let mut card = FakeCard::default();
        let context = &mut card as *mut FakeCard as u64;
        let mut engine = AudioEngine::new();
        let line = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"Line out"))
            .unwrap();
        let mic = engine
            .add_device(&device(INPUT, KIND_MICROPHONE, b"Mic"))
            .unwrap();
        assert_eq!(
            engine.set_output_control(mic, fake_apply, None, context, 0x1234),
            Err(EngineError::OutOfRange)
        );
        assert_eq!(
            engine.set_output_control(99, fake_apply, None, context, 0x1234),
            Err(EngineError::UnknownDevice)
        );
        engine
            .set_output_control(line, fake_apply, None, context, 0x1234)
            .unwrap();
        // The current setting goes out at once.
        assert_eq!((card.calls, card.percent, card.muted), (1, 50, false));
        assert_eq!(engine.output_control().unwrap().device_id, line);

        engine.set_volume(OUTPUT, 80).unwrap();
        assert_eq!((card.percent, card.muted), (80, false));
        engine.set_mute(OUTPUT, 1).unwrap();
        assert!(card.muted);
        engine.set_mute(OUTPUT, 0).unwrap();
        assert!(!card.muted);

        // Another output becomes the default: this one goes quiet.
        let hdmi = engine
            .add_device(&device(OUTPUT, KIND_DISPLAY, b"Monitor"))
            .unwrap();
        assert!(!card.muted, "adding a device keeps the default");
        engine.set_default(OUTPUT, hdmi).unwrap();
        assert!(card.muted);
        engine.set_default(OUTPUT, line).unwrap();
        assert!(!card.muted);
        engine.set_enabled(line, 0).unwrap();
        assert!(card.muted, "turned off");
        engine.set_enabled(line, 1).unwrap();
        engine.set_default(OUTPUT, line).unwrap();
        assert!(!card.muted);

        // Removing the device drops the hook.
        let calls = card.calls;
        engine.remove_device(line).unwrap();
        assert_eq!(engine.output_control(), None);
        engine.set_volume(OUTPUT, 10).unwrap();
        assert_eq!(card.calls, calls);
    }

    #[test]
    fn a_card_that_stops_answering_is_reported() {
        let mut card = FakeCard::default();
        let context = &mut card as *mut FakeCard as u64;
        let mut engine = AudioEngine::new();
        let line = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"Line out"))
            .unwrap();
        engine
            .set_output_control(line, fake_apply, Some(fake_restart), context, 0x1234)
            .unwrap();
        card.dead = true;
        engine.set_volume(OUTPUT, 70).unwrap();
        assert_eq!(engine.output_control(), None);
        let info = engine.driver_info(line).unwrap();
        assert_eq!(info.status, DRIVER_FAILED);
        assert_eq!(&info.reason[..28], REASON_VOLUME_FAILED);
        assert_eq!(engine.device(line).unwrap().enabled, 0);
        // No more calls once it failed.
        let calls = card.calls;
        engine.set_volume(OUTPUT, 20).unwrap();
        assert_eq!(card.calls, calls);
        assert_eq!(engine.set_enabled(line, 1), Err(EngineError::Disabled));

        // A restart that does not work keeps it off, with the reason.
        assert_eq!(engine.restart_driver(line), Err(EngineError::Disabled));
        assert_eq!(card.restarts, 1);
        let info = engine.driver_info(line).unwrap();
        assert_eq!(info.status, DRIVER_FAILED);
        assert_eq!(&info.reason[..21], b"Restart did not work\0");

        // One that works brings it back with the menu's volume.
        card.restart_works = true;
        engine.restart_driver(line).unwrap();
        let info = engine.driver_info(line).unwrap();
        assert_eq!(info.status, DRIVER_WORKING);
        assert_eq!(info.reason, [0; NAME_MAX]);
        let device = *engine.device(line).unwrap();
        assert_eq!((device.enabled, device.is_default), (1, 1));
        assert_eq!((card.percent, card.muted), (20, false));
        assert!(engine.output_control().is_some());
    }

    #[test]
    fn only_drivers_that_can_restart_do() {
        let mut card = FakeCard::default();
        let context = &mut card as *mut FakeCard as u64;
        let mut engine = AudioEngine::new();
        let line = engine
            .add_device(&device(OUTPUT, KIND_SPEAKERS, b"Line out"))
            .unwrap();
        let mic = engine
            .add_device(&device(INPUT, KIND_MICROPHONE, b"Mic"))
            .unwrap();
        assert_eq!(engine.restart_driver(line), Err(EngineError::Disabled));
        assert_eq!(engine.restart_driver(99), Err(EngineError::UnknownDevice));
        engine
            .set_output_control(line, fake_apply, None, context, 0x1234)
            .unwrap();
        assert_eq!(engine.restart_driver(line), Err(EngineError::Disabled));
        engine
            .set_output_control(line, fake_apply, Some(fake_restart), context, 0x1234)
            .unwrap();
        assert_eq!(engine.restart_driver(mic), Err(EngineError::Disabled));
        card.restart_works = true;
        assert_eq!(engine.restart_driver(line), Ok(()));
        assert_eq!(card.restarts, 1);
    }

    #[test]
    fn backend_table_drives_the_engine() {
        let mut engine = AudioEngine::new();
        let mut backend = Backend {
            context: core::ptr::null_mut(),
            snapshot: None,
            set_volume: None,
            set_mute: None,
            set_default: None,
            set_surround: None,
            driver_info: None,
            set_enabled: None,
            restart_driver: None,
        };
        // SAFETY: valid pointers; the engine outlives the backend's use.
        unsafe {
            assert_eq!(starstruck_audio_engine_init(&mut engine), DONE);
            assert_eq!(starstruck_audio_engine_init(core::ptr::null_mut()), REFUSED);
            assert_eq!(
                starstruck_audio_engine_attach(&mut engine, core::ptr::null_mut()),
                REFUSED
            );
            assert_eq!(
                starstruck_audio_engine_attach(&mut engine, &mut backend),
                DONE
            );
        }
        let id = engine
            .add_device(&device(OUTPUT, KIND_HEADPHONES, b"Headphones"))
            .unwrap();
        let mut state = Snapshot::default();
        let mut info = DriverInfo::default();
        // SAFETY: the table was filled by `attach` with this engine.
        unsafe {
            assert_eq!((backend.set_volume.unwrap())(backend.context, 0, 80), DONE);
            assert_eq!(
                (backend.set_volume.unwrap())(backend.context, 0, 180),
                REFUSED
            );
            assert_eq!((backend.set_surround.unwrap())(backend.context, 1), DONE);
            assert_eq!((backend.set_default.unwrap())(backend.context, 0, id), DONE);
            assert_eq!(
                (backend.driver_info.unwrap())(backend.context, id, &mut info),
                DONE
            );
            assert_eq!(
                (backend.driver_info.unwrap())(backend.context, 99, &mut info),
                REFUSED
            );
            // No driver hook for this device: refused.
            assert_eq!(
                (backend.restart_driver.unwrap())(backend.context, id),
                REFUSED
            );
            assert_eq!(
                (backend.snapshot.unwrap())(backend.context, &mut state),
                DONE
            );
            assert_eq!(
                (backend.snapshot.unwrap())(backend.context, core::ptr::null_mut()),
                REFUSED
            );
        }
        assert_eq!(state.volume[OUTPUT], 80);
        assert_eq!(state.surround_on, 1);
        assert_eq!(&info.bus[..3], b"PCI");
        assert_eq!(info.vendor_id, 0x8086);
    }
}
