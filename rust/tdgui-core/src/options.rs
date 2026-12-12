//! Decoder options as they cross the C ABI: a JSON object whose keys are the
//! `tape-decode decode` long flags with `-` replaced by `_` (plan §3.3), plus
//! the profile tuning keys of `src/tuning.rs` (no CLI flags).
//!
//! Every key is optional; a missing key takes the CLI default. Unknown keys are
//! an error. `resources/decoder-options.json` describes every key for the GUI
//! settings panel; a unit test keeps the two in sync.

use anyhow::{bail, Context as _, Result};
use serde::{Deserialize, Deserializer, Serialize};

use crate::cli::{
    CliFieldOrderAction, CliIre0AdjustMode, CliSampleFormat, CliWowInterpolation,
    DEFAULT_HYSTERESIS, DEFAULT_THRESHOLD_P_DDD,
};

/// The decode-relevant options of upstream `DecodeArgs` (cli.rs), with the same
/// field names and types. Left out: the profile (passed separately), input and
/// output paths, `--offset` (session/export start), `--overwrite`, `--debug`,
/// the `--mt-*` flags (export parameters) and `--export-raw-tbc` (never used).
///
/// Added: `skip_chroma` (the CLI skips chroma when `--chroma-out` is absent).
/// `input_format` and `frequency` are listed so the settings panel can be
/// generated from one schema; the decoder takes both from the opened
/// `td_source`, and `td_spec_new` ignores them.
#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(default, deny_unknown_fields)]
pub struct DecodeArgs {
    pub input_format: CliSampleFormat,
    pub frequency: Option<f64>,
    pub skip_chroma: bool,

    /// Explicit opt-in to the fork's profile FIR equalizer.
    pub luma_fir_eq: bool,
    pub phase_quiet_profile: bool,
    pub legacy_chroma_agc: bool,
    pub crosshatch_settings: String,
    pub chroma_alignment_settings: String,
    pub luma_deringing_settings: String,
    pub chroma_trap: bool,
    pub sharpness: u32,
    pub notch: Option<f64>,
    pub notch_q: f64,
    pub ntscj: bool,
    pub level_adjust: f32,
    #[serde(deserialize_with = "ire0_adjust_modes")]
    pub ire0_adjust: Option<Vec<CliIre0AdjustMode>>,
    pub high_boost: Option<f64>,
    pub disable_diff_demod: bool,
    pub fm_audio_notch: Option<f64>,
    pub nldeemp: bool,
    pub subdeemp: bool,
    pub y_comb: f32,
    pub cafc: Option<bool>,
    pub track_phase: Option<i64>,
    pub detect_chroma_track_phase: bool,
    pub enable_color_killer: bool,
    pub disable_phase_correction: bool,
    pub disable_burst_hsync: bool,
    pub secam_servo_passes: u8,
    pub secam_lo_trim: Option<f64>,
    pub cti_mix: f32,
    pub cti_width: u32,
    pub no_comb: bool,
    pub disable_right_hsync: bool,
    pub fallback_vsync: Option<bool>,
    pub relaxed_line0: bool,
    pub field_order_confidence: i64,
    pub field_order_action: Option<CliFieldOrderAction>,
    pub use_saved_levels: bool,
    pub skip_hsync_refine: bool,
    pub no_dod: bool,
    pub dod_threshold_p: f32,
    pub dod_threshold_a: Option<f32>,
    pub dod_hysteresis: f32,
    pub wow_level_adjust_smoothing: Option<f32>,
    pub wow_interpolation_method: CliWowInterpolation,

    /// Profile tuning (src/tuning.rs): overrides of the tape profile's
    /// parameters, named like vhs-decode's `rf_params`; no CLI flags (the CLI
    /// sets them in a --profile-file). Only the keys set (not null), with
    /// values checked by `tuning::normalize`.
    #[serde(skip)]
    pub tuning: serde_json::Map<String, serde_json::Value>,
}

impl Default for DecodeArgs {
    /// The CLI defaults (clap `default_value*` of upstream `DecodeArgs`).
    fn default() -> Self {
        Self {
            input_format: CliSampleFormat::U8,
            frequency: None,
            skip_chroma: false,
            luma_fir_eq: false,
            phase_quiet_profile: false,
            legacy_chroma_agc: false,
            crosshatch_settings: String::new(),
            chroma_alignment_settings: String::new(),
            luma_deringing_settings: String::new(),
            chroma_trap: false,
            sharpness: 0,
            notch: None,
            notch_q: 10.0,
            ntscj: false,
            level_adjust: 0.1,
            ire0_adjust: None,
            high_boost: None,
            disable_diff_demod: false,
            fm_audio_notch: None,
            nldeemp: false,
            subdeemp: false,
            y_comb: 0.0,
            cafc: None,
            track_phase: None,
            detect_chroma_track_phase: false,
            enable_color_killer: false,
            disable_phase_correction: false,
            disable_burst_hsync: false,
            secam_servo_passes: 1,
            secam_lo_trim: None,
            cti_mix: 1.0,
            cti_width: 2,
            no_comb: false,
            disable_right_hsync: false,
            fallback_vsync: None,
            relaxed_line0: false,
            field_order_confidence: 100,
            field_order_action: None,
            use_saved_levels: false,
            skip_hsync_refine: false,
            no_dod: false,
            dod_threshold_p: DEFAULT_THRESHOLD_P_DDD,
            dod_threshold_a: None,
            dod_hysteresis: DEFAULT_HYSTERESIS,
            wow_level_adjust_smoothing: None,
            wow_interpolation_method: CliWowInterpolation::Linear,
            tuning: serde_json::Map::new(),
        }
    }
}

/// `ire0_adjust` as the CLI's comma-separated string ("backporch,hsync") or as
/// an array of mode names; null for none.
fn ire0_adjust_modes<'de, D: Deserializer<'de>>(
    deserializer: D,
) -> std::result::Result<Option<Vec<CliIre0AdjustMode>>, D::Error> {
    #[derive(Deserialize)]
    #[serde(untagged)]
    enum Modes {
        List(Vec<CliIre0AdjustMode>),
        Text(String),
    }
    let Some(modes) = Option::<Modes>::deserialize(deserializer)? else {
        return Ok(None);
    };
    match modes {
        Modes::List(list) => Ok(Some(list)),
        Modes::Text(text) => text
            .split(',')
            .map(str::trim)
            .filter(|part| !part.is_empty())
            .map(|part| match part.to_ascii_lowercase().as_str() {
                "backporch" => Ok(CliIre0AdjustMode::Backporch),
                "hsync" => Ok(CliIre0AdjustMode::Hsync),
                other => Err(serde::de::Error::custom(format!(
                    "unknown ire0_adjust mode `{other}` (expected backporch, hsync)"
                ))),
            })
            .collect::<std::result::Result<Vec<_>, _>>()
            .map(Some),
    }
}

impl DecodeArgs {
    /// Parse an options JSON object (NULL/empty → all defaults) and apply the
    /// range checks clap performs.
    pub fn from_json(json: Option<&str>) -> Result<Self> {
        let args: Self = match json.map(str::trim) {
            None | Some("") => Self::default(),
            Some(text) => {
                let mut object: serde_json::Map<String, serde_json::Value> =
                    serde_json::from_str(text).context("invalid decoder options JSON")?;
                // The profile tuning keys go to `tuning`, the rest are the CLI's.
                let mut tuning = serde_json::Map::new();
                for param in crate::tuning::PARAMS {
                    if let Some(value) = object.remove(param.key) {
                        if let Some(value) = crate::tuning::normalize(param, &value)? {
                            tuning.insert(param.key.to_string(), value);
                        }
                    }
                }
                let mut args: Self = serde_json::from_value(serde_json::Value::Object(object))
                    .context("invalid decoder options JSON")?;
                args.tuning = tuning;
                args
            }
        };
        args.validate()?;
        Ok(args)
    }

    /// The value checks clap applies to the CLI flags.
    pub fn validate(&self) -> Result<()> {
        if self.sharpness > 100 {
            bail!("sharpness must be in 0..=100, not {}", self.sharpness);
        }
        if self.secam_servo_passes > 2 {
            bail!(
                "secam_servo_passes must be in 0..=2, not {}",
                self.secam_servo_passes
            );
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;

    const SCHEMA: &str = include_str!("../../../resources/decoder-options.json");

    #[test]
    fn schema_keys_match_struct_fields() {
        let schema: Vec<serde_json::Value> = serde_json::from_str(SCHEMA).unwrap();
        let schema_keys: BTreeSet<String> = schema
            .iter()
            .map(|entry| entry["key"].as_str().unwrap().to_string())
            .collect();
        assert_eq!(schema_keys.len(), schema.len(), "duplicate keys in the schema");
        let defaults = serde_json::to_value(DecodeArgs::default()).unwrap();
        let mut struct_keys: BTreeSet<String> = defaults.as_object().unwrap().keys().cloned().collect();
        struct_keys.extend(crate::tuning::PARAMS.iter().map(|p| p.key.to_string()));
        assert_eq!(schema_keys, struct_keys);
    }

    /// `group_switch` names the member that turns an optional parameter
    /// group on (the GUI greys the other members while it reads 0).
    #[test]
    fn schema_group_switches_match_tuning() {
        let schema: Vec<serde_json::Value> = serde_json::from_str(SCHEMA).unwrap();
        for param in crate::tuning::PARAMS {
            let entry = schema.iter().find(|e| e["key"] == param.key).unwrap();
            let switch = crate::tuning::PARAMS
                .iter()
                .find(|s| s.off && !param.off && !param.group.is_empty() && s.group == param.group);
            assert_eq!(entry.get("group_switch").and_then(|v| v.as_str()), switch.map(|s| s.key), "{}", param.key);
        }
    }

    #[test]
    fn schema_entries_are_well_formed() {
        let schema: Vec<serde_json::Value> = serde_json::from_str(SCHEMA).unwrap();
        let defaults = serde_json::to_value(DecodeArgs::default()).unwrap();
        let groups = ["input", "rf_demod", "profile_luma", "profile_rf", "profile_chroma", "profile_levels", "sync_tbc", "chroma_decode", "dropouts", "output"];
        for entry in &schema {
            let key = entry["key"].as_str().unwrap();
            let ty = entry["type"].as_str().unwrap();
            assert!(
                ["bool", "int", "float", "enum", "string"].contains(&ty),
                "{key}: type {ty}"
            );
            assert!(groups.contains(&entry["group"].as_str().unwrap()), "{key}: group");
            assert!(!entry["help"].as_str().unwrap().is_empty(), "{key}: help");
            if ty == "enum" {
                assert!(entry["choices"].as_array().is_some_and(|c| !c.is_empty()), "{key}: choices");
            }
            // A non-null schema default is the CLI default the struct uses.
            let default = &entry["default"];
            if !default.is_null() {
                let mut one = serde_json::Map::new();
                one.insert(key.to_string(), default.clone());
                let parsed = DecodeArgs::from_json(Some(&serde_json::Value::Object(one).to_string()))
                    .unwrap_or_else(|e| panic!("{key}: default does not parse: {e:#}"));
                let reserialized = serde_json::to_value(parsed).unwrap();
                assert_eq!(reserialized[key], defaults[key], "{key}: default differs from the struct");
            } else {
                assert!(defaults[key].is_null(), "{key}: schema default null, struct default {}", defaults[key]);
            }
        }
    }

    #[test]
    fn parse_options() {
        let args = DecodeArgs::from_json(Some(
            r#"{"sharpness": 30, "ire0_adjust": "backporch,hsync", "field_order_action": "drop",
                "wow_interpolation_method": "cubic", "cafc": true, "notch": 4.2,
                "input_format": "s16le"}"#,
        ))
        .unwrap();
        assert_eq!(args.sharpness, 30);
        assert_eq!(
            args.ire0_adjust.as_deref(),
            Some(&[CliIre0AdjustMode::Backporch, CliIre0AdjustMode::Hsync][..])
        );
        assert!(matches!(args.field_order_action, Some(CliFieldOrderAction::Drop)));
        assert!(matches!(args.wow_interpolation_method, CliWowInterpolation::Cubic));
        assert_eq!(args.cafc, Some(true));
        assert!(matches!(args.input_format, CliSampleFormat::S16LE));
        let args = DecodeArgs::from_json(Some(r#"{"ire0_adjust": ["hsync"]}"#)).unwrap();
        assert_eq!(args.ire0_adjust.as_deref(), Some(&[CliIre0AdjustMode::Hsync][..]));
        // Defaults for missing keys, NULL and empty input.
        let args = DecodeArgs::from_json(Some("{}")).unwrap();
        assert_eq!(args.notch_q, 10.0);
        assert_eq!(args.secam_servo_passes, 1);
        assert!(DecodeArgs::from_json(None).is_ok());
        // Errors.
        assert!(DecodeArgs::from_json(Some(r#"{"no_such_option": 1}"#)).is_err());
        assert!(DecodeArgs::from_json(Some(r#"{"sharpness": 101}"#)).is_err());
        assert!(DecodeArgs::from_json(Some(r#"{"secam_servo_passes": 3}"#)).is_err());
        assert!(DecodeArgs::from_json(Some(r#"{"ire0_adjust": "sideways"}"#)).is_err());
        assert!(DecodeArgs::from_json(Some(r#"{"field_order_action": "Detect"}"#)).is_err());
    }
}
