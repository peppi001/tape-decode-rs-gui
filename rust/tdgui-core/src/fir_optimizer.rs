//! Manual FIR correction derived from Profile Maker alpha.5.
//! No automatic search is performed by the GUI.
use anyhow::{bail, Context, Result};
use serde_json::{json, Value};
use crate::{source::SourceDesc, spec::Spec};

pub fn resolved_profile(profile: &str, options: &str) -> Result<Value> {
    let args = crate::options::DecodeArgs::from_json(Some(options))?;
    let mut p = crate::spec::profile_json_for_options(profile, &args)?;
    crate::tuning::apply(&args.tuning, &mut p)?;
    Ok(p)
}
fn options_for(base: &Value, p: &Value) -> Result<Value> {
    let mut options = base.clone();
    let f = p.pointer("/decoder_params/video_custom_luma_filters").unwrap_or(&Value::Null);
    let list = if f.is_null() { json!([]) } else { f.clone() };
    let filters = crate::tuning::parse_luma_filters(&list.to_string())?;
    options["video_custom_luma_filters"] = json!(crate::tuning::luma_filters_text(&filters));
    options["luma_fir_eq"] = json!(list.as_array().is_some_and(|a| a.iter().any(|f| f["kind"] == "Fir")));
    Ok(options)
}
fn without_fir(mut p:Value)->Value{
    if let Some(a)=p.pointer_mut("/decoder_params/video_custom_luma_filters").and_then(Value::as_array_mut){a.retain(|v|v["kind"]!="Fir");}p
}
// Add a unity-DC even/odd basis to the current best FIR. The
// coefficients accumulate across delays: this is not a three-tap
// replacement search. Preserve the reference rate of imported FIRs.
fn perturb(profile:&Value,rate:f64,us:f64,even:f64,odd:f64)->Result<Option<Value>>{
    if profile.pointer("/decoder_params/video_custom_luma_filters").and_then(Value::as_array)
        .is_some_and(|a| a.iter().filter(|f| f["kind"]=="Fir").count()>1) {
        bail!("The decoder supports exactly one active FIR; edit the coefficients first");
    }
    let existing=profile.pointer("/decoder_params/video_custom_luma_filters")
        .and_then(Value::as_array).and_then(|a|a.iter().find(|f|f["kind"]=="Fir"));
    let (reference,anchor,taps)=if let Some(f)=existing{
        let r=f["sample_rate_hz"].as_f64().context("Missing FIR reference rate")?;
        let a=f["anchor"].as_u64().context("Missing FIR anchor")? as usize;
        let t=f["taps"].as_array().context("Missing FIR taps")?.iter()
            .map(|v|v.as_f64().context("Invalid FIR tap")).collect::<Result<Vec<_>>>()?;
        if t.is_empty()||t.len()>129||a>=t.len()||!r.is_finite()||r<=0.0{bail!("Invalid existing FIR")}
        (r,a,t)
    }else{(rate*1e6,0,vec![1.0])};
    let d=(us*reference/1e6).round().clamp(1.0,64.0) as usize;
    let left=anchor.max(d);let right=(taps.len()-1-anchor).max(d);
    if left+right+1>129{return Ok(None)}
    let mut result=vec![0.0;left+right+1];
    let start=left-anchor;
    result[start..start+taps.len()].copy_from_slice(&taps);
    result[left-d]+=even-odd;result[left]-=2.0*even;result[left+d]+=even+odd;
    let dc=result.iter().sum::<f64>();result[left]+=1.0-dc;
    // Keep correction energy bounded. The decoder also validates L1 <= 4.
    let correction=result.iter().enumerate().map(|(i,&v)|(v-if i==left{1.0}else{0.0}).abs()).sum::<f64>();
    if correction>1.0||result.iter().map(|v|v.abs()).sum::<f64>()>4.0{return Ok(None)}
    let mut p=without_fir(profile.clone());
    let dp=p.get_mut("decoder_params").and_then(Value::as_object_mut).context("Missing decoder_params")?;
    let a=dp.entry("video_custom_luma_filters").or_insert(json!([]));
    if a.is_null(){*a=json!([])}
    a.as_array_mut().context("Invalid custom filter list")?.push(json!({"kind":"Fir","sample_rate_hz":reference,"anchor":left,"taps":result}));
    Ok(Some(p))
}
pub fn manual_adjust(source:&SourceDesc, profile:&str, options_json:&str, delay:f64, even:f64, odd:f64, remove:bool)->Result<Value> {
    if !delay.is_finite() || !(0.025..=2.0).contains(&delay)
        || !even.is_finite() || even.abs()>0.25 || !odd.is_finite() || odd.abs()>0.25 {
        bail!("Invalid manual FIR adjustment");
    }
    let options:Value=serde_json::from_str(options_json)?;
    let mut p=resolved_profile(profile,options_json)?;
    if remove || !options["luma_fir_eq"].as_bool().unwrap_or(false) { p=without_fir(p); }
    if !remove {
        p=perturb(&p,source.rf_hz/1e6,delay,even,odd)?
            .context("Correction exceeds the FIR energy or 129-tap limit; reduce the adjustment")?;
    }
    let out=options_for(&options,&p)?;
    // Validate with the same decoder constructor used by the preview.
    Spec::new(source,profile,Some(&out.to_string()))?;
    Ok(json!({"luma_fir_eq":out["luma_fir_eq"],"video_custom_luma_filters":out["video_custom_luma_filters"]}))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]fn custom_motor_accumulates_multiple_physical_delays(){
        let base=json!({"decoder_params":{"video_custom_luma_filters":null}});
        let a=perturb(&base,40.0,0.12,-0.05,0.03).unwrap().unwrap();
        let b=perturb(&a,40.0,0.7,0.02,-0.04).unwrap().unwrap();
        let f=&b["decoder_params"]["video_custom_luma_filters"][0];
        let taps=f["taps"].as_array().unwrap();let center=f["anchor"].as_u64().unwrap() as usize;
        assert_eq!(center,28);
        assert!(taps[center-5].as_f64().unwrap().abs()>0.01);
        assert!(taps[center+28].as_f64().unwrap().abs()>0.01);
        assert!((taps.iter().map(|v|v.as_f64().unwrap()).sum::<f64>()-1.0).abs()<1e-12);
        let c=perturb(&b,17.8977273,0.25,0.02,0.0).unwrap().unwrap();
        assert_eq!(c["decoder_params"]["video_custom_luma_filters"][0]["sample_rate_hz"],40000000.0);
    }
    #[test]fn custom_motor_manual_basis_controls(){
        let base=json!({"decoder_params":{"video_custom_luma_filters":null}});
        let p=perturb(&base,40.0,0.25,0.03,-0.02).unwrap().unwrap();
        let f=&p["decoder_params"]["video_custom_luma_filters"][0];
        let taps=f["taps"].as_array().unwrap();
        assert_eq!(f["anchor"],10);
        assert!((taps[0].as_f64().unwrap()-0.05).abs()<1e-12);
        assert!((taps[10].as_f64().unwrap()-0.94).abs()<1e-12);
        assert!((taps[20].as_f64().unwrap()-0.01).abs()<1e-12);
        assert!((taps.iter().map(|t|t.as_f64().unwrap()).sum::<f64>()-1.0).abs()<1e-12);
        assert!(perturb(&base,40.0,0.25,0.5,0.0).unwrap().is_none());
    }
    #[test]
    fn custom_motor_preferred_manual_fir() {
        let base=json!({"decoder_params":{"video_custom_luma_filters":null}});
        let p=perturb(&base,40.0,0.25,-0.10,0.10).unwrap().unwrap();
        let f=&p["decoder_params"]["video_custom_luma_filters"][0];
        let taps=f["taps"].as_array().unwrap();
        assert_eq!(f["anchor"],10);
        assert_eq!(taps.len(),21);
        assert!((taps[0].as_f64().unwrap()+0.20).abs()<1e-12);
        assert!((taps[10].as_f64().unwrap()-1.20).abs()<1e-12);
        assert!(taps[20].as_f64().unwrap().abs()<1e-12);
        assert!((taps.iter().map(|t|t.as_f64().unwrap()).sum::<f64>()-1.0).abs()<1e-12);
    }
    #[test]
    fn custom_motor_manual_validation_and_removal() {
        let source=SourceDesc {
            path:"/dev/null".into(),format:crate::source::InputFormat::S16Le,
            rf_hz:40e6,len_samples:0,flac_header:None,warnings:Vec::new(),
        };
        let r=manual_adjust(&source,"PAL_VHS","{}",0.25,0.03,-0.02,false).unwrap();
        assert_eq!(r["luma_fir_eq"],true);
        let filters:Value=serde_json::from_str(r["video_custom_luma_filters"].as_str().unwrap()).unwrap();
        assert_eq!(filters.as_array().unwrap().iter().filter(|f| f["type"]=="fir").count(),1);
        let removed=manual_adjust(&source,"PAL_VHS",&r.to_string(),0.25,0.0,0.0,true).unwrap();
        assert_eq!(removed["luma_fir_eq"],false);
        assert!(manual_adjust(&source,"PAL_VHS","{}",0.25,0.5,0.0,false).is_err());
    }
}
