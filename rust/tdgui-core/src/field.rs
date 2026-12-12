//! A decoded field as handed to the C++ side.

use tape_decode::{LumaOutput, WriteableField};

pub struct Field {
    pub inner: WriteableField,
    /// The chroma as the CLI writes it, when that differs from the decoded
    /// chroma (NTSC colour-framed fields in the second colour frame are
    /// written inverted, which depends on the field's `seq_no`).
    chroma_written: Option<Vec<u16>>,
    corrected_luma: Option<Vec<u16>>,
    corrected_chroma: Option<Vec<u16>>,
}

impl Field {
    /// Wrap a field whose `seq_no` is final.
    pub fn new(inner: WriteableField) -> Self {
        let chroma_written = match inner.chroma_output() {
            Some(std::borrow::Cow::Owned(chroma)) => Some(chroma),
            _ => None,
        };
        Self {
            inner,
            chroma_written,
            corrected_luma: None,
            corrected_chroma: None,
        }
    }

    /// Encoded 16-bit luma (`Raw` luma is never requested).
    pub(crate) fn set_corrected_luma(&mut self, luma:Vec<u16>) {self.corrected_luma=Some(luma);}

    pub fn luma(&self) -> &[u16] {
        if let Some(y)=self.corrected_luma.as_deref(){return y;}
        match self.inner.luma() {
            LumaOutput::Encoded(values) => values,
            LumaOutput::Raw(_) => &[],
        }
    }

    /// Chroma exactly as the CLI writes it to `_chroma.tbc`.
    pub(crate) fn set_corrected_chroma(&mut self, chroma:Vec<u16>) {self.corrected_chroma=Some(chroma);}

    pub fn chroma(&self) -> Option<&[u16]> {
        self.corrected_chroma.as_deref().or_else(|| self.chroma_written.as_deref()).or_else(|| self.inner.chroma())
    }

    pub fn info_json(&self) -> String {
        serde_json::to_string(&self.inner.info).expect("FieldInfoEntry serializes")
    }

    pub fn dropout_count(&self) -> usize {
        self.inner
            .info
            .drop_outs
            .as_ref()
            .map_or(0, |d| d.field_line.len().min(d.startx.len()).min(d.endx.len()))
    }
}
