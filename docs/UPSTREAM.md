# Upstream tracking and divergence log

This is the divergence log of plan §3.2 / §9. Upstreams are pinned git
submodules under `third_party/` and are **never edited in place**. Code we need
from them in modified form is copied into this repository with a provenance
header and `// LOCAL:` markers, listed in `docs/upstream-files.txt`, and diffed
against the pinned submodule by `scripts/upstream-diff.sh`.

Keep this file current with every change that adds, removes or alters a
divergence. Sections are appended to by component (tape-decode-rs, tbc-tools);
keep the headings. vhs-decode (hifi-decode) is §7.

## 1. Pinned revisions

| Submodule | Path | Pinned commit | Notes |
|---|---|---|---|
| tape-decode-rs | `third_party/tape-decode-rs` | `4a67b9d88be1d35e79e5a6d13d376adeb1b81850` (peppi001 fork, Profile Maker alpha.5) | Fork library crate linked directly into `rust/tdgui-core`; based on `a2206f011e35135526e9cb42c01570e5eb7ed42c`. FIR and legacy AGC opt-in; crosshatch remains disabled. |
| tbc-tools | `third_party/tbc-tools` | `e57936d6615164864c6bd1560e86dce081b28b6b` | Built from our own CMake lists (D4). |
| vhs-decode | `third_party/vhs-decode` | `a80106300e175387124634e21e833aa4e57c0738` (nightly-2026-11-17) | Reference only (`update = none`, not built or checked out by default): hifi-decode, ported to Rust in `rust/tdgui-hifi` (§7). |

`rust/tdgui-core/Cargo.lock` mirrors the dependency versions of
`third_party/tape-decode-rs/Cargo.lock` (realfft, rustfft, sci-rs, symphonia…),
so our decode is bit-identical to the upstream CLI built with the same
`-C target-cpu`. Re-sync it on every bump (step 4 below).

The fork is pinned by gitlink, not a moving branch or an external executable. Its
library is statically linked into the GUI. `luma_fir_eq` and `legacy_chroma_agc`
are disabled by default; the FIR JSON survives profile round trips and the
selected FIR mode is retained during preview/export SECAM calibration. The
standalone alpha.5 optimizer UI is not yet integrated; the separate experimental
crosshatch algorithm is not enabled. The original CLI provenance headers remain
pinned to the actual base revision from which those local copies were derived.

## 2. Copied and patched files

The machine-readable list is `docs/upstream-files.txt` (kinds: `copy`,
`partial`, `derived`, `patched`). Each local file names its upstream path and
commit in a header between `UPSTREAM-PROVENANCE` and `END-PROVENANCE`.

### 2.1 tape-decode-rs (`rust/tdgui-core/src/upstream/`)

| Local file | Upstream file | Kind | Local changes | Why |
|---|---|---|---|---|
| `reader.rs` | `crates/tape-decode-cli/src/reader.rs` | copy | `open_source` wraps the file in the local `largeread::LargeReadFile`; added `open_source_cancellable` (disk reads fail once a cancel flag is raised) | Raw readers + `SampleSource`/`DecodeReader` (D2); large reads keep many parallel preview sessions fast on a spinning disk (symphonia reads 32 KB at a time); a session or tap superseded by a seek stops reading at once. |
| `flac.rs` | `crates/tape-decode-cli/src/flac.rs` | copy | `StreamInfoTotalHidden` wrapper; STREAMINFO parser appended | MISRC FLAC (D1; length rules in the local `flacmeta.rs`). |
| `metadata.rs` | `crates/tape-decode-cli/src/metadata.rs` | copy | none | `.tbc.json` `videoParameters`/`pcmAudioParameters` (D2). |
| `fields_match.rs` | `crates/tape-decode-cli/src/fields_match.rs` | copy | none | MSRE used by the MT stitch (D2). |
| `decode.rs` | `crates/tape-decode-cli/src/decode.rs` | copy | `FieldSink` instead of `DecodeWriter`; cancel hooks; out-sample bound; `Tape` seeks to the first needed sample | Serial decode, SECAM calibration, MT stitcher (D2). |
| `profiles/mod.rs` | `crates/tape-decode-cli/src/profiles/mod.rs` | copy | `include_str!` paths point into the submodule | Profile resolution; the JSON tables are **not** copied (D2). |
| `cli.rs` | `crates/tape-decode-cli/src/cli.rs` | partial | value enums derive serde instead of clap; `run_decode` (cli.rs:383-590) split into `resolve_profile` / `build_request` / `wants_secam_calibration` / `run_secam_calibration`; `inputfreq` from the source, `skip_chroma` an option, `rf_export_raw_tbc` false | `DecodeRequest` construction (D2). |
| `spec_metadata.rs` | `crates/tape-decode/src/decode/mod.rs` (`Decoder::metadata`), `decode/field.rs` (out scale, line count), `spec.rs` (black IRE, colour system) | derived | re-expressed over the public `DecodeRequest` | TBC video parameters before any field decodes (D5). |
| `../tap.rs` (`rust/tdgui-core/src/tap.rs`) | `crates/tape-decode-cli/src/decode.rs` (`Tape`) | derived | own module: 16-bit sample storage in blocks, engine-set horizon/reserve, memory budget, cancellable readers, fallback for sessions before the buffered range | One sequential reader shared by the preview sessions of a seek on a spinning disk (D13). |

The CLI-only `writer.rs`, `os.rs`, `main.rs` and the `compare`/`write-profile`
subcommands are not copied. `src/options.rs` is our own serde mirror of
`DecodeArgs` (same field names and types as the clap struct) and must follow
upstream option changes; `resources/decoder-options.json` describes it for the
GUI (a unit test keeps both in sync).

### 2.2 tbc-tools (`src/thirdparty_patched/tbc-tools/`)

Patched copies go under `src/thirdparty_patched/tbc-tools/`, keep the
upstream relative path below `third_party/tbc-tools/`, carry the same
provenance header (with `//` comments) and are listed as `patched` in
`docs/upstream-files.txt`. The current list (D3, D6, D7) is in §6.2.

## 3. Upstream API surfaces we depend on

### 3.1 tape-decode (pinned fork library crate)

- `Decoder::new(Arc<DecoderSpec>, start_sample)`, `Decoder::decode(window, window_start, final_chunk) -> (consumed, Vec<WriteableField>)`, `Decoder::metadata()`, `Decoder::secam_lo_trim()`; an empty-window `decode` reports the first sample needed without side effects.
- `DecoderSpec::new(&DecodeRequest)`, `readlen()`, `samples_per_field()`, `decodes_chroma()`, `chroma_phase_continuous()`.
- `DecodeRequest` (all fields, built in `upstream/cli.rs`), `DecodeProfile { sys_params, decoder_params, decode_options }`, `SysParams` (read by `spec_metadata.rs`: `color_system`, `frame_lines`, `line_period`, `outlinelen`, `ire0`, `hz_ire`, `vsync_ire`, `output_zero`, `color_burst_us`, `active_video_us`, `fps`), `DecoderParams::is_composite_color`, `DecodeOptions` (profile defaults), `LineSystem::line_count`, `ColorSystem`, `FieldOrderAction`, `WowInterpolation`, `Ire0Adjust`, `NotchFilter`.
- `WriteableField { info: FieldInfoEntry }`, `luma() -> &LumaOutput`, `chroma()`, `chroma_output()` (second NTSC colour frame inverted), `set_sequence_position(seq_no)`.
- `FieldInfoEntry` (serde field names define the `.tbc.json` entry), `DropOuts`, `VitsMetrics`, `DecoderMetadata`, `BLOCKSIZE`.
- Behaviour relied on: a fresh decoder emits its first field only at a detected *first* field after locking on (up to ~2 fields after the start); the MT stitch is deterministic for fixed parameters.

### 3.2 symphonia (via the copied `flac.rs`)

`FlacReader::seek` rejects timestamps past `Track::num_frames` (the STREAMINFO
total), and `num_frames` is private to the reader (symphonia-bundle-flac 0.6.0,
`demuxer.rs`). D1 depends on a total of 0 meaning "unknown" there. The reader
test `flac_normal_and_misrc` asserts the stock behaviour so a fix upstream is
noticed.

### 3.3 tbc-tools

See §6.3.

## 4. Divergences

### D1 — MISRC FLAC sample count and seeking (tape-decode-rs, copy)

MISRC-GUI (harrypm/MISRC-GUI, `common/flac_writer.c`, `misrc_capture.c`
`cli_finalize_rf_flac_metadata`, `misrc_gui/output/gui_record.c`
`gui_record_finalize_flac_metadata`) writes mono RF FLAC with the STREAMINFO
sample rate = RF rate / 1000 (40000 Hz for 40 MSPS); frame headers use the
same rate and the SEEKTABLE carries real sample numbers. Finalized captures
have the STREAMINFO total rewritten to round(N / 1000) and Vorbis tags
`RF_TOTAL_SAMPLES` = N, `RF_SAMPLE_RATE`, `RF_SAMPLE_RATE_KHZ`,
`DURATION_SECONDS`, `LENGTH`; unfinalized ones keep libFLAC's real total.
Upstream takes the header total literally: `--offset` past it yields 0 fields
(verified with the pinned CLI at offset 2.8e9 on the sample capture), because
symphonia's seek returns `OutOfRange` for any target past the stated total.

Ours (`upstream/flac.rs`, `flacmeta.rs`, `source.rs`):
- RF length = the real sample count of the stream, read from the last frame
  header (CRC-8 and CRC-16 checked), whatever the header states. The header
  and tags are checked against it and the RF rate (consistent: header total
  = the count, 0, its low 36 bits or round(count / 1000); `RF_TOTAL_SAMPLES`
  = the count; `RF_SAMPLE_RATE` = the RF rate; header rate = the RF rate or
  RF / 1000); a mismatch is a warning (`SourceDesc::warnings`,
  `td_source_warnings`, `td_flac_probe`'s message), not an error. Refused only
  when not mono, a header rate of 0 or no complete last frame (was: header
  total × RF rate / header rate, files assumed correct; then: exactly two
  shapes accepted, which refused FLAC-Chop cuts).
- The FLAC is read through `StreamInfoTotalHidden`, which presents the 36-bit
  STREAMINFO total as 0 (= unknown) to symphonia. Seeks past the header total
  then work (SEEKTABLE + binary search), and reading never stops at it.
  Nothing else changes (MD5 is not verified on decode).
- Tests: `flacmeta::unit::*` (the rules), `tests::readers::flac_misrc_gui_synthetic`
  (FLACs built in the test: finalized MISRC-GUI file read and seeked; FLAC-Chop
  shape read and seeked without a warning; other rate, other header total and
  wrong `RF_TOTAL_SAMPLES` opened at the stream's length with a warning;
  truncated file refused), `tests::readers::flac_misrc_untagged_ffmpeg` (ffmpeg
  FLAC at 40000 Hz with the real and the /1000 total; full read, seeks near the
  end; other totals warned about), `tests::ffi_smoke::flac_probe`,
  `tests::golden::golden_session_seek_misrc_flac` (seeks at 10 s, 70 s and
  74 s of the real capture).

### D2 — CLI-only pieces copied into tdgui-core (tape-decode-rs, copy)

Readers, profile resolution, request building, `.tbc.json` metadata types and
the serial/MT decode drivers live only in the CLI crate. They are copied into
`rust/tdgui-core/src/upstream/` (table in §2.1). Local changes are limited to
visibility/plumbing, error and cancel hooks, and:
- `decode.rs`: fields go to a `FieldSink` trait object instead of the CLI's
  file writer; the MT orchestrator takes an exclusive `end` sample and never
  spawns segments starting past it (the sink stops at the first field with
  `file_loc ≥ end`; earlier fields are unaffected, so a bounded export equals
  the CLI's output truncated at `end`); the `Tape` seeks a seekable source to
  the first sample needed instead of streaming from sample 0 (identical
  samples reach the decoders; avoids decoding a whole FLAC prefix); worker
  stop flags are raised together on teardown.
- `cli.rs`: `inputfreq` comes from the `td_source` rate; luma-only is the
  `skip_chroma` option instead of an absent `--chroma-out`; raw f32 luma is
  never requested; SECAM calibration takes a cancel flag.

Equivalence is checked by `tests::golden::golden_export_matches_cli`
(bit-identical `.tbc`, `_chroma.tbc`, `.tbc.json` vs the CLI, MT and serial).

### D3 — tbc-tools dropout correction on in-memory windows (tbc-tools, copy)

See §6.4 (D3).

### D4 — tbc-tools built from our own CMake lists (tbc-tools, build)

See §6.4 (D4) and `cmake/TbcTools.cmake`. D6 (ONNX Runtime optional; patched comb.cpp without it)
and D7 (tbc-tools logic re-expressed in `src/stages/`) are in §6.4 too.

### D5 — TBC video parameters derived from the request (tape-decode-rs, derived)

`Decoder::metadata()` is only available after a field has been decoded, and
the `DecoderSpec` fields it reads are crate-private. `spec_metadata.rs`
re-derives the same values from the public `DecodeRequest` (sys params, NTSC-J,
level adjust, composite colour) so `td_spec_video_params` is available right
after spec construction. The golden session tests assert it equals
`Decoder::metadata()` bit for bit, and the export golden test that the whole
`.tbc.json` equals the CLI's. Review it by hand on every bump
(`scripts/upstream-diff.sh --upstream-changes spec_metadata`).

### D14 — profile parameters as GUI options (tape-decode-rs, derived)

tape-decode sets its filter parameters only in profiles (`--profile-file` on
the CLI). The GUI exposes them as options (the Profile groups, keys named like
vhs-decode's parameters) and applies them to the flattened profile JSON before
it is deserialized (`rust/tdgui-core/src/tuning.rs`; `Spec::new` loads the
profile with `spec::load_profile_json` instead of `load_profile_arg`). With
every Profile setting at Auto the profile is unchanged. Bump check: §5 step 5.

### D13 — shared sequential input for preview sessions (tape-decode-rs, derived)

`rust/tdgui-core/src/tap.rs` (`InputTap`) re-expresses upstream's `Tape`
(`decode.rs`: a forerunner thread owns the only reader and streams the input
forward into memory; decoders copy samples out and wait on a condvar for
samples not read yet; everything before the slowest live reader and the
reserve of a reader still to start is dropped). Local differences: samples of
integer formats and FLAC up to 16 bits are stored as their 16-bit codes and
widened on the way out with the readers' exact arithmetic (unit test: every
code round-trips bit-identically); storage is a deque of 1 M-sample blocks
(no front drain); reading goes ahead to a horizon set by the preview engine
(the buffer's end) and at most a byte budget past the floor; readers carry a
cancel flag (`Session::next` treats an interrupted wait as a cancel); the tap
starts and keeps `LEAD` samples before a session start (`BLOCKSIZE` +
`BLOCKCUT`); a session whose start the tap no longer holds opens its own
reader. Used by `Session::open_tap` / `td_session_open_tap` (preview only;
the export keeps the upstream `Tape`). Equivalence: `tap::tests`, and
`tests::golden::tap_sessions_synth` / `golden_session_seek_slice` compare
fields of tap sessions with sessions reading on their own. Review it by hand
on a bump if upstream's `Tape` changes.
## 5. Bump procedure

1. `git -C third_party/<name> fetch && git -C third_party/<name> checkout <rev>`.
2. `scripts/upstream-diff.sh --upstream-changes` — what changed upstream in
   every file we copied or derived from, since the commit in our headers.
   Port relevant changes into the copies (keep `// LOCAL:` markers; keep the
   local changes minimal) and re-check the derived file by hand.
3. Update the commit in every provenance header (and §1 above), then
   `scripts/upstream-diff.sh --check` must pass. `scripts/upstream-diff.sh`
   (or `--stat`) shows the remaining local changes for review.
4. tape-decode-rs: re-sync `rust/tdgui-core/Cargo.lock` with upstream's
   (`cp third_party/tape-decode-rs/Cargo.lock rust/tdgui-core/Cargo.lock`, then
   `cargo build` inside `rust/tdgui-core` re-adds our own dependencies while
   keeping the shared versions).
5. Options: compare upstream `DecodeArgs` (cli.rs) with `src/options.rs` and
   `resources/decoder-options.json` — new, renamed or re-defaulted flags. The
   `cargo test` unit tests catch struct/schema drift; `DecodeRequest` changes
   surface as compile errors in `upstream/cli.rs`.
   Profile parameters: the GUI's Profile settings (`rust/tdgui-core/src/tuning.rs`,
   `PARAMS`) hardcode the JSON paths of `DecoderParams`, `NonlinearParams`,
   `DecodeOptions` and `SysParams` (`crates/tape-decode/src/request.rs`). Compare
   those structs with `PARAMS` and `resources/decoder-options.json`: new, renamed
   or removed parameters, and parameters that became optional (a `none` value)
   or gained a serde default (`missing`). `tuning::tests::every_profile_parameter_is_covered`
   fails for a parameter an embedded profile sets that `PARAMS` lacks, and
   `profile_values_round_trip_every_profile` for one whose mapping is wrong; a
   parameter no embedded profile sets is only found by reading `request.rs`.
6. Run the golden tests (acceptance gate): build the upstream CLI from the new
   submodule with the same `RUSTFLAGS` as the tests, then
   `TDGUI_SAMPLE_DIR=<samples> TDGUI_TD_CLI=<cli> RUSTFLAGS="-C target-cpu=native" cargo test --release -- --test-threads=1`
   in `rust/tdgui-core`. Export output must be bit-identical to the CLI.
7. Update this file (revisions, file table, API surfaces, divergences).

## 6. tbc-tools

Everything specific to tbc-tools (chroma stage, dropout correction): the
details behind §2.2, §3.3 and D3/D4/D6/D7, plus its tests and bump steps.

### 6.1 Pinned revision

`third_party/tbc-tools` at `e57936d6615164864c6bd1560e86dce081b28b6b`. Never
edited; running its Python leaves `__pycache__` in the submodule, so use
`PYTHONDONTWRITEBYTECODE=1` (see 6.6).

### 6.2 Copied, patched and derived files

| Local file | Upstream file | Kind | Local changes | Why |
|---|---|---|---|---|
| `src/thirdparty_patched/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.h` | `src/tbc-dropout-correct/dropoutcorrect.h` | patched | no QThread/Q_OBJECT/`run()`/abort flag/`CorrectorPool`; constructor from `VideoParameters`; public `correctFrame()`; `Statistics` public | D3 |
| `src/thirdparty_patched/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.cpp` | `src/tbc-dropout-correct/dropoutcorrect.cpp` | patched | `run()` replaced by `correctFrame()` (its per-frame body, single source); algorithm unchanged | D3 |
| `src/thirdparty_patched/tbc-tools/src/tbc-chroma-decoder/comb.cpp` | `src/tbc-chroma-decoder/comb.cpp` | patched | `split3DnnTransform`'s `thread_local` FFT work arrays `alignas(64)` (upstream crash fix); `LDCHROMA_HAS_ONNX` (1 with ONNX Runtime = upstream code; 0 without: the ONNX/CUDA provider helpers and the embedded-model include compiled out, `split3DnnTransform` takes upstream's "nnTransform3D unavailable" fallback) | D6 |
| `src/thirdparty_patched/tbc-tools/stubs/onnxruntime_cxx_api.h` | (none: stands in for ONNX Runtime's header included by upstream `comb.h`) | local | empty header; on the include path only without ONNX Runtime | D6 |
| `src/stages/tbcadapter.cpp` | `src/library/tbc/tbcmetadata.cpp` | derived | `VideoParameters::read` + `initialiseVideoSystemParameters` (fSC table, line defaults), `getNumberOfFrames`/`getFieldNumber` pairing | D7 |
| `src/stages/chromastage.cpp` | `src/tbc-chroma-decoder/main.cpp`, `decoderpool.cpp`, `sourcefield.cpp` | derived | option validation / decoder set-up, `DecoderPool::process` ordering, `applyFullFrameDecodeBounds` (verbatim), `SourceField::loadFields` from memory | D7 |

The matching entries in `docs/upstream-files.txt`:

```
# --- tbc-tools (D3, D6, D7) ----------------------------------------------------
patched  src/thirdparty_patched/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.h    third_party/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.h
patched  src/thirdparty_patched/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.cpp  third_party/tbc-tools/src/tbc-dropout-correct/dropoutcorrect.cpp
patched  src/thirdparty_patched/tbc-tools/src/tbc-chroma-decoder/comb.cpp             third_party/tbc-tools/src/tbc-chroma-decoder/comb.cpp
derived  src/stages/tbcadapter.cpp      third_party/tbc-tools/src/library/tbc/tbcmetadata.cpp
derived  src/stages/chromastage.cpp     third_party/tbc-tools/src/tbc-chroma-decoder/main.cpp
derived  src/stages/chromastage.cpp     third_party/tbc-tools/src/tbc-chroma-decoder/decoderpool.cpp
derived  src/stages/chromastage.cpp     third_party/tbc-tools/src/tbc-chroma-decoder/sourcefield.cpp
derived  src/stages/chromastage.cpp     third_party/tbc-tools/src/tbc-video-export/src/tbc_video_export/process/wrapper/wrapper_tbc_chroma_decoder.py
derived  src/stages/dropoutcorrector.cpp third_party/tbc-tools/src/tbc-video-export/src/tbc_video_export/process/wrapper/wrapper_tbc_dropout_correct.py
```

Shipped data: `resources/export-profiles.json` is tbc-video-export's
`--dump-default-config` output plus a leading `_provenance` key.

### 6.3 API surfaces we depend on

- `TbcMetaData::VideoParameters`, `TbcMetaData::Field` (+ `VitsMetrics`,
  `DropOuts`), `TbcMetaData::LineParameters::applyTo`, `parseVideoSystemName`,
  `VideoSystem`.
- `SourceField { field, data, guide, fieldNumber }` and the layout contract of
  `SourceField::loadFields` (look-behind / frames / look-ahead, two entries per
  frame, blank frames = black with frame 1's metadata, second field shifted by
  2 samples when `isSubcarrierLocked` on 625-line PAL/SECAM).
- `ComponentFrame` (`init`, `y/u/v`, `getY`, `setY`); `OutputWriter`
  (`Configuration`, `updateConfiguration` adjusting `VideoParameters` for
  padding, `getStreamHeader`, `convert`).
- Decoder classes called directly (not through `DecoderPool`/`DecoderThread`):
  `PalColour::updateConfiguration/decodeFrames`, `Comb::updateConfiguration/decodeFrames`,
  `MonoDecoder(MonoConfiguration)::configure/decodeFrames`,
  `SecamDecoder(SecamConfiguration)::configure/decodeFrames`,
  `SecamPredemodDecoder(SecamConfiguration)::configure/decodeFrames`, their
  `Configuration` structs and `getLookBehind/getLookAhead`,
  `TransformPal3D::getLookBehind/getLookAhead`.
- `DropOutCorrect` algorithm (patched copy, D3) and `Filters` (library).
- tbc-video-export behaviour mirrored in C++: export modes and per-TBC
  decoder options (`program_state.py`, `wrapper_tbc_chroma_decoder.py`),
  dropout-correct `-i` / `--overcorrect` rules
  (`wrapper_tbc_dropout_correct.py`), default decoders per system
  (`common/video_system.py`).

### 6.4 Divergences

#### D3 — dropout correction on in-memory windows (tbc-tools, patched)

`DropOutCorrect` is a `QThread` that pulls frames from a file-reading
`CorrectorPool`. The patched copy drops the thread/pool plumbing and exposes
`correctFrame()` (the per-frame body of `run()` for one source) on in-memory
`SourceVideo::Data`. `TbcDropoutCorrector` (src/stages) wraps it behind our
`DropoutCorrector` interface and applies it to the luma and chroma planes
separately, as tbc-video-export runs tbc-dropout-correct once per TBC. Multi-
source correction (VBI frame mapping, several captures) is not carried over.
Checked by `tests/stages` `stages_dropoutcorrector`: bit-identical to the
upstream tool (built unmodified as `tdgui-ref-dropout-correct`) on both TBCs,
intra/inter-field × overcorrect, with the sample's own dropouts and with ~1600
synthetic spans (burst, burst/active boundary, line ends, adjacent lines).

#### D4 — tbc-tools built from our own CMake lists (tbc-tools, build)

`cmake/TbcTools.cmake` defines `tbc-library` (dropouts, filters, jsonio,
logging, sourcevideo, sqliteio, tbcmetadata; Qt6::Sql only for sqliteio; no
VBI), `tbc-chroma` (all decoder classes, DecoderPool/OutputWriter, no
`main.cpp`, `LDCHROMA_HAS_CUDA=0`; `LDCHROMA_HAS_ONNX=1` with ONNX Runtime,
else 0, see D6), `tbc-dropout` (D3) and `tdgui-stages` (src/stages). Upstream
sources are compiled with `-w`. Upstream's own CMake (CUDA detection,
`ONNXRUNTIME_ROOT`) is not used: ONNX Runtime comes from
`cmake/OnnxRuntime.cmake` (Microsoft's prebuilt CPU release, pinned version
and SHA-256), and `cmake/TbcTools.cmake` embeds
`src/tbc-chroma-decoder/resources/chroma_net_v2.onnx` the way upstream's
`src/tbc-chroma-decoder/CMakeLists.txt` does (same generated
`chroma_net_v2_onnx_data.{h,cpp}`, `kChromaNetV2OnnxData[Size]`). A bump must
compare the source lists and that model embedding with
`src/library/CMakeLists.txt` and `src/tbc-chroma-decoder/CMakeLists.txt`.

#### D6 — ONNX Runtime optional for the chroma decoder (tbc-tools, patched)

Upstream `comb.cpp` links ONNX Runtime unconditionally for the NN Transform 3D
decoder (`--decoder nntsc3d` / `nntransform3d`: an embedded `chroma_net_v2`
model run on 4×16×16 FFT tiles, CPU or optional CUDA / CoreML provider), and
`comb.h` includes its header.

- **Upstream bug fixed in the patched copy (both builds):**
  `Comb::FrameBuffer::split3DnnTransform()` plans its 4×16×16 FFTs on
  `fftw_malloc()`ed buffers (SIMD-aligned) but runs them with
  `fftw_execute_dft()` on `static thread_local fftw_complex` arrays, which
  are only 8-byte aligned. With an FFTW that has AVX/SSE2 codelets (Debian /
  Ubuntu's `libfftw3`) the first NN frame crashes (`vmovapd` on a misaligned
  address, SIGSEGV). The copy declares the two arrays `alignas(64)`; worth
  reporting upstream, after which this part of the patch can go.
- **With ONNX Runtime** (default; `cmake/OnnxRuntime.cmake` fetches Microsoft's
  prebuilt CPU release 1.23.2 and the package scripts bundle it): `tbc-chroma`
  compiles the patched `comb.cpp` with `LDCHROMA_HAS_ONNX=1` (upstream's code
  path; only the alignment fix differs) plus the embedded model (D4), and
  `LDCHROMA_HAS_CUDA=0`. `ChromaStage` offers
  `nntsc3d` (= `nntransform3d`) for NTSC, like tbc-chroma-decoder's `main.cpp`
  (`dimensions = 3`, `nnTransform3D = true`; look-behind 1, look-ahead 2). It
  sets `LDDECODE_NNTRANSFORM3D_PROVIDER=cpu` when unset (our runtime has no
  CUDA provider; upstream's `auto` would probe the CUDA driver first) and holds
  the FFTW planner lock during the first NN decode on each thread, because
  `split3DnnTransform()` creates its `thread_local` FFTW plans unguarded.
  `nnTransform3D` (upstream's CUDA kernel path) is refused: it needs CUDA.
- **Without ONNX Runtime** (`-DTDGUI_WITH_ONNXRUNTIME=OFF`, or `AUTO` when it
  cannot be fetched): the patched `comb.cpp` compiles the ONNX code out behind
  `LDCHROMA_HAS_ONNX=0`, and an empty stub `onnxruntime_cxx_api.h` (first on
  the `tbc-chroma` include path) satisfies the unmodified `comb.h`. If the NN
  path is ever reached it behaves like upstream's "nnTransform3D unavailable"
  fallback (2D chroma). `ChromaStage` lists `nntsc3d` as unavailable and the
  settings panel does not offer it (its help says why).

All other decoders are unaffected (golden tests). `tests/stages`
`nnTransform3d` runs the NN decoder on a synthetic NTSC capture (colour bars):
it must recover the bars' I/Q within 10 % of the 2D comb's levels and differ
from the 2D comb (which is what upstream's fallback would produce). It is not
a bit-exact golden test against the reference tool.

#### D7 — tbc-tools logic re-expressed in our stages (tbc-tools, derived)

To run the decoders without files, `src/stages` re-expresses small pieces of
upstream logic (§6.2): the `.tbc.json` → `VideoParameters` conversion and fSC
table, frame pairing, `DecoderPool::process` ordering and full-frame bounds,
`SourceField::loadFields`, and tbc-video-export's Y/C merge rules (Y from the
luma TBC decoded with the luma decoder and `--chroma-gain 0`; U/V from the
chroma TBC with `--luma-nr 0`). The golden test `stages_chromastage` compares
`ChromaStage` against `tbc-chroma-decoder` (upstream `main.cpp` built against
our `tbc-chroma`) bit for bit: PAL 2D, Transform 2D/3D, SECAM FM, SECAM
pre-demod, mono, Y/C merge and combined, gain/phase/NR, simple-PAL, threshold,
padding, line overrides (odd first line → BFF), full frame, black-and-white,
y4m headers. NTSC comb decoders are not covered (no NTSC sample yet).

Known upstream behaviour kept as is: `SecamDecoder` prints `SECAMDIAG` /
`SECAMINPUT` diagnostics to stderr for every field.

#### D8 — export command building re-implemented (tbc-tools, derived)

tbc-video-export is a Python orchestrator that needs a finished `.tbc` and
complete `.tbc.json` (§2.6). `src/export/ffmpegargs.cpp` re-implements its
ffmpeg command builder (`process/wrapper/wrapper_ffmpeg.py`, profile selection
from `config/config.py` / `config/profile.py`, colour and frame-rate tables from
`common/video_system.py`, bit-depth formats from `common/enums.py`) over the
shipped `resources/export-profiles.json`. Same argument order, profile/variant
selection (hwaccel, video system, SECAM→PAL and PAL-M→NTSC geometry fallback,
including the upstream quirk that an unconstrained variant such as
`h264_vaapi` wins before the fallback), filter chain, codec options
(x264/x265 `videoformat=`, mpeg2 `-video_format`, ffv1 full-frame slices),
automatic `tbc_*` metadata, MKV JSON attachment. Deliberate
differences (the upstream checksum tee is not ported):

- One video input, `-i pipe:0`: a y4m stream that is
  already the merged YUV444P16 (GRAY16 for luma only / 4fsc) from ChromaStage,
  so the graph starts with `[0:v]`. Upstream has two chroma-decoder pipes and
  `extractplanes`/`mergeplanes` (bit-identical: OutputWriter is per-plane).
- `-thread_queue_size N` is an output option, right before the output file:
  ffmpeg 9 no longer accepts it before an input ("cannot be applied to input
  url pipe:0"); upstream puts it before each video input.
- Raw 4fsc luma: ExportJob sends the two fields woven into one GRAY16 y4m frame
  (`A0:0`, unknown SAR, like rawvideo) instead of `-f rawvideo … -i <tbc>` +
  `il=l=i:c=i`; the woven frame equals `il`'s output.
- Audio inputs are aligned PCM pipes (`-f s16le|s24le|s32le -ar -ac -i
  {AUDIO<i>}`) with no `-ss/-t/-itsoffset` (trimming/alignment is done by
  AlignMap), plus `-shortest` before the output (R12). Each is preceded by
  `-probesize 32 -analyzeduration 0`: with the default probe size ffmpeg waits
  for seconds of audio before reading more video, which deadlocks the
  in-process pipes.
- Chapters: our markers are written to an FFMETADATA1 file and mapped with
  `-map_metadata`/`-map_chapters` (upstream only maps tbc-export-metadata's
  ffmetadata). No subtitle/VBI metadata export, no `--two-step`.
- `-y` is on by default (the GUI confirms overwrites); `tbc_tools_application`
  / `tbc_tools_version` name our application.

Checked by `tests/export` `export_ffmpegargs`: the expected command lines are
tbc-video-export's own `--dry-run` output (12 cases: ffv1 PAL Y/C, prores_hq,
h264_web NTSC/SECAM/PAL-M anamorphic, luma-only, h264 VA-API, h265 NVENC +
device, d10 SECAM, black level + D1, full-frame ffv1 slices, 4fsc),
stored in the test and rewritten only by the differences above; when python3
can run the pinned submodule the stored lines are re-checked live, so a bump
that changes upstream's commands fails the test. `export_golden` runs the real
tbc-video-export (with our reference tbc-chroma-decoder/tbc-dropout-correct on
PATH) against ExportJob: byte-identical y4m (pal2d, transform3d), identical
decoded ffv1 frames and stream parameters, identical raw 4fsc frames.

#### D15 — horizontal shift of the active area (tbc-tools, GUI-only)

`tbc-chroma-decoder` takes the active area's horizontal bounds only from the
`.tbc.json` (`activeVideoStart`/`End`); it has no option to move them. The
Framing setting *Shift active area* (`active_area_shift`, ±64 samples) adds an
offset to both bounds in `ChromaStage::configure` after the line overrides,
so the output width is unchanged. `ChromaStage::clampActiveAreaShift` keeps
the area 16 samples inside the line (the full-frame decode margin);
`--full-frame` replaces the bounds, so the shift does nothing there. The
preview's crop, guides and scopes use the same shifted bounds
(`MainWindow::previewParams`). TBC side outputs keep the capture's bounds.
At 0 the stage is unchanged, so the golden test still applies.

### 6.5 Tests

`export_ffmpegargs` and `export_golden` (tests/export) cover D8 and the whole
export pipeline (see D8); the golden test also needs python3, ffmpeg/ffprobe
and `baseband_stereo_ch1_ch2.wav` in `$TDGUI_SAMPLE_DIR`.

```
TDGUI_SAMPLE_DIR=/path/to/samples \
TDGUI_TAPE_DECODE=/path/to/tape-decode   # or -DTDGUI_TAPE_DECODE_CLI=... at configure
ctest --test-dir build -R stages_
```

`stages_testdata` (fixture) runs `tape-decode decode --input-format s16le
--frequency 40 --profile PAL_VHS` on `slice_10s_3s.s16` once into
`build/tests/stages/testdata`; without the sample or CLI the golden cases skip.

### 6.6 Bump steps (tbc-tools)

1. Check out the new revision; `scripts/upstream-diff.sh --upstream-changes tbc-tools`.
2. Port upstream changes into the three patched files; re-check D7 sources by hand
   (`tbcmetadata.cpp` defaults/reader, `decoderpool.cpp`, `sourcefield.cpp`,
   `main.cpp` option handling, tbc-video-export wrappers).
3. Compare our source lists with upstream's `CMakeLists.txt` files (new
   decoder sources, new dependencies, the embedded NN model's file name and
   symbols) and `ChromaOptions` with `main.cpp`'s options (NN decoder names,
   `nnTransform3D` look-ahead). If upstream's ONNX Runtime minimum moves past
   our pin, bump `TDGUI_ONNXRUNTIME_VERSION` and the SHA-256 table in
   `cmake/OnnxRuntime.cmake` (one entry per release archive we ship). Build once
   with `-DTDGUI_WITH_ONNXRUNTIME=OFF` too: the patched `comb.cpp` must still compile.
4. Regenerate `resources/export-profiles.json`:
   `cd $(mktemp -d) && PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=<repo>/third_party/tbc-tools/src/tbc-video-export/src python3 -m tbc_video_export --dump-default-config`
   and re-add the `_provenance` key with the new commit.
5. Run `ctest -R stages_` with the sample: all golden cases must pass.
6. Run `ctest -R export_` with the sample. If `liveUpstreamDryRun` fails,
   upstream changed its ffmpeg commands: port the change into
   `src/export/ffmpegargs.cpp` and replace the stored `kOracle` lines in
   `tests/export/tst_ffmpegargs.cpp` with the new `--dry-run` output.

## 7. vhs-decode (hifi-decode)

The HiFi (AFM) audio decoder of plan §4.9 / L1 is a Rust port of hifi-decode
(`vhsdecode/hifi/`, Python with numba/scipy/soxr; GPL-3) in the crate
`rust/tdgui-hifi`, exposed by tdgui-core as `td_hifi_*` (§7.3).

### 7.1 Pinned revision

`third_party/vhs-decode` at `a80106300e175387124634e21e833aa4e57c0738`
(github.com/oyvindln/vhs-decode, the canonical repository). It is a
**reference-only** submodule: `.gitmodules` sets `update = none` and
`shallow = true`, so `git submodule update --init --recursive` and CI do not
fetch it (or its large test-data submodules); `scripts/upstream-diff.sh`
fetches the pinned commit on first use. Nothing is built from it.

### 7.2 Ported files

All are Python → Rust re-expressions, listed as `derived` in
`docs/upstream-files.txt`, with provenance headers; the module docs carry the
`LOCAL:` notes.

| Local file (`rust/tdgui-hifi/src/`) | Upstream (`vhsdecode/hifi/`) | What |
|---|---|---|
| `params.rs` | `constants.py`, `HiFiDecode.py` (`AFEParams*`, `get_standard`), `main.py` (option defaults) | Options (JSON instead of argparse), standards, defaults |
| `frontend.rs` | `HiFiDecode.py` (`block_decode`, `demod_process_audio`, `head_switch_resample`, `cancelDC_trim`, `AFEFilterable`) | Per-block front end (D9, D11) |
| `demod.rs` | `HiFiDecode.py` (`FMDiscriminator.demod_quadrature`) | FM discriminator (D9) |
| `doc.rs` | `HiFiDecode.py` (`_detect_dropouts` … `dropout_compensate`) | Dropout compensation (D10) |
| `headswitch.rs` | `HiFiDecode.py` (`headswitch_*`, `smooth`, `merge_boundaries`) | Head-switch interpolation (D10) |
| `post.rs` | `HiFiDecode.py` (`DCBlocker`, `build_shelf_filter`, `Deemphasis`, `Expander`, `mix_for_mode_stereo`), `PostProcessor.py` (workers) | DC blocker, de-emphasis, expander, mixing, gain |

Not from vhs-decode: `design.rs`, `iir.rs`, `peaks.rs` re-implement the
`scipy.signal` functions hifi-decode calls (`cheby2`, `zpk2sos`, `bilinear`,
`sosfiltfilt` — vhs-decode's `sosfiltfilt_rust` is the same algorithm —
and `find_peaks`); their unit tests hold values generated with scipy 1.18
(generators in the test modules' docs). `fir.rs` (FIR design, resampler) and
`stream.rs` (random access) are new.

### 7.3 API surface

None at build time. The C ABI added on our side: `td_hifi_open`,
`td_hifi_defaults_json`, `td_hifi_sample_rate/channels/frames`,
`td_hifi_read` (blocking), `td_hifi_try_read`, `td_hifi_is_ready`,
`td_hifi_prefetch`, `td_hifi_peaks` (overview), `td_hifi_info_json`,
`td_hifi_free` (`rust/tdgui-core/include/tdgui_core.h`).

### 7.4 Divergences

#### D9 — band-pass, demodulator and resamplers re-implemented (vhs-decode, derived)

- **Band-pass.** Upstream filters the RF per carrier with a Chebyshev II
  (order 22, 220 dB, stopband edges `carrier ± 2·(deviation + 35.753 kHz)`)
  applied with `sosfiltfilt`, i.e. |H|² at zero phase, at the full input rate.
  Here the same Chebyshev II is designed (scipy-equivalent, at the input rate)
  and its |H|² is the target of a complex linear-phase FIR (frequency
  sampling, Kaiser window, 160 µs long) that passes positive frequencies only
  and decimates to ~1 MHz; inputs above ~5 MHz are first decimated by a real
  low-pass (≥ 2·(carrier + width) + 0.5 MHz). Same passband shape (including
  its asymmetry around each carrier), ~10× cheaper.
- **Demodulator.** Upstream's quadrature demodulator multiplies the real
  band-passed RF by a cos/−sin oscillator without low-pass filtering and takes
  the angle of `z[n]·conj(z[n−1])`; the −2·fc image therefore stays in the
  product. Here `z` is already the analytic signal, so the product is only
  rotated by the carrier's phase step; the output scaling (`rate / (2π ·
  deviation)`, 0 at the carrier) is upstream's. On the sample capture (5 MSps)
  the image corrupts upstream's R channel (1.8 MHz carrier) badly: its R has
  0.17–0.44 coherence with the linear track's R, ours 0.83–0.88 (L: 0.83 for
  both). Upstream's dropout detection then flags R as a dropout and copies L
  into it, so upstream's default output is mono on this tape; ours keeps the
  stereo. The image also biases upstream's carrier estimate (it reports
  −54 / +43 kHz "uncalibrated"; we measure +4.0 / +1.3 kHz).
- **Resampling.** soxr (VHQ) is replaced by a Kaiser-windowed sinc on absolute
  grids (demodulator rate → 192 kHz: passband 85 %, 120 dB; 192 kHz → output
  rate: 90 %, 120 dB).

#### D10 — dropout and head-switch details (vhs-decode, derived)

- Dropout detection windows (128 samples at 192 kHz) are aligned to the
  absolute 192 kHz grid instead of the start of each block, and only the FFT
  bins upstream keeps (40–96 kHz) are computed (direct DFT).
- Head-switch interpolation: Python slice semantics with negative indices at
  block edges are clamped; with the margins of D11 such cases never reach the
  output. `find_peaks` breaks height ties with a stable sort (scipy: unstable).

#### D11 — random access (vhs-decode, new structure)

Upstream decodes a file front to back in 0.5 s blocks with overlaps and a
stateful post-processor. `stream.rs` makes it seekable:

- Fixed 0.5 s block grid anchored at RF sample 0. Each block's front end is
  computed from real RF context on both sides (4096 samples at 192 kHz)
  instead of upstream's copied/trimmed overlaps; the carrier bias subtracted
  (`cancelDC_trim`) is the mean over the block itself.
- **Time alignment.** Output frame n is RF time n / output rate (checked by a
  synthetic test to the sample's phase). Upstream's output lags the RF by
  ~132 frames at 48 kHz (~2.75 ms, from its block padding/trimming).
- Post-processing (DC blocker, de-emphasis, expander) of block b restarts
  from a fresh state at block b − 1 (upstream primes with block 0, as we do
  at the start). Output therefore depends only on the position, never on the
  read history, so preview and export are identical. Against a continuous
  upstream-style run on the sample the difference is −85 to −105 dB
  (worst block −66.7 dB) relative to the signal (`examples/warmup.rs`).
- Caches (64 front-end and 64 output blocks), parallel decoding (blocks, and
  the two carriers), background read-ahead/prefetch, and a min/max overview
  kept for every decoded block (`td_hifi_peaks`) for the waveform strip.

#### D12 — not ported (vhs-decode)

`--demod hilbert`, `--bias_guess`, `--auto_fine_tune` (all off by default),
spectral noise reduction (`--NR_spectral_amount`, default 0), `--normalize`
(peak normalisation needs the whole file), `--preview` quality settings,
`--resampler_quality`, GNU Radio output, the 1.5 ms mute at the start of the
first block, and the UI. Dual-mono modes give two channels of one stream
instead of two files. Input formats and the MISRC FLAC convention are the
app's (D1), not hifi-decode's readers. Video8/Hi8 (`tape_format: "8mm"`) is
ported but untested (no sample).

### 7.5 Quality against hifi-decode (sample capture)

Measured on `hifi_rf_8-bit_5msps.flac` (75 s, PAL VHS) against hifi-decode at
the pinned commit (`hifi-decode --pal -f 5 --threads 4`, input converted to
raw `.s8` because libsndfile stops at the MISRC header count; output switched
to float WAV), 48 kHz, after removing upstream's 132-frame lag:

| Configuration | L level | L response 50 Hz–20 kHz | L residual SNR | L/R lag |
|---|---|---|---|---|
| default (expander, de-emphasis, head-switch, DOC) | 0.00 dB | within ±0.05 dB | 34.9 dB | 132 frames |
| expander off | 0.00 dB | within ±0.02 dB | 36.7 dB | 132 frames |
| raw (expander, de-emphasis, head-switch, DOC off) | 0.00 dB | within ±0.09 dB | 30.3 dB | 132 frames |

The R channel does not compare (D9): upstream's R is image-corrupted, ours
matches the linear track as well as L does. The capture's linear audio
(`baseband_stereo_ch1_ch2.wav`) started ~160 ms before the RF (it is 0.2 s
longer), so it serves as a content reference, not as an absolute A/V
reference; absolute timing is verified with synthetic FM signals instead.

Speed (one core of the 4-vCPU build container): 4.8× real time built for
the native CPU, 4.4× for generic x86-64 (the AVX2/FMA kernels are chosen at
run time); other architectures use portable, auto-vectorised kernels.
hifi-decode needs 4 processes for 2.3× (33 s for 75 s). A cold seek returns its first field in ~100 ms on
4 cores.

`tests/audio/tst_hifiquality.cpp` (ctest `hifi_quality`) re-checks the lag,
L level/response/SNR and the R-channel finding on 10 s of the sample; it
needs `hifi_ref_default.wav` (the default-configuration output above) in
`$TDGUI_SAMPLE_DIR`.

### 7.6 Bump steps (vhs-decode)

1. `git -C third_party/vhs-decode fetch --depth 1 origin <rev> && git -C third_party/vhs-decode checkout <rev>`
   (or `scripts/upstream-diff.sh` once to fetch the pinned one first).
2. `scripts/upstream-diff.sh --upstream-changes tdgui-hifi`: port relevant
   changes of `HiFiDecode.py`, `PostProcessor.py`, `constants.py`, `main.py`
   (new options → `params.rs` and the options box of the Audio tracks dialog).
3. Update the commit in the six provenance headers, §1 and §7.1;
   `scripts/upstream-diff.sh --check` must pass.
4. Regenerate `hifi_ref_default.wav` with the new hifi-decode and run
   `hifi_quality` and the `hifi_rust` tests; update §7.5.

## Crosshatch Remover provenance

The GUI's Rust core embeds the DSP, PAL, NTSC and PAL settings source from
[peppi001/vhs-crosshatch-fix@15ea03d](https://github.com/peppi001/vhs-crosshatch-fix/tree/15ea03dcc769e2f9463f65cf06be6167ee2e29da).
The adapter uses decoded fields in memory and preserves field order, chroma and
metadata. Changes to the imported kernels are module paths and optional stage
strength multipliers; factory values retain the original arithmetic. The older
experimental tape-decode crosshatch plan is not enabled. The standalone noise reduction is not included. Chroma alignment and deringing
are imported from the same commit, with only module paths and CI test names
adapted. The GUI starts with -2.75 TBC samples as an optional PAL-derived
alignment setting; the native algorithm's defaults remain unchanged.
