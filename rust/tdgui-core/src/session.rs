//! Preview sessions (plan §4.2): one serial decoder started fresh at any RF
//! sample, pulled a few fields at a time.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

use anyhow::Result;
use tape_decode::{Decoder, DecoderMetadata, DecoderSpec, WriteableField, BLOCKSIZE};

use crate::field::Field;
use crate::reader::DecodeReader;
use crate::source::SourceDesc;
use crate::spec::Spec;
use crate::tap::{is_interrupted, InputTap};

pub struct Session {
    reader: DecodeReader,
    decoder: Decoder,
    chunk: usize,
    window: Vec<f32>,
    read_buffer: Vec<f32>,
    /// Absolute sample offset of `window[0]`.
    base: u64,
    /// The first sample the decoder still needs (everything before it is consumed).
    position: u64,
    pending: VecDeque<WriteableField>,
    crosshatch: Option<crate::crosshatch::Stream>,
    emitted: usize,
    /// Fields starting before this sample are dropped (seek warm-up).
    min_file_loc: u64,
    eof: bool,
    metadata: Option<DecoderMetadata>,
    /// Reading from an input tap (not a reader of its own).
    uses_tap: bool,
}

impl Session {
    /// Open a session decoding from `start_sample`, like
    /// `tape-decode decode --offset start_sample`.
    pub fn open(
        source: &SourceDesc,
        spec: &Spec,
        start_sample: u64,
        cancel: Option<&AtomicBool>,
    ) -> Result<Self> {
        Self::open_with(source, spec, start_sample, cancel, None, None)
    }

    /// Like [`Session::open`], reading the input from `tap` (one sequential
    /// reader shared by several sessions) instead of a reader of its own,
    /// unless there is none or it no longer holds the samples from
    /// `start_sample` on (then it opens its own). Once `cancel` is raised,
    /// reads stop: waiting for the tap, and reading the disk (an own reader;
    /// opening fails then). [`Session::next`] then returns what it has, as on
    /// a cancel.
    pub fn open_tap(
        source: &SourceDesc,
        spec: &Spec,
        start_sample: u64,
        tap: Option<&InputTap>,
        cancel: Option<Arc<AtomicBool>>,
    ) -> Result<Self> {
        Self::open_with(source, spec, start_sample, cancel.as_deref(), tap, cancel.clone())
    }

    fn open_with(
        source: &SourceDesc,
        spec: &Spec,
        start_sample: u64,
        cancel: Option<&AtomicBool>,
        tap: Option<&InputTap>,
        reader_cancel: Option<Arc<AtomicBool>>,
    ) -> Result<Self> {
        let decoder_spec: Arc<DecoderSpec> = spec.preview_spec(source, start_sample, cancel)?;
        let mut decoder = Decoder::new(Arc::clone(&decoder_spec), start_sample);
        // An empty window does no work and reports the first sample needed.
        let first_needed = decoder.decode(&[], 0, false).0;
        let tapped = tap.and_then(|tap| tap.reader(first_needed, reader_cancel.clone()).ok());
        let uses_tap = tapped.is_some();
        let reader = match tapped {
            Some(reader) => DecodeReader::new(Box::new(reader)),
            None => {
                let mut reader = source.open_reader_cancellable(reader_cancel)?;
                reader.seek_samples(first_needed)?;
                reader
            }
        };
        let chunk = decoder_spec.readlen() + 4 * BLOCKSIZE;
        Ok(Self {
            reader,
            decoder,
            chunk,
            window: Vec::with_capacity(2 * chunk),
            read_buffer: vec![0.0; chunk],
            base: first_needed,
            position: first_needed,
            pending: VecDeque::new(),
            crosshatch: spec.crosshatch.clone().map(crate::crosshatch::Stream::new),
            emitted: 0,
            min_file_loc: 0,
            eof: false,
            metadata: None,
            uses_tap,
        })
    }

    /// Open a session for showing RF sample `target`: the decoder starts
    /// `warmup` samples earlier (so it has locked on and the field order is
    /// established by `target`), and fields starting before `target` are
    /// dropped. `seq_no` counts the delivered fields only.
    pub fn open_seek(
        source: &SourceDesc,
        spec: &Spec,
        target: u64,
        warmup: u64,
        cancel: Option<&AtomicBool>,
    ) -> Result<Self> {
        let mut session = Self::open(source, spec, target.saturating_sub(warmup), cancel)?;
        session.min_file_loc = target;
        Ok(session)
    }

    /// Whether the session reads from an input tap ([`Session::open_tap`]).
    pub fn uses_tap(&self) -> bool {
        self.uses_tap
    }

    pub fn position(&self) -> u64 {
        self.position
    }

    /// True once the input is exhausted and every field has been returned.
    pub fn eof(&self) -> bool {
        self.eof && self.pending.is_empty() && self.crosshatch.as_ref().is_none_or(|s|s.is_empty())
    }

    pub fn metadata(&self) -> Option<&DecoderMetadata> {
        self.metadata.as_ref()
    }

    /// Decode until `max_fields` fields are ready, the decoder has consumed at
    /// least `max_samples` samples during this call (0 = no limit), `cancel` is
    /// raised (checked before every input chunk) or the input ends.
    pub fn next(
        &mut self,
        max_fields: usize,
        max_samples: u64,
        cancel: Option<&AtomicBool>,
    ) -> Result<Vec<Field>> {
        let start = self.position;
        let mut out = Vec::new();
        loop {
            while out.len() < max_fields {
                if self.crosshatch.is_some() && cancel.is_some_and(|c|c.load(Ordering::Relaxed)) {return Ok(out);}
                let Some(mut field) = self.pending.pop_front() else {
                    break;
                };
                if field.info.file_loc < self.min_file_loc {
                    continue;
                }
                self.emitted += 1;
                field.set_sequence_position(self.emitted);
                let field=Field::new(field);
                if let Some(s)=self.crosshatch.as_mut(){if let Some(f)=s.push(field)?{out.push(f);}}else{out.push(field);}
            }
            if self.eof && self.pending.is_empty() {
                if let Some(s)=self.crosshatch.as_mut(){while out.len()<max_fields {if let Some(f)=s.pop(){out.push(f);}else{break;}}}
            }
            if out.len() >= max_fields
                || self.eof
                || (max_samples != 0 && self.position.saturating_sub(start) >= max_samples)
                || cancel.is_some_and(|c| c.load(Ordering::Relaxed))
            {
                return Ok(out);
            }
            match self.step() {
                Ok(()) => {}
                // A cancel noticed while waiting for the input tap, or
                // reading the disk (the read fails then).
                Err(error) if is_interrupted(&error) || cancel.is_some_and(|c| c.load(Ordering::Relaxed)) => {
                    return Ok(out)
                }
                Err(error) => return Err(error),
            }
        }
    }

    /// Read one chunk and run the decoder over the window (the loop body of
    /// upstream `decode_serial`).
    fn step(&mut self) -> Result<()> {
        let read = self.reader.read(&mut self.read_buffer)?;
        self.window.extend_from_slice(&self.read_buffer[..read]);
        let final_chunk = read < self.chunk;
        let (consumed, fields) = self.decoder.decode(&self.window, self.base, final_chunk);
        self.pending.extend(fields);
        if self.metadata.is_none() {
            self.metadata = self.decoder.metadata();
        }
        if final_chunk {
            self.eof = true;
            self.position = consumed.max(self.position);
            return Ok(());
        }
        if consumed > self.base + self.window.len() as u64 {
            // The decoder skipped past everything buffered (no sync).
            self.reader.seek_samples(consumed)?;
            self.window.clear();
        } else {
            self.window.drain(..(consumed - self.base) as usize);
        }
        self.base = consumed;
        self.position = consumed;
        Ok(())
    }
}
