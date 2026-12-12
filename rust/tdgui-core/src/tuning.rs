//! Profile tuning: GUI options that override the tape profile's parameters
//! (`decoder_params`, the `decode_options` without a CLI flag, and the level
//! and deviation entries of `sys_params`). tape-decode has no CLI flags for
//! these; on the command line they are set in a `--profile-file`.
//!
//! The option keys are vhs-decode's `rf_params` / `sys_params` names where
//! vhs-decode has the parameter (a vhs-decode params file maps onto them one
//! to one, see the GUI's "Import vhs-decode Parameters…"). A null option keeps
//! the profile's value.
//!
//! The overrides are applied to the flattened profile JSON before it is
//! deserialized, through the table [`PARAMS`]: each option names its JSON
//! path. Parameters the profile may leave unset (`null`) are shown as the
//! value with the same effect (`none`); members of an optional parameter
//! group (`group`) turn the whole group off when the member marked `off` is
//! set to 0.
//!
//! UPDATING tape-decode-rs: the keys are hardcoded here. Check
//! `DecoderParams`, `NonlinearParams`, `DecodeOptions` and `SysParams` in
//! third_party/tape-decode-rs/crates/tape-decode/src/request.rs against
//! [`PARAMS`] and resources/decoder-options.json; the test
//! `every_profile_parameter_is_covered` fails for a parameter an embedded
//! profile sets that is not here (see docs/UPSTREAM.md).

use anyhow::{bail, Context as _, Result};
use serde_json::{json, Map, Value};
use tape_decode::{DecodeProfile, ShelfKind, VideoLumaFilter};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    Float,
    Int,
    Bool,
    /// `video_custom_luma_filters`: a JSON array (see [`parse_luma_filters`]).
    LumaFilters,
    /// `chroma_rotation`: "a, b" or "none".
    Rotation,
}

/// The value of a parameter a profile leaves out (serde defaults).
#[derive(Clone, Copy, Debug)]
pub enum Missing {
    Null,
    Bool(bool),
    Num(f64),
}

#[derive(Debug)]
pub struct Param {
    pub key: &'static str,
    pub path: &'static [&'static str],
    pub kind: Kind,
    /// The value that stands for an unset (`null`) leaf, both ways.
    pub none: Option<f64>,
    /// The optional parameter group (object) this is a member of.
    pub group: &'static [&'static str],
    /// Setting this member to 0 turns the group off (`null`).
    pub off: bool,
    pub missing: Missing,
}

const DP: &str = "decoder_params";
const NL: &str = "nonlinear";
const SP: &str = "sys_params";
const DO: &str = "decode_options";

const fn p(key: &'static str, path: &'static [&'static str], kind: Kind) -> Param {
    Param { key, path, kind, none: None, group: &[], off: false, missing: Missing::Null }
}
const fn none(mut param: Param, value: f64) -> Param {
    param.none = Some(value);
    param
}
const fn member(mut param: Param, group: &'static [&'static str], off: bool) -> Param {
    param.group = group;
    param.off = off;
    param
}
const fn missing(mut param: Param, value: Missing) -> Param {
    param.missing = value;
    param
}

use Kind::{Bool, Float, Int};

/// Every profile tuning option, in schema order.
pub const PARAMS: &[Param] = &[
    // --- Luma & de-emphasis ---
    member(p("deemph_gain", &[DP, "deemph", "gain"], Float), &[DP, "deemph"], false),
    member(p("deemph_mid", &[DP, "deemph", "mid"], Float), &[DP, "deemph"], false),
    member(p("deemph_q", &[DP, "deemph", "q"], Float), &[DP, "deemph"], false),
    p("use_sub_deemphasis", &[DP, NL, "use_sub_deemphasis"], Bool),
    p("nonlinear_highpass_freq", &[DP, NL, "highpass_freq"], Float),
    p("nonlinear_highpass_limit_h", &[DP, NL, "highpass_limit_h"], Float),
    p("nonlinear_highpass_limit_l", &[DP, NL, "highpass_limit_l"], Float),
    none(p("nonlinear_bandpass_upper", &[DP, NL, "bandpass_upper"], Float), 0.0),
    p("nonlinear_bandpass_order", &[DP, NL, "bandpass_order"], Int),
    p("nonlinear_amp_lpf_freq", &[DP, NL, "amp_lpf_freq"], Float),
    p("nonlinear_exp_scaling", &[DP, NL, "exp_scaling"], Float),
    none(p("nonlinear_scaling_1", &[DP, NL, "scaling_1"], Float), 1.0),
    none(p("nonlinear_scaling_2", &[DP, NL, "scaling_2"], Float), 1.0),
    member(p("nonlinear_logistic_mid", &[DP, NL, "logistic", "mid"], Float), &[DP, NL, "logistic"], false),
    member(p("nonlinear_logistic_rate", &[DP, NL, "logistic", "rate"], Float), &[DP, NL, "logistic"], true),
    none(p("nonlinear_static_factor", &[DP, NL, "static_factor"], Float), 0.0),
    none(p("nonlinear_deviation", &[SP, "nonlinear_deviation"], Float), 0.0),
    p("video_lpf_freq", &[DP, "video_lpf_freq"], Float),
    p("video_lpf_order", &[DP, "video_lpf_order"], Int),
    p("video_lpf_supergauss", &[DP, "video_lpf_supergauss"], Bool),
    p("video_custom_luma_filters", &[DP, "video_custom_luma_filters"], Kind::LumaFilters),
    member(p("video_eq_loband_corner", &[DP, "video_eq", "loband", "corner"], Float), &[DP, "video_eq"], true),
    member(p("video_eq_loband_transition", &[DP, "video_eq", "loband", "transition"], Float), &[DP, "video_eq"], false),
    member(p("video_eq_loband_order_limit", &[DP, "video_eq", "loband", "order_limit"], Int), &[DP, "video_eq"], false),
    // --- RF filters ---
    member(p("video_bpf_low", &[DP, "video_bpf", "low"], Float), &[DP, "video_bpf"], false),
    member(p("video_bpf_high", &[DP, "video_bpf", "high"], Float), &[DP, "video_bpf"], true),
    member(p("video_bpf_order", &[DP, "video_bpf", "order"], Int), &[DP, "video_bpf"], false),
    p("video_lpf_extra", &[DP, "video_lpf_extra"], Float),
    p("video_lpf_extra_order", &[DP, "video_lpf_extra_order"], Int),
    p("video_hpf_extra", &[DP, "video_hpf_extra"], Float),
    p("video_hpf_extra_order", &[DP, "video_hpf_extra_order"], Int),
    member(p("video_rf_peak_freq", &[DP, "video_rf_peak", "freq"], Float), &[DP, "video_rf_peak"], false),
    member(p("video_rf_peak_gain", &[DP, "video_rf_peak", "gain"], Float), &[DP, "video_rf_peak"], true),
    member(p("video_rf_peak_bandwidth", &[DP, "video_rf_peak", "bandwidth"], Float), &[DP, "video_rf_peak"], false),
    member(p("boost_bpf_low", &[DP, "boost_bpf", "low"], Float), &[DP, "boost_bpf"], false),
    member(p("boost_bpf_high", &[DP, "boost_bpf", "high"], Float), &[DP, "boost_bpf"], true),
    member(p("boost_bpf_mult", &[DP, "boost_bpf", "mult"], Float), &[DP, "boost_bpf"], false),
    member(p("boost_rf_linear_0", &[DP, "boost_ramp", "rf_linear_0"], Float), &[DP, "boost_ramp"], false),
    member(p("boost_rf_linear_20", &[DP, "boost_ramp", "rf_linear_20"], Float), &[DP, "boost_ramp"], false),
    member(p("start_rf_linear", &[DP, "boost_ramp", "start_freq"], Float), &[DP, "boost_ramp"], false),
    member(p("fm_audio_channel_0_freq", &[DP, "fm_audio_channels", "channel_0_freq"], Float), &[DP, "fm_audio_channels"], true),
    member(p("fm_audio_channel_1_freq", &[DP, "fm_audio_channels", "channel_1_freq"], Float), &[DP, "fm_audio_channels"], false),
    missing(p("use_fsc_notch_filter", &[DO, "use_fsc_notch_filter"], Bool), Missing::Bool(false)),
    // --- Chroma ---
    missing(p("is_composite_color", &[DP, "is_composite_color"], Bool), Missing::Bool(false)),
    p("color_under_carrier", &[DP, "color_under_carrier"], Float),
    p("chroma_bpf_lower", &[DP, "chroma_bpf_lower"], Float),
    p("chroma_bpf_upper", &[DP, "chroma_bpf_upper"], Float),
    p("chroma_bpf_order", &[DP, "chroma_bpf_order"], Int),
    p("chroma_audio_notch_freq", &[DP, "chroma_audio_notch_freq"], Float),
    missing(p("chroma_deemphasis_enabled", &[DP, "chroma_deemphasis_enabled"], Bool), Missing::Bool(false)),
    none(p("chroma_conversion_lo", &[DP, "chroma_conversion_lo"], Float), 0.0),
    none(p("chroma_carrier_mult", &[DP, "chroma_carrier_mult"], Int), 0.0),
    p("chroma_rotation", &[DP, "chroma_rotation"], Kind::Rotation),
    p("chroma_offset", &[DP, "chroma_offset"], Float),
    missing(p("chroma_afc_fine_tune_fh_ratio", &[DO, "chroma_afc_fine_tune_fh_ratio"], Float), Missing::Num(0.25)),
    // --- Levels ---
    p("ire0", &[SP, "ire0"], Float),
    p("hz_ire", &[SP, "hz_ire"], Float),
    p("vsync_ire", &[SP, "vsync_ire"], Float),
    none(p("burst_abs_ref", &[SP, "burst_abs_ref"], Float), 0.0),
];

pub fn param(key: &str) -> Option<&'static Param> {
    PARAMS.iter().find(|param| param.key == key)
}

/// Check an option value and bring it to its JSON type (an integer for an
/// int option given as 6.0). `None` for null (the profile's value).
pub fn normalize(param: &Param, value: &Value) -> Result<Option<Value>> {
    if value.is_null() {
        return Ok(None);
    }
    let key = param.key;
    Ok(Some(match param.kind {
        Kind::Float => json!(value.as_f64().with_context(|| format!("{key} must be a number"))?),
        Kind::Int => {
            let v = value.as_f64().with_context(|| format!("{key} must be a number"))?;
            if v < 0.0 || v.fract() != 0.0 {
                bail!("{key} must be a whole number of 0 or more, not {v}");
            }
            json!(v as u64)
        }
        Kind::Bool => json!(value.as_bool().with_context(|| format!("{key} must be true or false"))?),
        Kind::LumaFilters | Kind::Rotation => {
            let text = value.as_str().with_context(|| format!("{key} must be a string"))?;
            if text.trim().is_empty() {
                return Ok(None);
            }
            // Parse now, so a bad value is reported with the options.
            to_profile(param, &json!(text))?;
            json!(text)
        }
    }))
}

/// An option value as the profile JSON value.
fn to_profile(param: &Param, value: &Value) -> Result<Value> {
    match param.kind {
        Kind::LumaFilters => {
            let filters = parse_luma_filters(value.as_str().unwrap_or_default())?;
            Ok(if filters.is_empty() { Value::Null } else { luma_filters_profile_json(&filters) })
        }
        Kind::Rotation => parse_rotation(value.as_str().unwrap_or_default()),
        _ => match (param.none, value.as_f64()) {
            (Some(none), Some(v)) if v == none => Ok(Value::Null),
            _ => Ok(value.clone()),
        },
    }
}

/// A profile JSON value as the option value.
fn from_profile(param: &Param, value: Option<&Value>) -> Value {
    let value = match value {
        None => match param.missing {
            Missing::Null => &Value::Null,
            Missing::Bool(b) => return json!(b),
            Missing::Num(n) => return json!(n),
        },
        Some(v) => v,
    };
    match param.kind {
        Kind::LumaFilters => {
            let filters = match value {
                Value::Array(items) => items.iter().filter_map(|item| parse_luma_filter(item).ok()).collect(),
                _ => Vec::new(),
            };
            json!(luma_filters_text(&filters))
        }
        Kind::Rotation => match value.as_array() {
            Some(pair) if pair.len() == 2 => json!(format!("{}, {}", pair[0], pair[1])),
            _ => json!("none"),
        },
        _ if value.is_null() => param.none.map_or(Value::Null, |n| match param.kind {
            Kind::Int => json!(n as u64),
            _ => json!(n),
        }),
        _ => value.clone(),
    }
}

fn get<'a>(root: &'a Value, path: &[&str]) -> Option<&'a Value> {
    path.iter().try_fold(root, |node, key| node.get(key))
}

/// The object at `path`, created (with the objects on the way) when it is
/// missing or null.
fn object_at<'a>(root: &'a mut Value, path: &[&str]) -> Result<&'a mut Map<String, Value>> {
    let mut node = root;
    for key in path {
        let obj = node.as_object_mut().context("profile parameter path is not an object")?;
        let next = obj.entry(key.to_string()).or_insert(Value::Null);
        if next.is_null() {
            *next = Value::Object(Map::new());
        }
        node = next;
    }
    node.as_object_mut().context("profile parameter path is not an object")
}

fn set_null(root: &mut Value, path: &[&str]) {
    let (last, parent) = path.split_last().expect("non-empty path");
    let mut node = root;
    for key in parent {
        match node.get_mut(*key) {
            Some(next) => node = next,
            None => return,
        }
    }
    if let Some(obj) = node.as_object_mut() {
        obj.insert(last.to_string(), Value::Null);
    }
}

/// Apply the tuning options (`options`: option key → value, as
/// [`normalize`] returns them) to a flattened profile JSON and deserialize it.
pub fn apply(options: &Map<String, Value>, profile: &mut Value) -> Result<DecodeProfile> {
    let mut created: Vec<&'static [&'static str]> = Vec::new();
    let mut off: Vec<&'static [&'static str]> = Vec::new();
    // A group the profile does not use stays off while its switch (the `off`
    // member) is not set to a non-zero value: the other members alone are
    // ignored, as the GUI shows them (unavailable while the switch reads 0).
    let dormant: Vec<&'static [&'static str]> = PARAMS
        .iter()
        .filter(|param| param.off && get(profile, param.group).is_none_or(Value::is_null))
        .filter(|switch| options.get(switch.key).and_then(Value::as_f64).is_none_or(|v| v == 0.0))
        .map(|switch| switch.group)
        .collect();
    for param in PARAMS {
        let Some(value) = options.get(param.key) else { continue };
        if dormant.contains(&param.group) {
            continue;
        }
        if param.off && value.as_f64() == Some(0.0) {
            off.push(param.group);
            continue;
        }
        if !param.group.is_empty() && get(profile, param.group).is_none_or(Value::is_null) {
            created.push(param.group);
        }
        let (leaf, parent) = param.path.split_last().expect("non-empty path");
        let target = to_profile(param, value)?;
        object_at(profile, parent)?.insert(leaf.to_string(), target);
    }
    for group in &off {
        set_null(profile, group);
    }
    serde_json::from_value(profile.clone()).map_err(|error| {
        let error = anyhow::Error::new(error);
        match created.iter().copied().find(|group| !off.contains(group)) {
            Some(group) => {
                let keys: Vec<&str> = PARAMS.iter().filter(|p| p.group == group).map(|p| p.key).collect();
                error.context(format!(
                    "the tape profile has no {}: set {} together",
                    group.last().unwrap(),
                    keys.join(", ")
                ))
            }
            None => error.context("invalid profile parameters"),
        }
    })
}

/// The profile's values of the tuning options (what "Auto" stands for), keyed
/// like the options.
pub fn profile_values(profile: &Value) -> Map<String, Value> {
    PARAMS
        .iter()
        .map(|param| {
            let group_off = !param.group.is_empty() && get(profile, param.group).is_none_or(Value::is_null);
            let value = if group_off {
                // A group the profile does not use: its off member shows 0.
                if param.off { json!(0.0) } else { Value::Null }
            } else {
                from_profile(param, get(profile, param.path))
            };
            (param.key.to_string(), value)
        })
        .collect()
}

/// "a, b" / "[a, b]" → [a, b]; "none" / "[]" → null.
fn parse_rotation(text: &str) -> Result<Value> {
    let inner = text.trim().trim_start_matches('[').trim_end_matches(']').trim();
    if inner.is_empty() || inner.eq_ignore_ascii_case("none") || inner.eq_ignore_ascii_case("null") {
        return Ok(Value::Null);
    }
    let bad = || format!("chroma rotation: expected two whole numbers (\"2, 0\") or none, not \"{text}\"");
    let parts: Vec<i64> = inner
        .split(',')
        .map(|part| part.trim().parse::<i64>())
        .collect::<std::result::Result<_, _>>()
        .with_context(bad)?;
    if parts.len() != 2 {
        bail!(bad());
    }
    Ok(json!(parts))
}

/// Parse a JSON array of custom luma filters, in vhs-decode's form
/// (`{"type": "analog", "zeros_tau": [...], "poles_tau": [...]}`,
/// `{"type": "highshelf" | "lowshelf", "gain", "midfreq", "q"}`) or in
/// tape-decode's profile form (`"kind": "Analog" | "Shelf"`, `"shelf_kind"`).
/// The fork also accepts `{"kind":"Fir","sample_rate_hz":...,"anchor":...,"taps":[...]}`.
pub fn parse_luma_filters(text: &str) -> Result<Vec<VideoLumaFilter>> {
    let value: Value = serde_json::from_str(text).context("custom luma filters: invalid JSON")?;
    let Value::Array(items) = value else {
        bail!("custom luma filters: expected a JSON array of filters");
    };
    items
        .iter()
        .enumerate()
        .map(|(i, item)| parse_luma_filter(item).with_context(|| format!("custom luma filter {}", i + 1)))
        .collect()
}

fn parse_luma_filter(item: &Value) -> Result<VideoLumaFilter> {
    let obj = item.as_object().context("expected an object")?;
    let num = |key: &str| -> Result<f64> {
        obj.get(key).and_then(Value::as_f64).with_context(|| format!("`{key}` must be a number"))
    };
    let taus = |key: &str| -> Result<Vec<f64>> {
        obj.get(key)
            .and_then(Value::as_array)
            .with_context(|| format!("`{key}` must be an array of numbers"))?
            .iter()
            .map(|v| v.as_f64().with_context(|| format!("`{key}` must be an array of numbers")))
            .collect()
    };
    let kind = match (obj.get("type"), obj.get("kind")) {
        (Some(Value::String(t)), _) => t.to_ascii_lowercase(),
        (_, Some(Value::String(k))) if k.eq_ignore_ascii_case("shelf") => {
            match obj.get("shelf_kind").and_then(Value::as_str) {
                Some(s) if s.eq_ignore_ascii_case("high") => "highshelf".into(),
                Some(s) if s.eq_ignore_ascii_case("low") => "lowshelf".into(),
                _ => bail!("`shelf_kind` must be \"High\" or \"Low\""),
            }
        }
        (_, Some(Value::String(k))) => k.to_ascii_lowercase(),
        _ => bail!("missing `type` (analog, highshelf, lowshelf or fir)"),
    };
    let shelf = |shelf_kind| -> Result<VideoLumaFilter> {
        Ok(VideoLumaFilter::Shelf { shelf_kind, gain: num("gain")?, midfreq: num("midfreq")?, q: num("q")? })
    };
    match kind.as_str() {
        "analog" => Ok(VideoLumaFilter::Analog { zeros_tau: taus("zeros_tau")?, poles_tau: taus("poles_tau")? }),
        "highshelf" => shelf(ShelfKind::High),
        "lowshelf" => shelf(ShelfKind::Low),
        "fir" => {
            let anchor = obj.get("anchor").and_then(Value::as_u64)
                .and_then(|v| usize::try_from(v).ok()).context("FIR anchor must be a non-negative integer")?;
            Ok(VideoLumaFilter::Fir { sample_rate_hz: num("sample_rate_hz")?, anchor, taps: taus("taps")? })
        }
        other => bail!("unknown filter type `{other}` (expected analog, highshelf, lowshelf or fir)"),
    }
}

/// Custom luma filters as compact vhs-decode-form JSON ("[]" for none).
pub fn luma_filters_text(filters: &[VideoLumaFilter]) -> String {
    let items: Vec<Value> = filters
        .iter()
        .map(|filter| match filter {
            VideoLumaFilter::Analog { zeros_tau, poles_tau } => {
                json!({"type": "analog", "zeros_tau": zeros_tau, "poles_tau": poles_tau})
            }
            VideoLumaFilter::Fir { sample_rate_hz, anchor, taps } => json!({
                "type": "fir", "sample_rate_hz": sample_rate_hz, "anchor": anchor, "taps": taps,
            }),
            VideoLumaFilter::Shelf { shelf_kind, gain, midfreq, q } => json!({
                "type": match shelf_kind { ShelfKind::High => "highshelf", ShelfKind::Low => "lowshelf" },
                "gain": gain, "midfreq": midfreq, "q": q,
            }),
        })
        .collect();
    Value::Array(items).to_string()
}

/// Custom luma filters in the profile's form.
fn luma_filters_profile_json(filters: &[VideoLumaFilter]) -> Value {
    Value::Array(
        filters
            .iter()
            .map(|filter| match filter {
                VideoLumaFilter::Analog { zeros_tau, poles_tau } => {
                    json!({"kind": "Analog", "zeros_tau": zeros_tau, "poles_tau": poles_tau})
                }
                VideoLumaFilter::Fir { sample_rate_hz, anchor, taps } => json!({
                    "kind": "Fir", "sample_rate_hz": sample_rate_hz, "anchor": anchor, "taps": taps,
                }),
                VideoLumaFilter::Shelf { shelf_kind, gain, midfreq, q } => json!({
                    "kind": "Shelf",
                    "shelf_kind": match shelf_kind { ShelfKind::High => "High", ShelfKind::Low => "Low" },
                    "gain": gain, "midfreq": midfreq, "q": q,
                }),
            })
            .collect(),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::options::DecodeArgs;
    use crate::spec::load_profile_json;

    fn options(json: &str) -> Map<String, Value> {
        DecodeArgs::from_json(Some(json)).unwrap().tuning
    }

    #[test]
    fn overrides_apply() {
        let mut json = load_profile_json("PAL_SVHS").unwrap();
        let o = options(
            r#"{"deemph_gain": 13.0, "deemph_mid": 273755.82, "deemph_q": 0.462088186,
                "nonlinear_bandpass_upper": 0, "nonlinear_static_factor": 0.0,
                "nonlinear_logistic_rate": 10.0, "video_lpf_freq": 4805000,
                "video_lpf_order": 12.0, "video_lpf_supergauss": false, "use_sub_deemphasis": false,
                "nonlinear_highpass_limit_h": 3.0, "video_rf_peak_gain": 0, "chroma_rotation": "1, 2",
                "ire0": 7.5, "chroma_afc_fine_tune_fh_ratio": 0.3,
                "video_custom_luma_filters": "[{\"poles_tau\": [8.825e-07, 8.876e-08, 1.718e-08], \"type\": \"analog\", \"zeros_tau\": [1.305e-06, 6.383e-08]}, {\"gain\": 4.0, \"midfreq\": 2000000, \"q\": 0.4967045, \"type\": \"highshelf\"}]"}"#,
        );
        let profile = apply(&o, &mut json).unwrap();
        let p = &profile.decoder_params;
        let d = p.deemph.as_ref().unwrap();
        assert_eq!((d.gain, d.mid, d.q), (13.0, 273755.82, 0.462088186));
        assert!(p.nonlinear.bandpass_upper.is_none());
        assert_eq!(p.nonlinear.static_factor, None);
        assert!(!p.nonlinear.use_sub_deemphasis);
        assert_eq!(p.nonlinear.highpass_limit_h, 3.0);
        assert_eq!(p.nonlinear.logistic.as_ref().unwrap().rate, 10.0);
        assert_eq!(p.video_lpf_freq, 4805000.0);
        assert_eq!(p.video_lpf_order, 12);
        assert!(!p.video_lpf_supergauss);
        assert!(p.video_rf_peak.is_none());
        assert_eq!(p.chroma_rotation, Some([1, 2]));
        assert_eq!(profile.sys_params.ire0, 7.5);
        assert_eq!(profile.decode_options.chroma_afc_fine_tune_fh_ratio, 0.3);
        let filters = p.video_custom_luma_filters.as_ref().unwrap();
        assert_eq!(filters.len(), 2);
        assert!(matches!(
            filters[1],
            VideoLumaFilter::Shelf { shelf_kind: ShelfKind::High, midfreq, .. } if midfreq == 2e6
        ));
        // The overridden profile still builds a decoder.
        let request = crate::cli::build_request(&DecodeArgs::default(), profile, 40.0);
        tape_decode::DecoderSpec::new(&request).unwrap();
    }

    #[test]
    fn profile_values_round_trip_every_profile() {
        for name in crate::profiles::profile_names().unwrap() {
            let json = load_profile_json(&name).unwrap();
            let before = profile_values(&json);
            assert_eq!(before.len(), PARAMS.len());
            // Setting every option to the profile's value changes nothing.
            let mut all = before.clone();
            all.retain(|_, v| !v.is_null());
            let o = DecodeArgs::from_json(Some(&Value::Object(all).to_string())).unwrap().tuning;
            let mut changed = json.clone();
            apply(&o, &mut changed).unwrap_or_else(|e| panic!("{name}: {e:#}"));
            assert_eq!(profile_values(&changed), before, "{name}");
        }
    }

    /// Drift guard for tape-decode-rs updates: every parameter any embedded
    /// profile sets in `decoder_params` / `decode_options` is in [`PARAMS`]
    /// (or has a CLI flag). When this fails after a submodule bump, add the
    /// new parameter to `PARAMS` and resources/decoder-options.json.
    #[test]
    fn every_profile_parameter_is_covered() {
        // decode_options with a CLI flag (DecodeArgs).
        const CLI: &[&str] = &["burst_hsync", "cafc", "fallback_vsync", "field_order_action", "fm_audio_notch"];
        fn leaves(node: &Value, path: &mut Vec<String>, out: &mut Vec<String>) {
            match node {
                Value::Object(obj) => {
                    for (key, value) in obj {
                        path.push(key.clone());
                        leaves(value, path, out);
                        path.pop();
                    }
                }
                _ => out.push(path.join(".")),
            }
        }
        let covered: Vec<String> = PARAMS.iter().map(|p| p.path.join(".")).collect();
        for name in crate::profiles::profile_names().unwrap() {
            let json = load_profile_json(&name).unwrap();
            for section in [DP, DO] {
                let mut found = Vec::new();
                leaves(&json[section], &mut vec![section.to_string()], &mut found);
                for leaf in found {
                    let cli = leaf.strip_prefix("decode_options.").is_some_and(|k| CLI.contains(&k));
                    // A custom-filter list or an optional group set to null is a leaf too.
                    let in_param = covered.iter().any(|c| c == &leaf || c.starts_with(&format!("{leaf}.")));
                    assert!(cli || in_param, "{name}: profile parameter {leaf} has no tuning option");
                }
            }
        }
    }

    #[test]
    fn groups_turn_on_and_off() {
        let mut json = load_profile_json("PAL_SVHS").unwrap(); // no video_bpf
        assert_eq!(profile_values(&json)["video_bpf_high"], json!(0.0));
        // Members without the switch (high) leave the group off.
        let profile = apply(&options(r#"{"video_bpf_low": 3e6, "video_bpf_order": 4}"#), &mut json.clone()).unwrap();
        assert!(profile.decoder_params.video_bpf.is_none());
        let err = apply(&options(r#"{"video_bpf_high": 8e6}"#), &mut json.clone()).unwrap_err();
        assert!(format!("{err:#}").contains("video_bpf_low, video_bpf_high, video_bpf_order"), "{err:#}");
        let profile =
            apply(&options(r#"{"video_bpf_low": 3e6, "video_bpf_high": 8e6, "video_bpf_order": 4}"#), &mut json)
                .unwrap();
        assert_eq!(profile.decoder_params.video_bpf.as_ref().unwrap().order, 4);
        assert_eq!(profile_values(&json)["video_bpf_order"], json!(4));
    }

    #[test]
    fn bad_values() {
        for bad in [
            r#"{"video_lpf_order": 2.5}"#,
            r#"{"video_lpf_order": -1}"#,
            r#"{"deemph_gain": "x"}"#,
            r#"{"use_sub_deemphasis": 1}"#,
            r#"{"chroma_rotation": "1"}"#,
            r#"{"video_custom_luma_filters": "[{\"type\": \"bandpass\"}]"}"#,
        ] {
            assert!(DecodeArgs::from_json(Some(bad)).is_err(), "{bad}");
        }
        assert!(options(r#"{"chroma_rotation": "", "deemph_q": null}"#).is_empty());
    }

    #[test]
    fn custom_motor_fir_round_trip() {
        let input = r#"[{"kind":"Fir","sample_rate_hz":17897727.3,"anchor":1,"taps":[-0.1,1.0,0.1]}]"#;
        let filters = parse_luma_filters(input).unwrap();
        let text = luma_filters_text(&filters);
        let roundtrip = parse_luma_filters(&text).unwrap();
        match &roundtrip[0] {
            VideoLumaFilter::Fir { sample_rate_hz, anchor, taps } => {
                assert_eq!(*sample_rate_hz, 17897727.3);
                assert_eq!(*anchor, 1);
                assert_eq!(taps.as_slice(), &[-0.1, 1.0, 0.1]);
            }
            _ => panic!("FIR filter lost during round trip"),
        }
        assert_eq!(luma_filters_profile_json(&roundtrip), serde_json::from_str::<Value>(input).unwrap());
    }

    #[test]
    fn luma_filter_forms() {
        let tape = r#"[{"kind": "Shelf", "shelf_kind": "Low", "gain": 2, "midfreq": 1e6, "q": 0.7},
                       {"kind": "Analog", "zeros_tau": [1e-6], "poles_tau": []}]"#;
        let filters = parse_luma_filters(tape).unwrap();
        assert_eq!(parse_luma_filters(&luma_filters_text(&filters)).unwrap().len(), 2);
        assert!(parse_luma_filters("[]").unwrap().is_empty());
        assert!(parse_luma_filters(r#"{"type": "analog"}"#).is_err());
        assert!(parse_luma_filters(r#"[{"type": "highshelf", "gain": 1}]"#).is_err());
    }
}
