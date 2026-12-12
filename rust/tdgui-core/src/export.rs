//! Export decodes (plan §4.8): the CLI's deterministic decode (serial, or the
//! multithreaded stitch) over an RF range, streamed field by field from a
//! background thread.

use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{sync_channel, Receiver, RecvTimeoutError, SyncSender};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::Duration;

use anyhow::{anyhow, bail, Result};
use tape_decode::{DecoderMetadata, WriteableField};

use crate::decode::{decode_all, decode_all_mt, FieldSink, MtParams};
use crate::field::Field;
use crate::source::SourceDesc;
use crate::spec::Spec;

/// Upstream CLI defaults of the `--mt-*` flags that are not export parameters.
const MT_OVERLAP_COUNT: usize = 2;
const MT_THRESHOLD: f64 = 64.0;
const MT_TRIM_FRACTION: f64 = 0.10;
/// Fields buffered between the decode thread and the consumer.
const CHANNEL_FIELDS: usize = 8;

enum Msg {
    Field(Box<Field>),
    Done(Result<()>),
}

struct ChannelSink {
    tx: SyncSender<Msg>,
    end: Option<u64>,
    stop: Arc<AtomicBool>,
    position: Arc<AtomicU64>,
    crosshatch: Option<crate::crosshatch::Stream>,
}

impl ChannelSink {
    fn send_field(&self,field:Field)->bool {
        let loc=field.inner.info.file_loc;
        if self.tx.send(Msg::Field(Box::new(field))).is_err(){return false;}
        self.position.fetch_max(loc,Ordering::Relaxed);
        !self.stop.load(Ordering::Relaxed)
    }
    fn flush(&mut self) {
        while !self.stop.load(Ordering::Relaxed) {
            let Some(f)=self.crosshatch.as_mut().and_then(|s|s.pop()) else {break};
            if !self.send_field(f){break;}
        }
    }
}

impl FieldSink for ChannelSink {
    fn field(&mut self, field: WriteableField, _: Option<&DecoderMetadata>) -> Result<bool> {
        if self.end.is_some_and(|end| field.info.file_loc >= end) {
            return Ok(false);
        }
        let field=Field::new(field);
        let ready=if let Some(s)=self.crosshatch.as_mut(){s.push(field)?}else{Some(field)};
        Ok(if let Some(f)=ready{self.send_field(f)}else{!self.stop.load(Ordering::Relaxed)})
    }

    fn keep_going(&mut self) -> bool {
        !self.stop.load(Ordering::Relaxed)
    }
}

pub struct Export {
    rx: Option<Receiver<Msg>>,
    stop: Arc<AtomicBool>,
    handle: Option<JoinHandle<()>>,
    position: Arc<AtomicU64>,
    eof: bool,
}

pub struct ExportParams {
    pub in_sample: u64,
    /// Exclusive bound on `file_loc`; `None` decodes to the end of input.
    pub out_sample: Option<u64>,
    /// 0 = serial.
    pub threads: usize,
    pub distance: u64,
}

impl Export {
    pub fn open(source: &SourceDesc, spec: &Spec, params: ExportParams) -> Result<Self> {
        if params.threads != 0 && params.distance == 0 {
            bail!("the multithreaded distance must be at least 1 field");
        }
        if params.out_sample.is_some_and(|out| out <= params.in_sample) {
            bail!("the export range is empty (out <= in)");
        }
        let (tx, rx) = sync_channel(CHANNEL_FIELDS);
        let stop = Arc::new(AtomicBool::new(false));
        let position = Arc::new(AtomicU64::new(params.in_sample));
        let source = source.clone();
        let request_spec = Arc::clone(&spec.spec);
        let crosshatch=spec.crosshatch.clone().map(crate::crosshatch::Stream::new);
        let calibration = spec.needs_secam_calibration.then(|| (spec.request.clone(), spec.args.luma_fir_eq));
        let thread_stop = Arc::clone(&stop);
        let thread_position = Arc::clone(&position);
        let handle = std::thread::Builder::new()
            .name("tdgui-export".into())
            .spawn(move || {
                let done_tx = tx.clone();
                let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                    run_export(
                        &source,
                        request_spec,
                        calibration,
                        params,
                        ChannelSink {
                            tx,
                            end: None,
                            stop: Arc::clone(&thread_stop),
                            position: thread_position,
                            crosshatch,
                        },
                        &thread_stop,
                    )
                }))
                .unwrap_or_else(|payload| Err(anyhow!("export thread panicked: {}", panic_message(&*payload))));
                let _ = done_tx.send(Msg::Done(result));
            })?;
        Ok(Self {
            rx: Some(rx),
            stop,
            handle: Some(handle),
            position,
            eof: false,
        })
    }

    /// Up to `max` fields; blocks until at least one field is ready, the export
    /// ends (`eof()` turns true) or `cancel` is raised.
    pub fn next(&mut self, max: usize, cancel: Option<&AtomicBool>) -> Result<Vec<Field>> {
        let mut out = Vec::new();
        let Some(rx) = self.rx.as_ref() else {
            return Ok(out);
        };
        while out.len() < max && !self.eof {
            let msg = if out.is_empty() {
                match rx.recv_timeout(Duration::from_millis(20)) {
                    Ok(msg) => msg,
                    Err(RecvTimeoutError::Timeout) => {
                        if cancel.is_some_and(|c| c.load(Ordering::Relaxed)) {
                            break;
                        }
                        continue;
                    }
                    Err(RecvTimeoutError::Disconnected) => {
                        self.eof = true;
                        bail!("the export thread ended without a result");
                    }
                }
            } else {
                match rx.try_recv() {
                    Ok(msg) => msg,
                    Err(_) => break,
                }
            };
            match msg {
                Msg::Field(field) => out.push(*field),
                Msg::Done(result) => {
                    self.eof = true;
                    result?;
                }
            }
        }
        Ok(out)
    }

    pub fn eof(&self) -> bool {
        self.eof
    }

    /// `file_loc` of the latest field the decode committed (the input sample
    /// before the export starts).
    pub fn position(&self) -> u64 {
        self.position.load(Ordering::Relaxed)
    }
}

impl Drop for Export {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
        // Dropping the receiver fails the sink's next send, which unwinds the
        // decode (workers are stopped and joined by the stitcher's teardown).
        drop(self.rx.take());
        if let Some(handle) = self.handle.take() {
            let _ = handle.join();
        }
    }
}

fn panic_message(payload: &(dyn std::any::Any + Send)) -> String {
    payload
        .downcast_ref::<&str>()
        .map(|s| s.to_string())
        .or_else(|| payload.downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "non-string panic payload".into())
}

fn run_export(
    source: &SourceDesc,
    spec: Arc<tape_decode::DecoderSpec>,
    calibration: Option<(tape_decode::DecodeRequest, bool)>,
    params: ExportParams,
    mut sink: ChannelSink,
    stop: &AtomicBool,
) -> Result<()> {
    // SECAM two-pass: calibrate at the export start, like the CLI at --offset.
    let spec = match calibration {
        Some((request, enable_fir)) => {
            let mut reader = source.open_reader()?;
            let (_, spec) = crate::cli::run_secam_calibration(
                request,
                spec,
                enable_fir,
                &mut reader,
                params.in_sample,
                Some(stop),
            )?;
            spec
        }
        None => spec,
    };
    if stop.load(Ordering::Relaxed) {
        return Ok(());
    }
    sink.end = params.out_sample;
    let reader = source.open_reader()?;
    if params.threads == 0 {
        let mut reader = reader;
        decode_all(&mut reader, &mut sink, spec, params.in_sample)?;
    } else {
        let mt = MtParams {
            threads: params.threads,
            distance_size: params.distance,
            overlap_count: MT_OVERLAP_COUNT,
            threshold: MT_THRESHOLD,
            trim_fraction: MT_TRIM_FRACTION,
        };
        decode_all_mt(reader, &mut sink, spec, mt, params.in_sample, params.out_sample)?;
    }
    sink.flush();
    Ok(())
}
