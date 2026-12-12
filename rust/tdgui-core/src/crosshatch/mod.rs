//! In-memory adapter of the standalone crosshatch library at 15ea03d.
//! Correction is after TBC, before either preview or export chroma decoding.
mod dsp;
mod ntsc;
mod pal;
mod settings;
mod chroma_adjust;
mod deringing;
use dsp::Shape;
pub(crate) use settings::{PalBand,PalSettings};
use anyhow::{ensure,Context,Result};
use serde::Deserialize;
use std::collections::VecDeque;
use crate::{field::Field,spec::VideoInfo};

#[derive(Clone,Copy,Debug,PartialEq,Eq)]
enum System { PAL, NTSC }
#[derive(Clone,Debug)]
struct Geometry {system:System,width:usize,height:usize,sample_rate:f64,x0:usize,x1:usize}
impl Geometry {
    fn validate(&self)->Result<()> {
        match self.system {
            System::PAL=>ensure!(self.width==1135&&self.height==313&&(self.sample_rate-17734375.0).abs()<5.0&&self.x0==185&&self.x1==1107,"Unsupported PAL crosshatch geometry"),
            System::NTSC=>ensure!(self.width==910&&(262..=263).contains(&self.height)&&(self.sample_rate-14318181.818).abs()<5.0&&(100..=200).contains(&self.x0)&&self.x1>=800&&self.x1<=self.width&&self.x1-self.x0>=650,"Unsupported NTSC crosshatch geometry")
        }
        Ok(())
    }
    fn shape(&self)->Shape {Shape{h:self.height,w:self.width}}
    fn bounds(&self)->(usize,usize){match self.system{System::PAL=>(23,310),System::NTSC=>(24,self.height-4)}}
    fn samples(&self)->usize {self.width*self.height}
}
#[derive(Clone,Debug,Default)]
struct Dropouts {field_line:Vec<usize>}
#[derive(Clone,Debug,Default)]
struct FieldMeta {is_first_field:bool,is_duplicate_field:bool,dropouts:Dropouts}
fn valid_row(meta:&FieldMeta,r:usize)->bool{
    !meta.dropouts.field_line.iter().any(|&v|r>=v.saturating_sub(2)&&r<v.saturating_add(2))
}
#[cfg(test)]
fn gate(g:&Geometry,m:&FieldMeta,i:usize)->f64{
    let r=i/g.width;let x=i%g.width;let (top,bottom)=g.bounds();
    if r<top||r>=bottom||x<g.x0||x>=g.x1||!valid_row(m,r){0.0}
    else {((x-g.x0) as f64/12.0).min(1.0)*((g.x1-x) as f64/12.0).min(1.0)}
}
#[derive(Clone,Copy,Debug,PartialEq,Eq,Deserialize)]
#[serde(rename_all="snake_case")]
enum Preset {Off,PalDefault,PalExtreme,NtscDefault}
#[derive(Clone,Debug,Deserialize)]
#[serde(default,deny_unknown_fields)]
struct Settings {
    preset:Preset,
    mix:f64,
    pal:PalSettings,
    notch:f64,
    spatial:f64,
    temporal:f64,
    fundamental:f64,
    second:f64,
}
impl Default for Settings {
    fn default()->Self {Self{preset:Preset::Off,mix:1.0,pal:PalSettings::default(),notch:1.0,spatial:1.0,temporal:1.0,fundamental:1.0,second:1.0}}
}
#[derive(Clone)]
pub(crate) struct Config {settings:Settings,geometry:Geometry,spf:u64,chroma:chroma_adjust::ChromaSettings,deringing:deringing::DeringingSettings}
impl Config {
    pub(crate) fn new(text:&str,chroma_text:&str,deringing_text:&str,info:&VideoInfo)->Result<Option<Self>> {
        let settings:Settings=if text.trim().is_empty(){Settings::default()}else{serde_json::from_str(text).context("Invalid Crosshatch Remover settings")?};
        for v in [settings.mix,settings.notch,settings.spatial,settings.temporal,settings.fundamental,settings.second] {
            ensure!((0.0..=1.0).contains(&v),"Crosshatch strength must be between 0 and 1");
        }
        settings.pal.validate()?;
        let chroma=if chroma_text.trim().is_empty(){chroma_adjust::ChromaSettings::default()}else{chroma_adjust::ChromaSettings::from_json(chroma_text).context("Invalid Chroma Alignment settings")?};
        let deringing=if deringing_text.trim().is_empty(){deringing::DeringingSettings::default()}else{deringing::DeringingSettings::from_json(deringing_text).context("Invalid Luma Deringing settings")?};
        let cross_active=settings.preset!=Preset::Off&&settings.mix!=0.0;
        if !cross_active&&!chroma.active()&&!deringing.active(){return Ok(None)}
        let mut settings=settings;
        if !cross_active { settings.preset=Preset::Off; }
        let system=match info.color_system {"PAL"=>System::PAL,"NTSC"=>System::NTSC,_=>anyhow::bail!("Crosshatch Remover requires PAL or NTSC colour")};
        ensure!(!(cross_active||chroma.active())||info.has_chroma,"Crosshatch Remover and Chroma Alignment need decoded chroma");
        ensure!(!cross_active||matches!((system,settings.preset),(System::PAL,Preset::PalDefault|Preset::PalExtreme)|(System::NTSC,Preset::NtscDefault)),
            "Crosshatch preset does not match the capture standard; choose Off or the matching preset");
        let m=&info.metadata;
        let geometry=Geometry{system,width:m.field_width,height:m.field_height,sample_rate:m.sample_rate,x0:usize::try_from(m.active_video_start)?,x1:usize::try_from(m.active_video_end)?};
        geometry.validate()?;
        Ok(Some(Self{settings,geometry,spf:info.rf_samples_per_field,chroma,deringing}))
    }
    fn extreme(&self)->bool { self.settings.preset==Preset::PalExtreme }
}
enum Prepared {Bypass,Single(Vec<u16>),Extreme(pal::Prepared)}
struct Entry {field:Field,meta:FieldMeta,prepared:Prepared}
struct History {loc:u64,meta:FieldMeta,prepared:Prepared}
pub(crate) struct Stream {config:Config,pending:VecDeque<Entry>,history:VecDeque<History>}
impl Stream {
    pub(crate) fn new(config:Config)->Self {Self{config,pending:VecDeque::new(),history:VecDeque::new()}}
    pub(crate) fn is_empty(&self)->bool {self.pending.is_empty()}
    pub(crate) fn push(&mut self,field:Field)->Result<Option<Field>> {
        let g=&self.config.geometry;let s=&self.config.settings;
        let y=field.luma();
        ensure!(y.len()==g.samples(),"Post-TBC luma field geometry mismatch");
        if s.preset!=Preset::Off||self.config.chroma.active(){
            let c=field.chroma().context("Post-TBC correction received no chroma")?;
            ensure!(c.len()==y.len(),"Post-TBC chroma field geometry mismatch");
        }
        let info=&field.inner.info;
        let meta=FieldMeta{is_first_field:info.is_first_field,is_duplicate_field:info.is_duplicate_field,
            dropouts:Dropouts{field_line:info.drop_outs.as_ref().map(|d|d.field_line.iter().map(|&v|v as usize).collect()).unwrap_or_default()}};
        let prepared=if s.preset==Preset::Off {Prepared::Bypass} else {
            // Validate above; crosshatch analysis always uses the unshifted C.
            let c=field.chroma().context("Crosshatch Remover received no chroma")?;
            dsp::with_fft_gaussian(true,||match s.preset {
            Preset::PalDefault=>Prepared::Single(pal::correct_detail(y,c,&meta,g,&s.pal).0),
            Preset::NtscDefault=>Prepared::Single(ntsc::correct_with_strength(y,c,&meta,g,s.fundamental,s.second).0),
            Preset::PalExtreme=>Prepared::Extreme(pal::prepare_with_strength(y,c,&meta,g,s.notch,s.spatial)),
            Preset::Off=>unreachable!(),
        })};
        self.pending.push_back(Entry{field,meta,prepared});
        if self.pending.len()>(if self.config.extreme(){4}else{0}) {Ok(self.pop())}else{Ok(None)}
    }
    pub(crate) fn pop(&mut self)->Option<Field> {
        let Entry{mut field,meta,prepared}=self.pending.pop_front()?;
        let loc=field.inner.info.file_loc;
        let g=&self.config.geometry;let s=&self.config.settings;
        let mut out=match &prepared {
            Prepared::Bypass=>field.luma().to_vec(),
            Prepared::Single(y)=>y.clone(),
            Prepared::Extreme(p)=>{
                let mut refs=Vec::new();
                // Preserve the standalone +/-2 and +/-4 same-parity rule.
                // Additionally reject discontinuous RF positions at seek/segment boundaries.
                let matches=|other:&FieldMeta,other_loc:u64,d:usize| {
                    let expected=self.config.spf.saturating_mul(d as u64);
                    other.is_first_field==meta.is_first_field&&!other.is_duplicate_field&&!meta.is_duplicate_field
                    && loc.abs_diff(other_loc).abs_diff(expected)<=self.config.spf/3
                };
                for (i,h) in self.history.iter().enumerate() {
                    let d=self.history.len()-i;
                    if (d==2||d==4)&&matches(&h.meta,h.loc,d) {
                        if let Prepared::Extreme(n)=&h.prepared {refs.push((n,d));}
                    }
                }
                for (i,h) in self.pending.iter().enumerate() {
                    let d=i+1;
                    if (d==2||d==4)&&matches(&h.meta,h.field.inner.info.file_loc,d) {
                        if let Prepared::Extreme(n)=&h.prepared {refs.push((n,d));}
                    }
                }
                dsp::with_fft_gaussian(true,||pal::finish_with_strength(p,&refs,g,s.temporal))
            }
        };
        if s.preset!=Preset::Off && s.mix!=1.0 {
            for (v,&y) in out.iter_mut().zip(field.luma()) {*v=dsp::u16_round(y as f64+(*v as f64-y as f64)*s.mix);}
        }
        // Same order as the standalone workflow: crosshatch then edge-local
        // luma deringing. Chroma alignment is independent and runs last,
        // so it never changes the chroma confidence used by crosshatch.
        if self.config.deringing.active(){
            out=deringing::correct(&out,&meta,g,self.config.deringing);
        }
        if s.preset!=Preset::Off || self.config.deringing.active(){
            field.set_corrected_luma(out);
        }
        if self.config.chroma.active(){
            // The input was validated in push(); it remains unchanged until now.
            if let Some(c)=field.chroma(){
                let corrected=chroma_adjust::correct(c,&meta,g,self.config.chroma);
                field.set_corrected_chroma(corrected);
            }
        }
        if self.config.extreme(){
            self.history.push_back(History{loc,meta,prepared});
            if self.history.len()>4 {self.history.pop_front();}
        }
        Some(field)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn custom_motor_crosshatch_presets() {
        let source=crate::source::SourceDesc{path:"/dev/null".into(),format:crate::source::InputFormat::S16Le,rf_hz:40e6,len_samples:0,flac_header:None,warnings:Vec::new()};
        for (profile,preset) in [("PAL_VHS","pal_default"),("PAL_VHS","pal_extreme"),("NTSC_VHS","ntsc_default")] {
            let options=serde_json::json!({"crosshatch_settings":serde_json::json!({"preset":preset}).to_string()});
            let spec=crate::spec::Spec::new(&source,profile,Some(&options.to_string())).unwrap();
            assert!(spec.crosshatch.is_some(),"{preset}");
        }
        assert!(crate::spec::Spec::new(&source,"PAL_VHS",None).unwrap().crosshatch.is_none());
        let wrong=serde_json::json!({"crosshatch_settings":"{\"preset\":\"ntsc_default\"}"});
        assert!(crate::spec::Spec::new(&source,"PAL_VHS",Some(&wrong.to_string())).is_err());
        let bad=serde_json::json!({"crosshatch_settings":"{\"preset\":\"pal_default\",\"mix\":2.0}"});
        assert!(crate::spec::Spec::new(&source,"PAL_VHS",Some(&bad.to_string())).is_err());
        let p=PalSettings::default();
        assert_eq!(p.bands.iter().filter(|b|b.enabled).count(),1);
        assert_eq!(p.bands[1].center_mhz,1.254);
        assert_eq!(p.bands[1].strength,0.99);
    }
    #[test]
    fn custom_motor_edge_corrections_independent_of_crosshatch() {
        let source=crate::source::SourceDesc{path:"/dev/null".into(),format:crate::source::InputFormat::S16Le,rf_hz:40e6,len_samples:0,flac_header:None,warnings:Vec::new()};
        let chroma=chroma_adjust::ChromaSettings{enabled:true,horizontal_shift:-2.75,..Default::default()};
        let luma=deringing::DeringingSettings{enabled:true,..Default::default()};
        let c=serde_json::to_string(&chroma).unwrap();
        let y=serde_json::to_string(&luma).unwrap();
        for profile in ["PAL_VHS","NTSC_VHS"] {
            for (cs,ys) in [(c.as_str(),""),("",y.as_str()),(c.as_str(),y.as_str())] {
                let opts=serde_json::json!({"chroma_alignment_settings":cs,"luma_deringing_settings":ys});
                let spec=crate::spec::Spec::new(&source,profile,Some(&opts.to_string())).unwrap();
                let cfg=spec.crosshatch.as_ref().unwrap();
                assert_eq!(cfg.settings.preset,Preset::Off);
                assert!(!cfg.extreme());
                assert_eq!(cfg.chroma.active(),!cs.is_empty());
                assert_eq!(cfg.deringing.active(),!ys.is_empty());
            }
        }
        let opts=serde_json::json!({"chroma_alignment_settings":serde_json::to_string(&chroma_adjust::ChromaSettings::default()).unwrap(),
            "luma_deringing_settings":serde_json::to_string(&deringing::DeringingSettings::default()).unwrap()});
        assert!(crate::spec::Spec::new(&source,"PAL_VHS",Some(&opts.to_string())).unwrap().crosshatch.is_none());
    }
    // Independent NumPy/SciPy reference hash retained from the standalone
    // tests/filters.rs, not calculated from this implementation.
    #[test]
    fn custom_motor_crosshatch_pal_factory_reference() {
        let g=Geometry{system:System::PAL,width:1135,height:313,sample_rate:17734375.0,x0:185,x1:1107};
        let y:Vec<u16>=(0..g.samples()).map(|i|(28000+(i*71)%5000+(i/g.width%4)*120) as u16).collect();
        let c:Vec<u16>=(0..g.samples()).map(|i|{
            let x=i%g.width;let r=i/g.width;
            (32767+[1i32,0,-1,0][x%4]*(200+(x*19+r*17)%12000) as i32) as u16
        }).collect();
        let m=FieldMeta{dropouts:Dropouts{field_line:vec![120]},..Default::default()};
        dsp::with_fft_gaussian(true,||{
            let out=pal::correct_detail(&y,&c,&m,&g,&PalSettings::default()).0;
            let hash=out.iter().flat_map(|v|v.to_le_bytes()).fold(0xcbf29ce484222325u64,|h,b|(h^b as u64).wrapping_mul(0x100000001b3));
            assert_eq!(hash,0xe5f6aa631ab6b053);
            let mut off=PalSettings::default();
            for band in &mut off.bands {band.enabled=false;}
            assert_eq!(pal::correct_detail(&y,&c,&m,&g,&off).0,y);
        });
    }
    #[test]
    fn custom_motor_crosshatch_factory_strengths_are_exact() {
        let g=Geometry{system:System::NTSC,width:910,height:263,sample_rate:14318181.818,x0:134,x1:894};
        let y:Vec<u16>=(0..g.samples()).map(|i|(28000+(i*71%3500)) as u16).collect();
        let c:Vec<u16>=(0..g.samples()).map(|i|[43767,32767,21767,32767][i%4]).collect();
        let m=FieldMeta::default();
        dsp::with_fft_gaussian(true,||{
            assert_eq!(ntsc::correct(&y,&c,&m,&g).0,ntsc::correct_with_strength(&y,&c,&m,&g,1.0,1.0).0);
            assert_eq!(ntsc::correct_with_strength(&y,&c,&m,&g,0.0,0.0).0,y);
        });
    }
}
