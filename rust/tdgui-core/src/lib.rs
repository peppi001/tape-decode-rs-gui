//! tdgui-core: the Rust side of tape-decode-gui. See docs/PLAN.md §3.
//!
//! - [`upstream`]: code copied from the tape-decode CLI crate (D1, D2).
//! - [`source`], [`flacmeta`], [`options`], [`spec`]: inputs (FLAC capture
//!   rules in `flacmeta`) and decoder configuration; [`tuning`]: overrides of
//!   the profile's decoder parameters.
//! - [`session`] (preview) and [`export`] (deterministic decode) produce
//!   [`field::Field`]s.
//! - [`tap`]: one sequential reader shared by the preview sessions of a seek
//!   (spinning disks).
//! - [`hifi`]: HiFi RF captures decoded on the fly (tdgui-hifi).
//! - [`ffi`]: the C ABI (cbindgen → include/tdgui_core.h).
pub mod upstream;

// The copied files refer to each other as `crate::<module>`, as upstream.
pub(crate) use upstream::{cli, decode, fields_match, flac, metadata, profiles, reader, spec_metadata};

pub(crate) mod crosshatch;
pub mod export;
pub mod ffi;
pub mod field;
pub mod flacmeta;
pub mod fir_optimizer;
pub mod hifi;
pub mod largeread;
pub mod options;
pub mod session;
pub mod source;
pub mod spec;
pub mod tap;
pub mod tuning;

#[cfg(test)]
mod tests;
