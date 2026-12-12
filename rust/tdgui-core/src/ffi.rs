//! C ABI consumed by the Qt application (plan §3.3). cbindgen turns this file
//! into `include/tdgui_core.h`.
//!
//! Conventions:
//! - Handles (`td_source`, `td_spec`, `td_session`, `td_export`, `td_field`,
//!   `td_cancel`) are opaque, created by a `*_new`/`*_open` function and released
//!   with the matching `*_free` (NULL is accepted and ignored).
//! - Functions that can fail take `char **err_out` (may be NULL). On failure
//!   they store a heap string describing the error there; release it with
//!   `td_string_free`. On success `*err_out` is left untouched.
//! - Every other `char *` returned is also heap-allocated, NUL-terminated UTF-8
//!   and released with `td_string_free`.
//! - Paths are UTF-8. RF positions and lengths are in RF samples of the source.
//! - No Rust panic unwinds into C: a panic is reported as an error.
//! - Thread safety: `td_source` and `td_spec` are immutable after creation and
//!   may be shared by any number of threads (they must outlive every session
//!   and export opened from them). A `td_session`, `td_export` or `td_field` is
//!   used by one thread at a time (it may move between threads). `td_cancel`
//!   may be triggered from any thread while another uses it.
#![allow(non_camel_case_types, clippy::missing_safety_doc)]

use std::ffi::{c_char, c_int, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use anyhow::{anyhow, bail, Context as _, Result};
use tape_decode::DecoderMetadata;

use crate::export::{Export, ExportParams};
use crate::field::Field;
use crate::options::DecodeArgs;
use crate::profiles::profile_names;
use crate::session::Session;
use crate::source::{guess_format, InputFormat, SourceDesc};
use crate::spec::{load_profile_arg, Spec, VideoInfo};
use crate::tap::InputTap;

// --- Types -------------------------------------------------------------------

/// RF input sample format (the CLI's `--input-format`).
/// cbindgen:prefix-with-name=false
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum td_input_format {
    /// Unsigned 8-bit samples.
    TD_FORMAT_U8 = 0,
    /// Signed 8-bit samples.
    TD_FORMAT_S8 = 1,
    /// Signed little-endian 16-bit samples.
    TD_FORMAT_S16LE = 2,
    /// Unsigned little-endian 16-bit samples.
    TD_FORMAT_U16LE = 3,
    /// Little-endian 32-bit float samples.
    TD_FORMAT_F32LE = 4,
    /// Mono FLAC (MISRC scaled headers supported).
    TD_FORMAT_FLAC = 5,
}

impl From<td_input_format> for InputFormat {
    fn from(value: td_input_format) -> Self {
        match value {
            td_input_format::TD_FORMAT_U8 => InputFormat::U8,
            td_input_format::TD_FORMAT_S8 => InputFormat::S8,
            td_input_format::TD_FORMAT_S16LE => InputFormat::S16Le,
            td_input_format::TD_FORMAT_U16LE => InputFormat::U16Le,
            td_input_format::TD_FORMAT_F32LE => InputFormat::F32Le,
            td_input_format::TD_FORMAT_FLAC => InputFormat::Flac,
        }
    }
}

impl From<InputFormat> for td_input_format {
    fn from(value: InputFormat) -> Self {
        match value {
            InputFormat::U8 => td_input_format::TD_FORMAT_U8,
            InputFormat::S8 => td_input_format::TD_FORMAT_S8,
            InputFormat::S16Le => td_input_format::TD_FORMAT_S16LE,
            InputFormat::U16Le => td_input_format::TD_FORMAT_U16LE,
            InputFormat::F32Le => td_input_format::TD_FORMAT_F32LE,
            InputFormat::Flac => td_input_format::TD_FORMAT_FLAC,
        }
    }
}

/// An RF capture: path, format, rate and length. Immutable; shareable.
pub struct td_source(SourceDesc);

/// A resolved decoder configuration (profile + options + source rate).
/// Immutable; shareable.
pub struct td_spec(Spec);

/// A preview decode session (one serial decoder).
pub struct td_session(Session);

/// A deterministic export decode (serial or multithreaded stitch).
pub struct td_export(Export);

/// One decoded field: luma, chroma and metadata. Owned by the caller.
pub struct td_field(Field);

/// A cancellation flag shared between threads.
pub struct td_cancel(Arc<AtomicBool>, Mutex<String>);

/// An input tap: one sequential reader of a source shared by several preview
/// sessions (see `td_tap_new`). Thread-safe.
pub struct td_tap(InputTap);

/// A HiFi RF capture decoded on the fly (see `td_hifi_open`).
pub struct td_hifi(tdgui_hifi::HifiStream);

/// TBC output parameters of a spec: the `videoParameters` the CLI writes plus
/// facts the GUI needs. Levels are 16-bit output codes.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct td_video_params {
    /// `videoParameters.system` as the CLI writes it: "PAL", "NTSC" or "PAL-M"
    /// (NUL-terminated).
    pub system: [c_char; 16],
    /// The profile's video colour system: "PAL", "NTSC", "SECAM" or
    /// "MONOCHROME" (NUL-terminated). Selects the chroma decoder family;
    /// composite formats carry colour in the luma and report has_chroma false.
    pub color_system: [c_char; 16],
    /// Output samples per line.
    pub field_width: u32,
    /// Output lines per field.
    pub field_height: u32,
    /// TBC output sample rate in Hz (4fsc for PAL/NTSC).
    pub sample_rate: f64,
    pub black_16b_ire: f64,
    pub white_16b_ire: f64,
    pub blanking_16b_ire: f64,
    pub colour_burst_start: i64,
    pub colour_burst_end: i64,
    pub active_video_start: i64,
    pub active_video_end: i64,
    /// RF sample rate of the source in Hz.
    pub rf_sample_rate: f64,
    /// Fields per second (50, 59.94...).
    pub field_rate: f64,
    /// Nominal RF samples per field (what the multithreaded decode uses).
    pub rf_samples_per_field: u64,
    /// 525-line system.
    pub is_525: bool,
    /// Fields carry a separate chroma plane (colour-under, chroma not skipped).
    pub has_chroma: bool,
    /// ME-SECAM-style chroma whose carrier phase continues across fields.
    pub chroma_phase_continuous: bool,
}

/// Per-field metadata (the `.tbc.json` field entry), from `td_field_info`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct td_field_meta {
    /// RF sample at which the field starts (`fileLoc`).
    pub file_loc: u64,
    /// 1-based position in the session/export output (`seqNo`).
    pub seq_no: u64,
    pub is_first_field: bool,
    pub detected_first_field: bool,
    pub is_duplicate_field: bool,
    /// Sync confidence, 0..100.
    pub sync_conf: i64,
    /// `fieldPhaseID`.
    pub field_phase_id: i64,
    /// -1: colour killer active for the whole field; 0: colour for the whole
    /// field; n: colour from field line n on.
    pub burst_start_line: i64,
    /// `decodeFaults` bit set; 0 when the field has none.
    pub decode_faults: i64,
    /// VITS black PSNR in dB, NaN when not measured.
    pub b_psnr: f64,
    /// VITS white SNR in dB, NaN when not measured.
    pub w_snr: f64,
    /// `diskLoc`.
    pub disk_loc: f64,
    /// Number of dropout runs (see `td_field_dropouts`).
    pub dropout_count: usize,
}

// --- Helpers -----------------------------------------------------------------

fn set_error(err_out: *mut *mut c_char, error: &anyhow::Error) {
    if err_out.is_null() {
        return;
    }
    let text = format!("{error:#}").replace('\0', " ");
    let text = CString::new(text).unwrap_or_default();
    unsafe { *err_out = text.into_raw() };
}

fn panic_text(payload: &(dyn std::any::Any + Send)) -> String {
    payload
        .downcast_ref::<&str>()
        .map(|s| s.to_string())
        .or_else(|| payload.downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "non-string panic payload".into())
}

/// Run `f`, turning an error or a panic into `fallback` plus `*err_out`.
fn guard<T>(err_out: *mut *mut c_char, fallback: T, f: impl FnOnce() -> Result<T>) -> T {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(Ok(value)) => value,
        Ok(Err(error)) => {
            set_error(err_out, &error);
            fallback
        }
        Err(payload) => {
            set_error(err_out, &anyhow!("internal error (panic): {}", panic_text(&*payload)));
            fallback
        }
    }
}

/// Run `f` where no error can be reported; a panic yields `fallback`.
fn guard_quiet<T>(fallback: T, f: impl FnOnce() -> T) -> T {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or(fallback)
}

fn string_out(text: String) -> *mut c_char {
    CString::new(text.replace('\0', " "))
        .unwrap_or_default()
        .into_raw()
}

unsafe fn str_arg<'a>(ptr: *const c_char, what: &str) -> Result<&'a str> {
    if ptr.is_null() {
        bail!("{what} is NULL");
    }
    CStr::from_ptr(ptr)
        .to_str()
        .with_context(|| format!("{what} is not valid UTF-8"))
}

unsafe fn opt_str_arg<'a>(ptr: *const c_char, what: &str) -> Result<Option<&'a str>> {
    if ptr.is_null() {
        Ok(None)
    } else {
        str_arg(ptr, what).map(Some)
    }
}

unsafe fn handle<'a, T>(ptr: *const T, what: &str) -> Result<&'a T> {
    ptr.as_ref().with_context(|| format!("{what} is NULL"))
}

unsafe fn handle_mut<'a, T>(ptr: *mut T, what: &str) -> Result<&'a mut T> {
    ptr.as_mut().with_context(|| format!("{what} is NULL"))
}

fn cancel_flag<'a>(cancel: *const td_cancel) -> Option<&'a AtomicBool> {
    unsafe { cancel.as_ref() }.map(|c| &*c.0)
}

fn fixed_str(text: &str) -> [c_char; 16] {
    let mut out = [0 as c_char; 16];
    for (dst, &byte) in out.iter_mut().zip(text.as_bytes().iter().take(15)) {
        *dst = byte as c_char;
    }
    out
}

fn video_params(info: &VideoInfo, metadata: &DecoderMetadata) -> td_video_params {
    td_video_params {
        system: fixed_str(metadata.system),
        color_system: fixed_str(info.color_system),
        field_width: metadata.field_width as u32,
        field_height: metadata.field_height as u32,
        sample_rate: metadata.sample_rate,
        black_16b_ire: metadata.black_16b_ire,
        white_16b_ire: metadata.white_16b_ire,
        blanking_16b_ire: metadata.blanking_16b_ire,
        colour_burst_start: metadata.colour_burst_start,
        colour_burst_end: metadata.colour_burst_end,
        active_video_start: metadata.active_video_start,
        active_video_end: metadata.active_video_end,
        rf_sample_rate: info.rf_hz,
        field_rate: info.field_rate,
        rf_samples_per_field: info.rf_samples_per_field,
        is_525: info.is_525,
        has_chroma: info.has_chroma,
        chroma_phase_continuous: info.chroma_phase_continuous,
    }
}

fn hand_out_fields(fields: Vec<Field>, out: *mut *mut td_field) -> c_int {
    let count = fields.len();
    for (i, field) in fields.into_iter().enumerate() {
        unsafe { *out.add(i) = Box::into_raw(Box::new(td_field(field))) };
    }
    count as c_int
}

// --- General -----------------------------------------------------------------

/// NUL-terminated version string of tdgui-core (static storage; do not free).
#[no_mangle]
pub extern "C" fn td_core_version() -> *const c_char {
    concat!(env!("CARGO_PKG_VERSION"), "\0").as_ptr() as *const c_char
}

/// Release a string returned by this library (error messages included).
/// NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_string_free(s: *mut c_char) {
    if !s.is_null() {
        guard_quiet((), || drop(CString::from_raw(s)));
    }
}

// --- Sources -----------------------------------------------------------------

/// Guess the input format and RF rate from the file name alone (MISRC/cxadc
/// conventions: extensions `.flac` `.u8` `.s8` `.s16` `.u16` `.f32`, rate tokens
/// such as `_40msps`, `28.6msps`, `40mhz`; FLAC and MISRC-GUI names (`rfA_`,
/// `_12-bit`, `misrc`) default to 40 MHz). Returns true when the format was recognised and stores
/// it in `*fmt` (if not NULL). `*rf_hz` (if not NULL) receives the rate in Hz,
/// or 0 when the name states none. The file is not opened.
#[no_mangle]
pub unsafe extern "C" fn td_format_guess(
    path: *const c_char,
    fmt: *mut td_input_format,
    rf_hz: *mut f64,
) -> bool {
    guard_quiet(false, || {
        let Ok(path) = str_arg(path, "path") else {
            return false;
        };
        let (format, rate) = guess_format(Path::new(path));
        if let Some(rf_hz) = rf_hz.as_mut() {
            *rf_hz = rate.unwrap_or(0.0);
        }
        match format {
            Some(format) => {
                if let Some(fmt) = fmt.as_mut() {
                    *fmt = format.into();
                }
                true
            }
            None => false,
        }
    })
}

/// What a FLAC capture states about itself (`td_flac_probe`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct td_flac_info {
    /// STREAMINFO sample rate in Hz (MISRC-GUI: the RF rate / 1000).
    pub header_rate: u32,
    /// STREAMINFO total samples (0 = unknown; MISRC-GUI finalized: real / 1000).
    pub header_total: u64,
    pub bits_per_sample: u32,
    pub channels: u32,
    /// Samples in the stream (end of the last frame).
    pub stream_total: u64,
    /// The RF rate the file states: MISRC-GUI's `RF_SAMPLE_RATE` tag, else the
    /// header rate × 1000 when that is an RF rate; 0 if neither.
    pub stated_rf_hz: f64,
    /// MISRC-GUI's `RF_*` Vorbis tags are present.
    pub has_misrc_tags: bool,
    /// After a successful check: the header rate is the RF rate / 1000
    /// (MISRC-GUI's kHz convention; false: the RF rate itself, or neither).
    pub misrc: bool,
    /// After a successful check: the RF length in samples.
    pub len_samples: u64,
}

/// Read a FLAC capture's STREAMINFO, MISRC-GUI tags and real sample count
/// into `*info` and check it for an RF rate of `rf_hz` (0 = the rate the file
/// states) the way `td_source_open` does. Returns 1 when the file opens
/// (`*err_out`: what its header or tags state that does not match, one
/// warning per line, or null), 0 when it was read but cannot be decoded
/// (`*info` filled, the reason in `*err_out`), -1 when it could not be read as
/// FLAC (`*err_out`).
#[no_mangle]
pub unsafe extern "C" fn td_flac_probe(
    path: *const c_char,
    rf_hz: f64,
    info: *mut td_flac_info,
    err_out: *mut *mut c_char,
) -> c_int {
    let read = guard(err_out, None, || {
        let path = str_arg(path, "path")?;
        Ok(Some(crate::flacmeta::read_flac_info(Path::new(path))?))
    });
    let Some(meta) = read else { return -1 };
    let mut out = td_flac_info {
        header_rate: meta.sample_rate,
        header_total: meta.header_total,
        bits_per_sample: meta.bits_per_sample,
        channels: meta.channels,
        stream_total: meta.stream_total,
        stated_rf_hz: meta.stated_rf_hz(),
        has_misrc_tags: meta.tags.rf_total_samples.is_some() || meta.tags.rf_sample_rate.is_some(),
        ..Default::default()
    };
    let rate = if rf_hz > 0.0 { rf_hz } else { out.stated_rf_hz };
    let result = guard(err_out, 0, || {
        let r = meta.resolve(rate)?;
        out.len_samples = r.len;
        out.misrc = matches!(r.kind, crate::flacmeta::FlacKind::Misrc { .. });
        if !r.warnings.is_empty() && !err_out.is_null() {
            *err_out = string_out(r.warnings.join("\n"));
        }
        Ok(1)
    });
    if let Some(info) = info.as_mut() {
        *info = out;
    }
    result
}

/// Open an RF capture descriptor. `rf_hz` is the RF sample rate in Hz (2 MHz to
/// 1 GHz). The file is checked (a FLAC must decode; what its header or tags
/// state that does not match is in `td_source_warnings`) but no reader is
/// kept open: every session/export opens its own. Free with `td_source_free`.
#[no_mangle]
pub unsafe extern "C" fn td_source_open(
    path: *const c_char,
    fmt: td_input_format,
    rf_hz: f64,
    err_out: *mut *mut c_char,
) -> *mut td_source {
    guard(err_out, std::ptr::null_mut(), || {
        let path = str_arg(path, "path")?;
        let source = SourceDesc::open(Path::new(path), fmt.into(), rf_hz)?;
        Ok(Box::into_raw(Box::new(td_source(source))))
    })
}

/// Length of the capture in RF samples. Raw formats: file size / sample width.
/// FLAC: the real sample count of the stream (whatever the header states; see
/// `td_flac_probe`).
#[no_mangle]
pub unsafe extern "C" fn td_source_len_samples(source: *const td_source) -> u64 {
    guard_quiet(0, || source.as_ref().map_or(0, |s| s.0.len_samples))
}

/// What the file states that does not match it (a FLAC's header or tags),
/// one warning per line; null when nothing. Free with `td_string_free`.
#[no_mangle]
pub unsafe extern "C" fn td_source_warnings(source: *const td_source) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || match source.as_ref() {
        Some(s) if !s.0.warnings.is_empty() => string_out(s.0.warnings.join("\n")),
        _ => std::ptr::null_mut(),
    })
}

/// RF sample rate of the source in Hz.
#[no_mangle]
pub unsafe extern "C" fn td_source_rf_hz(source: *const td_source) -> f64 {
    guard_quiet(0.0, || source.as_ref().map_or(0.0, |s| s.0.rf_hz))
}

/// Release a source. Every spec, session and export using it must be freed first.
#[no_mangle]
pub unsafe extern "C" fn td_source_free(source: *mut td_source) {
    if !source.is_null() {
        guard_quiet((), || drop(Box::from_raw(source)));
    }
}

// --- Profiles and specs ------------------------------------------------------

/// JSON array of the embedded profile names, sorted (e.g. `["405_BETAMAX",...]`).
#[no_mangle]
pub extern "C" fn td_profile_names() -> *mut c_char {
    guard(std::ptr::null_mut(), std::ptr::null_mut(), || {
        Ok(string_out(serde_json::to_string(&profile_names()?)?))
    })
}

/// The decoder options JSON object (every key of resources/decoder-options.json)
/// with the CLI defaults, and the profile-derived defaults resolved for
/// `profile` (a profile name or a profile JSON file path): `cafc`,
/// `fallback_vsync`, `field_order_action`, `fm_audio_notch`,
/// `disable_burst_hsync` and the profile tuning keys (src/tuning.rs). NULL on
/// error.
#[no_mangle]
pub unsafe extern "C" fn td_profile_defaults_json(
    profile: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let profile_arg = profile;
        let profile = load_profile_arg(str_arg(profile, "profile")?)?;
        let options = &profile.decode_options;
        let args = DecodeArgs {
            cafc: Some(options.cafc),
            fallback_vsync: Some(options.fallback_vsync),
            fm_audio_notch: Some(options.fm_audio_notch),
            disable_burst_hsync: !options.burst_hsync,
            ..DecodeArgs::default()
        };
        let mut value = serde_json::to_value(&args)?;
        value["field_order_action"] = serde_json::Value::String(
            match options.field_order_action {
                tape_decode::FieldOrderAction::Detect => "detect",
                tape_decode::FieldOrderAction::Duplicate => "duplicate",
                tape_decode::FieldOrderAction::Drop => "drop",
                tape_decode::FieldOrderAction::None => "none",
            }
            .into(),
        );
        // The profile tuning options: the profile's decoder parameters.
        let profile_json = crate::spec::load_profile_json(str_arg(profile_arg, "profile")?)?;
        for (key, v) in crate::tuning::profile_values(&profile_json) {
            value[key] = v;
        }
        // Not a decoder option: the profile's FM (HiFi) audio carriers in MHz,
        // offered by the GUI as RF notch frequencies.
        if let Some(ch) = &profile.decoder_params.fm_audio_channels {
            value["fm_audio_carriers_mhz"] =
                serde_json::json!([ch.channel_0_freq / 1e6, ch.channel_1_freq / 1e6]);
        }
        Ok(string_out(value.to_string()))
    })
}

/// Build a decoder spec. `profile_name_or_path`: an embedded profile name or a
/// path to a profile JSON file. `options_json`: a JSON object of decoder options
/// (keys as in resources/decoder-options.json; missing keys take the CLI
/// defaults; unknown keys are an error); NULL or "" for all defaults. The RF
/// rate comes from `source` (the `input_format`/`frequency` options are
/// ignored). Construction validates everything (≈0.1 s). Free with
/// `td_spec_free`.
#[no_mangle]
pub unsafe extern "C" fn td_spec_new(
    source: *const td_source,
    profile_name_or_path: *const c_char,
    options_json: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut td_spec {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let profile = str_arg(profile_name_or_path, "profile")?;
        let options = opt_str_arg(options_json, "options_json")?;
        let spec = Spec::new(&source.0, profile, options)?;
        Ok(Box::into_raw(Box::new(td_spec(spec))))
    })
}

/// Return the flattened tape profile, including decoder tuning overrides.
#[no_mangle]
pub unsafe extern "C" fn td_resolved_profile_json(profile: *const c_char, options: *const c_char, err_out: *mut *mut c_char) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let p = crate::fir_optimizer::resolved_profile(str_arg(profile, "profile")?, str_arg(options, "options")?)?;
        Ok(string_out(serde_json::to_string_pretty(&p)?))
    })
}

/// Search native decoded fields using the alpha.5 quality gates. Caller owns the returned JSON.
#[no_mangle]
pub unsafe extern "C" fn td_fir_optimize(source: *const td_source, profile: *const c_char, options: *const c_char,
    center: u64, seconds: f64, cancel: *const td_cancel, err_out: *mut *mut c_char) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let local = AtomicBool::new(false);
        let result = crate::fir_optimizer::optimize(&source.0, str_arg(profile, "profile")?, str_arg(options, "options")?,
            center, seconds, cancel_flag(cancel).unwrap_or(&local), |status| {
                if let Some(c) = cancel.as_ref() {
                    *c.1.lock().unwrap_or_else(|e|e.into_inner()) = status.to_string();
                }
            })?;
        Ok(string_out(result.to_string()))
    })
}

/// Snapshot of the current FIR search progress. Poll from the UI thread.
#[no_mangle]
pub unsafe extern "C" fn td_fir_progress(cancel: *const td_cancel) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || {
        let Some(c)=cancel.as_ref() else { return std::ptr::null_mut(); };
        string_out(c.1.lock().unwrap_or_else(|e|e.into_inner()).clone())
    })
}

/// Generate a bounded FIR correction from the supplied seed options.
#[no_mangle]
pub unsafe extern "C" fn td_fir_adjust(source: *const td_source, profile: *const c_char, options: *const c_char,
    delay: f64, even: f64, odd: f64, remove: bool, err_out: *mut *mut c_char) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let result=crate::fir_optimizer::manual_adjust(&source.0, str_arg(profile,"profile")?, str_arg(options,"options")?,
            delay,even,odd,remove)?;
        Ok(string_out(result.to_string()))
    })
}

/// Release a spec. Sessions and exports opened with it must be freed first.
#[no_mangle]
pub unsafe extern "C" fn td_spec_free(spec: *mut td_spec) {
    if !spec.is_null() {
        guard_quiet((), || drop(Box::from_raw(spec)));
    }
}

/// The TBC video parameters the decode will report (identical to what the
/// CLI writes as `videoParameters`), available right after construction.
/// A zeroed struct for a NULL spec.
#[no_mangle]
pub unsafe extern "C" fn td_spec_video_params(spec: *const td_spec) -> td_video_params {
    let zero = td_video_params {
        system: [0; 16],
        color_system: [0; 16],
        field_width: 0,
        field_height: 0,
        sample_rate: 0.0,
        black_16b_ire: 0.0,
        white_16b_ire: 0.0,
        blanking_16b_ire: 0.0,
        colour_burst_start: 0,
        colour_burst_end: 0,
        active_video_start: 0,
        active_video_end: 0,
        rf_sample_rate: 0.0,
        field_rate: 0.0,
        rf_samples_per_field: 0,
        is_525: false,
        has_chroma: false,
        chroma_phase_continuous: false,
    };
    guard_quiet(zero, || match spec.as_ref() {
        Some(spec) => video_params(&spec.0.info, &spec.0.info.metadata),
        None => zero,
    })
}

/// A complete `.tbc.json` document: `{"fields":<fields_json_array>,
/// "pcmAudioParameters":{...},"videoParameters":{...}}` plus a newline, with the
/// parameter objects exactly as the CLI writes them and
/// `numberOfSequentialFields` = the array length. `fields_json_array` is a JSON
/// array of `td_field_info_json` strings joined with "," inside "[...]"; it is
/// spliced verbatim, so the document is byte-identical to the CLI's for the
/// same fields. NULL on error.
#[no_mangle]
pub unsafe extern "C" fn td_tbc_json(
    spec: *const td_spec,
    fields_json_array: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut c_char {
    guard(err_out, std::ptr::null_mut(), || {
        let spec = handle(spec, "spec")?;
        let fields = str_arg(fields_json_array, "fields_json_array")?;
        Ok(string_out(spec.0.tbc_json(fields)?))
    })
}

// --- Cancellation ------------------------------------------------------------

/// A new, untriggered cancellation flag. Free with `td_cancel_free` once no
/// call uses it any more.
#[no_mangle]
pub extern "C" fn td_cancel_new() -> *mut td_cancel {
    Box::into_raw(Box::new(td_cancel(Arc::new(AtomicBool::new(false)), Mutex::new(String::new()))))
}

/// Trigger the flag (any thread). Calls observing it return early.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_trigger(cancel: *const td_cancel) {
    if let Some(cancel) = cancel.as_ref() {
        cancel.0.store(true, Ordering::SeqCst);
    }
}

/// Clear the flag so it can be reused.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_reset(cancel: *const td_cancel) {
    if let Some(cancel) = cancel.as_ref() {
        cancel.0.store(false, Ordering::SeqCst);
    }
}

/// Whether the flag is triggered.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_is_triggered(cancel: *const td_cancel) -> bool {
    cancel.as_ref().is_some_and(|c| c.0.load(Ordering::SeqCst))
}

/// Release a flag. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_cancel_free(cancel: *mut td_cancel) {
    if !cancel.is_null() {
        guard_quiet((), || drop(Box::from_raw(cancel)));
    }
}

// --- Preview sessions --------------------------------------------------------

/// Open a preview session: a fresh serial decoder starting at RF sample
/// `start_sample`, exactly like `tape-decode decode --offset start_sample`
/// (it opens its own reader and seeks; FLAC seeks via the seek table). No
/// decoding happens here, except with `secam_servo_passes` 2 on ME-SECAM, where
/// the first session of a spec runs the calibration decode (~60 fields) once.
/// Free with `td_session_free`.
#[no_mangle]
pub unsafe extern "C" fn td_session_open(
    source: *const td_source,
    spec: *const td_spec,
    start_sample: u64,
    err_out: *mut *mut c_char,
) -> *mut td_session {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let spec = handle(spec, "spec")?;
        check_same_rate(source, spec)?;
        let session = Session::open(&source.0, &spec.0, start_sample, None)?;
        Ok(Box::into_raw(Box::new(td_session(session))))
    })
}

/// Open a preview session for showing RF sample `target_sample` (plan §4.2
/// seek): the decoder starts `warmup_samples` earlier (2 ×
/// `rf_samples_per_field` is a good value: a fresh decoder only starts
/// emitting at a first field after it locked on) and fields with
/// `file_loc < target_sample` are dropped, so the first field returned is the
/// first field starting at or after the target. `seq_no` counts delivered
/// fields from 1. Otherwise like `td_session_open`.
#[no_mangle]
pub unsafe extern "C" fn td_session_open_seek(
    source: *const td_source,
    spec: *const td_spec,
    target_sample: u64,
    warmup_samples: u64,
    err_out: *mut *mut c_char,
) -> *mut td_session {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let spec = handle(spec, "spec")?;
        check_same_rate(source, spec)?;
        let session = Session::open_seek(&source.0, &spec.0, target_sample, warmup_samples, None)?;
        Ok(Box::into_raw(Box::new(td_session(session))))
    })
}

/// Like `td_session_open`, but the session reads its input from `tap` (shared
/// with other sessions) instead of opening its own reader, as long as the tap
/// still holds the samples the decoder starts at; otherwise (or with a NULL
/// `tap`) it opens its own. `cancel` (may be NULL) is the flag later passed to
/// `td_session_next`: it also interrupts a wait for samples the tap has not
/// read yet and the session's own reads from the disk (the call then returns
/// what it has, as on a cancel; opening fails when it is raised before). The
/// tap must outlive the session.
#[no_mangle]
pub unsafe extern "C" fn td_session_open_tap(
    source: *const td_source,
    spec: *const td_spec,
    tap: *const td_tap,
    start_sample: u64,
    cancel: *const td_cancel,
    err_out: *mut *mut c_char,
) -> *mut td_session {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let spec = handle(spec, "spec")?;
        let tap = tap.as_ref().map(|t| &t.0);
        check_same_rate(source, spec)?;
        let cancel = cancel.as_ref().map(|c| Arc::clone(&c.0));
        let session = Session::open_tap(&source.0, &spec.0, start_sample, tap, cancel)?;
        Ok(Box::into_raw(Box::new(td_session(session))))
    })
}

// --- Input taps ----------------------------------------------------------------

/// A session opened at sample s on a tap reads from s minus this many samples:
/// a tap holds samples from its start sample (and reserve) minus this.
pub const TD_TAP_LEAD_SAMPLES: u64 = 65536;
const _: () = assert!(TD_TAP_LEAD_SAMPLES == crate::tap::LEAD);

/// Start an input tap: a thread that opens `source`, seeks once to
/// `start_sample` and reads forward into memory (up to the horizon, see
/// `td_tap_set_horizon`, or further when a session asks), holding at most
/// `budget_bytes` of samples (16-bit codes for integer formats and FLAC up
/// to 16 bits, else f32). Sessions opened on it (`td_session_open_tap`) take
/// their samples from that memory; samples before the slowest session and
/// the reserve (`td_tap_set_reserve`) are dropped. Never fails here (an
/// input error reaches the sessions). Free with `td_tap_free`.
#[no_mangle]
pub unsafe extern "C" fn td_tap_new(source: *const td_source, start_sample: u64, budget_bytes: u64) -> *mut td_tap {
    guard_quiet(std::ptr::null_mut(), || match source.as_ref() {
        Some(source) => Box::into_raw(Box::new(td_tap(InputTap::new(&source.0, start_sample, budget_bytes)))),
        None => std::ptr::null_mut(),
    })
}

/// Read ahead (without a session asking) up to RF sample `horizon`.
#[no_mangle]
pub unsafe extern "C" fn td_tap_set_horizon(tap: *const td_tap, horizon: u64) {
    guard_quiet((), || {
        if let Some(tap) = tap.as_ref() {
            tap.0.set_horizon(horizon);
        }
    })
}

/// Keep the samples from `reserve` on for sessions still to be opened
/// (`has_reserve` false: none announced; only the open sessions keep samples).
#[no_mangle]
pub unsafe extern "C" fn td_tap_set_reserve(tap: *const td_tap, reserve: u64, has_reserve: bool) {
    guard_quiet((), || {
        if let Some(tap) = tap.as_ref() {
            tap.0.set_reserve(has_reserve.then_some(reserve));
        }
    })
}

/// Stop reading at once (between blocks). Sessions waiting for samples fail.
#[no_mangle]
pub unsafe extern "C" fn td_tap_stop(tap: *const td_tap) {
    guard_quiet((), || {
        if let Some(tap) = tap.as_ref() {
            tap.0.stop();
        }
    })
}

/// The buffered range `[*start, *frontier)` and its size in bytes; returns
/// true once the input ended or the tap was stopped. Any out pointer may be NULL.
#[no_mangle]
pub unsafe extern "C" fn td_tap_info(
    tap: *const td_tap,
    start: *mut u64,
    frontier: *mut u64,
    buffered_bytes: *mut u64,
) -> bool {
    guard_quiet(true, || {
        let Some(tap) = tap.as_ref() else {
            return true;
        };
        let (s, f, ended, bytes) = tap.0.info();
        for (ptr, value) in [(start, s), (frontier, f), (buffered_bytes, bytes)] {
            if let Some(out) = ptr.as_mut() {
                *out = value;
            }
        }
        ended
    })
}

/// Release a tap (stops it). Sessions opened on it must be freed first.
#[no_mangle]
pub unsafe extern "C" fn td_tap_free(tap: *mut td_tap) {
    if !tap.is_null() {
        guard_quiet((), || drop(Box::from_raw(tap)));
    }
}

fn check_same_rate(source: &td_source, spec: &td_spec) -> Result<()> {
    if source.0.rf_hz != spec.0.rf_hz {
        bail!(
            "the spec was built for {} Hz, the source is {} Hz",
            spec.0.rf_hz,
            source.0.rf_hz
        );
    }
    Ok(())
}

/// Decode forward and store up to `max_fields` new fields in `out[0..n)`
/// (caller-owned array of at least `max_fields` pointers; each field is then
/// owned by the caller and freed with `td_field_free`). Returns n ≥ 0, or -1
/// on error (`*err_out` set). Returns as soon as one of these holds:
/// `max_fields` fields are ready; the decoder has consumed at least
/// `max_samples` RF samples during this call (0 = no limit; use it to notice
/// long stretches without fields); `cancel` (may be NULL) is triggered
/// (checked before every input chunk, about one field of samples); or the
/// input ended (`td_session_eof`). Fields decoded beyond `max_fields` are kept
/// for the next call. Fields are numbered `seq_no` 1, 2, ... per session.
#[no_mangle]
pub unsafe extern "C" fn td_session_next(
    session: *mut td_session,
    out: *mut *mut td_field,
    max_fields: c_int,
    max_samples: u64,
    cancel: *const td_cancel,
    err_out: *mut *mut c_char,
) -> c_int {
    guard(err_out, -1, || {
        let session = handle_mut(session, "session")?;
        if max_fields <= 0 {
            return Ok(0);
        }
        if out.is_null() {
            bail!("out is NULL");
        }
        let fields = session
            .0
            .next(max_fields as usize, max_samples, cancel_flag(cancel))?;
        Ok(hand_out_fields(fields, out))
    })
}

/// The RF sample the decoder has consumed up to: everything before it is done
/// with. Starts near the session's start sample.
#[no_mangle]
pub unsafe extern "C" fn td_session_position(session: *const td_session) -> u64 {
    guard_quiet(0, || session.as_ref().map_or(0, |s| s.0.position()))
}

/// True once the input is exhausted and every decoded field has been returned.
#[no_mangle]
pub unsafe extern "C" fn td_session_eof(session: *const td_session) -> bool {
    guard_quiet(true, || session.as_ref().is_none_or(|s| s.0.eof()))
}

/// The video parameters as this session's decoder reports them (`DecoderMetadata`),
/// available once it has decoded a field. Returns false (leaving `*out`
/// untouched) before that. They equal `td_spec_video_params`.
#[no_mangle]
pub unsafe extern "C" fn td_session_video_params(
    session: *const td_session,
    spec: *const td_spec,
    out: *mut td_video_params,
) -> bool {
    guard_quiet(false, || {
        let (Some(session), Some(spec), Some(out)) = (session.as_ref(), spec.as_ref(), out.as_mut())
        else {
            return false;
        };
        match session.0.metadata() {
            Some(metadata) => {
                *out = video_params(&spec.0.info, metadata);
                true
            }
            None => false,
        }
    })
}

/// Release a session. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_session_free(session: *mut td_session) {
    if !session.is_null() {
        guard_quiet((), || drop(Box::from_raw(session)));
    }
}

// --- Fields ------------------------------------------------------------------

/// The field's metadata. A zeroed struct for NULL.
#[no_mangle]
pub unsafe extern "C" fn td_field_info(field: *const td_field) -> td_field_meta {
    let zero = td_field_meta {
        file_loc: 0,
        seq_no: 0,
        is_first_field: false,
        detected_first_field: false,
        is_duplicate_field: false,
        sync_conf: 0,
        field_phase_id: 0,
        burst_start_line: 0,
        decode_faults: 0,
        b_psnr: f64::NAN,
        w_snr: f64::NAN,
        disk_loc: 0.0,
        dropout_count: 0,
    };
    guard_quiet(zero, || {
        let Some(field) = field.as_ref() else {
            return zero;
        };
        let info = &field.0.inner.info;
        td_field_meta {
            file_loc: info.file_loc,
            seq_no: info.seq_no as u64,
            is_first_field: info.is_first_field,
            detected_first_field: info.detected_first_field,
            is_duplicate_field: info.is_duplicate_field,
            sync_conf: info.sync_conf,
            field_phase_id: info.field_phase_id,
            burst_start_line: info.burst_start_line,
            decode_faults: info.decode_faults.unwrap_or(0),
            b_psnr: info.vits_metrics.b_psnr.unwrap_or(f64::NAN),
            w_snr: info.vits_metrics.w_snr.unwrap_or(f64::NAN),
            disk_loc: f64::from(info.disk_loc),
            dropout_count: field.0.dropout_count(),
        }
    })
}

/// The field's encoded 16-bit luma, `field_width × field_height` samples in
/// line order, exactly as the CLI writes it to `.tbc` (native endianness).
/// `*len` (if not NULL) receives the sample count. Owned by the field.
#[no_mangle]
pub unsafe extern "C" fn td_field_luma(field: *const td_field, len: *mut usize) -> *const u16 {
    guard_quiet(std::ptr::null(), || {
        let luma = field.as_ref().map_or(&[][..], |f| f.0.luma());
        if let Some(len) = len.as_mut() {
            *len = luma.len();
        }
        if luma.is_empty() {
            std::ptr::null()
        } else {
            luma.as_ptr()
        }
    })
}

/// The field's 16-bit chroma exactly as the CLI writes it to `_chroma.tbc`
/// (same geometry as the luma), or NULL (with `*len` = 0) when the spec has no
/// chroma. Owned by the field.
#[no_mangle]
pub unsafe extern "C" fn td_field_chroma(field: *const td_field, len: *mut usize) -> *const u16 {
    guard_quiet(std::ptr::null(), || {
        let chroma = field.as_ref().and_then(|f| f.0.chroma());
        if let Some(len) = len.as_mut() {
            *len = chroma.map_or(0, <[u16]>::len);
        }
        chroma.map_or(std::ptr::null(), <[u16]>::as_ptr)
    })
}

/// Dropout run `i` (0 ≤ i < dropout_count): 1-based field line and the
/// [startx, endx) sample range on it, as in the `.tbc.json` `dropOuts`.
/// Returns false when `i` is out of range.
#[no_mangle]
pub unsafe extern "C" fn td_field_dropouts(
    field: *const td_field,
    i: usize,
    field_line: *mut u32,
    startx: *mut u32,
    endx: *mut u32,
) -> bool {
    guard_quiet(false, || {
        let Some(field) = field.as_ref() else {
            return false;
        };
        if i >= field.0.dropout_count() {
            return false;
        }
        let drop_outs = field.0.inner.info.drop_outs.as_ref().expect("counted above");
        if let Some(out) = field_line.as_mut() {
            *out = drop_outs.field_line[i] as u32;
        }
        if let Some(out) = startx.as_mut() {
            *out = drop_outs.startx[i] as u32;
        }
        if let Some(out) = endx.as_mut() {
            *out = drop_outs.endx[i] as u32;
        }
        true
    })
}

/// The field's `.tbc.json` entry, serialized exactly as the CLI writes it.
#[no_mangle]
pub unsafe extern "C" fn td_field_info_json(field: *const td_field) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || match field.as_ref() {
        Some(field) => string_out(field.0.info_json()),
        None => std::ptr::null_mut(),
    })
}

/// Release a field. NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_field_free(field: *mut td_field) {
    if !field.is_null() {
        guard_quiet((), || drop(Box::from_raw(field)));
    }
}

// --- Exports -----------------------------------------------------------------

/// Start a deterministic export decode in background threads: the same fields
/// as `tape-decode decode --offset in_sample` (with `--mt-threads threads
/// --mt-distance-size distance` when `threads` > 0; serial when 0), truncated
/// to the fields with `file_loc < out_sample` (`out_sample` 0 = to the end of
/// input). The decode stops at the first field at or past `out_sample`.
/// `--secam-servo-passes 2` calibrates at `in_sample` as the CLI does at its
/// offset. Fields are numbered `seq_no` 1, 2, ... Free with `td_export_free`.
#[no_mangle]
pub unsafe extern "C" fn td_export_open(
    source: *const td_source,
    spec: *const td_spec,
    in_sample: u64,
    out_sample: u64,
    threads: c_int,
    distance: c_int,
    err_out: *mut *mut c_char,
) -> *mut td_export {
    guard(err_out, std::ptr::null_mut(), || {
        let source = handle(source, "source")?;
        let spec = handle(spec, "spec")?;
        check_same_rate(source, spec)?;
        if threads < 0 || distance < 0 {
            bail!("threads and distance must not be negative");
        }
        let export = Export::open(
            &source.0,
            &spec.0,
            ExportParams {
                in_sample,
                out_sample: (out_sample != 0).then_some(out_sample),
                threads: threads as usize,
                distance: distance as u64,
            },
        )?;
        Ok(Box::into_raw(Box::new(td_export(export))))
    })
}

/// Store up to `max` next fields in `out[0..n)` (caller-owned array; each field
/// then owned by the caller). Blocks until at least one field is ready, the
/// export ends or `cancel` (may be NULL; polled every 20 ms) is triggered.
/// Returns n ≥ 0 (0 with `td_export_eof` true at the end, or 0 on cancel), or
/// -1 on a decode error (`*err_out` set; the export is then over).
#[no_mangle]
pub unsafe extern "C" fn td_export_next(
    exp: *mut td_export,
    out: *mut *mut td_field,
    max: c_int,
    cancel: *const td_cancel,
    err_out: *mut *mut c_char,
) -> c_int {
    guard(err_out, -1, || {
        let exp = handle_mut(exp, "export")?;
        if max <= 0 {
            return Ok(0);
        }
        if out.is_null() {
            bail!("out is NULL");
        }
        let fields = exp.0.next(max as usize, cancel_flag(cancel))?;
        Ok(hand_out_fields(fields, out))
    })
}

/// True once every field of the export has been returned (or it failed).
#[no_mangle]
pub unsafe extern "C" fn td_export_eof(exp: *const td_export) -> bool {
    guard_quiet(true, || exp.as_ref().is_none_or(|e| e.0.eof()))
}

/// Progress: `file_loc` of the latest field the decode produced (may be ahead
/// of what `td_export_next` returned so far); `in_sample` before the first.
#[no_mangle]
pub unsafe extern "C" fn td_export_position(exp: *const td_export) -> u64 {
    guard_quiet(0, || exp.as_ref().map_or(0, |e| e.0.position()))
}

/// Stop the export (if still running), join its threads and release it.
/// Mid-stream this returns once each decoder thread finishes its current
/// input chunk (well under a second). NULL is ignored.
#[no_mangle]
pub unsafe extern "C" fn td_export_free(exp: *mut td_export) {
    if !exp.is_null() {
        guard_quiet((), || drop(Box::from_raw(exp)));
    }
}

// --- HiFi audio (plan §4.9) -----------------------------------------------------

/// All HiFi decoder options with their defaults, as a JSON object (free with
/// `td_string_free`). Keys: `standard` ("pal"/"ntsc"), `tape_format`
/// ("vhs"/"8mm"), `audio_mode` (null = format default, "s", "ms", "d", "dms",
/// "l", "r", "sum"), `audio_rate` (Hz), `gain` (linear), `deemphasis`,
/// `expander`, `head_switch_interpolation` (bools), `doc` ("full"/"mute"/"off"),
/// `left_carrier_hz`, `right_carrier_hz`, `left_deviation_hz`,
/// `right_deviation_hz` (0 = standard), and the advanced expander/de-emphasis
/// values (`expander_gain` dB, `expander_ratio`, `expander_env_detection`
/// "peak"/"rms", `expander_attack_tau`, `expander_hold_tau`,
/// `expander_release_tau`, `expander_weighting_low_tau`,
/// `expander_weighting_high_tau`, `deemphasis_low_tau`, `deemphasis_high_tau`,
/// `nr_deemphasis_low_tau`, `nr_deemphasis_high_tau`; seconds; null = format
/// default). Unknown keys are an error in `td_hifi_open`.
#[no_mangle]
pub extern "C" fn td_hifi_defaults_json() -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || {
        string_out(tdgui_hifi::HifiOptions::default().to_json())
    })
}

/// Open a HiFi RF capture (same formats and MISRC FLAC handling as
/// `td_source_open`; `rf_hz` is the HiFi capture's rate, e.g. 5e6) for
/// decoding with `options_json` (NULL or "" = defaults; see
/// `td_hifi_defaults_json`). Output frame n is RF time n / sample rate, so a
/// capture on the same clock as the video RF needs no offset. Free with
/// `td_hifi_free`.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_open(
    path: *const c_char,
    fmt: td_input_format,
    rf_hz: f64,
    options_json: *const c_char,
    err_out: *mut *mut c_char,
) -> *mut td_hifi {
    guard(err_out, std::ptr::null_mut(), || {
        let path = str_arg(path, "path")?;
        let options = if options_json.is_null() {
            tdgui_hifi::HifiOptions::default()
        } else {
            tdgui_hifi::HifiOptions::from_json(str_arg(options_json, "options_json")?)
                .context("invalid HiFi options")?
        };
        let source = SourceDesc::open(Path::new(path), fmt.into(), rf_hz)?;
        let stream = crate::hifi::open_hifi(source, &options)?;
        Ok(Box::into_raw(Box::new(td_hifi(stream))))
    })
}

/// Output sample rate in Hz (the `audio_rate` option).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_sample_rate(hifi: *const td_hifi) -> f64 {
    guard_quiet(0.0, || hifi.as_ref().map_or(0.0, |h| h.0.sample_rate()))
}

/// Output channels (always 2, interleaved).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_channels(hifi: *const td_hifi) -> u32 {
    guard_quiet(0, || hifi.as_ref().map_or(0, |h| h.0.channels() as u32))
}

/// Output frames covering the capture.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_frames(hifi: *const td_hifi) -> i64 {
    guard_quiet(0, || hifi.as_ref().map_or(0, |h| h.0.frames()))
}

/// Read `count` interleaved stereo frames starting at `frame` into `out`
/// (2 × count floats), decoding as needed: blocks until done. Frames before 0
/// or past the end are silence. Thread-safe; any number of threads may read
/// concurrently. Decoded audio depends only on the position, never on what was
/// read before. Returns false only on invalid arguments.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_read(
    hifi: *const td_hifi,
    frame: i64,
    count: i32,
    out: *mut f32,
) -> bool {
    guard_quiet(false, || {
        let (Some(h), false, true) = (hifi.as_ref(), out.is_null(), count >= 0) else {
            return false;
        };
        let out = std::slice::from_raw_parts_mut(out, count as usize * 2);
        h.0.read(frame, out);
        true
    })
}

/// Like `td_hifi_read`, but never decodes: returns true and the audio when
/// every needed block is already decoded; otherwise fills `out` with silence,
/// schedules the decode in the background and returns false.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_try_read(
    hifi: *const td_hifi,
    frame: i64,
    count: i32,
    out: *mut f32,
) -> bool {
    guard_quiet(false, || {
        let (Some(h), false, true) = (hifi.as_ref(), out.is_null(), count >= 0) else {
            return false;
        };
        let out = std::slice::from_raw_parts_mut(out, count as usize * 2);
        h.0.try_read(frame, out)
    })
}

/// True when `count` frames at `frame` can be read without decoding.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_is_ready(hifi: *const td_hifi, frame: i64, count: i64) -> bool {
    guard_quiet(false, || {
        hifi.as_ref()
            .is_some_and(|h| h.0.is_ready(frame, count.max(0) as usize))
    })
}

/// Start decoding `count` frames at `frame` in the background (returns at
/// once). The newest request is served first. Reads also read ahead by
/// themselves; call this after a seek to warm the cache.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_prefetch(hifi: *const td_hifi, frame: i64, count: i64) {
    guard_quiet((), || {
        if let Some(h) = hifi.as_ref() {
            h.0.prefetch(frame, count.max(0) as usize);
        }
    })
}

/// Min/max overview for drawing a zoomed-out waveform; never decodes.
/// Splits `count` frames at `frame` into `bins` equal bins and writes 4 floats
/// per bin to `out` (min L, max L, min R, max R; 4 × bins floats) from an
/// overview kept for every block decoded so far (256-frame resolution; it is
/// never evicted, unlike the audio caches). Bins outside the capture are 0.
/// Bins not decoded yet are NaN and are scheduled for decoding in the
/// background; returns true when none is NaN. Use `td_hifi_try_read` when a
/// bin is shorter than 256 frames.
#[no_mangle]
pub unsafe extern "C" fn td_hifi_peaks(
    hifi: *const td_hifi,
    frame: i64,
    count: i64,
    bins: i32,
    out: *mut f32,
) -> bool {
    guard_quiet(false, || {
        let (Some(h), false, true) = (hifi.as_ref(), out.is_null(), bins > 0) else {
            return false;
        };
        let out = std::slice::from_raw_parts_mut(out.cast::<[f32; 4]>(), bins as usize);
        h.0.peaks(frame, count.max(0), bins as usize, out)
    })
}

/// Information as JSON (free with `td_string_free`): `options` (as given),
/// `audio_rate`, `frames`, `block_frames`, `carriers_hz` [L, R],
/// `deviations_hz` [L, R], `audio_mode`, `bias_hz` [L, R] (carrier offset
/// measured on the most recently decoded block), `last_error` (null if none: an RF
/// read error makes the affected block silent).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_info_json(hifi: *const td_hifi) -> *mut c_char {
    guard_quiet(std::ptr::null_mut(), || {
        let Some(h) = hifi.as_ref() else {
            return std::ptr::null_mut();
        };
        let s = &h.0;
        let r = s.resolved();
        let info = serde_json::json!({
            "options": s.options(),
            "audio_rate": r.audio_rate,
            "frames": s.frames(),
            "block_frames": s.block_frames(),
            "carriers_hz": [r.afe.left_carrier, r.afe.right_carrier],
            "deviations_hz": [r.afe.left_deviation, r.afe.right_deviation],
            "audio_mode": r.audio_mode,
            "bias_hz": s.bias_hz(),
            "last_error": s.last_error(),
        });
        string_out(info.to_string())
    })
}

/// Release a HiFi decoder (waits for its background decoding to stop).
#[no_mangle]
pub unsafe extern "C" fn td_hifi_free(hifi: *mut td_hifi) {
    if !hifi.is_null() {
        guard_quiet((), || drop(Box::from_raw(hifi)));
    }
}
