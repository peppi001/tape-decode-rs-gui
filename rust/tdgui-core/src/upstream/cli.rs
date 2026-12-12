// UPSTREAM-PROVENANCE (tdgui; stripped by scripts/upstream-diff.sh)
// Upstream: third_party/tape-decode-rs/crates/tape-decode-cli/src/cli.rs
// Upstream commit: a2206f011e35135526e9cb42c01570e5eb7ed42c
// Local changes (each marked `// LOCAL:`):
//   - PARTIAL copy: only the value enums (derive serde instead of clap) and the request building of `run_decode` (cli.rs:383-590) are kept; `DecodeArgs` is replaced by the serde struct in src/options.rs (same field names and types).
//   - `run_decode` is split into `resolve_profile`, `build_request`, `wants_secam_calibration` and `run_secam_calibration`, whose bodies are the upstream statements.
//   - `inputfreq` comes from the opened source; `skip_chroma` is an option; `rf_export_raw_tbc` is always false.
//   - the SECAM calibration takes a cancel flag; the two DEFAULT_* constants are pub(crate).
// See docs/UPSTREAM.md.
// END-PROVENANCE
//! Command-line front end: argument parsing, profile lookup, and wiring the
//! parsed options into a `DecoderSpec` before running the decode.
//!
//! LOCAL: only the request building of `run_decode` is kept (plan §3.2): the
//! clap types, the output handling and the other subcommands are dropped.

// LOCAL: imports trimmed to what the kept code uses.
use std::sync::atomic::AtomicBool;
use std::sync::Arc;

use anyhow::{bail, Result};
use serde::{Deserialize, Serialize};

use crate::decode::calibrate_secam_lo_trim;
use crate::options::DecodeArgs;
use crate::profiles::{load_profile, load_profile_file};
use crate::reader::{DecodeReader, SampleFormat};
use tape_decode::{
    DecodeProfile, DecodeRequest, DecoderSpec, FieldOrderAction, Ire0Adjust, NotchFilter,
    WowInterpolation,
};

// LOCAL: crate-visible (used by src/options.rs).
pub(crate) const DEFAULT_THRESHOLD_P_DDD: f32 = 0.18;
pub(crate) const DEFAULT_HYSTERESIS: f32 = 1.25;
/// Fields the SECAM carrier servo calibration pass decodes at most.
const SECAM_CALIBRATION_FIELDS: usize = 60;

// LOCAL: serde instead of clap (values are the CLI value names).
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliFieldOrderAction {
    Detect,
    Duplicate,
    Drop,
    None,
}

impl From<CliFieldOrderAction> for FieldOrderAction {
    fn from(value: CliFieldOrderAction) -> Self {
        match value {
            CliFieldOrderAction::Detect => FieldOrderAction::Detect,
            CliFieldOrderAction::Duplicate => FieldOrderAction::Duplicate,
            CliFieldOrderAction::Drop => FieldOrderAction::Drop,
            CliFieldOrderAction::None => FieldOrderAction::None,
        }
    }
}

// LOCAL: serde instead of clap (values are the CLI value names).
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliWowInterpolation {
    Linear,
    Quadratic,
    Cubic,
}

impl From<CliWowInterpolation> for WowInterpolation {
    fn from(value: CliWowInterpolation) -> Self {
        match value {
            CliWowInterpolation::Linear => WowInterpolation::Linear,
            CliWowInterpolation::Quadratic => WowInterpolation::Quadratic,
            CliWowInterpolation::Cubic => WowInterpolation::Cubic,
        }
    }
}

// LOCAL: serde instead of clap (values are the CLI value names).
#[derive(Clone, Copy, Debug, Eq, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliIre0AdjustMode {
    /// Set the black level from each field's back porch level.
    Backporch,
    /// Scale the levels from each field's sync tip to back porch distance, which corrects AGC errors on second-generation tapes.
    Hsync,
}

// LOCAL: serde instead of clap (values are the CLI value names).
#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum CliSampleFormat {
    /// Unsigned 8-bit samples.
    U8,
    /// Signed 8-bit samples.
    S8,
    /// Signed little-endian 16-bit samples.
    S16LE,
    /// Unsigned little-endian 16-bit samples.
    U16LE,
    /// Little-endian 32-bit float samples.
    F32LE,
    /// Mono FLAC stream (decoded to its native bit depth).
    Flac,
}

impl From<CliSampleFormat> for SampleFormat {
    fn from(value: CliSampleFormat) -> Self {
        match value {
            CliSampleFormat::U8 => SampleFormat::U8,
            CliSampleFormat::S8 => SampleFormat::S8,
            CliSampleFormat::S16LE => SampleFormat::S16LE,
            CliSampleFormat::U16LE => SampleFormat::U16LE,
            CliSampleFormat::F32LE => SampleFormat::F32LE,
            CliSampleFormat::Flac => SampleFormat::Flac,
        }
    }
}

// LOCAL: `run_decode` split into the functions below; their bodies are the
// upstream statements, in upstream order.

/// LOCAL: the profile lookup of `run_decode`.
pub fn resolve_profile(profile: Option<&str>, profile_file: Option<&std::path::Path>) -> Result<DecodeProfile> {
    let cli = (profile, profile_file); // LOCAL: stands in for the parsed arguments.
    let profile = match cli {
        (Some(name), None) => load_profile(name)?,
        (None, Some(path)) => load_profile_file(path)?,
        _ => bail!("exactly one of --profile or --profile-file is required"),
    };
    Ok(profile)
}

/// LOCAL: the `DecodeRequest` construction of `run_decode`.
pub fn build_request(cli: &DecodeArgs, profile: DecodeProfile, inputfreq: f64) -> DecodeRequest {
    #[allow(unused_mut)]
    let mut request = DecodeRequest {
        // LOCAL: the RF rate comes from the opened source.
        inputfreq,

        chroma_trap: cli.chroma_trap,
        sharpness: cli.sharpness,
        notch: cli.notch.map(|freq| NotchFilter {
            freq,
            q: cli.notch_q,
        }),
        dod_threshold_p: cli.dod_threshold_p,
        dod_threshold_a: cli.dod_threshold_a,
        dod_hysteresis: cli.dod_hysteresis,
        track_phase: cli.track_phase,
        high_boost: cli.high_boost,
        video_disable_diff_demod: cli.disable_diff_demod,
        fm_audio_notch: cli
            .fm_audio_notch
            .unwrap_or(profile.decode_options.fm_audio_notch),
        disable_comb: cli.no_comb,
        // LOCAL: luma-only is an option here, not the absence of --chroma-out.
        skip_chroma: cli.skip_chroma,
        video_nldeemp_enabled: cli.nldeemp,
        subdeemp: cli.subdeemp,
        y_comb: cli.y_comb,
        cafc: cli.cafc.unwrap_or(profile.decode_options.cafc),
        rf_disable_right_hsync: cli.disable_right_hsync,
        fallback_vsync: cli
            .fallback_vsync
            .unwrap_or(profile.decode_options.fallback_vsync),
        rf_relaxed_line0: cli.relaxed_line0,
        rf_field_order_confidence: cli.field_order_confidence.clamp(0, 100),
        rf_saved_levels: cli.use_saved_levels,
        rf_skip_hsync_refine: cli.skip_hsync_refine,
        // LOCAL: raw f32 luma is never requested (plan §4.7).
        rf_export_raw_tbc: false,
        rf_ire0_adjust: {
            let modes = cli.ire0_adjust.as_deref().unwrap_or_default();
            Ire0Adjust {
                backporch: modes.contains(&CliIre0AdjustMode::Backporch),
                hsync: modes.contains(&CliIre0AdjustMode::Hsync),
            }
        },
        rf_detect_chroma_track_phase: cli.detect_chroma_track_phase,
        rf_enable_color_killer: cli.enable_color_killer,
        rf_disable_burst_hsync: cli.disable_burst_hsync || !profile.decode_options.burst_hsync,
        rf_disable_phase_correction: cli.disable_phase_correction,
        rf_secam_carrier_servo: cli.secam_servo_passes >= 1,
        secam_lo_trim: cli.secam_lo_trim,
        // LOCAL: fork-specific AGC remains opt-in.
        legacy_chroma_agc: cli.legacy_chroma_agc,
        cti_mix: cli.cti_mix,
        cti_width: cli.cti_width,

        wow_level_adjust_smoothing: cli.wow_level_adjust_smoothing,
        wow_interpolation_method: cli.wow_interpolation_method.into(),

        field_order_action: cli
            .field_order_action
            .map(FieldOrderAction::from)
            .unwrap_or(profile.decode_options.field_order_action),
        level_adjust: cli.level_adjust,
        do_dod: !cli.no_dod,
        decode_profile: profile,
        ntscj: cli.ntscj,
    };

    request
}

/// LOCAL: whether `run_decode` runs the SECAM servo calibration pass.
pub fn wants_secam_calibration(cli: &DecodeArgs, request: &DecodeRequest, spec: &DecoderSpec) -> bool {
    let calibrate_secam = cli.secam_servo_passes == 2
        && request.secam_lo_trim.is_none()
        && spec.chroma_phase_continuous();
    calibrate_secam
}

/// LOCAL: the SECAM servo calibration block of `run_decode`. Returns the
/// request and spec the decode runs with. The reader is rewound to sample 0,
/// as upstream does.
pub fn run_secam_calibration(
    mut request: DecodeRequest,
    mut spec: Arc<DecoderSpec>,
    enable_fir: bool, // LOCAL: retain the selected FIR mode after calibration
    mut reader: &mut DecodeReader,
    start_offset: u64,
    cancel: Option<&AtomicBool>, // LOCAL: cancel hook
) -> Result<(DecodeRequest, Arc<DecoderSpec>)> {
    let calibrate_secam = true; // LOCAL: decided by `wants_secam_calibration`.
    if calibrate_secam {
        tracing::info!(
            "SECAM servo two-pass: calibration decode of up to {} fields...",
            SECAM_CALIBRATION_FIELDS
        );
        let calibration = DecodeRequest {
            do_dod: false,
            ..request.clone()
        };
        let trim = calibrate_secam_lo_trim(
            &mut reader,
            Arc::new(DecoderSpec::new_with_luma_fir_eq(&calibration, enable_fir)?),
            start_offset,
            SECAM_CALIBRATION_FIELDS,
            cancel, // LOCAL: cancel hook
        )?;
        reader.seek_samples(0)?;
        match trim {
            Some(trim) => {
                tracing::info!(
                    "SECAM servo two-pass: converged LO trim {trim:.0} Hz, starting decode"
                );
                request.secam_lo_trim = Some(trim);
                spec = Arc::new(DecoderSpec::new_with_luma_fir_eq(&request, enable_fir)?);
            }
            None => tracing::warn!(
                "SECAM servo two-pass: no usable carrier measurements, starting decode without a seeded trim"
            ),
        }
    }
    Ok((request, spec))
}
