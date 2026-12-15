//! Intel High Definition Audio: reading a codec.
//!
//! A codec is the chip on the other side of the HD Audio link that owns the
//! actual jacks and speakers. It is a small tree of numbered nodes: the root,
//! one or more function groups, and inside the audio function group the
//! widgets (converters, mixers, and "pin complexes", which are the jacks).
//! This module asks a codec about itself through one command at a time and
//! turns its pins into the outputs and inputs the audio menu lists.
//!
//! It only sends "get" commands: nothing about the codec is changed.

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

const FUNCTION_GROUP_AUDIO: u32 = 0x01;
const WIDGET_TYPE_OUTPUT: u32 = 0x0;
const WIDGET_TYPE_INPUT: u32 = 0x1;
const WIDGET_TYPE_PIN: u32 = 0x4;
const WIDGET_CAP_STEREO: u32 = 1 << 0;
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
    }

    /// Widget caps for a stereo output converter (a DAC).
    pub const DAC: u32 = (WIDGET_TYPE_OUTPUT << 20) | WIDGET_CAP_STEREO;
    /// Widget caps for a stereo input converter (an ADC).
    pub const ADC: u32 = (WIDGET_TYPE_INPUT << 20) | WIDGET_CAP_STEREO;
    /// Widget caps for a stereo pin.
    pub const PIN: u32 = (WIDGET_TYPE_PIN << 20) | WIDGET_CAP_STEREO;
    pub const PIN_OUT: u32 = PIN_CAP_OUTPUT;
    pub const PIN_IN: u32 = PIN_CAP_INPUT;

    /// Config default for a jack of `device` type, wired to a real jack.
    pub const fn jack(device: u32) -> u32 {
        device << 20
    }

    pub struct FakeCodec {
        pub vendor_id: u32,
        pub widgets: &'static [FakeWidget],
        pub commands: u32,
        /// Stop answering after this many commands.
        pub answer_limit: u32,
    }

    impl FakeCodec {
        pub fn new(widgets: &'static [FakeWidget]) -> Self {
            Self {
                vendor_id: 0x1AF4_0022,
                widgets,
                commands: 0,
                answer_limit: u32::MAX,
            }
        }

        /// The answer this codec gives to `command`.
        pub fn answer(&mut self, command: u32) -> Option<u32> {
            self.commands += 1;
            if self.commands > self.answer_limit {
                return None;
            }
            let node = ((command >> 20) & 0xFF) as u8;
            let verb = (command >> 8) & 0xFFF;
            let payload = command & 0xFF;
            let widget = self.widgets.iter().find(|w| w.node == node);
            Some(match (node, verb, payload) {
                (0, VERB_GET_PARAMETER, PARAM_VENDOR_ID) => self.vendor_id,
                (0, VERB_GET_PARAMETER, PARAM_NODE_COUNT) => (1 << 16) | 1,
                (1, VERB_GET_PARAMETER, PARAM_FUNCTION_GROUP_TYPE) => FUNCTION_GROUP_AUDIO,
                (1, VERB_GET_PARAMETER, PARAM_NODE_COUNT) => {
                    let first = self.widgets.iter().map(|w| w.node).min().unwrap_or(2) as u32;
                    (first << 16) | self.widgets.len() as u32
                }
                (_, VERB_GET_PARAMETER, PARAM_AUDIO_WIDGET_CAPS) => widget.map_or(0, |w| w.caps),
                (_, VERB_GET_PARAMETER, PARAM_PIN_CAPS) => widget.map_or(0, |w| w.pin_caps),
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
        },
        FakeWidget {
            node: 3,
            caps: PIN,
            pin_caps: PIN_OUT,
            config: jack(0x0),
        },
        FakeWidget {
            node: 4,
            caps: ADC,
            pin_caps: 0,
            config: 0,
        },
        FakeWidget {
            node: 5,
            caps: PIN,
            pin_caps: PIN_IN,
            config: jack(0x8),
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
}
