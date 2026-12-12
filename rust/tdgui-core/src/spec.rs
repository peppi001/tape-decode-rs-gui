//! A resolved decode configuration: profile + options + source rate →
//! `DecodeRequest` → `DecoderSpec` (plan §3.3, §4.7).

use std::path::Path;
use std::sync::atomic::AtomicBool;
use std::sync::{Arc, Mutex};

use anyhow::{Context as _, Result};
use tape_decode::{ColorSystem, DecodeRequest, DecoderMetadata, DecoderSpec, LineSystem};

use crate::cli::{build_request, resolve_profile, run_secam_calibration, wants_secam_calibration};
use crate::metadata::metadata_to_tbc;
use crate::options::DecodeArgs;
use crate::profiles::{flatten_profile, profile_names};
use crate::source::SourceDesc;
use crate::spec_metadata::metadata_for_request;

/// Profile and decode-independent facts about the output, known as soon as the
/// spec is built.
#[derive(Clone)]
pub struct VideoInfo {
    pub metadata: DecoderMetadata,
    /// The video standard's colour system of the profile ("PAL", "NTSC",
    /// "SECAM", "MONOCHROME"), independent of how chroma is carried.
    pub color_system: &'static str,
    pub is_525: bool,
    pub rf_hz: f64,
    pub field_rate: f64,
    pub rf_samples_per_field: u64,
    pub has_chroma: bool,
    pub chroma_phase_continuous: bool,
}

pub struct Spec {
    pub args: DecodeArgs,
    pub request: DecodeRequest,
    pub spec: Arc<DecoderSpec>,
    pub rf_hz: f64,
    pub info: VideoInfo,
    pub(crate) crosshatch: Option<crate::crosshatch::Config>,
    /// Whether `--secam-servo-passes 2` calibration applies.
    pub needs_secam_calibration: bool,
    /// The calibrated spec for preview sessions, computed once on first use.
    preview_calibrated: Mutex<Option<Arc<DecoderSpec>>>,
}

const PHASE_QUIET_NAME: &str = "PAL_VHS_LP_phase_quiet_fir";
const PHASE_QUIET_JSON: &str = include_str!("PAL_VHS_LP_phase_quiet_fir.json");

/// Resolve the optional built-in LP base, then apply explicit GUI overrides
/// in the usual tuning path. The source tape format itself is unchanged.
pub(crate) fn profile_json_for_options(profile: &str, args: &DecodeArgs) -> Result<serde_json::Value> {
    if profile == "PAL_VHS_LP" && args.phase_quiet_profile {
        return load_profile_json(PHASE_QUIET_NAME);
    }
    load_profile_json(profile)
}

/// Resolve a profile name, or a path to a profile JSON file when the argument
/// is not an embedded profile name and names an existing file / ends in .json.
pub fn load_profile_arg(profile: &str) -> Result<tape_decode::DecodeProfile> {
    if profile == PHASE_QUIET_NAME {
        return Ok(serde_json::from_str(PHASE_QUIET_JSON)?);
    }
    let names = profile_names()?;
    if names.iter().any(|name| name == profile) {
        return resolve_profile(Some(profile), None);
    }
    let path = Path::new(profile);
    if path.is_file() || profile.ends_with(".json") {
        return resolve_profile(None, Some(path));
    }
    anyhow::bail!("unknown profile: {profile}")
}

/// Like [`load_profile_arg`], the flattened profile JSON (before it is
/// deserialized; the profile tuning options apply to it).
pub fn load_profile_json(profile: &str) -> Result<serde_json::Value> {
    if profile == PHASE_QUIET_NAME {
        return Ok(serde_json::from_str(PHASE_QUIET_JSON)?);
    }
    let names = profile_names()?;
    if names.iter().any(|name| name == profile) {
        return flatten_profile(Some(profile), None);
    }
    let path = Path::new(profile);
    if path.is_file() || profile.ends_with(".json") {
        return flatten_profile(None, Some(path));
    }
    anyhow::bail!("unknown profile: {profile}")
}

impl Spec {
    pub fn new(source: &SourceDesc, profile: &str, options_json: Option<&str>) -> Result<Self> {
        let args = DecodeArgs::from_json(options_json)?;
        let mut profile_json = profile_json_for_options(profile, &args)?;
        let profile = crate::tuning::apply(&args.tuning, &mut profile_json)
            .with_context(|| format!("failed to load profile {profile}"))?;
        let request = build_request(&args, profile, source.rf_mhz());
        let spec = Arc::new(DecoderSpec::new_with_luma_fir_eq(&request, args.luma_fir_eq).context("invalid decoder settings")?);
        let needs_secam_calibration = wants_secam_calibration(&args, &request, &spec);
        let sys = &request.decode_profile.sys_params;
        let info = VideoInfo {
            metadata: metadata_for_request(&request),
            color_system: match sys.color_system {
                ColorSystem::Ntsc => "NTSC",
                ColorSystem::Pal => "PAL",
                ColorSystem::Secam => "SECAM",
                ColorSystem::Monochrome => "MONOCHROME",
            },
            is_525: sys.frame_lines == LineSystem::Line525,
            rf_hz: source.rf_hz,
            field_rate: sys.fps * 2.0,
            rf_samples_per_field: spec.samples_per_field(),
            has_chroma: spec.decodes_chroma() && !request.skip_chroma,
            chroma_phase_continuous: spec.chroma_phase_continuous(),
        };
        let crosshatch=crate::crosshatch::Config::new(&args.crosshatch_settings,&args.chroma_alignment_settings,&args.luma_deringing_settings,&info)?;
        Ok(Self {
            crosshatch,
            args,
            request,
            spec,
            rf_hz: source.rf_hz,
            info,
            needs_secam_calibration,
            preview_calibrated: Mutex::new(None),
        })
    }

    /// Calibrate the SECAM servo at `start_offset` like the CLI's
    /// `--secam-servo-passes 2` does at `--offset` (opening its own reader), or
    /// return the plain spec when no calibration applies.
    pub fn calibrated_at(
        &self,
        source: &SourceDesc,
        start_offset: u64,
        cancel: Option<&AtomicBool>,
    ) -> Result<Arc<DecoderSpec>> {
        if !self.needs_secam_calibration {
            return Ok(Arc::clone(&self.spec));
        }
        let mut reader = source.open_reader()?;
        let (_, spec) = run_secam_calibration(
            self.request.clone(),
            Arc::clone(&self.spec),
            self.args.luma_fir_eq,
            &mut reader,
            start_offset,
            cancel,
        )?;
        Ok(spec)
    }

    /// The spec preview sessions use: calibrated once, at the first session's
    /// start, when SECAM two-pass calibration applies.
    pub fn preview_spec(
        &self,
        source: &SourceDesc,
        start_offset: u64,
        cancel: Option<&AtomicBool>,
    ) -> Result<Arc<DecoderSpec>> {
        if !self.needs_secam_calibration {
            return Ok(Arc::clone(&self.spec));
        }
        let mut cached = self.preview_calibrated.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(spec) = cached.as_ref() {
            return Ok(Arc::clone(spec));
        }
        let spec = self.calibrated_at(source, start_offset, cancel)?;
        if !cancel.is_some_and(|c| c.load(std::sync::atomic::Ordering::Relaxed)) {
            *cached = Some(Arc::clone(&spec));
        }
        Ok(spec)
    }

    /// A complete `.tbc.json` document for `fields_json_array` (a JSON array of
    /// field objects as `td_field_info_json` writes them), byte-identical to the
    /// CLI's when the fields are.
    pub fn tbc_json(&self, fields_json_array: &str) -> Result<String> {
        let fields = fields_json_array.trim();
        let parsed: Vec<serde::de::IgnoredAny> =
            serde_json::from_str(fields).context("fields must be a JSON array")?;
        let tail = serde_json::to_vec(&metadata_to_tbc(&self.info.metadata, parsed.len()))?;
        let mut out = String::with_capacity(fields.len() + tail.len() + 16);
        out.push_str("{\"fields\":");
        out.push_str(fields);
        out.push(',');
        out.push_str(std::str::from_utf8(&tail[1..tail.len() - 1])?);
        out.push_str("}\n");
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::source::InputFormat;

    pub(crate) fn dummy_source(rf_hz: f64) -> SourceDesc {
        SourceDesc {
            path: "/dev/null".into(),
            format: InputFormat::S16Le,
            rf_hz,
            len_samples: 0,
            flac_header: None,
            warnings: Vec::new(),
        }
    }

    #[test]
    fn every_profile_builds() {
        for name in profile_names().unwrap() {
            let spec = Spec::new(&dummy_source(40e6), &name, None)
                .unwrap_or_else(|e| panic!("{name}: {e:#}"));
            let m = &spec.info.metadata;
            assert!(m.field_width > 0 && m.field_height > 0, "{name}");
            assert!(m.black_16b_ire < m.white_16b_ire, "{name}");
        }
    }

    #[test]
    fn custom_motor_fir_requires_opt_in() {
        let source = dummy_source(40e6);
        let reference = Spec::new(&source, "PAL_VHS", None).unwrap();
        assert!(!reference.args.luma_fir_eq);
        assert!(!reference.request.legacy_chroma_agc);
        let filter = r#"[{"kind":"Fir","sample_rate_hz":17897727.3,"anchor":1,"taps":[-0.1,1.0,0.1]}]"#;
        let options = serde_json::json!({"luma_fir_eq": true, "legacy_chroma_agc": true,
                                        "video_custom_luma_filters": filter}).to_string();
        let modified = Spec::new(&source, "PAL_VHS", Some(&options)).unwrap();
        assert!(modified.args.luma_fir_eq && modified.request.legacy_chroma_agc);
        let bad_filter = r#"[{"kind":"Fir","sample_rate_hz":17897727.3,"anchor":9,"taps":[1.0]}]"#;
        let disabled = serde_json::json!({"video_custom_luma_filters": bad_filter}).to_string();
        let enabled = serde_json::json!({"video_custom_luma_filters": bad_filter, "luma_fir_eq": true}).to_string();
        assert!(Spec::new(&source, "PAL_VHS", Some(&disabled)).is_ok());
        assert!(Spec::new(&source, "PAL_VHS", Some(&enabled)).is_err());
    }

    #[test]
    fn custom_motor_phase_quiet_profile_preserves_original() {
        let options = r#"{"phase_quiet_profile":true,"luma_fir_eq":true}"#;
        let expected: serde_json::Value = serde_json::from_str(PHASE_QUIET_JSON).unwrap();
        let args = DecodeArgs::from_json(Some(options)).unwrap();
        assert_eq!(profile_json_for_options("PAL_VHS_LP", &args).unwrap(), expected);
        let filters = expected["decoder_params"]["video_custom_luma_filters"].as_array().unwrap();
        assert_eq!(filters[0]["kind"], "Analog");
        assert_eq!(filters[1]["kind"], "Fir");
        assert_eq!(filters[1]["sample_rate_hz"], 17897727.3);
        assert_eq!(filters[1]["anchor"], 24);
        assert_eq!(filters[1]["taps"].as_array().unwrap().len(), 49);
        for rate in [17897727.3, 40e6] {
            let spec=Spec::new(&dummy_source(rate), "PAL_VHS_LP", Some(options)).unwrap();
            assert!(spec.args.luma_fir_eq);
        }
        let exported=crate::fir_optimizer::resolved_profile("PAL_VHS_LP", options).unwrap();
        assert_eq!(exported, expected);
        assert_eq!(profile_json_for_options("PAL_VHS", &args).unwrap(),load_profile_json("PAL_VHS").unwrap());
        assert_eq!(profile_json_for_options("PAL_VHS_LP", &DecodeArgs::default()).unwrap(),load_profile_json("PAL_VHS_LP").unwrap());
    }

    #[test]
    fn pal_vhs_params() {
        let spec = Spec::new(&dummy_source(40e6), "PAL_VHS", None).unwrap();
        assert_eq!(spec.info.metadata.system, "PAL");
        assert_eq!(spec.info.color_system, "PAL");
        assert!(spec.info.has_chroma);
        assert_eq!(spec.info.field_rate, 50.0);
        assert_eq!(spec.info.rf_samples_per_field, 800_001);
        let luma_only = Spec::new(&dummy_source(40e6), "PAL_VHS", Some(r#"{"skip_chroma":true}"#)).unwrap();
        assert!(!luma_only.info.has_chroma);
    }

    #[test]
    fn tbc_json_shape() {
        let spec = Spec::new(&dummy_source(40e6), "PAL_VHS", None).unwrap();
        let doc = spec.tbc_json("[]").unwrap();
        assert!(doc.starts_with("{\"fields\":[],\"pcmAudioParameters\":{"));
        assert!(doc.ends_with("}}\n"));
        let v: serde_json::Value = serde_json::from_str(&doc).unwrap();
        assert_eq!(v["videoParameters"]["numberOfSequentialFields"], 0);
        assert!(spec.tbc_json("{}").is_err());
    }
}
