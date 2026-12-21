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
/// Pin Widget Control: listen to the jack (input enable).
pub const PIN_CONTROL_IN: u32 = 1 << 5;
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
    zero_db(bus, path.codec, path.group, node, parameter)
}

fn zero_db(
    bus: &mut impl CodecBus,
    codec: u8,
    group: u8,
    node: u8,
    parameter: u32,
) -> Result<u32, CodecError> {
    let mut caps = get_parameter(bus, codec, node, parameter)?;
    if caps == 0 {
        caps = get_parameter(bus, codec, group, parameter)?;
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

/// 4-bit verb that reads an amp's gain and mute bit.
pub const VERB4_GET_AMP_GAIN_MUTE: u32 = 0xB;
/// Payload bits for reading an amp: the output amp, left channel.
pub const AMP_GET_OUTPUT: u32 = 1 << 15;
pub const AMP_GET_LEFT: u32 = 1 << 13;
/// The mute bit in an amp's caps and in its gain.
pub const AMP_CAP_MUTE: u32 = 1 << 31;
pub const AMP_GAIN_MUTED: u32 = 1 << 7;

/// The amp the volume slider moves: the first output amp on the way from
/// the converter to the jack. Shared with C inside the start-up report.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct VolumeAmp {
    pub codec: u8,
    pub node: u8,
    /// The step that means 0 dB, and the highest step.
    pub zero_db_step: u8,
    pub steps: u8,
    /// How much one step changes the sound, in quarter decibels.
    pub step_quarter_db: u8,
    /// 1 if the amp has a mute switch.
    pub can_mute: u8,
}

const _: () = assert!(core::mem::size_of::<VolumeAmp>() == 6);

impl VolumeAmp {
    /// Packs the amp into one number, for the audio engine's hook.
    pub const fn pack(self) -> u64 {
        self.codec as u64
            | (self.node as u64) << 8
            | (self.zero_db_step as u64) << 16
            | (self.steps as u64) << 24
            | (self.step_quarter_db as u64) << 32
            | (self.can_mute as u64) << 40
    }

    pub const fn unpack(packed: u64) -> Self {
        Self {
            codec: packed as u8,
            node: (packed >> 8) as u8,
            zero_db_step: (packed >> 16) as u8,
            steps: (packed >> 24) as u8,
            step_quarter_db: (packed >> 32) as u8,
            can_mute: (packed >> 40) as u8,
        }
    }
}

/// Loudness of each volume percent in quarter decibels below full: the
/// engine's curve (percent cubed, `volume_to_gain_q15`) is
/// 60 x log10(percent / 100) dB. Index 0 is unused (0% is silence).
pub const VOLUME_QUARTER_DB: [i16; 101] = [
    0, -480, -408, -365, -336, -312, -293, -277, -263, -251, -240, -230, -221, -213, -205, -198,
    -191, -185, -179, -173, -168, -163, -158, -153, -149, -144, -140, -136, -133, -129, -125, -122,
    -119, -116, -112, -109, -106, -104, -101, -98, -96, -93, -90, -88, -86, -83, -81, -79, -77,
    -74, -72, -70, -68, -66, -64, -62, -60, -59, -57, -55, -53, -52, -50, -48, -47, -45, -43, -42,
    -40, -39, -37, -36, -34, -33, -31, -30, -29, -27, -26, -25, -23, -22, -21, -19, -18, -17, -16,
    -15, -13, -12, -11, -10, -9, -8, -6, -5, -4, -3, -2, -1, 0,
];

/// The output amp that will carry the volume for `path`, if any: the
/// converter's, then the mixer's or selector's, then the jack's.
pub fn volume_amp(
    bus: &mut impl CodecBus,
    path: &OutputPath,
) -> Result<Option<VolumeAmp>, CodecError> {
    let candidates = [
        (path.converter, path.converter_caps),
        (path.middle, path.middle_caps),
        (path.pin, path.pin_caps),
    ];
    for (node, caps) in candidates {
        if node == 0 || caps & WIDGET_CAP_OUT_AMP == 0 {
            continue;
        }
        let mut amp = get_parameter(bus, path.codec, node, PARAM_AMP_OUT_CAPS)?;
        if amp == 0 {
            amp = get_parameter(bus, path.codec, path.group, PARAM_AMP_OUT_CAPS)?;
        }
        let steps = ((amp >> 8) & 0x7F) as u8;
        let can_mute = amp & AMP_CAP_MUTE != 0;
        if steps == 0 && !can_mute {
            continue;
        }
        return Ok(Some(VolumeAmp {
            codec: path.codec,
            node,
            zero_db_step: ((amp & 0x7F) as u8).min(steps),
            steps,
            step_quarter_db: (((amp >> 16) & 0x7F) as u8).saturating_add(1),
            can_mute: u8::from(can_mute),
        }));
    }
    Ok(None)
}

/// The amp step for a volume percent: 100% is 0 dB (never a boost), lower
/// settings follow [`VOLUME_QUARTER_DB`], rounded to the nearest step.
pub fn volume_step(amp: &VolumeAmp, percent: u8) -> u8 {
    if percent == 0 {
        return 0;
    }
    let below = -i32::from(VOLUME_QUARTER_DB[usize::from(percent.min(100))]);
    let size = i32::from(amp.step_quarter_db.max(1));
    let steps_down = (below + size / 2) / size;
    (i32::from(amp.zero_db_step) - steps_down).max(0) as u8
}

/// The amp setting for a volume: gain bits, plus the mute bit when muted
/// (or at 0% on an amp that can mute).
pub fn volume_payload(amp: &VolumeAmp, percent: u8, muted: bool) -> u32 {
    let silent = muted || percent == 0;
    let gain = if silent {
        0
    } else {
        u32::from(volume_step(amp, percent))
    };
    let mute = if silent && amp.can_mute != 0 {
        AMP_MUTE
    } else {
        0
    };
    AMP_SET_OUTPUT | AMP_SET_LEFT | AMP_SET_RIGHT | mute | gain
}

/// Sets the volume amp for both channels.
pub fn set_volume(
    bus: &mut impl CodecBus,
    amp: &VolumeAmp,
    percent: u8,
    muted: bool,
) -> Result<(), CodecError> {
    send(
        bus,
        command16(
            amp.codec,
            amp.node,
            VERB4_SET_AMP_GAIN_MUTE,
            volume_payload(amp, percent, muted),
        ),
    )?;
    Ok(())
}

/// Reads the volume amp's left channel back: gain, with
/// [`AMP_GAIN_MUTED`] set when muted.
pub fn read_volume(bus: &mut impl CodecBus, amp: &VolumeAmp) -> Result<u32, CodecError> {
    Ok(send(
        bus,
        command16(
            amp.codec,
            amp.node,
            VERB4_GET_AMP_GAIN_MUTE,
            AMP_GET_OUTPUT | AMP_GET_LEFT,
        ),
    )? & 0xFF)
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

/// How sound gets from an input jack (a microphone or line in) to an input
/// converter (ADC).
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct InputPath {
    pub codec: u8,
    /// The audio function group that holds the jack.
    pub group: u8,
    pub pin: u8,
    pub pin_caps: u32,
    /// A mixer or selector between the jack and the converter (0: none).
    pub middle: u8,
    pub middle_is_selector: bool,
    /// Which of the middle node's inputs is the jack.
    pub middle_select: u8,
    pub middle_caps: u32,
    pub converter: u8,
    pub converter_caps: u32,
    /// Which of the converter's inputs to use, and whether there was a choice.
    pub converter_select: u8,
    pub converter_choices: u8,
}

/// Finds an input converter that can hear input jack `pin`: straight, or
/// through one mixer or selector. `None` if the jack has no such route.
pub fn find_input_path(
    bus: &mut impl CodecBus,
    codec: u8,
    pin: u8,
) -> Result<Option<InputPath>, CodecError> {
    let (first_group, groups) = node_range(
        get_parameter(bus, codec, 0, PARAM_NODE_COUNT)?,
        MAX_FUNCTION_GROUPS,
    );
    for group in first_group..first_group + groups {
        let (first, count) = node_range(
            get_parameter(bus, codec, group as u8, PARAM_NODE_COUNT)?,
            MAX_WIDGETS,
        );
        if !(first..first + count).contains(&(pin as u32)) {
            continue;
        }
        let pin_caps = get_parameter(bus, codec, pin, PARAM_AUDIO_WIDGET_CAPS)?;
        for node in first..first + count {
            let node = node as u8;
            let caps = get_parameter(bus, codec, node, PARAM_AUDIO_WIDGET_CAPS)?;
            if widget_type(caps) != WIDGET_TYPE_INPUT {
                continue;
            }
            let mut inputs = [0u8; MAX_CONNECTIONS];
            let choices = read_connections(bus, codec, node, &mut inputs)?;
            let path = InputPath {
                codec,
                group: group as u8,
                pin,
                pin_caps,
                converter: node,
                converter_caps: caps,
                converter_choices: choices as u8,
                ..InputPath::default()
            };
            for (index, &hop) in inputs[..choices].iter().enumerate() {
                if hop == pin {
                    return Ok(Some(InputPath {
                        converter_select: index as u8,
                        ..path
                    }));
                }
                let hop_caps = get_parameter(bus, codec, hop, PARAM_AUDIO_WIDGET_CAPS)?;
                let kind = widget_type(hop_caps);
                if kind != WIDGET_TYPE_MIXER && kind != WIDGET_TYPE_SELECTOR {
                    continue;
                }
                let mut middle_inputs = [0u8; MAX_CONNECTIONS];
                let middle_count = read_connections(bus, codec, hop, &mut middle_inputs)?;
                if let Some(middle_select) =
                    middle_inputs[..middle_count].iter().position(|&n| n == pin)
                {
                    return Ok(Some(InputPath {
                        converter_select: index as u8,
                        middle: hop,
                        middle_is_selector: kind == WIDGET_TYPE_SELECTOR,
                        middle_select: middle_select as u8,
                        middle_caps: hop_caps,
                        ..path
                    }));
                }
            }
        }
        return Ok(None);
    }
    Ok(None)
}

/// Sets input amp `index` of `node` to 0 dB, or mutes it.
fn set_in_amp(
    bus: &mut impl CodecBus,
    path: &InputPath,
    node: u8,
    index: u8,
    mute: bool,
) -> Result<(), CodecError> {
    let gain = zero_db(bus, path.codec, path.group, node, PARAM_AMP_IN_CAPS)?;
    let payload = AMP_SET_INPUT
        | AMP_SET_LEFT
        | AMP_SET_RIGHT
        | ((index as u32 & 0xF) << 8)
        | if mute { AMP_MUTE } else { gain };
    send(
        bus,
        command16(path.codec, node, VERB4_SET_AMP_GAIN_MUTE, payload),
    )?;
    Ok(())
}

/// Switches the jack's input on and tells the converter to record into
/// stream `stream_tag` in `format`. Amps are set to 0 dB (no boost).
pub fn open_input(
    bus: &mut impl CodecBus,
    path: &InputPath,
    stream_tag: u8,
    format: u16,
) -> Result<(), CodecError> {
    let c = path.codec;
    for node in [path.group, path.converter, path.middle, path.pin] {
        if node != 0 {
            send(bus, command(c, node, VERB_SET_POWER_STATE, 0))?;
        }
    }
    if path.pin_caps & WIDGET_CAP_IN_AMP != 0 {
        set_in_amp(bus, path, path.pin, 0, false)?;
    }
    send(
        bus,
        command(c, path.pin, VERB_SET_PIN_WIDGET_CONTROL, PIN_CONTROL_IN),
    )?;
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
            set_in_amp(bus, path, path.middle, path.middle_select, false)?;
        }
    }
    if path.converter_choices > 1 {
        send(
            bus,
            command(
                c,
                path.converter,
                VERB_SET_CONNECT_SELECT,
                path.converter_select as u32,
            ),
        )?;
    }
    if path.converter_caps & WIDGET_CAP_IN_AMP != 0 {
        set_in_amp(bus, path, path.converter, path.converter_select, false)?;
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
    Ok(())
}

/// Switches the jack's input off, takes the converter off its stream and
/// mutes it: the microphone is off again.
pub fn close_input(bus: &mut impl CodecBus, path: &InputPath) -> Result<(), CodecError> {
    let c = path.codec;
    send(
        bus,
        command(c, path.converter, VERB_SET_CHANNEL_STREAMID, 0),
    )?;
    if path.converter_caps & WIDGET_CAP_IN_AMP != 0 {
        set_in_amp(bus, path, path.converter, path.converter_select, true)?;
    }
    send(bus, command(c, path.pin, VERB_SET_PIN_WIDGET_CONTROL, 0))?;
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
    /// Widget caps for a stereo input converter (an ADC) with an input amp,
    /// as QEMU's.
    pub const ADC: u32 = (WIDGET_TYPE_INPUT << 20) | WIDGET_CAP_STEREO | WIDGET_CAP_IN_AMP;
    /// Widget caps for a stereo pin.
    pub const PIN: u32 = (WIDGET_TYPE_PIN << 20) | WIDGET_CAP_STEREO;
    /// Widget caps for a stereo mixer with input amps, and a selector.
    pub const MIXER: u32 = (WIDGET_TYPE_MIXER << 20) | WIDGET_CAP_STEREO | WIDGET_CAP_IN_AMP;
    pub const SELECTOR: u32 = (WIDGET_TYPE_SELECTOR << 20) | WIDGET_CAP_STEREO;
    pub const PIN_OUT: u32 = PIN_CAP_OUTPUT;
    pub const PIN_IN: u32 = PIN_CAP_INPUT;
    /// Amp caps the fake reports, as QEMU's: mute switch, 1 dB steps
    /// (step size 3), 74 steps, 0 dB at step 74.
    pub const AMP_CAPS: u32 = AMP_CAP_MUTE | (3 << 16) | (0x4A << 8) | 0x4A;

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
                if verb == VERB4_GET_AMP_GAIN_MUTE {
                    let slot = self
                        .settings
                        .get(node as usize)
                        .copied()
                        .unwrap_or_default();
                    return Some(slot.out_amp & 0xFF);
                }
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
    fn volume_curve_matches_the_engine() {
        for percent in 1..=100u32 {
            let expected = 240.0 * libm_log10(percent as f64 / 100.0);
            let got = VOLUME_QUARTER_DB[percent as usize] as f64;
            assert!(
                (got - expected).abs() <= 0.5,
                "{percent}%: {got} vs {expected}"
            );
        }
    }

    fn libm_log10(x: f64) -> f64 {
        extern crate std;
        x.log10()
    }

    #[test]
    fn volume_steps_follow_the_curve_and_never_boost() {
        let amp = VolumeAmp {
            codec: 0,
            node: 2,
            zero_db_step: 0x4A,
            steps: 0x4A,
            step_quarter_db: 4,
            can_mute: 1,
        };
        assert_eq!(volume_step(&amp, 100), 74);
        // 50% is 18 dB down: 18 steps of 1 dB.
        assert_eq!(volume_step(&amp, 50), 56);
        assert_eq!(volume_step(&amp, 10), 14);
        assert_eq!(volume_step(&amp, 1), 0);
        assert_eq!(volume_step(&amp, 0), 0);
        let mut previous = 0;
        for percent in 1..=100 {
            let step = volume_step(&amp, percent);
            assert!(step >= previous && step <= amp.zero_db_step);
            previous = step;
        }
        assert_eq!(volume_payload(&amp, 50, false), 0xB000 | 56);
        assert_eq!(volume_payload(&amp, 50, true), 0xB000 | 0x80);
        assert_eq!(volume_payload(&amp, 0, false), 0xB000 | 0x80);
        // An amp with no mute switch goes to its lowest step instead.
        let quiet = VolumeAmp { can_mute: 0, ..amp };
        assert_eq!(volume_payload(&quiet, 50, true), 0xB000);
        // An amp whose 0 dB is below the top never goes above 0 dB.
        let boost = VolumeAmp {
            zero_db_step: 40,
            steps: 127,
            step_quarter_db: 2,
            ..amp
        };
        assert_eq!(volume_step(&boost, 100), 40);
        assert_eq!(volume_step(&boost, 50), 4);
    }

    #[test]
    fn finds_the_volume_amp_and_sets_it() {
        let mut codec = FakeCodec::new(&DUPLEX);
        let path = find_output_path(&mut codec, 0, 3).unwrap().unwrap();
        let amp = volume_amp(&mut codec, &path).unwrap().unwrap();
        assert_eq!(
            amp,
            VolumeAmp {
                codec: 0,
                node: 2,
                zero_db_step: 0x4A,
                steps: 0x4A,
                step_quarter_db: 4,
                can_mute: 1,
            }
        );
        assert_eq!(VolumeAmp::unpack(amp.pack()), amp);
        set_volume(&mut codec, &amp, 50, false).unwrap();
        assert_eq!(codec.settings[2].out_amp, 0xB000 | 56);
        assert_eq!(read_volume(&mut codec, &amp).unwrap(), 56);
        set_volume(&mut codec, &amp, 50, true).unwrap();
        assert_eq!(read_volume(&mut codec, &amp).unwrap(), AMP_GAIN_MUTED);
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
    fn opens_the_line_in_and_switches_it_off_again() {
        let mut codec = FakeCodec::new(&DUPLEX);
        let path = find_input_path(&mut codec, 0, 5).unwrap().unwrap();
        assert_eq!((path.group, path.converter, path.middle), (1, 4, 0));
        assert_eq!((path.converter_select, path.converter_choices), (0, 1));

        open_input(&mut codec, &path, 1, 0x0011).unwrap();
        let adc = codec.settings[4];
        assert_eq!(adc.stream_id, 0x10);
        assert_eq!(adc.format, 0x0011);
        assert_eq!(adc.in_amp, 0x704A, "input 0 unmuted at 0 dB");
        assert_eq!(codec.settings[5].pin_control, PIN_CONTROL_IN);
        assert_eq!(codec.settings[5].pin_control & PIN_CONTROL_OUT, 0);

        close_input(&mut codec, &path).unwrap();
        assert_eq!(codec.settings[4].stream_id, 0);
        assert_eq!(codec.settings[4].in_amp & AMP_MUTE, AMP_MUTE);
        assert_eq!(codec.settings[5].pin_control, 0, "microphone off");
        // Nothing playback uses was touched.
        assert_eq!(codec.settings[2].stream_id, 0);
        assert_eq!(codec.settings[3].pin_control, 0);
    }

    #[test]
    fn finds_a_microphone_behind_a_selector() {
        // Like a laptop codec: one ADC behind a selector that picks the
        // line in or the microphone; the microphone has a boost amp.
        static LAPTOP_INPUTS: [FakeWidget; 4] = [
            FakeWidget {
                node: 8,
                caps: ADC,
                pin_caps: 0,
                config: 0,
                connections: &[9],
            },
            FakeWidget {
                node: 9,
                caps: SELECTOR,
                pin_caps: 0,
                config: 0,
                connections: &[10, 11],
            },
            FakeWidget {
                node: 10,
                caps: PIN,
                pin_caps: PIN_IN,
                config: jack(0x8),
                connections: &[],
            },
            FakeWidget {
                node: 11,
                caps: PIN | WIDGET_CAP_IN_AMP,
                pin_caps: PIN_IN,
                config: jack(0xA),
                connections: &[],
            },
        ];
        let mut codec = FakeCodec::new(&LAPTOP_INPUTS);
        let path = find_input_path(&mut codec, 0, 11).unwrap().unwrap();
        assert_eq!((path.converter, path.middle), (8, 9));
        assert!(path.middle_is_selector);
        assert_eq!(path.middle_select, 1);
        open_input(&mut codec, &path, 2, 0x0011).unwrap();
        assert_eq!(codec.settings[9].select, 1, "the microphone chosen");
        assert_eq!(codec.settings[11].in_amp, 0x704A, "boost at 0 dB");
        assert_eq!(codec.settings[11].pin_control, PIN_CONTROL_IN);
        assert_eq!(codec.settings[8].stream_id, 0x20);
        assert_eq!(codec.settings[10].pin_control, 0, "line in left alone");
    }

    #[test]
    fn output_jacks_and_unknown_pins_have_no_input_path() {
        let mut codec = FakeCodec::new(&DUPLEX);
        assert_eq!(find_input_path(&mut codec, 0, 3), Ok(None));
        assert_eq!(find_input_path(&mut codec, 0, 0x40), Ok(None));
        let mut dead = FakeCodec::new(&DUPLEX);
        dead.answer_limit = 3;
        assert_eq!(
            find_input_path(&mut dead, 0, 5),
            Err(CodecError::NoResponse)
        );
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
