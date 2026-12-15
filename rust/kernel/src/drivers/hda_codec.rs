//! Intel High Definition Audio: reading a codec.
//!
//! A codec is the chip on the other side of the HD Audio link that owns the
//! actual jacks and speakers. It is a small tree of numbered nodes: the root,
//! one or more function groups, and inside the audio function group the
//! widgets (converters, mixers, and "pin complexes", which are the jacks).
//! This module asks a codec about itself through one command at a time and
//! turns its pins into the outputs and inputs the audio menu lists.
//!
//! Reading only sends "get" commands. [`open_output`] is the one place that
//! changes codec settings: it routes an output converter to a jack for
//! playback, and [`close_output`] puts those settings back.

use crate::audio::engine::{
    INPUT, KIND_DISPLAY, KIND_HEADPHONES, KIND_LINE_IN, KIND_MICROPHONE, KIND_SPEAKERS, OUTPUT,
};

/// Get Parameter (12-bit verb).
pub const VERB_GET_PARAMETER: u32 = 0xF00;
/// Get Configuration Default (12-bit verb): how the pin is wired on the board.
pub const VERB_GET_CONFIG_DEFAULT: u32 = 0xF1C;

pub const PARAM_VENDOR_ID: u32 = 0x00;
pub const PARAM_NODE_COUNT: u32 = 0x04;
pub const PARAM_FUNCTION_GROUP_TYPE: u32 = 0x05;
pub const PARAM_AUDIO_WIDGET_CAPS: u32 = 0x09;
pub const PARAM_PIN_CAPS: u32 = 0x0C;
pub const PARAM_AMP_IN_CAPS: u32 = 0x0D;
pub const PARAM_CONNECTION_LIST_LENGTH: u32 = 0x0E;
pub const PARAM_AMP_OUT_CAPS: u32 = 0x12;

/// Get Connection List Entry (12-bit verb): which nodes feed this one.
pub const VERB_GET_CONNECT_LIST: u32 = 0xF02;
/// Set Connection Select (12-bit verb): which input a selector or pin uses.
pub const VERB_SET_CONNECT_SELECT: u32 = 0x701;
/// Set Power State (12-bit verb): 0 is fully on (D0).
pub const VERB_SET_POWER_STATE: u32 = 0x705;
/// Set Converter Stream and Channel (12-bit verb): stream tag << 4 | channel.
/// Stream tag 0 means "not playing anything".
pub const VERB_SET_CHANNEL_STREAMID: u32 = 0x706;
/// Set Pin Widget Control (12-bit verb).
pub const VERB_SET_PIN_WIDGET_CONTROL: u32 = 0x707;
/// Set Converter Format (4-bit verb, 16-bit payload).
pub const VERB4_SET_STREAM_FORMAT: u32 = 0x2;
/// Set Amplifier Gain and Mute (4-bit verb, 16-bit payload).
pub const VERB4_SET_AMP_GAIN_MUTE: u32 = 0x3;

/// Pin Widget Control: drive the jack (output enable).
pub const PIN_CONTROL_OUT: u32 = 1 << 6;
/// Amp Gain/Mute payload bits.
const AMP_SET_OUTPUT: u32 = 1 << 15;
const AMP_SET_INPUT: u32 = 1 << 14;
const AMP_SET_LEFT: u32 = 1 << 13;
const AMP_SET_RIGHT: u32 = 1 << 12;
const AMP_MUTE: u32 = 1 << 7;

const FUNCTION_GROUP_AUDIO: u32 = 0x01;
const WIDGET_TYPE_OUTPUT: u32 = 0x0;
const WIDGET_TYPE_INPUT: u32 = 0x1;
const WIDGET_TYPE_MIXER: u32 = 0x2;
const WIDGET_TYPE_SELECTOR: u32 = 0x3;
const WIDGET_TYPE_PIN: u32 = 0x4;
const WIDGET_CAP_STEREO: u32 = 1 << 0;
const WIDGET_CAP_IN_AMP: u32 = 1 << 1;
const WIDGET_CAP_OUT_AMP: u32 = 1 << 2;
const WIDGET_CAP_DIGITAL: u32 = 1 << 9;
const PIN_CAP_OUTPUT: u32 = 1 << 4;
const PIN_CAP_INPUT: u32 = 1 << 5;
const PIN_CAP_HDMI: u32 = 1 << 7;
const PIN_CAP_DISPLAYPORT: u32 = 1 << 24;
const CONNECTIVITY_NONE: u32 = 0x1;

/// Most function groups looked at in one codec.
pub const MAX_FUNCTION_GROUPS: u32 = 8;
/// Most widgets looked at in one function group. Real codecs have 10 to 60.
pub const MAX_WIDGETS: u32 = 96;
/// Most jacks remembered across all codecs.
pub const MAX_ENDPOINTS: usize = 8;
/// Longest jack name, including the terminating NUL.
pub const ENDPOINT_NAME_MAX: usize = 16;

/// Sends one codec command and returns its answer, or `None` if the codec
/// did not answer in time.
pub trait CodecBus {
    fn command(&mut self, command: u32) -> Option<u32>;
}

/// Builds a command with a 12-bit verb and an 8-bit payload.
pub const fn command(codec: u8, node: u8, verb: u32, payload: u32) -> u32 {
    ((codec as u32 & 0xF) << 28) | ((node as u32) << 20) | ((verb & 0xFFF) << 8) | (payload & 0xFF)
}

/// Builds a command with a 4-bit verb and a 16-bit payload.
pub const fn command16(codec: u8, node: u8, verb: u32, payload: u32) -> u32 {
    ((codec as u32 & 0xF) << 28) | ((node as u32) << 20) | ((verb & 0xF) << 16) | (payload & 0xFFFF)
}

/// One jack, as the audio menu will show it.
/// Shared with C as `struct starstruck_hda_endpoint` (`hda_probe.h`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Endpoint {
    pub codec: u8,
    pub node: u8,
    /// `OUTPUT` or `INPUT` from the audio engine.
    pub direction: u8,
    /// One of the audio engine's `KIND_*` values.
    pub kind: u8,
    pub channels: u8,
    pub reserved: [u8; 3],
    pub config_default: u32,
    /// Plain uppercase ASCII, NUL-terminated.
    pub name: [u8; ENDPOINT_NAME_MAX],
}

const _: () = assert!(core::mem::size_of::<Endpoint>() == 28);

impl Endpoint {
    pub const EMPTY: Self = Self {
        codec: 0,
        node: 0,
        direction: 0,
        kind: 0,
        channels: 0,
        reserved: [0; 3],
        config_default: 0,
        name: [0; ENDPOINT_NAME_MAX],
    };

    pub fn name_str(&self) -> &str {
        let end = self
            .name
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(ENDPOINT_NAME_MAX);
        core::str::from_utf8(&self.name[..end]).unwrap_or("")
    }
}

/// What one codec told us.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct CodecSummary {
    pub vendor_id: u32,
    pub audio_groups: u32,
    pub converters_out: u32,
    pub converters_in: u32,
    pub pins: u32,
}

/// Why reading a codec stopped.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum CodecError {
    /// The codec stopped answering.
    NoResponse,
}

/// The jacks found so far, across codecs. Fixed size.
#[derive(Clone, Copy, Debug)]
pub struct EndpointList {
    pub items: [Endpoint; MAX_ENDPOINTS],
    pub count: usize,
    /// Jacks seen after the list was full.
    pub dropped: u32,
}

impl Default for EndpointList {
    fn default() -> Self {
        Self {
            items: [Endpoint::EMPTY; MAX_ENDPOINTS],
            count: 0,
            dropped: 0,
        }
    }
}

impl EndpointList {
    fn push(&mut self, endpoint: Endpoint) {
        if self.count < MAX_ENDPOINTS {
            self.items[self.count] = endpoint;
            self.count += 1;
        } else {
            self.dropped += 1;
        }
    }

    pub fn as_slice(&self) -> &[Endpoint] {
        &self.items[..self.count]
    }

    pub fn count_direction(&self, direction: u8) -> u32 {
        self.as_slice()
            .iter()
            .filter(|e| e.direction == direction)
            .count() as u32
    }
}

/// What a pin's default configuration says it is: direction, kind, name.
/// `None` for pins that are not wired to anything or that the menu does not
/// list (CD input, modem, telephone and the like).
pub fn classify_pin(
    config_default: u32,
    pin_caps: u32,
    widget_caps: u32,
) -> Option<(u8, u8, &'static str)> {
    if (config_default >> 30) & 0x3 == CONNECTIVITY_NONE {
        return None;
    }
    let digital_display = pin_caps & (PIN_CAP_HDMI | PIN_CAP_DISPLAYPORT) != 0;
    let (direction, kind, name) = match (config_default >> 20) & 0xF {
        0x0 => (OUTPUT, KIND_SPEAKERS, "LINE OUT"),
        0x1 => (OUTPUT, KIND_SPEAKERS, "SPEAKERS"),
        0x2 => (OUTPUT, KIND_HEADPHONES, "HEADPHONES"),
        0x4 | 0x5 if digital_display => (OUTPUT, KIND_DISPLAY, "HDMI OR DP"),
        0x4 => (OUTPUT, KIND_SPEAKERS, "DIGITAL OUT"),
        0x5 if widget_caps & WIDGET_CAP_DIGITAL != 0 => (OUTPUT, KIND_DISPLAY, "HDMI OR DP"),
        0x8 => (INPUT, KIND_LINE_IN, "LINE IN"),
        0xA => (INPUT, KIND_MICROPHONE, "MICROPHONE"),
        _ => return None,
    };
    // A pin that says what it can do must be able to do it. Some codecs
    // report no capabilities at all; then the wiring description decides.
    let needed = if direction == OUTPUT {
        PIN_CAP_OUTPUT
    } else {
        PIN_CAP_INPUT
    };
    if pin_caps != 0 && pin_caps & needed == 0 {
        return None;
    }
    Some((direction as u8, kind, name))
}

fn get_parameter(
    bus: &mut impl CodecBus,
    codec: u8,
    node: u8,
    parameter: u32,
) -> Result<u32, CodecError> {
    bus.command(command(codec, node, VERB_GET_PARAMETER, parameter))
        .ok_or(CodecError::NoResponse)
}

/// (first node, count) from a Node Count answer, with the count capped.
fn node_range(answer: u32, cap: u32) -> (u32, u32) {
    let first = (answer >> 16) & 0xFF;
    let count = (answer & 0xFF).min(cap);
    // Node numbers are 8-bit; never walk past 255.
    let count = count.min(256 - first.min(256));
    (first, count)
}

/// Reads one codec and adds its jacks to `endpoints`.
pub fn read_codec(
    bus: &mut impl CodecBus,
    codec: u8,
    endpoints: &mut EndpointList,
) -> Result<CodecSummary, CodecError> {
    let mut summary = CodecSummary {
        vendor_id: get_parameter(bus, codec, 0, PARAM_VENDOR_ID)?,
        ..CodecSummary::default()
    };
    let (first_group, groups) = node_range(
        get_parameter(bus, codec, 0, PARAM_NODE_COUNT)?,
        MAX_FUNCTION_GROUPS,
    );
    for group in first_group..first_group + groups {
        let group = group as u8;
        let kind = get_parameter(bus, codec, group, PARAM_FUNCTION_GROUP_TYPE)?;
        if kind & 0xFF != FUNCTION_GROUP_AUDIO {
            continue;
        }
        summary.audio_groups += 1;
        let (first_widget, widgets) = node_range(
            get_parameter(bus, codec, group, PARAM_NODE_COUNT)?,
            MAX_WIDGETS,
        );
        for node in first_widget..first_widget + widgets {
            let node = node as u8;
            let caps = get_parameter(bus, codec, node, PARAM_AUDIO_WIDGET_CAPS)?;
            match (caps >> 20) & 0xF {
                WIDGET_TYPE_OUTPUT => summary.converters_out += 1,
                WIDGET_TYPE_INPUT => summary.converters_in += 1,
                WIDGET_TYPE_PIN => {
                    summary.pins += 1;
                    let pin_caps = get_parameter(bus, codec, node, PARAM_PIN_CAPS)?;
                    let config = bus
                        .command(command(codec, node, VERB_GET_CONFIG_DEFAULT, 0))
                        .ok_or(CodecError::NoResponse)?;
                    if let Some((direction, kind, name)) = classify_pin(config, pin_caps, caps) {
                        let mut endpoint = Endpoint {
                            codec,
                            node,
                            direction,
                            kind,
                            channels: if caps & WIDGET_CAP_STEREO != 0 { 2 } else { 1 },
                            config_default: config,
                            ..Endpoint::EMPTY
                        };
                        let bytes = name.as_bytes();
                        let length = bytes.len().min(ENDPOINT_NAME_MAX - 1);
                        endpoint.name[..length].copy_from_slice(&bytes[..length]);
                        endpoints.push(endpoint);
                    }
                }
                _ => {}
            }
        }
    }
    Ok(summary)
}

/// Most connections read from one node. Real nodes have 1 to 10.
pub const MAX_CONNECTIONS: usize = 16;

/// The nodes that feed `node`, in the codec's order. Ranges are expanded,
/// and the list stops at [`MAX_CONNECTIONS`].
pub fn read_connections(
    bus: &mut impl CodecBus,
    codec: u8,
    node: u8,
    out: &mut [u8; MAX_CONNECTIONS],
) -> Result<usize, CodecError> {
    let length_answer = get_parameter(bus, codec, node, PARAM_CONNECTION_LIST_LENGTH)?;
    let long_form = length_answer & 0x80 != 0;
    let length = (length_answer & 0x7F) as usize;
    let (per_answer, bits) = if long_form { (2, 16) } else { (4, 8) };
    let range_flag = 1u32 << (bits - 1);
    let mask = range_flag - 1;
    let mut count = 0usize;
    let mut previous: Option<u32> = None;
    let mut index = 0usize;
    while index < length && count < MAX_CONNECTIONS {
        let answer = bus
            .command(command(codec, node, VERB_GET_CONNECT_LIST, index as u32))
            .ok_or(CodecError::NoResponse)?;
        for slot in 0..per_answer {
            if index + slot >= length || count >= MAX_CONNECTIONS {
                break;
            }
            let entry = (answer >> (slot * bits)) & ((1 << bits) - 1);
            let value = entry & mask;
            if entry & range_flag != 0 {
                // "Every node from the previous entry up to this one."
                if let Some(start) = previous {
                    let mut n = start + 1;
                    while n <= value && count < MAX_CONNECTIONS {
                        out[count] = n as u8;
                        count += 1;
                        n += 1;
                    }
                }
            } else if value <= 0xFF {
                out[count] = value as u8;
                count += 1;
            }
            previous = Some(value);
        }
        index += per_answer;
    }
    Ok(count)
}

/// How sound gets from an output converter (DAC) to a jack.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct OutputPath {
    pub codec: u8,
    /// The audio function group that holds the jack.
    pub group: u8,
    pub pin: u8,
    /// Which of the pin's inputs to use, and whether there was a choice.
    pub pin_select: u8,
    pub pin_choices: u8,
    /// A mixer or selector between the converter and the jack (0: none).
    pub middle: u8,
    pub middle_is_selector: bool,
    /// Which of the middle node's inputs is the converter.
    pub middle_select: u8,
    pub converter: u8,
    pub converter_caps: u32,
    pub middle_caps: u32,
    pub pin_caps: u32,
}

fn widget_type(caps: u32) -> u32 {
    (caps >> 20) & 0xF
}

/// Finds a converter that can reach output jack `pin`: straight, or through
/// one mixer or selector. `None` if the jack has no such route.
pub fn find_output_path(
    bus: &mut impl CodecBus,
    codec: u8,
    pin: u8,
) -> Result<Option<OutputPath>, CodecError> {
    // The function group that holds the pin.
    let (first_group, groups) = node_range(
        get_parameter(bus, codec, 0, PARAM_NODE_COUNT)?,
        MAX_FUNCTION_GROUPS,
    );
    let mut group = None;
    for g in first_group..first_group + groups {
        let (first, count) = node_range(
            get_parameter(bus, codec, g as u8, PARAM_NODE_COUNT)?,
            MAX_WIDGETS,
        );
        if (first..first + count).contains(&(pin as u32)) {
            group = Some(g as u8);
            break;
        }
    }
    let Some(group) = group else {
        return Ok(None);
    };
    let pin_caps = get_parameter(bus, codec, pin, PARAM_AUDIO_WIDGET_CAPS)?;
    let mut pin_inputs = [0u8; MAX_CONNECTIONS];
    let pin_count = read_connections(bus, codec, pin, &mut pin_inputs)?;
    for (pin_index, &first_hop) in pin_inputs[..pin_count].iter().enumerate() {
        let caps = get_parameter(bus, codec, first_hop, PARAM_AUDIO_WIDGET_CAPS)?;
        let path = OutputPath {
            codec,
            group,
            pin,
            pin_select: pin_index as u8,
            pin_choices: pin_count as u8,
            pin_caps,
            ..OutputPath::default()
        };
        match widget_type(caps) {
            WIDGET_TYPE_OUTPUT => {
                return Ok(Some(OutputPath {
                    converter: first_hop,
                    converter_caps: caps,
                    ..path
                }));
            }
            kind @ (WIDGET_TYPE_MIXER | WIDGET_TYPE_SELECTOR) => {
                let mut inputs = [0u8; MAX_CONNECTIONS];
                let count = read_connections(bus, codec, first_hop, &mut inputs)?;
                for (index, &second_hop) in inputs[..count].iter().enumerate() {
                    let second = get_parameter(bus, codec, second_hop, PARAM_AUDIO_WIDGET_CAPS)?;
                    if widget_type(second) == WIDGET_TYPE_OUTPUT {
                        return Ok(Some(OutputPath {
                            middle: first_hop,
                            middle_is_selector: kind == WIDGET_TYPE_SELECTOR,
                            middle_select: index as u8,
                            middle_caps: caps,
                            converter: second_hop,
                            converter_caps: second,
                            ..path
                        }));
                    }
                }
            }
            _ => {}
        }
    }
    Ok(None)
}

fn send(bus: &mut impl CodecBus, command: u32) -> Result<u32, CodecError> {
    bus.command(command).ok_or(CodecError::NoResponse)
}

/// The 0 dB step of a node's amp (its own, or the group's default).
/// `parameter` is [`PARAM_AMP_OUT_CAPS`] or [`PARAM_AMP_IN_CAPS`].
fn zero_db_gain(
    bus: &mut impl CodecBus,
    path: &OutputPath,
    node: u8,
    parameter: u32,
) -> Result<u32, CodecError> {
    let mut caps = get_parameter(bus, path.codec, node, parameter)?;
    if caps == 0 {
        caps = get_parameter(bus, path.codec, path.group, parameter)?;
    }
    Ok(caps & 0x7F)
}

fn set_out_amp(
    bus: &mut impl CodecBus,
    path: &OutputPath,
    node: u8,
    mute: bool,
) -> Result<(), CodecError> {
    let gain = zero_db_gain(bus, path, node, PARAM_AMP_OUT_CAPS)?;
    let payload =
        AMP_SET_OUTPUT | AMP_SET_LEFT | AMP_SET_RIGHT | if mute { AMP_MUTE } else { gain };
    send(
        bus,
        command16(path.codec, node, VERB4_SET_AMP_GAIN_MUTE, payload),
    )?;
    Ok(())
}

/// Routes the path's converter to its jack and tells the converter to play
/// stream `stream_tag` in `format`. Amps are set to 0 dB (no boost).
pub fn open_output(
    bus: &mut impl CodecBus,
    path: &OutputPath,
    stream_tag: u8,
    format: u16,
) -> Result<(), CodecError> {
    let c = path.codec;
    for node in [path.group, path.converter, path.middle, path.pin] {
        if node != 0 {
            send(bus, command(c, node, VERB_SET_POWER_STATE, 0))?;
        }
    }
    send(
        bus,
        command16(c, path.converter, VERB4_SET_STREAM_FORMAT, format as u32),
    )?;
    send(
        bus,
        command(
            c,
            path.converter,
            VERB_SET_CHANNEL_STREAMID,
            (stream_tag as u32 & 0xF) << 4,
        ),
    )?;
    if path.converter_caps & WIDGET_CAP_OUT_AMP != 0 {
        set_out_amp(bus, path, path.converter, false)?;
    }
    if path.middle != 0 {
        if path.middle_is_selector {
            send(
                bus,
                command(
                    c,
                    path.middle,
                    VERB_SET_CONNECT_SELECT,
                    path.middle_select as u32,
                ),
            )?;
        } else if path.middle_caps & WIDGET_CAP_IN_AMP != 0 {
            // A mixer: unmute the converter's input at 0 dB.
            let gain = zero_db_gain(bus, path, path.middle, PARAM_AMP_IN_CAPS)?;
            let payload = AMP_SET_INPUT
                | AMP_SET_LEFT
                | AMP_SET_RIGHT
                | ((path.middle_select as u32 & 0xF) << 8)
                | gain;
            send(
                bus,
                command16(c, path.middle, VERB4_SET_AMP_GAIN_MUTE, payload),
            )?;
        }
        if path.middle_caps & WIDGET_CAP_OUT_AMP != 0 {
            set_out_amp(bus, path, path.middle, false)?;
        }
    }
    if path.pin_choices > 1 {
        send(
            bus,
            command(c, path.pin, VERB_SET_CONNECT_SELECT, path.pin_select as u32),
        )?;
    }
    if path.pin_caps & WIDGET_CAP_OUT_AMP != 0 {
        set_out_amp(bus, path, path.pin, false)?;
    }
    send(
        bus,
        command(c, path.pin, VERB_SET_PIN_WIDGET_CONTROL, PIN_CONTROL_OUT),
    )?;
    Ok(())
}

/// Undoes [`open_output`]: jack off, converter muted and detached from any
/// stream. Best effort: a codec that stopped answering is left as it is.
pub fn close_output(bus: &mut impl CodecBus, path: &OutputPath) -> Result<(), CodecError> {
    let c = path.codec;
    send(bus, command(c, path.pin, VERB_SET_PIN_WIDGET_CONTROL, 0))?;
    send(
        bus,
        command(c, path.converter, VERB_SET_CHANNEL_STREAMID, 0),
    )?;
    if path.converter_caps & WIDGET_CAP_OUT_AMP != 0 {
        set_out_amp(bus, path, path.converter, true)?;
    }
    Ok(())
}

/// A pretend codec for tests: a fixed tree that answers like hardware.
#[cfg(test)]
pub mod fake {
    use super::*;

    #[derive(Clone, Copy)]
    pub struct FakeWidget {
        pub node: u8,
        pub caps: u32,
        pub pin_caps: u32,
        pub config: u32,
        /// The nodes that feed this one.
        pub connections: &'static [u8],
    }

    /// Widget caps for a stereo output converter (a DAC) with an output amp.
    pub const DAC: u32 = (WIDGET_TYPE_OUTPUT << 20) | WIDGET_CAP_STEREO | WIDGET_CAP_OUT_AMP;
    /// Widget caps for a stereo input converter (an ADC).
    pub const ADC: u32 = (WIDGET_TYPE_INPUT << 20) | WIDGET_CAP_STEREO;
    /// Widget caps for a stereo pin.
    pub const PIN: u32 = (WIDGET_TYPE_PIN << 20) | WIDGET_CAP_STEREO;
    /// Widget caps for a stereo mixer with input amps, and a selector.
    pub const MIXER: u32 = (WIDGET_TYPE_MIXER << 20) | WIDGET_CAP_STEREO | WIDGET_CAP_IN_AMP;
    pub const SELECTOR: u32 = (WIDGET_TYPE_SELECTOR << 20) | WIDGET_CAP_STEREO;
    pub const PIN_OUT: u32 = PIN_CAP_OUTPUT;
    pub const PIN_IN: u32 = PIN_CAP_INPUT;
    /// Amp caps the fake reports: 74 steps, 0 dB at step 74 (as QEMU).
    pub const AMP_CAPS: u32 = (0x4A << 8) | 0x4A;

    /// Config default for a jack of `device` type, wired to a real jack.
    pub const fn jack(device: u32) -> u32 {
        device << 20
    }

    /// Settings the fake was given, by node (nodes 0 to 15).
    #[derive(Clone, Copy, Debug, Default)]
    pub struct FakeSettings {
        pub stream_id: u32,
        pub format: u32,
        pub pin_control: u32,
        pub out_amp: u32,
        pub in_amp: u32,
        pub select: u32,
        pub power: u32,
    }

    pub struct FakeCodec {
        pub vendor_id: u32,
        pub widgets: &'static [FakeWidget],
        pub commands: u32,
        /// Stop answering after this many commands.
        pub answer_limit: u32,
        pub settings: [FakeSettings; 16],
        /// Commands that changed a setting.
        pub set_commands: u32,
    }

    impl FakeCodec {
        pub fn new(widgets: &'static [FakeWidget]) -> Self {
            Self {
                vendor_id: 0x1AF4_0022,
                widgets,
                commands: 0,
                answer_limit: u32::MAX,
                settings: [FakeSettings::default(); 16],
                set_commands: 0,
            }
        }

        /// The answer this codec gives to `command`.
        pub fn answer(&mut self, command: u32) -> Option<u32> {
            self.commands += 1;
            if self.commands > self.answer_limit {
                return None;
            }
            let node = ((command >> 20) & 0xFF) as u8;
            let widget = self.widgets.iter().find(|w| w.node == node).copied();
            if command & 0x7_0000 != 0x7_0000 {
                // A 4-bit verb with a 16-bit payload.
                let verb = (command >> 16) & 0xF;
                let payload = command & 0xFFFF;
                self.set_commands += 1;
                if let Some(slot) = self.settings.get_mut(node as usize) {
                    match verb {
                        VERB4_SET_STREAM_FORMAT => slot.format = payload,
                        VERB4_SET_AMP_GAIN_MUTE if payload & AMP_SET_OUTPUT != 0 => {
                            slot.out_amp = payload
                        }
                        VERB4_SET_AMP_GAIN_MUTE => slot.in_amp = payload,
                        _ => {}
                    }
                }
                return Some(0);
            }
            let verb = (command >> 8) & 0xFFF;
            let payload = command & 0xFF;
            if verb & 0xF00 == 0x700 {
                self.set_commands += 1;
                if let Some(slot) = self.settings.get_mut(node as usize) {
                    match verb {
                        VERB_SET_CHANNEL_STREAMID => slot.stream_id = payload,
                        VERB_SET_PIN_WIDGET_CONTROL => slot.pin_control = payload,
                        VERB_SET_CONNECT_SELECT => slot.select = payload,
                        VERB_SET_POWER_STATE => slot.power = payload | 0x100,
                        _ => {}
                    }
                }
                return Some(0);
            }
            let connections = widget.map_or(&[][..], |w| w.connections);
            let amp_caps = |w: Option<FakeWidget>, bit: u32| {
                w.map_or(0, |w| if w.caps & bit != 0 { AMP_CAPS } else { 0 })
            };
            Some(match (node, verb, payload) {
                (0, VERB_GET_PARAMETER, PARAM_VENDOR_ID) => self.vendor_id,
                (0, VERB_GET_PARAMETER, PARAM_NODE_COUNT) => (1 << 16) | 1,
                (1, VERB_GET_PARAMETER, PARAM_FUNCTION_GROUP_TYPE) => FUNCTION_GROUP_AUDIO,
                (1, VERB_GET_PARAMETER, PARAM_NODE_COUNT) => {
                    let first = self.widgets.iter().map(|w| w.node).min().unwrap_or(2) as u32;
                    let last = self.widgets.iter().map(|w| w.node).max().unwrap_or(1) as u32;
                    (first << 16) | (last + 1 - first)
                }
                (_, VERB_GET_PARAMETER, PARAM_AUDIO_WIDGET_CAPS) => widget.map_or(0, |w| w.caps),
                (_, VERB_GET_PARAMETER, PARAM_PIN_CAPS) => widget.map_or(0, |w| w.pin_caps),
                (_, VERB_GET_PARAMETER, PARAM_AMP_OUT_CAPS) => amp_caps(widget, WIDGET_CAP_OUT_AMP),
                (_, VERB_GET_PARAMETER, PARAM_AMP_IN_CAPS) => amp_caps(widget, WIDGET_CAP_IN_AMP),
                (_, VERB_GET_PARAMETER, PARAM_CONNECTION_LIST_LENGTH) => connections.len() as u32,
                (_, VERB_GET_CONNECT_LIST, index) => {
                    let mut answer = 0;
                    for slot in 0..4 {
                        if let Some(&n) = connections.get(index as usize + slot) {
                            answer |= (n as u32) << (slot * 8);
                        }
                    }
                    answer
                }
                (_, VERB_GET_CONFIG_DEFAULT, _) => widget.map_or(0, |w| w.config),
                _ => 0,
            })
        }
    }

    impl CodecBus for FakeCodec {
        fn command(&mut self, command: u32) -> Option<u32> {
            self.answer(command)
        }
    }

    /// Like QEMU's "hda-duplex": a line out and a line in.
    pub static DUPLEX: [FakeWidget; 4] = [
        FakeWidget {
            node: 2,
            caps: DAC,
            pin_caps: 0,
            config: 0,
            connections: &[],
        },
        FakeWidget {
            node: 3,
            caps: PIN,
            pin_caps: PIN_OUT,
            config: jack(0x0),
            connections: &[2],
        },
        FakeWidget {
            node: 4,
            caps: ADC,
            pin_caps: 0,
            config: 0,
            connections: &[5],
        },
        FakeWidget {
            node: 5,
            caps: PIN,
            pin_caps: PIN_IN,
            config: jack(0x8),
            connections: &[],
        },
    ];

    /// Like a laptop codec: headphones fed by a mixer, which a DAC feeds.
    pub static MIXED: [FakeWidget; 5] = [
        FakeWidget {
            node: 2,
            caps: DAC,
            pin_caps: 0,
            config: 0,
            connections: &[],
        },
        FakeWidget {
            node: 3,
            caps: DAC,
            pin_caps: 0,
            config: 0,
            connections: &[],
        },
        FakeWidget {
            node: 0x0C,
            caps: MIXER,
            pin_caps: 0,
            config: 0,
            connections: &[0x0B, 3],
        },
        FakeWidget {
            node: 0x0B,
            caps: SELECTOR,
            pin_caps: 0,
            config: 0,
            connections: &[0x0C, 2],
        },
        FakeWidget {
            node: 0x0F,
            caps: PIN,
            pin_caps: PIN_OUT,
            config: jack(0x2),
            connections: &[0x0B, 0x0C],
        },
    ];
}

#[cfg(test)]
mod tests {
    use super::fake::*;
    use super::*;

    #[test]
    fn builds_commands_in_the_spec_layout() {
        assert_eq!(
            command(0, 0, VERB_GET_PARAMETER, PARAM_VENDOR_ID),
            0x000F_0000
        );
        assert_eq!(command(2, 0x1F, VERB_GET_CONFIG_DEFAULT, 0), 0x21FF_1C00);
    }

    #[test]
    fn reads_a_duplex_codec() {
        let mut codec = FakeCodec::new(&DUPLEX);
        let mut list = EndpointList::default();
        let summary = read_codec(&mut codec, 0, &mut list).unwrap();
        assert_eq!(summary.vendor_id, 0x1AF4_0022);
        assert_eq!(summary.audio_groups, 1);
        assert_eq!(summary.converters_out, 1);
        assert_eq!(summary.converters_in, 1);
        assert_eq!(summary.pins, 2);
        assert_eq!(list.count, 2);
        let out = list.items[0];
        assert_eq!(
            (out.node, out.direction, out.kind, out.channels),
            (3, OUTPUT as u8, KIND_SPEAKERS as u8, 2)
        );
        assert_eq!(out.name_str(), "LINE OUT");
        let input = list.items[1];
        assert_eq!(
            (input.node, input.direction, input.kind),
            (5, INPUT as u8, KIND_LINE_IN as u8)
        );
        assert_eq!(input.name_str(), "LINE IN");
    }

    #[test]
    fn names_each_kind_of_jack() {
        let cases = [
            (
                jack(0x1),
                PIN_OUT,
                Some((OUTPUT, KIND_SPEAKERS, "SPEAKERS")),
            ),
            (
                jack(0x2),
                PIN_OUT,
                Some((OUTPUT, KIND_HEADPHONES, "HEADPHONES")),
            ),
            (
                jack(0x5),
                PIN_OUT | PIN_CAP_HDMI,
                Some((OUTPUT, KIND_DISPLAY, "HDMI OR DP")),
            ),
            (
                jack(0x4),
                PIN_OUT,
                Some((OUTPUT, KIND_SPEAKERS, "DIGITAL OUT")),
            ),
            (
                jack(0xA),
                PIN_IN,
                Some((INPUT, KIND_MICROPHONE, "MICROPHONE")),
            ),
            // CD input, modem line, telephone: not listed.
            (jack(0x3), PIN_IN, None),
            (jack(0x6), PIN_IN, None),
            (jack(0x7), PIN_IN, None),
            // Wired to nothing on this board.
            ((0x1 << 30) | jack(0x2), PIN_OUT, None),
            // Says headphones but cannot output.
            (jack(0x2), PIN_IN, None),
        ];
        for (config, pin_caps, expected) in cases {
            let got = classify_pin(config, pin_caps, PIN);
            assert_eq!(
                got,
                expected.map(|(d, k, n)| (d as u8, k as u8, n)),
                "config {config:#x}"
            );
        }
        // No capabilities reported: trust the wiring description.
        assert_eq!(
            classify_pin(jack(0x2), 0, PIN),
            Some((OUTPUT as u8, KIND_HEADPHONES as u8, "HEADPHONES"))
        );
    }

    #[test]
    fn stops_when_the_codec_goes_quiet() {
        let mut codec = FakeCodec::new(&DUPLEX);
        codec.answer_limit = 5;
        let mut list = EndpointList::default();
        assert_eq!(
            read_codec(&mut codec, 0, &mut list),
            Err(CodecError::NoResponse)
        );
    }

    #[test]
    fn keeps_a_fixed_number_of_jacks() {
        static MANY: [FakeWidget; 10] = {
            let mut widgets = [FakeWidget {
                node: 0,
                caps: PIN,
                pin_caps: PIN_OUT,
                config: jack(0x1),
                connections: &[],
            }; 10];
            let mut i = 0;
            while i < 10 {
                widgets[i].node = 2 + i as u8;
                i += 1;
            }
            widgets
        };
        let mut codec = FakeCodec::new(&MANY);
        let mut list = EndpointList::default();
        read_codec(&mut codec, 0, &mut list).unwrap();
        assert_eq!(list.count, MAX_ENDPOINTS);
        assert_eq!(list.dropped, 2);
        assert_eq!(list.count_direction(OUTPUT as u8), MAX_ENDPOINTS as u32);
    }

    #[test]
    fn caps_node_ranges() {
        assert_eq!(node_range((2 << 16) | 200, MAX_WIDGETS), (2, MAX_WIDGETS));
        assert_eq!(node_range((250 << 16) | 20, MAX_WIDGETS), (250, 6));
    }

    #[test]
    fn builds_four_bit_verb_commands() {
        assert_eq!(
            command16(0, 2, VERB4_SET_STREAM_FORMAT, 0x0011),
            0x0022_0011
        );
        assert_eq!(
            command16(1, 3, VERB4_SET_AMP_GAIN_MUTE, 0xB04A),
            0x1033_B04A
        );
    }

    #[test]
    fn finds_a_direct_path_and_opens_and_closes_it() {
        let mut codec = FakeCodec::new(&DUPLEX);
        let path = find_output_path(&mut codec, 0, 3).unwrap().unwrap();
        assert_eq!((path.group, path.converter, path.middle), (1, 2, 0));
        assert_eq!(path.pin_choices, 1);

        open_output(&mut codec, &path, 1, 0x0011).unwrap();
        let dac = codec.settings[2];
        assert_eq!(dac.stream_id, 0x10);
        assert_eq!(dac.format, 0x0011);
        assert_eq!(dac.out_amp, 0xB04A, "unmuted at 0 dB");
        assert_eq!(codec.settings[3].pin_control, PIN_CONTROL_OUT);
        assert_eq!(codec.settings[1].power, 0x100, "group powered on");

        close_output(&mut codec, &path).unwrap();
        assert_eq!(codec.settings[2].stream_id, 0);
        assert_eq!(codec.settings[2].out_amp & AMP_MUTE, AMP_MUTE);
        assert_eq!(codec.settings[3].pin_control, 0);
    }

    #[test]
    fn finds_a_path_through_a_selector() {
        let mut codec = FakeCodec::new(&MIXED);
        let path = find_output_path(&mut codec, 0, 0x0F).unwrap().unwrap();
        assert_eq!(path.middle, 0x0B);
        assert!(path.middle_is_selector);
        assert_eq!((path.middle_select, path.converter), (1, 2));
        assert_eq!((path.pin_select, path.pin_choices), (0, 2));
        open_output(&mut codec, &path, 1, 0x0011).unwrap();
        assert_eq!(codec.settings[0x0B].select, 1, "the DAC's input chosen");
        assert_eq!(codec.settings[0x0F].pin_control, PIN_CONTROL_OUT);
    }

    #[test]
    fn finds_a_path_through_a_mixer() {
        static MIXER_ONLY: [FakeWidget; 3] = [
            FakeWidget {
                node: 3,
                caps: DAC,
                pin_caps: 0,
                config: 0,
                connections: &[],
            },
            FakeWidget {
                node: 4,
                caps: MIXER,
                pin_caps: 0,
                config: 0,
                connections: &[5, 3],
            },
            FakeWidget {
                node: 5,
                caps: PIN,
                pin_caps: PIN_OUT,
                config: jack(0x1),
                connections: &[4],
            },
        ];
        let mut codec = FakeCodec::new(&MIXER_ONLY);
        let path = find_output_path(&mut codec, 0, 5).unwrap().unwrap();
        assert_eq!((path.middle, path.middle_select, path.converter), (4, 1, 3));
        assert!(!path.middle_is_selector);
        open_output(&mut codec, &path, 2, 0x0011).unwrap();
        assert_eq!(codec.settings[3].stream_id, 0x20);
        assert_eq!(codec.settings[4].in_amp, 0x714A, "mixer input 1 unmuted");
    }

    #[test]
    fn no_path_from_an_input_jack() {
        let mut codec = FakeCodec::new(&DUPLEX);
        assert_eq!(find_output_path(&mut codec, 0, 5).unwrap(), None);
        assert_eq!(find_output_path(&mut codec, 0, 0x40).unwrap(), None);
    }

    #[test]
    fn reads_long_and_ranged_connection_lists() {
        struct Lists;
        impl CodecBus for Lists {
            fn command(&mut self, command: u32) -> Option<u32> {
                let node = (command >> 20) & 0xFF;
                let verb = (command >> 8) & 0xFFF;
                let payload = command & 0xFF;
                Some(match (node, verb, payload) {
                    // Short form: 2, then a range up to 5, then 9.
                    (1, VERB_GET_PARAMETER, PARAM_CONNECTION_LIST_LENGTH) => 3,
                    (1, VERB_GET_CONNECT_LIST, 0) => 0x09_85_02,
                    // Long form: 0x10 and 0x11.
                    (2, VERB_GET_PARAMETER, PARAM_CONNECTION_LIST_LENGTH) => 0x80 | 2,
                    (2, VERB_GET_CONNECT_LIST, 0) => 0x0011_0010,
                    _ => 0,
                })
            }
        }
        let mut out = [0u8; MAX_CONNECTIONS];
        let n = read_connections(&mut Lists, 0, 1, &mut out).unwrap();
        assert_eq!(&out[..n], &[2, 3, 4, 5, 9]);
        let n = read_connections(&mut Lists, 0, 2, &mut out).unwrap();
        assert_eq!(&out[..n], &[0x10, 0x11]);
    }
}
