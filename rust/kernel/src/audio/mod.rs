//! Audio core: the parts of sound that sit between the drivers and the
//! Desktop's audio screens. Design: `docs/architecture/audio.md`.

pub mod engine;
pub mod playback;
pub mod surround;
