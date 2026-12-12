//! In-process port of Profile Maker alpha.5 (peppi001/tape-decode-rs 4a67b9d).
//! The edge, coherent-detail and search guards are preserved; the transport
//! uses native decoder sessions instead of CLI processes and temporary TBCs.
use anyhow::{bail, Context, Result};
use serde_json::{json, Value};
use std::sync::atomic::{AtomicBool, Ordering};
use crate::{field::Field, session::Session, source::SourceDesc, spec::Spec};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum System { PAL, NTSC }
#[derive(Clone, Copy, Debug)]
struct Geometry { system: System, width: usize, height: usize, sample_rate: f64, x0: usize, x1: usize }
impl Geometry {
    fn bounds(&self) -> (usize, usize) {
        (if self.system == System::PAL {24} else {20}, self.height - if self.system == System::PAL {3} else {4})
    }
    fn samples(&self) -> usize { self.width * self.height }
}
struct Levels { black: f64, white: f64 }
struct Decoded { g: Geometry, levels: Levels, fields: Vec<Field> }
impl Decoded {
    fn field(&self, index: usize) -> Result<&[u16]> {
        let data = self.fields.get(index).context("Field not available")?.luma();
        if data.len() != self.g.samples() { bail!("Invalid decoded field size"); }
        Ok(data)
    }
}
fn check(cancel: &AtomicBool) -> Result<()> {
    if cancel.load(Ordering::Relaxed) { bail!("Cancelled; settings unchanged"); }
    Ok(())
}
pub fn resolved_profile(profile: &str, options: &str) -> Result<Value> {
    let args = crate::options::DecodeArgs::from_json(Some(options))?;
    let mut p = crate::spec::load_profile_json(profile)?;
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
fn decode(source: &SourceDesc, profile: &str, options: &Value, start: u64, end: u64, cancel: &AtomicBool) -> Result<Decoded> {
    check(cancel)?;
    let spec = Spec::new(source, profile, Some(&options.to_string()))?;
    let m = &spec.info.metadata;
    let system = match m.system { "PAL" => System::PAL, "NTSC" => System::NTSC, _ => bail!("Only PAL and NTSC are supported") };
    let g = Geometry {system, width:m.field_width as usize, height:m.field_height as usize,
        sample_rate:m.sample_rate, x0:m.active_video_start.max(0) as usize, x1:m.active_video_end.max(0) as usize};
    let levels = Levels{black:m.black_16b_ire,white:m.white_16b_ire};
    if g.width>2048 || g.height>1024 || g.height<32 || g.x0>=g.x1 || g.x1>g.width || levels.white<=levels.black {
        bail!("Invalid TBC geometry or levels");
    }
    let warmup = spec.info.rf_samples_per_field.saturating_mul(4);
    let mut session = Session::open(source, &spec, start.saturating_sub(warmup), Some(cancel))?;
    let mut fields = Vec::new();
    let limit = end.saturating_add(warmup);
    while !session.eof() && session.position() <= limit && fields.len() < 128 {
        check(cancel)?;
        let before = session.position();
        let batch = session.next(4, spec.info.rf_samples_per_field.saturating_mul(4), Some(cancel))?;
        let empty = batch.is_empty();
        let mut done = false;
        for f in batch {
            if f.inner.info.file_loc >= end { done = true; break; }
            if f.inner.info.file_loc >= start { fields.push(f); }
        }
        if done || (empty && session.position()==before) { break; }
    }
    check(cancel)?;
    if fields.len()<6 { bail!("Too few decoded fields; choose a longer or different section"); }
    let result=Decoded{g,levels,fields};
    for i in 0..result.fields.len() { result.field(i)?; }
    Ok(result)
}
fn compatible(a:&Decoded,b:&Decoded)->bool {
    a.g.width==b.g.width && a.g.height==b.g.height && a.g.x0==b.g.x0 && a.g.x1==b.g.x1 &&
    a.fields.len()==b.fields.len() && a.fields.iter().zip(&b.fields).all(|(x,y)| {
        let x=&x.inner.info; let y=&y.inner.info;
        x.is_first_field==y.is_first_field && x.is_duplicate_field==y.is_duplicate_field &&
        x.file_loc.abs_diff(y.file_loc)<4
    })
}
#[derive(Clone)]
struct Edge{r:usize,x:usize,sign:f64,lo:f64,hi:f64,slope:f64,midpoint:f64}
fn avg(row:&[u16],a:usize,b:usize)->f64{row[a..b].iter().map(|&v|v as f64).sum::<f64>()/(b-a) as f64}
fn edges(d:&Decoded,i:usize)->Result<Vec<Edge>>{
    let g=d.g;let data=d.field(i)?;let (top,bottom)=g.bounds();let mut out=Vec::new();
    let scale=d.levels.white-d.levels.black;
    for r in (top..bottom).step_by(2){
        let row=&data[r*g.width..(r+1)*g.width];let mut x=g.x0+32;
        while x+32<g.x1{
            let lo=avg(row,x-28,x-18);let hi=avg(row,x+18,x+28);let diff=hi-lo;
            let stable=(avg(row,x-32,x-28)-lo).abs()+(avg(row,x+28,x+32)-hi).abs();
            let grad=(row[x+2] as f64-row[x-2] as f64)*diff.signum();
            if diff.abs()>0.12*scale&&stable<diff.abs()*0.10&&grad>diff.abs()*0.25{
                // Require a coherent edge across adjacent lines, not isolated noise.
                let next=&data[(r+1)*g.width..(r+2)*g.width];
                if (avg(next,x+18,x+28)-avg(next,x-28,x-18))*diff.signum()>diff.abs()*0.55{
                    // Align the reference edge to its half-height crossing.
                    // Freeze the location for every candidate, so a shift
                    // cannot masquerade as a ringing improvement.
                    let mid=(lo+hi)*0.5;
                    let center=(x-4..=x+4).min_by(|&a,&b|
                        (row[a] as f64-mid).abs().total_cmp(&(row[b] as f64-mid).abs())).unwrap();
                    let slope=(row[center+2] as f64-row[center-2] as f64)*diff.signum()/diff.abs();
                    if center>=g.x0+32&&center+32<g.x1&&slope>0.20{
                        out.push(Edge{r,x:center,sign:diff.signum(),lo,hi,slope,midpoint:(row[center] as f64-mid)/diff.abs()});
                        x+=32;continue
                    }
                }
            }x+=2;
        }
    }
    Ok(out)
}
fn score(d:&Decoded,i:usize,edges:&[Edge])->Result<f64>{
    let data=d.field(i)?;let mut sum=0.0;
    for e in edges{
        let row=&data[e.r*d.g.width..(e.r+1)*d.g.width];let x=e.x;
        let span=(e.hi-e.lo).abs();let mut ring=0.0;
        for j in 5..18{
            ring+=((row[x-j] as f64-e.lo)/span).powi(2)+((row[x+j] as f64-e.hi)/span).powi(2);
        }
        let slope=(row[x+2] as f64-row[x-2] as f64)*e.sign/span;
        let midpoint=(row[x] as f64-(e.lo+e.hi)*0.5)/span;
        let plateau=((avg(row,x-28,x-18)-e.lo)/span).powi(2)+((avg(row,x+18,x+28)-e.hi)/span).powi(2);
        // Penalize loss of the actual reference slope and displacement
        // from the original crossing, rather than demanding arbitrary sharpening.
        sum+=ring/26.0+0.30*(e.slope*0.98-slope).max(0.0).powi(2)
            +0.10*(midpoint-e.midpoint).powi(2)+0.5*plateau;
    }
    Ok(sum/edges.len().max(1) as f64)
}
// Measure coherent horizontal detail, not raw high-frequency energy.
 // Average four adjacent field lines and correlate horizontal gradients
 // between successive groups. Incoherent noise contributes much less than
 // structure; a four-line average also suppresses alternating crosshatch.
 // Use fixed 32x20 tiles and the strongest reference quartile at each scale.
const DETAIL_LAGS:[usize;4]=[1,2,4,8];
#[derive(Debug)]
struct DetailScale{lag:usize,tiles:Vec<(usize,f64)>}
#[derive(Debug)]
struct DetailReference{width:usize,groups:usize,scales:Vec<DetailScale>}
fn detail_plane(g:Geometry,data:&[u16],scale:f64)->(usize,usize,Vec<f64>){
    let (top,bottom)=g.bounds();
    let w=g.x1-g.x0;
    let groups=(bottom-top)/20*5;
    let mut plane=vec![0.0;w*groups];
    for r in 0..groups{
        for x in 0..w{
            plane[r*w+x]=(0..4).map(|j|data[(top+r*4+j)*g.width+g.x0+x] as f64).sum::<f64>()/(4.0*scale);
        }
    }
    (w,groups,plane)
}
fn tile_coherence(plane:&[f64],w:usize,groups:usize,lag:usize)->Vec<f64>{
    if w<=lag||groups<5{return Vec::new()}
    let cols=(w-lag)/32;
    let mut out=Vec::with_capacity(cols*(groups/5));
    for r in 0..groups/5{
        for c in 0..cols{
            let mut s=0.0;
            for dy in 0..4{
                let y=(r*5+dy)*w;
                for x in c*32..c*32+32{
                    let a=plane[y+x+lag]-plane[y+x];
                    let b=plane[y+w+x+lag]-plane[y+w+x];
                    s+=a*b;
                }
            }
            out.push(s);
        }
    }
    out
}
fn quantile(mut data:Vec<f64>,fraction:f64)->f64{
    if data.is_empty(){return 1.0}
    data.sort_by(f64::total_cmp);
    data[((data.len()-1) as f64*fraction).floor() as usize]
}
fn detail_reference(g:Geometry,data:&[u16],scale:f64)->DetailReference{
    let (width,groups,plane)=detail_plane(g,data,scale);
    let scales=DETAIL_LAGS.into_iter().map(|lag|{
        let energy=tile_coherence(&plane,width,groups,lag);
        let threshold=quantile(energy.clone(),0.75).max(0.002);
        let tiles=energy.into_iter().enumerate().filter(|&(_,v)|v>=threshold).collect();
        DetailScale{lag,tiles}
    }).collect();
    DetailReference{width,groups,scales}
}
#[derive(Clone,Copy,Debug)]
struct DetailCheck{global_min:f64,local_min:f64,global_max:f64,ok:bool}
fn check_detail(reference:&DetailReference,g:Geometry,data:&[u16],scale:f64)->DetailCheck{
    let (w,groups,plane)=detail_plane(g,data,scale);
    let mut result=DetailCheck{global_min:1.0,local_min:1.0,global_max:1.0,ok:true};
    if w!=reference.width||groups!=reference.groups{result.ok=false;return result}
    let mut measured=0;
    for s in &reference.scales{
        if s.tiles.len()<8{continue}
        measured+=1;
        let energy=tile_coherence(&plane,w,groups,s.lag);
        let mut sum=0.0;let mut baseline=0.0;let mut local=Vec::with_capacity(s.tiles.len());
        for &(i,v) in &s.tiles{
            let b=energy[i];
            sum+=b;baseline+=v;local.push((b/v).max(0.0).sqrt());
        }
        let global=(sum/baseline).max(0.0).sqrt();
        let lower=quantile(local,0.10);
        // Hard acceptance guard, not a weighted objective that can be
        // traded away for a better edge score. Slight band-specific
        // attenuation is allowed, but not widespread detail loss.
        let local_floor=match s.lag{1|2=>0.70,4=>0.80,_=>0.88};
        let global_floor=if s.lag<=2{0.95}else{0.96};
        result.ok&=global>=global_floor&&global<=1.20&&lower>=local_floor;
        result.global_min=result.global_min.min(global);
        result.local_min=result.local_min.min(lower);
        result.global_max=result.global_max.max(global);
    }
    // A flat or nearly blank scene cannot validate texture preservation.
    result.ok&=measured>=3;
    result
}
fn edge_retention(d:&Decoded,index:usize,edges:&[Edge])->Result<(f64,f64)>{
    let data=d.field(index)?;
    let ratios:Vec<f64>=edges.iter().map(|e|{
        let row=&data[e.r*d.g.width..(e.r+1)*d.g.width];
        (row[e.x+2] as f64-row[e.x-2] as f64)*e.sign/((e.hi-e.lo).abs()*e.slope)
    }).collect();
    Ok((quantile(ratios.clone(),0.50),quantile(ratios,0.10)))
}
#[cfg(test)]
fn candidate(base:&Value,rate:f64,delay:usize,even:f64,odd:f64)->Result<Value>{
    let mut p=base.clone();let dp=p.get_mut("decoder_params").and_then(Value::as_object_mut).context("Missing decoder_params")?;
    let filters=dp.entry("video_custom_luma_filters").or_insert(json!([]));if filters.is_null(){*filters=json!([]);}
    let a=filters.as_array_mut().context("Invalid custom filter list")?;
    a.retain(|v|v["kind"]!="Fir");
    let mut taps=vec![0.0;delay*2+1];taps[0]=even-odd;taps[delay]=1.0-2.0*even;taps[2*delay]=even+odd;
    a.push(json!({"kind":"Fir","sample_rate_hz":rate*1e6,"anchor":delay,"taps":taps}));
    Ok(p)
}
fn without_fir(mut p:Value)->Value{
    if let Some(a)=p.pointer_mut("/decoder_params/video_custom_luma_filters").and_then(Value::as_array_mut){a.retain(|v|v["kind"]!="Fir");}p
}
// Add a unity-DC even/odd basis to the current best FIR. The
// coefficients accumulate across delays: this is not a three-tap
// replacement search. Preserve the reference rate of imported FIRs.
fn perturb(profile:&Value,rate:f64,us:f64,even:f64,odd:f64)->Result<Option<Value>>{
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
fn y_difference(a:&Decoded,b:&Decoded,index:usize)->Result<String>{
    let x=a.field(index)?;let y=b.field(index)?;
    let (top,bottom)=a.g.bounds();let mut changed=0usize;let mut total=0usize;let mut sum=0u64;let mut max=0u16;
    for r in top..bottom{for i in a.g.x0..a.g.x1{
        let j=r*a.g.width+i;let diff=x[j].abs_diff(y[j]);
        total+=1;changed+=usize::from(diff!=0);sum+=diff as u64;max=max.max(diff);
    }}
    let ire=100.0/(a.levels.white-a.levels.black);
    Ok(format!("Y change: {:.2}% samples, mean {:.3} IRE, peak {:.3} IRE",
        100.0*changed as f64/total.max(1) as f64, sum as f64/total.max(1) as f64*ire,max as f64*ire))
}
fn ratio(v:f64,base:f64)->f64{v/base.max(1e-12)}
fn accepted(train:f64,valid:f64,base_train:f64,base_valid:f64,best:f64)->bool{
    // Permit a balanced tradeoff relative to the previous best, but never
    // accept a candidate that fails to improve either original field.
    let a=ratio(train,base_train);let b=ratio(valid,base_valid);
    a<0.999&&b<0.999&&(a+b)*0.5<best-0.0005
}

// RMS of the flat-side residuals on the frozen reliable edges. This is a
// local plateau-noise estimate, not a pure measurement of tape noise.
fn metrics(d:&Decoded,index:usize,edges:&[Edge])->Result<Value> {
    let data=d.field(index)?;
    let mut pre=0.0; let mut post=0.0; let mut noise=0.0; let mut n=0usize;
    for e in edges {
        let row=&data[e.r*d.g.width..(e.r+1)*d.g.width];
        let span=(e.hi-e.lo).abs();
        for j in 5..18 {
            pre+=((row[e.x-j] as f64-e.lo)/span).powi(2);
            post+=((row[e.x+j] as f64-e.hi)/span).powi(2);
        }
        let lo=avg(row,e.x-28,e.x-18); let hi=avg(row,e.x+18,e.x+28);
        for j in 18..28 {
            noise+=(row[e.x-j-1] as f64-lo).powi(2)+(row[e.x+j] as f64-hi).powi(2);
        }
        n+=1;
    }
    let n=n.max(1) as f64;
    Ok(json!({"pre_rms_pct":100.0*(pre/(13.0*n)).sqrt(),"post_rms_pct":100.0*(post/(13.0*n)).sqrt(),
        "plateau_noise_ire":100.0*(noise/(20.0*n)).sqrt()/(d.levels.white-d.levels.black)}))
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

pub fn optimize(source:&SourceDesc, profile:&str, options_json:&str, center:u64, seconds:f64, cancel:&AtomicBool,
    mut progress:impl FnMut(Value))->Result<Value> {
    if !seconds.is_finite() || !(0.25..=2.0).contains(&seconds) || !source.rf_hz.is_finite() || source.rf_hz<=0.0 { bail!("Invalid analysis duration or sample rate"); }
    let count=(seconds*source.rf_hz).round() as u64;
    if count>200_000_000 { bail!("Analysis exceeds 200 million RF samples"); }
    let mut start=center.saturating_sub(count/2);
    if source.len_samples>0 { start=start.min(source.len_samples.saturating_sub(count)); }
    let end=start.saturating_add(count);
    let options:Value=serde_json::from_str(options_json)?;
    let mut input=resolved_profile(profile,options_json)?;
    if !options["luma_fir_eq"].as_bool().unwrap_or(false) { input=without_fir(input); }
    progress(json!({"phase":"Decoding initial sample","trial":0,"total":65}));
    let initial=decode(source,profile,&options,start,end,cancel)?;
    progress(json!({"phase":"Measuring edges and coherent detail","trial":0,"total":65}));
    let index=initial.fields.len()/2;
    let train=index; let v1=index-2; let v2=index+2;
    let fields=[train,v1,v2];
    let e1=edges(&initial,train)?; let ev1=edges(&initial,v1)?; let ev2=edges(&initial,v2)?;
    if e1.len()<20 || ev1.is_empty() || ev2.is_empty() || ev1.len()+ev2.len()<40 {
        return Ok(json!({"changed":false,"summary":format!("No FIR change: insufficient reliable edges (preview {}, validation {}). Choose a section with strong contours.",e1.len(),ev1.len()+ev2.len())}));
    }
    let measure=|d:&Decoded|->Result<(f64,f64)> {
        let a=score(d,train,&e1)?;
        let b=(score(d,v1,&ev1)?*ev1.len() as f64+score(d,v2,&ev2)?*ev2.len() as f64)/(ev1.len()+ev2.len()) as f64;
        Ok((a,b))
    };
    let detail_refs=fields.iter().map(|&i| Ok(detail_reference(initial.g,initial.field(i)?,initial.levels.white-initial.levels.black))).collect::<Result<Vec<_>>>()?;
    let (start1,start2)=measure(&initial)?;
    let before=metrics(&initial,index,&e1)?;
    if start1<=1e-12||start2<=1e-12 { return Ok(json!({"changed":false,"summary":"No FIR change: edge error is already negligible.","before":before})); }
    let mut best=1.0; let mut best_train=1.0; let mut best_valid=1.0;
    let mut best_profile=input.clone();
    let mut tested=0; let mut rejected_sync=0; let mut rejected_detail=0; let mut rejected_score=0; let mut improved=0;
    let mut best_measured:Option<(f64,f64)>=None;
    let mut detail=json!({}); let mut after=before.clone();
    let stages=[(0.12,0.035),(0.25,0.035),(0.45,0.035),(0.70,0.035),(0.95,0.025),(1.2,0.02),
        (0.12,0.012),(0.25,0.012),(0.45,0.012),(0.70,0.012)];
    let mut plans=vec![(0.0,0.0,0.0)];
    for (i,(delay,step)) in stages.into_iter().enumerate() {
        for (even,odd) in [(-1.0,0.0),(1.0,0.0),(0.0,-1.0),(0.0,1.0),(-0.5,-1.0),(-0.5,1.0),(0.5,-1.0),(0.5,1.0)].into_iter().take(if i<6{8}else{4}) {
            plans.push((delay,step*even,step*odd));
        }
    }
    let total=plans.len();
    let mut stage_seed=best_profile.clone(); let mut prev_delay=-1.0; let mut prev_group=0;
    for (i,(delay,even,odd)) in plans.into_iter().enumerate() {
        check(cancel)?;
        progress(json!({"phase":"Searching FIR candidates","trial":i+1,"total":total,
            "tested":tested,"accepted":improved,"alignment_rejects":rejected_sync,"detail_rejects":rejected_detail,
            "score_rejects":rejected_score,"best_train_pct":100.0*(1.0-best_train),"best_valid_pct":100.0*(1.0-best_valid)}));
        let group=if i==0{0}else if i<=48{1}else{2};
        if delay!=prev_delay||group!=prev_group { stage_seed=best_profile.clone();prev_delay=delay;prev_group=group; }
        let p=if i==0 { without_fir(input.clone()) } else {
            match perturb(&stage_seed,source.rf_hz/1e6,delay,even,odd)? { Some(p)=>p,None=>continue }
        };
        if p==input||p==best_profile {continue}
        let trial=decode(source,profile,&options_for(&options,&p)?,start,end,cancel)?;
        tested+=1;
        if !compatible(&initial,&trial) { rejected_sync+=1; continue; }
        let (s1,s2)=measure(&trial)?;
        let (r1,r2)=(ratio(s1,start1),ratio(s2,start2));
        if best_measured.is_none_or(|(a,b)| r1+r2<a+b) {best_measured=Some((r1,r2));}
        if !accepted(s1,s2,start1,start2,best) {rejected_score+=1;continue}
        let mut min_detail=1.0_f64;let mut min_local=1.0_f64;let mut min_slope=1.0_f64;let mut ok=true;
        for (j,&idx) in fields.iter().enumerate() {
            let q=check_detail(&detail_refs[j],trial.g,trial.field(idx)?,trial.levels.white-trial.levels.black);
            let ed=match j{0=>&e1,1=>&ev1,_=>&ev2};
            let (median,lower)=edge_retention(&trial,idx,ed)?;
            min_detail=min_detail.min(q.global_min);min_local=min_local.min(q.local_min);min_slope=min_slope.min(median);
            ok&=q.ok&&median>=0.97&&lower>=0.85&&median<=1.20;
        }
        if !ok {rejected_detail+=1;continue}
        best=(r1+r2)*0.5;best_train=r1;best_valid=r2;best_profile=p;improved+=1;
        detail=json!({"coherent_detail_pct":100.0*min_detail,"local_detail_pct":100.0*min_local,"median_edge_pct":100.0*min_slope});
        after=metrics(&trial,index,&e1)?;
    }
    check(cancel)?;
    progress(json!({"phase":"Search finished","trial":total,"total":total,"tested":tested,"accepted":improved,
        "alignment_rejects":rejected_sync,"detail_rejects":rejected_detail,"score_rejects":rejected_score,
        "best_train_pct":100.0*(1.0-best_train),"best_valid_pct":100.0*(1.0-best_valid)}));
    let mut summary=format!("{}: {} tested, {} accepted, {} alignment rejects, {} detail rejects, {} edge-score rejects. Edge improvement {:.2}% / validation {:.2}%.",
        if improved==0 {"No FIR change; original retained"} else {"FIR search complete"},tested,improved,rejected_sync,rejected_detail,rejected_score,
        100.0*(1.0-best_train),100.0*(1.0-best_valid));
    if improved==0 {
        if let Some((a,b))=best_measured {
            summary+=&format!(" Best measured edge error: {:.2}% / {:.2}% of baseline.",100.0*a,100.0*b);
        } else {
            summary+=" No aligned candidate could be measured; try a different section.";
        }
    }
    if improved==0 { return Ok(json!({"changed":false,"summary":summary,"before":before,"after":after,"detail":detail})); }
    let out=options_for(&options,&best_profile)?;
    Ok(json!({"changed":true,"summary":summary,"before":before,"after":after,"detail":detail,
        "luma_fir_eq":out["luma_fir_eq"],"video_custom_luma_filters":out["video_custom_luma_filters"]}))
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
    #[test]fn custom_motor_acceptance_requires_both_baselines_to_improve(){
        assert!(!accepted(0.8,1.01,1.0,1.0,1.0));
        assert!(!accepted(1.0,0.8,1.0,1.0,1.0));
        assert!(accepted(0.8,0.9,1.0,1.0,1.0));
        assert!(!accepted(0.8,0.9,1.0,1.0,0.84));
    }
    #[test]fn custom_motor_coherent_detail_guard_rejects_blur_and_preserves_identity(){
        let g=Geometry{system:System::PAL,width:1135,height:313,sample_rate:17734375.0,x0:185,x1:1107};
        let mut a=vec![0u16;g.samples()];
        for r in 0..g.height{
            for x in 0..g.width{
                let phase=x as f64*0.8;
                let signal=phase.sin()*3500.0+(x as f64*0.24).sin()*4500.0;
                a[r*g.width+x]=(30000.0+signal) as u16;
            }
        }
        let scale=44672.0;
        let reference=detail_reference(g,&a,scale);
        assert!(check_detail(&reference,g,&a,scale).ok);
        let mut blurred=a.clone();
        for r in 0..g.height{
            for x in 4..g.width-4{
                let sum=(x-4..=x+4).map(|j|a[r*g.width+j] as u32).sum::<u32>();
                blurred[r*g.width+x]=(sum/9) as u16;
            }
        }
        let q=check_detail(&reference,g,&blurred,scale);
        assert!(!q.ok&&q.global_min<0.90,"{q:?}");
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
    #[test]fn custom_motor_candidate_unity_dc(){
        let p=candidate(&json!({"decoder_params":{"video_custom_luma_filters":null}}),40.0,28,-0.025,0.05).unwrap();
        let f=&p["decoder_params"]["video_custom_luma_filters"][0];
        let taps=f["taps"].as_array().unwrap();assert_eq!(taps.len(),57);
        assert!((taps.iter().map(|v|v.as_f64().unwrap()).sum::<f64>()-1.0).abs()<1e-12);
        assert_eq!(f["sample_rate_hz"],40000000.0);
    }
}

