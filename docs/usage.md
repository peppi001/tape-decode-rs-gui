# User guide

Jonas's Tape-decode GUI opens an analog-tape RF capture, previews it decoded, plays sidecar audio in sync and exports
an in/out range to video. For installing and building see the [README](../README.md),
[building.md](building.md) and [ci.md](ci.md).

![Main window](images/main-window.jpg)

The window has the picture in the centre, the **Decode Settings** panel on the left, the **Scopes** panel on
the right (waveform, line scope, vectorscope) and the **Timeline** panel at the bottom (audio waveform strip
above the timeline). The transport bar sits at the top; it also carries the status line (messages, errors, play
state): there is no status bar. The panels have no title bars; show or hide them with the three buttons at the
right end of the transport bar or *View ▸ Show Decode Settings / Show Scopes / Show Timeline*
(`Ctrl+Alt+1` / `2` / `3`, also in the *Window* menu). Their sizes are remembered.

Menus: *File* (open, save, close, *Quick Export…*, *Export…*), *Edit* (*Copy Frame*, *Save Frame as PNG…*),
*Playback*, *Mark* (in/out points, markers), *Audio* (audio tracks, *Mute*), *View* (picture options, zoom,
panels, full screen), *Window* (*Minimize*, *Zoom*/*Maximize*, *Jobs…*, panels) and *Help*.

With no capture open, the picture shows an **Open RF Capture…** button and the recent files: click one to open
it (a capture with a saved project reopens as it was).

## Opening a capture

Choose the capture with *File ▸ Open RF Capture…* (`Ctrl+O`), the folder button of the **Source** section (top of
the Decode Settings panel), *File ▸ Open Recent*, the button or a recent file in the empty picture, by dropping it on the window, or give it
on the command line (`tape-decode-gui capture.flac`). It opens at once with the format and rate guessed from its
name and the sidecar / HiFi RF files guessed next to it; the Source panel shows what was used, and changing it
reopens the capture. A `.tdproj` chosen the same way opens as a project ([Projects](#projects)).

The dock starts with the **Preset** row ([Presets](#presets)), then the **Source** section:

| Field | Meaning |
|---|---|
| File | The capture's file name (shortened in the middle when it does not fit; the tooltip and the field while editing have the full path). The folder button opens the file chooser (`*.flac *.u8 *.s8 *.s16 *.u16 *.f32 *.raw *.bin *.lds *.ldf`, projects, any file). Type a path and press `Enter` to open it. |
| Sample format | `u8`, `s8`, `s16le`, `u16le`, `f32le`, FLAC. Changing it reopens the capture. Shown once a file is chosen. |
| Sample rate | RF sample rate in MHz (1 to 200; default 40). A typed value applies on `Enter` or when leaving the field; arrow steps apply once they pause. Changing it reopens the capture. |
| Summary | Under the rate, in small text: the file size and the length it gives with the chosen format and rate (`100.0 MB · 00:00:05.000`; for FLAC, the real sample count of the stream, with the kind of FLAC and its bit depth). It updates as the format or rate changes, so a wrong rate or format shows up at once as an odd length. A FLAC that does not open at the chosen rate says why here ([FLAC captures](#flac-captures)). What was only guessed from the name (and should be checked) follows as an amber warning. With no capture open the line says that the settings apply to the next capture opened. |
| System, Tape format | The tape profile ([Tape profiles](#tape-profiles)). |

The **Audio Tracks** section below it (shown with a capture open; folded up while it has no track):

| Field | Meaning |
|---|---|
| Sidecar audio | The same-clock audio file (WAV, FLAC, W64, AIFF, RF64) of the open capture: the first sidecar track. Choose another with the folder button (or type a path and press `Enter`) to replace it; clear the field to remove the track. |
| HiFi RF | The same-clock HiFi RF capture, decoded to audio on the fly ([HiFi RF tracks](#hifi-rf-tracks)): the first HiFi track, replaced and removed the same way. Its size and duration are shown under it. |
| A/V offset | Nudges the monitored audio track (-2000 to +2000 ms; positive = the audio starts later in the file). The reset button next to it sets it back to 0 ms. Disabled without an audio track. |

The file fields show the file name; the tooltip has the full path. More tracks and their details are in
*Audio tracks…* ([Sidecar audio](#sidecar-audio)). The sections fold up with their headers (Source: remembered).

**Reopening with another format or rate.** The same capture is reopened with the new values and keeps its
settings, audio tracks, in/out points, markers and playhead (they are RF sample positions, so they keep their
place in the file for raw formats of the same sample size; between 8- and 16-bit raw formats they are rescaled;
to or from FLAC they are dropped). The timeline coverage is rebuilt. If the file does not open with the new
values (for example a FLAC at a rate it does not state), the error is reported and the capture stays open as it
was. When a newly chosen file does not open, the picture area shows the error and the Source panel keeps the
file, so the format or rate can be corrected there and it opens with them. The last format, rate and folder are
remembered for the next file.

**Formats.** `u8`/`s8` are 8-bit samples, `s16le`/`u16le` 16-bit little-endian, `f32le` 32-bit float. `flac` is
a FLAC file of RF samples ([FLAC captures](#flac-captures)); `.ldf` files (ld-decode, tbc-tools
`ld-lds-converter`) are FLAC with a 40000 Hz header and open as such. Raw files carry no header, so the format and
rate must be right; the length of the timeline is the file size divided by the sample width. Packed 10-bit `.lds`
captures have no reader: convert them first (`ld-lds-converter -i in.lds -o out.ldf`, or `--format s16`). The
sidecar is read with libsndfile and needs a header (WAV, FLAC, W64, AIFF, RF64); headerless PCM audio is not
supported. The RF format and the sidecar/HiFi files combine freely: any RF input with a WAV sidecar and/or raw or
FLAC HiFi RF.

**Name guessing.** When a file is chosen, the format and rate are guessed from its name and the summary says
what was guessed (for example *Format and rate guessed from the name: check them*; with no guess, the last-used
values are in effect). The extension (`.flac`, `.u8`, `.s8`, `.s16`, `.u16`, `.f32`, or a token such as `s16le` or `cxadc`)
gives the format; a number with a unit in the name (`40msps`, `28.636msps`, `8.000msps`, `40mhz`, `20_msps`) gives
the rate. MISRC-GUI's own names (`rfA_<base>_12-bit.flac`, `<base>_<tag>_8-bit.u8`; a rate token is added only when
the channel was resampled) and `*misrc*` names without a rate are read as 40 MHz, as is any `.flac`; `slice.s16`
is read as `s16le` with the rate left as it was. A FLAC states its own rate (MISRC-GUI's `RF_SAMPLE_RATE` tag, or
its header rate × 1000), and that rate replaces the one from the name (*Format from the name, rate from the FLAC
itself*); the same applies to a HiFi RF FLAC. Always check the values.

**Sidecar and HiFi guesses.** When a file is chosen (unless audio files were dropped with it), a WAV next to the
capture is opened as its sidecar, in this order:
MISRC-GUI's audio pair `*_stereo_ch1_ch2.wav`, then `*baseband*.wav`, then a single-channel `*audio*.wav`
(MISRC-GUI's `<base>[_label]_audio_ch<n>.wav`); files named `headswitch` (MISRC-GUI's channel-3 label) are never
used, and files of the same capture (the same MISRC-GUI base name, else the file name without its extension) come
first, then files named after no capture; files named after another capture in the folder are never used, so a
capture without audio of its own opens without any. MISRC-GUI's other audio
outputs (`*_stereo_ch3_ch4.wav`, `*_quad_4ch.wav`) are not used. A `*hifi*.flac` (or `.u8`, `.s8`, `.s16`,
`.u16`) next to the capture is opened as HiFi RF (asking for its rate if neither its name nor the file states one); this covers MISRC-GUI's SDR HiFi output
`<base>[_tag]_hifi_rf_16-bit_8.000msps.flac` (or `.s16`) and an RF channel tagged `hifi` (the same capture's
first, never another capture's). Opening another capture replaces the audio tracks with the ones guessed for it:
the previous capture's audio is not kept.

### FLAC captures

A FLAC RF capture's length is the real number of samples in it, read from the stream itself (the last frame
header, CRC-checked), so the timeline and seeking cover the whole capture whatever the header says. The header
(STREAMINFO) and MISRC-GUI's tags are only checked against that count and the RF rate set in the Source panel: a
mismatch opens the file anyway and is reported as a warning (the status bar and *Recent errors*, and the Source
panel's summary). A file is refused only when it cannot be decoded: more than one channel, a header rate of 0, or
a file that does not end with a complete frame (truncated, or still being recorded).

What a consistent file states:

- **Ordinary FLAC**: the header sample rate is the RF rate and its total sample count is the real count (or 0,
  unknown). FLAC can store rates only up to 1,048,575 Hz, so RF captures (2 MHz and up) never have this shape in
  practice.
- **MISRC-GUI FLAC** (what [MISRC-GUI](https://github.com/harrypm/MISRC-GUI)'s `misrc_capture` and `misrc_gui`
  write): mono, one FLAC sample per RF sample (8, 12 or 16 bit), one file per ADC channel, the header sample
  rate is the RF rate / 1000 (40 MSPS is stored as 40000 Hz; a resampled channel as its rate / 1000). A
  finalized capture also has its header total rewritten to the real count / 1000 (rounded, at least 1) and the
  Vorbis tags `RF_TOTAL_SAMPLES` (real count), `RF_SAMPLE_RATE` (Hz), `RF_SAMPLE_RATE_KHZ`, `DURATION_SECONDS` and
  `LENGTH`. Captures whose finalization did not run keep the real count in the header.
- **[FLAC-Chop](https://github.com/harrypm/FLAC-Chop) cuts**: MISRC-GUI's rate and tags, with the real count in
  the header (FLAC-Chop also rewrites a MISRC-GUI source's header to that before cutting it).

A header total is consistent when it is the real count, 0, the count / 1000, or (captures of 2^36 samples and
more, about 29 minutes at 40 MSPS) the count's low 36 bits. Warned about, for example: any other header total;
an `RF_TOTAL_SAMPLES` that is not the stream's count; an `RF_SAMPLE_RATE` that is not the RF rate set; a header
rate that is neither the RF rate nor the RF rate / 1000 (the warning names the rate the file states, e.g. *it
looks like a 17.898 MHz capture*).

Audio tracks are checked against the RF capture too: a sidecar or HiFi RF track whose length differs from the
capture's by more than 0.1 s is reported once (it may not be from the same capture, or samples were lost on one
side; see below), as is a HiFi RF FLAC whose header or tags disagree with it.

**Dropped samples.** MISRC-GUI does not pad lost data with zeros: a missed HDMI frame (frame-counter gap) or a
frame dropped for ring-buffer backpressure is simply not written, so the file closes up at the gap. It counts
the loss and logs it in its capture log (*Recording incomplete*, *Missed at least one frame*, *Direct record
data loss*), not in the file. Such a capture opens like any other (its counts stay consistent) and the decoder
resyncs across the splice like across a tape dropout. On MISRC hardware the RF and the audio travel in the same
HDMI frame, so a missed frame removes both and a sidecar from the same capture stays aligned; a ring-buffer
drop removes RF or audio alone and shifts the sidecar by the lost amount from that point. The positions of lost
data are not in the file, so the app cannot restore them.

Opening a capture resets the settings context from the profile, loads the sidecar and, if a saved project
for this capture exists with the same profile, restores it ([Projects](#projects)).

## Tape profiles

The **System** and **Tape format** combos in the Source section select the tape-decode profile: System is the
television system (PAL, NTSC, SECAM, MESECAM, PAL-M, PAL-N, 405-line, 819-line), Tape format the format and speed
that exist for it (`VHS`, `VHS (LP)`, `S-VHS ET`, `Hi8 (EP)`, `Betamax HiFi`, `U-matic (High Band)`, `1" Type B`,
...). The profile's ID (for example `PAL_VHS_LP`) is in their tooltips. Choosing one rebuilds the decoder and
re-decodes the shown position with the new profile; until a frame decodes the picture is empty, and when none
does (for example an NTSC profile on a PAL capture) the [no-signal](#no-signal-handling) message shows. A profile
that cannot be built for the capture is reported and the previous one stays selected. Changing the system keeps
the tape format when the new system has it, else the same format at another speed, else VHS; the summary line says when the format changed. *Custom Profile File…* at the end of the System
list uses a tape-decode profile file (JSON) instead; it is then listed as *File: <name>*. The profile decides
which chroma decoders and system-specific options apply.

## The settings panel

The **Decode Settings** dock lists the Preset row, Source, Audio Tracks and then the settings groups in one
scrolling list, in the order of the decode pipeline. The row at the top stays in place:

- **Filter settings…** shows the settings whose label, key or group contains the text (else whose help does);
  Preset, Source and Audio Tracks are hidden meanwhile.
- **Changed Only (n)** shows only the settings that differ from their defaults (n of them); it combines with the
  filter text and is remembered.
- The **copy** button copies the changed settings: *Copy Changed Settings* as text, one `Group / Label: value` per
  line, and *Copy as Command Line* as a `tape-decode decode` command with the profile, input format and rate and
  the changed decoder options spelled as the CLI flags (`--sharpness 20 --no-comb ...`). Placeholders such as
  `<input>` stand for what the GUI does not know; settings with no CLI equivalent (preview, colour decoding,
  export) trail as `#` comment lines.
- The **reset** button is *Reset All to Defaults* (as in the Preset menu; it asks first).

A changed setting has a bold label in the accent colour and a reset arrow at the end of its row (click it, or
Tab to it and press Space, to restore the default); a group header counts its changed settings
(*Sync & Time Base (2)*). Labels are shown positively: *Chroma comb* ticked is the default, unticked is
`--no-comb` (likewise *Differential demod*, *Burst hsync fix*, *Right-edge hsync fix*, *Hsync refinement*,
*Chroma phase fix*, *Dropout detection*). Units are in the fields (`1.4 MHz`, `100%`).
Settings whose value is *Auto* use the tape profile's value, shown greyed next to the *Auto* box or in the
*Auto (…)* entry (for example *RF high boost*, *Fallback vsync*, *Field order repair*, *First/last active frame
line*); *RF notch* and the absolute dropout threshold have an *On* box instead.
The help box under the list describes the setting under the pointer or with the keyboard focus, its default
and why it is unavailable, when it is.

| Group | Contents |
|---|---|
| RF & Demodulation | Chroma trap, sharpness, RF notch and Q, RF high boost, differential demod, FM audio notch, non-linear and sub de-emphasis |
| Profile: RF Filters | Tape profile parameters (collapsed by default, *Auto* = the profile's value): video FM band-pass, extra low-/high-pass and orders, RF peaking, RF high-boost band and multiplier, linear RF boost ramp, FM audio carriers, subcarrier notch |
| Profile: Luma & De-emphasis | De-emphasis gain, mid frequency and Q; whether the profile turns sub de-emphasis on; non-linear (sub) de-emphasis high-pass / band-pass, clip limits, order, amplitude low-pass, exponent, scalings, logistic midpoint and rate, static factor, deviation; video low-pass frequency, order and super-Gaussian shape; custom luma filters (JSON); Sharpness EQ band |
| Profile: Chroma | Composite colour, colour-under carrier, chroma band-pass and order, chroma audio notch, chroma de-emphasis, conversion LO, carrier multiplier, track rotation, offset, AFC fine-tune ratio |
| Profile: Levels | 0 IRE frequency, Hz per IRE, sync tip level, burst reference level |
| Sync & Time Base | NTSC-J, level margin, 0 IRE level, burst / right-edge hsync fixes, fallback vsync, relaxed line 0, field order confidence and repair, saved levels, hsync refinement, wow smoothing and interpolation |
| Chroma Demodulation | Luma comb clamp, chroma AFC, track phase and detection, colour killer, chroma phase fix, SECAM servo and LO trim, CTI mix and width, chroma comb |
| Dropout Detection | Detection, thresholds (relative, absolute), hysteresis |
| Dropout Correction | Corrector (None or `tbc`), inter-field correction, overcorrect, correct in preview |
| Colour Decoding | Decoder (`auto`, `pal2d`, `transform2d`, `transform3d`, `ntsc1d`, `ntsc2d`, `ntsc3d`, `ntsc3dnoadapt`, `nntsc3d`, `mono`, `secam`, `secam-predemod`), luma decoder (for separate Y/C), chroma gain and phase, luma and chroma NR, transform threshold, simple PAL, NTSC phase compensation, adaptive threshold, SECAM first line red (preview and export) |
| Framing & Cropping | Pad, full frame, shift active area left/right (output size unchanged), first/last active frame line, reverse field order |
| Preview | Luma-only preview & decode (no chroma demodulation or decoding in the preview: faster), 2D chroma in preview, 16:9 preview, Black level in preview. 2D chroma is never applied to the export; changing luma-only, 16:9 or black level here also sets the export's *Luma only*, *Anamorphic (16:9)* and *Black level* (still changeable in the Export window). |

The export settings are not in this panel: they are edited in the Export window (*File ▸ Export…*, see
[Export](#export)) and stored with the other settings (projects, presets, job specs) as before.

The **Profile** groups override the tape profile's parameters (`decoder_params`, the `decode_options` without a
flag, and the level entries of `sys_params`; the video standard's timing is not offered). tape-decode has no
command-line flags for them (*Copy as Command Line* lists them as comments: on the command line they go in a
`--profile-file`, e.g. one written by `tape-decode write-profile` and edited). A parameter the profile can leave
out shows the value with the same effect: scalings 1; static factor, band-pass upper edge, logistic rate, deviation,
burst reference, conversion LO and carrier multiplier 0. An optional filter is turned off by setting its marked
member to 0 (band-pass high, RF peaking gain, high-boost high, first FM audio carrier, Sharpness EQ corner); turning
one on that the profile does not have needs all of its members. *Sub de-emphasis in profile* is ORed with the
*Sub de-emphasis* option: while it is on (as for S-VHS), that option is greyed out and on; set it to Off to let the
option decide.

The settings are named like vhs-decode's parameters, so a vhs-decode parameters file can be applied with *Preset ▸
Import vhs-decode Parameters…*: the parameters it names (`rf_params` and `sys_params`) are set, the other Profile
settings go back to *Auto*, a `null` becomes the value that turns that stage off, and parameters without a setting
here (e.g. `fsc_mhz`) are listed and left out. *Custom luma filters* is a JSON array in vhs-decode's form, e.g.
`[{"type": "analog", "zeros_tau": [1.305e-06, 6.383e-08], "poles_tau": [8.825e-07, 8.876e-08, 1.718e-08]}, {"type": "highshelf", "gain": 4.0, "midfreq": 2000000, "q": 0.4967}]`
(`lowshelf` too); `[]` for none, empty for the profile's. *Chroma track rotation* is two whole numbers (`2, 0`) or `none`.

The `auto` chroma decoder follows tbc-video-export's choice for the system. `nntsc3d` (*NTSC NN Transform 3D*) is tbc-tools' neural-network 3D chroma filter for NTSC, run with the
bundled ONNX Runtime on the CPU. It is much slower than the comb filters, so the preview may lag (*2D chroma in preview* replaces it with `ntsc2d` there; the export always uses it).
Builds without ONNX Runtime do not offer it. The input format, rate and tape profile are in
the Source section above the settings ([Opening a capture](#opening-a-capture)).

### Link rules

Some settings disable or hide others, with the reason shown in the help box:

| When | Effect |
|---|---|
| The profile has no colour | The *Chroma Demodulation* and *Colour Decoding* groups are disabled. Preview and export are luma-only (mono decoder, gray pixel format). |
| Profile system is not NTSC / PAL-M | *NTSC-J* and *NTSC phase compensation* are hidden. |
| Profile system is not SECAM | The SECAM options are hidden. |
| *Dropout detection* is off | Detection thresholds and the whole *Dropout Correction* group are disabled (nothing to correct). |
| *Raw 4fsc luma* (Export window) | *Dropout Correction* and *Colour Decoding* are disabled; both stages are bypassed. |

### What re-runs when a setting changes

| Setting kind | Effect |
|---|---|
| RF & Demodulation, Sync & Time Base, Chroma Demodulation, Dropout Detection (decoder options) | The decoder is rebuilt in the background (after a 350 ms pause), playback stops and the preview re-seeks: the picture is re-decoded from RF, about 0.2 to 0.5 s. A message in the transport bar names what was applied (*Applied: Sharpness = 10, Chroma AFC = Off*; the tooltip has the options JSON); an invalid combination is reported there and the old decoder stays. |
| Colour Decoding, Framing & Cropping, Dropout Correction, Preview | Only the chroma stage re-runs on the cached fields: near-instant. |
| Preferences: buffer before playing, preview threads | Applied immediately to the frames decoded ahead and the worker count. |
| Preferences: decoded frame cache | Applied immediately (see [Decoded frame cache](#decoded-frame-cache)). |
| Export window options | Used when the export is started. |

Settings never block the window: decoders are built and frames rendered on worker threads. When a value
changes again before its picture is ready (a spin box held down), the render of the older value is abandoned
and the newest value's picture is shown first.

### Presets

A **preset** is a tape profile plus the changed settings, saved under a name as a `.tdpreset` file in the
presets folder of the application data directory (former user profiles and exported settings files are
presets). The **Preset** combo at the top of the dock lists *Default* (every setting at its default), the saved
presets and *Load Preset from File…*; choosing a preset resets all settings, applies its settings and selects its
tape profile. When the settings or the tape profile differ from the selected preset, it reads
*<name> (Modified)*. The **Preset** menu (also the `▾` button beside the combo) has *Save Preset* (into the
selected preset; for Default it asks for a name), *Save Preset As…*, *Delete Preset…*, *Revert to Saved*,
*Reset All to Defaults*, *Load Preset from File…* (a file from elsewhere is added to the presets),
*Export Preset to File…*, *Import vhs-decode Parameters…* and *Show Presets Folder*. Resetting never touches the tape profile, the source, the
audio tracks or the Preferences.

### Preferences

*Preferences…* (*Edit ▸ Preferences…*, `Ctrl+,`; on macOS in the application menu) holds the settings of this computer rather than of
a capture, on tabs: *Preview & Playback* (preview decode threads, the buffer before playing, seek refinement,
sequential input read-ahead),
*Frame Cache* (the decoded frame cache), *Project* (autosave) and *Export* (the ffmpeg executable, the export
decode / chroma / ffmpeg threads, the decode worker spacing and the free space below which an export pauses).
The help text under the tabs describes the setting under the mouse or with the focus. They apply at once, are remembered separately and are not part of presets; *Reset All*
leaves them alone (*Restore Defaults* in the dialog resets them). Projects still record them, so queued export
jobs use them, but opening a project does not change them. `--set` sets them too.

## The preview

Choose what is shown in the **View** menu:

| Menu | Options |
|---|---|
| Fields | Woven Frame, Split Fields, First Field Only, Second Field Only, First Field Stretched |
| Colour | Decoded (luma + chroma), Luma Only (composite formats: the composite signal), Chroma Only (disabled when the decode has no separate chroma TBC) |
| Area | Active Picture (the active area), Full Frame with Blanking (the whole 4fsc frame, including blanking and VBI) |

Toggles: *Aspect Ratio Correction* (on), *Dropout Overlay* (on; RF-detected dropouts), *Active Area Guides*
(off), *Quality Graph on Timeline* (off).

With *Colour ▸ Luma Only* (and with the *Luma only* preview setting) the preview neither decodes
the chroma TBC nor runs the chroma decoder, so it decodes faster (about 30 % less decode time for a VHS
capture). Switching back to a colour view decodes the cached frames again with chroma.

**Zoom.** `Ctrl+0` or *Zoom to fit*; *Zoom 1:1*; `Ctrl` + mouse wheel zooms the picture (10% to 800%).

**Line selection.** Click (or click and drag) on the picture to pick a line, in any picture layout (in
*Split Fields* each half picks a line of its field). The Scopes dock switches to *Line Scope* and shows that
line; a yellow marker on the picture follows the line chosen there.

**Full screen.** *View ▸ Full Screen* (`F11`) shows only the picture; `Esc` or `F11` returns to the previous
layout (panels as they were). The keyboard shortcuts keep working in full screen.

**Saving a frame.** *Edit ▸ Copy Frame* (`Ctrl+C`, when no text field has the focus) copies the displayed
frame to the clipboard, and *Edit ▸ Save Frame as PNG…* (`Ctrl+Shift+F`) saves it. Both use the decoded frame
at full resolution as laid out by the *Fields* and *Area* options (not the scaled view). The suggested file
name is the capture name plus the timecode (`capture_00-01-02.120.png`); the folder is remembered.

### Scopes

The menu at the top of the Scopes dock chooses the view (remembered):

| View | Shows |
|---|---|
| Waveform + Vectorscope (default) | Both at once: the waveform on top, a square vectorscope below it (side by side when the dock is wide). |
| Waveform | Waveform monitor of the active lines of the frame. *Signal*: Luma (Y), Composite (Luma + Chroma, Y+C) or RGB Parade; *Full line* includes sync and burst. IRE scale (lines every 10 IRE, labelled every 20). |
| Line Scope | One line: the Luma (Y), Chroma (C) and Composite (Y+C) traces (checkboxes, legend at the top right), with the IRE value under the cursor. Pick the line by clicking the picture, or set *Field* and *Line* (the line in that field). |
| Vectorscope | UV vectorscope of the decoded picture, *Gain* 1×, 2×, 5×, with 75 % colour-bar targets. Says "No colour in this picture" for a black-and-white picture. |

![Vectorscope](images/vectorscope.jpg)

Without data the scopes say what to do: *Open an RF capture to see the scopes*, *Waiting for the first decoded
frame…*, or (line scope) *Click a line in the picture to inspect it*.

Only the shown scopes are updated; during playback at most about 15 times a second (the frame playback
stops on is always shown). The waveform and vectorscope are computed on a worker thread.

### Status and time display

The transport bar holds, from left to right: the transport buttons (go to start, previous frame, Play/Pause,
next frame, go to end, loop, mute), the timecode of the current frame (`hh:mm:ss.mmm`, framed; its tooltip has
the RF sample number; click it to open *Go to Time or Frame*, `Ctrl+G`), transient messages (saved, restored,
settings applied, ...) for a few seconds, and on the right a warning button when there was an error, the play
state (*Buffering 1.2 of 3 s*, *Playing · 25.0 fps*, *Slow motion · 13.1 of 25 fps*) and, only while playing,
the read-ahead (*Buffer 21 frames · decoding 13.7 fps*: frames decoded ahead, preview decode speed). Long texts
are shortened; the tooltip has the full text and, for messages that name a file, its path. The timecode is
hidden while no capture is open; the capture itself (format, rate, profile) is shown in the Source section and
the window title (*capture — profile*).

The line under the picture shows the frame number (relative to the in point when one is set, otherwise
approximate), the sync confidence and the bPSNR of the first field.

Under the timeline: set in / set out / clear, the in/out readout (*In*, *Out*, *Duration* and the frame
count), the marker buttons and, at the right, the legend of the timeline colours (ⓘ).

Errors (decode errors, an audio file that cannot be opened, invalid decoder settings) appear as a message for a
few seconds and stay behind the warning button: click it for the last error and its time, with the earlier ones
under *Show Details*; *Clear* removes the button.

The window title is `<project or capture> — <tape profile> — Jonas's Tape Decode` (a project saved under its own
name shows that name; an unnamed project shows the capture's file name).

## Timeline

The timeline always shows the whole RF file, in samples, and shows a time ruler (`m:ss` labels, with tenths or
hundredths when zoomed in on a short capture; `h:mm:ss` from one hour), the playhead, in/out handles, markers
and the coverage strip. With no capture open it is empty.

| Action | Result |
|---|---|
| Click or drag in the timeline | Seek (scrubbing is coalesced: the latest position wins) |
| Drag the in/out handle (ruler area) | Move the in or out point |
| Hover | Time and sample number; the coverage there (decoded, faulty, no signal, not decoded yet) and the bPSNR, dropout count and sync confidence of the nearest decoded field |
| Right-click | Go here, set in/out here, add or remove markers, go to in/out, export (with the same icons and keys as the toolbar and menus) |

Click the audio waveform strip to seek to that position.

Under the timeline (once a capture is open): set in / set out / clear in and out, the marker buttons, a `?`
button that explains the timeline colours, and the in/out readout, e.g. `In 00:01:02.120 – Out 00:45:10.000 ·
44:07.880 · 66,200 frames` (duration and frame count at the video frame rate; *start*/*end* when only one
point is set; *No in/out set* otherwise). It follows the handles while they are dragged.

**In/out points** are RF samples. Set them with `I` and `O` (at the start and end of the displayed frame) or by
dragging the handles; `Alt+X` clears both. At export the in point snaps to the first first-field at or after
it, and the export stops at the last complete frame before the out point. Without an in point the export starts
at the beginning, without an out point it runs to the end.

**Two-stage seek.** A seek is shown from a decoder started 2 fields before the target, as soon as the two
fields of the frame exist (typically 1–2 field decodes). A second "converge" decoder then starts *Converge
fields* (Preferences ▸ *Seek refinement*, default 4) plus 8 fields earlier: it replaces the first frames of the fast pass only
where its output differs, and leaves a few decoded frames before the seek point so stepping back is instant.
A newer seek cancels both. tape-decode keeps very little state between fields: on the sample capture the fast
pass was already bit-identical to a long-running decode, so a replacement is rare (`TDGUI_DEBUG_ENGINE=1`
logs it). With an audio track, a seek reads the audio around the new position (sidecar file or HiFi RF) first
and starts reading the RF capture after it (waiting at most 1.5 s), so a spinning disk holding both is not
sent back and forth between them. Audio is always read in the background: the waveform and playback never wait
for the disk (`TDGUI_DEBUG_UI_STALL=<ms>` reports any event the UI thread takes longer than that to handle).

**Markers** (`M`) are drawn on the timeline and become chapters in the export (when *Write timeline markers as
chapters* is on). `Shift+M` removes the marker nearest to the playhead, and a right-click on the timeline
removes the marker nearest to the click. Markers are kept in the project.

### Coverage strip

| Look | Meaning |
|---|---|
| Solid green | Fields decoded here |
| Bright amber, dotted | Decoded, but faulty (decode faults reported, or sync confidence below 25) |
| Dark red, hatched | No valid fields found (no signal) |
| Flat dark grey | Not decoded yet |

The four differ in brightness and texture as well as in colour. The `?` button under the timeline shows this
legend.

The strip fills in as parts of the file are decoded by seeking and playing; it is not a full-file scan. The
index is saved in the project, so coverage is back when a capture is reopened. Below the strip the blue graph
is the bPSNR of the decoded fields (switch it off in *View*).

## Seeking, stepping and the read-ahead

A seek starts a decoder a few fields (3) before the target so it can lock on, discards earlier fields and
shows the first frame at or after the target. Further frames are decoded ahead in the background, paused or
playing, by the main decoder first and then by helper sessions on staggered segments ahead of the position
(*Preview threads*). How many is set by *Buffer before playing* (below): the frames Play needs to play that
many seconds without running dry, at least 2 s of frames (when the buffer is that long) plus a few more, so
these frames are both the stepping cache and the playback buffer. Stepping forward uses the cache; stepping back uses cached frames, or seeks one field
before.

### Captures on a hard disk (sequential input read-ahead)

With many preview threads, each decoder would read its own place of the capture: on a hard disk (a spinning
drive) the head then jumps between up to *Preview threads* places, the disk delivers a fraction of its speed and
seeks take seconds. With **Sequential input read-ahead** (Preferences ▸ *Preview & Playback*) on, a seek
instead starts one reader that seeks once, to a little before the target, and reads the capture strictly
forward into memory, as far as the buffer before playing needs; the main decoder and the helper sessions all
take their input from that memory (a decoder waits for samples not read yet) and never touch the file
themselves. When the buffer is full the reader stops too; when playback moves on it continues where it was,
without seeking again. A seek elsewhere stops it at once and starts a new one. The seek-refinement pass, which
starts before the target, still reads on its own.

- **Auto** (default): on when the capture is on a rotational drive. The drive type is detected when a capture
  is opened (Windows: the seek penalty the volume's disk reports; Linux: the disk's queue/rotational;
  network shares, macOS and drives that do not say: treated as SSD, off).
- **On** / **Off**: always / never. Off is the right choice for SSDs and fast arrays, where parallel reads cost
  nothing.

Memory: the reader holds at most 1 GB of input samples (16-bit samples for integer and up-to-16-bit FLAC
captures: 512 M samples, about 13 s of a 40 MSPS capture; f32 captures half that), dropping samples once
every decoder is past them. This comes on top of the frame cache. On a hard disk a seek to a place not read
before still costs the disk's seek time plus, for FLAC captures without a seek table, the FLAC seek (a binary
search over the file: tens to a few hundred ms).

### Decoded frame cache

Decoded frames are kept so that going back to them does not decode them again (Preferences ▸ *Frame
Cache*). The working set (the shown frame, the frames decoded ahead as the buffer before playing, the helpers' segments
and a little history) is always in memory and is never dropped for the limits below; the cache is what is kept
beyond it:

- **RAM** (default): more frames stay in memory, up to *RAM cache limit* (default 2048 MB, about 6–9 MB per PAL
  frame including its rendered picture, so roughly 10 s more). The least recently shown frames, farthest from the
  playhead, go first.
- **Disk**: frames leaving the working set are written to *Disk cache folder* (empty = the system temp folder;
  the files go into a `tdgui-frame-cache/session-…` subfolder) up to *Disk cache limit* (default 8192 MB, about
  3 MB per PAL frame, roughly 2 minutes), least recently used deleted first. Seeking back reads them instead of
  decoding (only the fields are stored; they are rendered again).

Changes apply immediately; switching the mode or folder starts an empty disk cache. The disk cache is emptied when
the capture is closed or the decoder settings change, and its session folder is deleted when the application
quits; folders left behind by a crash are deleted the next time a disk cache starts.

## Playback

| Button / key | Action |
|---|---|
| Play / Pause (`Space`) | Starts playback (after the playback buffer, below) or pauses it (the position stays) |
| Play (`L`) / Pause (`K`) | Play forward / pause. Reverse play (`J`) is not supported. |
| Loop In/Out (`Ctrl+L`, loop button) | While on, Play jumps back to the in point (or the start) when it reaches the out point (or the end) and goes on. Remembered. |
| Mute (`Ctrl+Shift+M`, speaker button, *Audio ▸ Mute*) | Silences the audio (playback timing and the level meters are unchanged). Remembered. There is no volume control: use the system's. |

Decoding may be slower than real time (roughly 0.4x for PAL VHS on four cores, faster on a desktop). The
**Buffer before playing** setting (Preferences, default 10 s, 0 to 120) says how many seconds of video
must be available before playing. It is one buffer for paused and playing alike: while paused, the preview
decodes it ahead of the shown frame in the background, and Play uses those frames as they are (nothing is
decoded again or dropped), so once it is full Play starts at once. Stopping keeps them for the next Play.
(It replaces the former *Frames decoded ahead* setting; a raised value of that is taken over as seconds.)

1. **Buffering.** Play decodes ahead (if the frames decoded while paused are not enough yet) until the
   buffer can play without running dry. With decode speed *r*
   (frames/s, measured, with a 20 % margin) and frame rate *R*, that takes `N x R x (1 - r/R)` frames (plus 2,
   at least 3), never more than the full `N x R`: what decoding adds while playing counts, so a fast machine
   starts sooner and one that decodes in real time starts at once. The play state shows
   *buffering 3.2/10 s* (seconds secured so far; the tooltip has the frame counts). With a loop shorter than
   the buffer, the loop's length is buffered. Paused or playing, the decoders keep those frames plus a
   margin decoded ahead (at least 2 s of frames for stepping). A decoded frame takes several MB (about 6 MB
   for PAL), so a long buffer on a slow machine takes a lot of memory.
2. **Real time.** Video plays at the frame rate with audio (*playing · 25.0 fps*). On a machine that keeps up
   it goes on in real time indefinitely.
3. **Slow motion.** If the buffer runs dry, playback goes on in slow motion instead of dropping frames or
   buffering again: every frame is shown as soon as it is decoded and the audio is muted
   (*slow motion · 12.0 of 25 fps*). Once a few frames are ready again it resumes in real time, in sync.

With a buffer of 0, Play starts at once (slow motion whenever decoding is slower than real time). After a loop
jump, the buffer is filled again. Starting an export stops playback and pauses preview decoding.

`Home` goes to the start of the capture and `End` to its end; `[` and `]` go to the in and out points.

## Sidecar audio

A sidecar is an audio file recorded on the **same clock** as the RF capture (for example MISRC's baseband
audio). Alignment needs no correlation: audio sample 0 is RF sample 0. Every decoded field records where it
starts in the RF (`fileLoc`), so field n covers the audio span
`[fileLoc_n, fileLoc_n+1) x audio_rate / RF_rate`. Each span is resampled (libsamplerate) to exactly one field's
worth of output samples, so audio and video stay locked, and the audio of fields that tape-decode dropped is
skipped.

- The sidecar guessed or dropped with the capture opens with it; set or replace it in the Source panel's
  *Sidecar* field, add more with *File > Add audio track...*, or use *File > Audio tracks...* (table with
  enable, kind (sidecar or HiFi RF), file, format, title, language and offset in ms; add and remove).
- **A/V offset** (Source panel, Audio section, -2000 to +2000 ms) nudges the monitored track: positive means the audio starts later
  in the sidecar file. It is stored per track.
- **Multiple tracks**: all enabled tracks are exported as separate audio streams with their title and
  language. Playback uses the first enabled track.
- The **audio waveform** above the timeline shows the aligned audio of the monitored track around the playhead
  (4 s window, one lane per channel) with in/out markers. Its header names the track, its sample rate and
  (when not zero) its offset. The level meters on its left (L and R, segmented, scale 0 to −60 dBFS with ticks
  at 0, −12, −24 and −48; green, amber above −12, red above −3) show the current frame's peak, or the playback
  peaks while playing; hover them for the values.
  The **−**, **+** and reset buttons under the meters set the shared *top level*: "+" lowers it by 6 dB
  per click (down to −48 dBFS) so weak audio fills the waveform height and the meters (whose 60 dB range
  and tick labels then run from the top level downward), "−" raises it again (never above 0 dBFS) and reset
  returns to 0 dBFS. In the waveform, audio beyond the top level is limited and drawn red; the meter bars'
  green/amber/red zones and the red clip cap stay tied to real dBFS. Hover a button for the current top
  level. The setting is remembered.
- Audio mutes while video is behind and while paused; the output device is the system default.

### HiFi RF tracks

A HiFi RF capture recorded on the same clock (for example MISRC's `hifi_rf_8-bit_5msps.flac`) can be an audio
track wherever a sidecar can: *File > Add HiFi RF track...*, *Add HiFi RF...* in *File > Audio tracks...*, the
*HiFi RF* field when opening, `--hifi` in scripted mode, projects and jobs. It is decoded on the fly (FM
demodulation, de-emphasis, noise reduction, head-switch and dropout handling) to 48 kHz stereo; audio frame n is
RF time n / 48000, so it aligns, plays, shows in the waveform strip and exports exactly like a sidecar file
that starts at RF sample 0.

- **Format and rate** are guessed from the name like the capture's (`5msps` = 5 MHz); a FLAC's own stated
  rate ([FLAC captures](#flac-captures)) wins. If neither states a rate, the app asks for it (scripted mode:
  `--hifi-rate`).
- **Options** (*Audio tracks* dialog, *HiFi decoding* box for the selected track): RF format and rate,
  standard (*Auto* follows the profile's video system: 525 lines = NTSC, else PAL), audio mode, gain, noise
  reduction (expander), de-emphasis, head-switch interpolation and dropout compensation (*Full*, *Mute*,
  *Off*). A change reopens the decoder. Only values that differ from the defaults are stored.
- **Decoding cost.** A cold position takes about 0.1 to 0.3 s to decode; sequential audio is decoded ahead
  in the background. Playback and the waveform strip never wait for it: audio not decoded yet plays as
  silence (like *behind - audio muted*) and the strip shows *decoding...* and fills in. Export waits for
  every block, so the exported audio is complete.

## No-signal handling

If the decoder produces no field for about 8 fields' worth of samples (no sync at the start of a capture,
blank tape, a dropout of seconds), the picture area shows *No valid fields found at hh:mm:ss.mmm in file -
searching...* and then, once fields resume, *No valid fields found from X until Y*. The range is stored in the
index and drawn red and hatched on the timeline. The preview does not hang: you can seek elsewhere at any time.
While searching, the message also suggests checking the input format, sample rate and tape profile, with a
*Show the source options* link that shows the Source panel (changing the format or rate there reopens the
capture).

A search that finds no field within *Buffer before playing* seconds (Preferences, at least 1 s) of the wanted
position gives up and shows *No valid fields found from X until Y* with the same hint; nothing further is
decoded until you seek or change a setting. This is what a wrong tape profile looks like, whether the capture was
opened with it or switched to it.

![No signal](images/no-signal.jpg)

## Export

*File ▸ Quick Export…* (`Ctrl+E`) asks for the output file and runs the export with the current settings
behind a progress dialog. *File ▸ Export…* (`Ctrl+Shift+E`) opens the Export window with all options, the
ffmpeg command. The window is not modal; the main window stays usable but preview
decoding pauses while an export runs.

![Export dialog](images/export-dialog.jpg)

| Part | Meaning |
|---|---|
| Output file | Target path. The container extension follows the profile and is corrected automatically. |
| Range | The in/out range (or the whole capture), with duration and approximate frame count. Follows the timeline's in/out points live. |
| Estimated size | Rough output size and the free space on the output disk; red when it does not fit. |
| Video, Audio, Output | The export settings (below). |
| Audio track | The tracks to include (check boxes), with title, language and offset. |
| ffmpeg command | The exact ffmpeg command line that will run. An error here (for example ffmpeg not found) disables Export. |
| Progress and log | Progress bar with frames, fps and time left; ffmpeg output. |

**Profiles** come from tbc-video-export: `ffv1` (default), `prores_hq`, `prores_4444xq`, `v210`, `v410`,
`j2k`, `d10`, `h264`, `h264_lossless`, `h264_web`, `h265`, `h265_lossless`, `h265_web`, `av1` and `av1_web`.
Each defines codec, pixel format, container and audio profile. *Hardware encoder* (`vaapi`, `nvenc`,
`quicksync`, `amf`, `videotoolbox`) picks the hardware variant where the profile has one.

**Export settings** are edited in the Export window only (groups *Video*, *Audio* and *Output*; the Decode
Settings dock does not show them). They are saved with the project, presets and job specs like the other
settings, and *Quick Export* uses the values last set there. Threads, the ffmpeg executable and the low-space
pause are in Preferences:

| Setting | Default | Meaning |
|---|---|---|
| Profile | `ffv1` | Export profile |
| Hardware encoder | None | Hardware variant of the profile |
| Field order | `tff` | `tff`, `bff` or `progressive` flag in the stream |
| Black level | `auto` | `auto`, `16`, `0` |
| Luma only | Off | Gray output with the mono decoder |
| Raw 4fsc luma | Off | Full 4fsc frame, 16-bit gray; bypasses chroma decoding and dropout correction |
| Anamorphic | off | Mark as 16:9 instead of 4:3 |
| No-signal stretches | Black frames | Black frames (keep length and audio) or skip |
| Extra video filters | empty | Appended to the ffmpeg `-vf` chain |
| Metadata | empty | Container metadata, `key=value;key=value` |
| Also write .tbc + .tbc.json | off | Also keeps the TBC(s) and metadata of the exported range for other tools |
| Pause export below (Preferences) | 10 GB | Pauses the export while the output disk has this much free space or less (0 = never) |
| Export decode threads / Decode worker spacing (Preferences) | 4 / 30 | tape-decode multithreaded workers (0 = serial) and the field spacing between worker starts |
| Export chroma threads (Preferences) | 4 | Parallel chroma decoder instances |
| ffmpeg threads (Preferences) | 0 | ffmpeg `-threads` (0 = default) |

Group *Audio*: *Codec* (*Auto* = the export profile's: FLAC for `ffv1`, PCM for ProRes, `v210`, `v410`, `j2k`
and `d10`, AAC for H.264, H.265 and AV1; or FLAC, PCM, AAC), *Bit depth* (16 or 24 bit; shown for FLAC and PCM
only, AAC has none; PCM is written as `pcm_s16le` / `pcm_s24le`) and *Sample rate* (48000). Projects and presets
from older versions load as before: *PCM 16-bit* / *PCM 24-bit* become *PCM* with that bit depth, and the old
32-bit depth becomes 24 bit (ffmpeg wrote FLAC at 24 bits anyway).

The colour decoding, framing and dropout correction settings apply to the export as well. The *Preview* group's
shortcuts never do.

**Pipeline.** The export runs in-process: RF reader, multithreaded tape-decode (the same deterministic
stitching as the tape-decode command line), dropout correction, chroma decoding, then yuv4mpeg to ffmpeg. The
audio of each exported field is generated from that field's position and piped to ffmpeg, so the audio covers
exactly the exported frames: same start, same length as the video.

**No-signal stretches** (setting *No-signal stretches*, default *black frames*): where the range has no fields
— before the decoder first locks on, or a gap of 1.5 frames or more — black frames are inserted at nominal
spacing, with the sidecar audio of that time, so the export keeps its length and stays in sync. Once it has
locked, tape-decode free-runs through dropouts and outputs (noisy) fields, so this mostly affects the start of a
capture. *skip* leaves such stretches out. Side outputs (`.tbc`) contain only decoded fields.

**Export now / job queue.** *Export* runs the export in this window. *Add to Job Queue* appends the
export as a job to the job queue file instead (see below); that is the way to queue several exports. *View Job
Queue* opens the Jobs window.

**Several exports of one capture** (*File ▸ Export…*, `Ctrl+Shift+E`). The window is not modal and follows the
timeline: set in/out, *Add to Job Queue*, move in/out, add the next one, and so on; run them from the Jobs
window or with `--run-queue`. Each job keeps the range and the project settings it was added with. The
suggested output name carries the range (`capture_12m03s-45m10s.mkv`) and never repeats a job queue output from
this window or an existing file (`_2`, `_3`, …).

**Disk space.** Before an export starts (*Export*, *Add to Job Queue*) its size is estimated from the
frame count, the picture size, a typical rate of the profile's codec and the audio. The rates are rough
(uncompressed `v210`/`v410` are exact; lossless and especially lossy codecs depend on the picture), so treat
the figure as an order of magnitude. If the estimate is more than the free space, a warning offers *Export anyway* or *Cancel*. The headless runner only
logs the warning.

**Low disk space while exporting.** Every 2 s the export checks the free space of the output disk. At or below
*Pause below free space* it pauses: nothing more is decoded or written, ffmpeg is kept waiting (nothing is
lost), and the progress dialog, the Export window and the Jobs window say *Paused: only 9.6 GB free on
/media/x (needs 10 GB). Free up space to continue.* It checks again every 5 s and resumes by itself once more
than the threshold + 1 GB is free. *Cancel* works while paused.

**ffmpeg lookup.** The app runs ffmpeg as a subprocess. The first of these that exists is used:

1. the *ffmpeg executable* setting (Export group; a full path or a name on `PATH`),
1. the path in the `TDGUI_FFMPEG` environment variable,
2. `ffmpeg` (`ffmpeg.exe` on Windows) next to the application,
3. `../Resources/bin/ffmpeg` relative to the executable (macOS bundle),
4. `../lib/tape-decode-gui/ffmpeg` relative to the executable (Linux package layout),
5. `ffmpeg` on `PATH`.

The installers bundle ffmpeg in one of the locations next to the application.

## Job queue

Exports can be queued in a **job queue file** (`.tdjobs`, JSON) and run by any number of worker processes,
VirtualDub style. Each job is self-contained: it stores the capture, format, rate, profile, all changed
settings, audio tracks, range and output, so the GUI state can change after queuing.

- **Adding jobs:** *Add to Job Queue* in the Export window, or `--enqueue <queue> --output <file>` in scripted
  mode. Jobs can be added while workers are running.
- **Jobs window** (*Window ▸ Jobs…*, `Ctrl+J`): pick the queue file (default `queue.tdjobs` in the application
  data folder), see each job's state, progress, fps and the worker (`host:pid #worker`) that runs it;
  *Up/Down* reorder waiting jobs, *Postpone* keeps waiting jobs from being started until *Un-postpone* (the same
  button) puts them back to waiting, *Reset* puts finished/failed jobs back to waiting and clears their last run (progress, fps, worker, time, error), *Abort* asks the worker
  to stop (a waiting job is marked aborted), *Remove*, *Clear finished*, *Show output*. Buttons that would not
  change any selected job are disabled. *Start runner* starts
  a background process (below) that exits when no job is left; start several to run jobs in parallel. It is
  disabled while no job is waiting (all postponed, running or finished).
- **Runner:** `tape-decode-gui --run-queue <file.tdjobs> [--workers N] [--watch]` runs without a display.
  Each worker claims the first waiting job, exports it, and claims the next; `--workers N` runs N jobs at once
  in one process; `--watch` keeps waiting for new jobs (stop with Ctrl+C: the running jobs go back to
  waiting). Several runner processes, also on other machines sharing the file, can serve one queue.
- **Safety:** every change is a read-modify-write under `<queue>.lock` and an atomic rename. A running job
  records its owner (host, PID, worker) and a heartbeat refreshed every 3 s. A job whose owner process no
  longer exists on this host, or whose heartbeat is older than 2 minutes (any host), is put back to waiting
  by the next process that touches the queue (the Jobs window does this every 10 s).

## Projects

A `.tdproj` file (JSON) records the capture path, format and rate, profile, all changed settings, audio tracks
with offsets, in/out points, markers, the playhead position and a summary of the field index (so coverage
returns at once). Paths inside the project folder are stored relative.

Each entry of `audio_tracks` has `kind` (`sidecar`, the default when missing, or `hifi`), `path`, `title`,
`language`, `enabled` and `offset_seconds`; a HiFi track also has
`"hifi": {"format": "flac", "rate_hz": 5000000, "options": {...}}` with the options that differ from the
decoder defaults. Jobs embed the same project JSON.

- Nothing is saved unless you ask: **Save project** (`Ctrl+S`) writes `<capture name>.tdproj` next to the capture.
  Turn on *Edit > Preferences > Project > Save the project automatically* (off by default) and it is also
  saved two seconds after a change (settings, in/out, markers, audio tracks), every 15 s for the field index,
  when the capture is closed and on exit. If the capture's folder is not writable it goes to the application
  data directory under `projects/`.
- Opening a capture restores its project (`<capture name>.tdproj`) if one exists and the profile is the same. Opened with another format or
  rate than the project's, positions are carried over as when reopening from the Source panel
  ([Opening a capture](#opening-a-capture)) and the field index is rebuilt.
- *File > Open project...* opens any `.tdproj`; *Save project as...* (`Ctrl+Shift+S`) writes one elsewhere and
  makes it the project that is saved from then on.

## Keyboard shortcuts

*Help ▸ Keyboard Shortcuts* (`F1`, `Ctrl+/`) lists every shortcut from the menus (so it is always current),
with a filter box, plus the mouse actions. The main ones:

| Key | Action |
|---|---|
| `Ctrl+O` / `Ctrl+Shift+O` | Open RF capture / open project |
| `Ctrl+S` / `Ctrl+Shift+S` | Save project / save project as |
| `Ctrl+W` | Close capture |
| `Ctrl+E` / `Ctrl+Shift+E` | Quick Export (choose the file, then it runs) / Export window |
| `Ctrl+J` | Jobs |
| `Ctrl+Q` | Quit |
| `Space` | Play / Pause |
| `L` / `K` | Play / Pause (`J`, reverse play, is not supported) |
| `Ctrl+Shift+M` | Mute on or off |
| `Ctrl+Alt+1` / `2` / `3` | Show or hide Decode Settings / Scopes / Timeline |
| `Ctrl+L` | Loop in/out on or off |
| `Left` / `Right` | Previous / next frame |
| `Alt+Left` / `Alt+Right` | Back / forward 50 frames |
| `Shift+Left` / `Shift+Right` | Back / forward 1 second |
| `Home` / `End` (`Ctrl+Left` / `Ctrl+Right`) | Go to start / end |
| `[` / `]` (`Shift+I` / `Shift+O`) | Go to in / out point |
| `Ctrl+G` | Go to time or frame (or click the timecode) |
| `I` / `O` | Set in / out point |
| `Alt+I` / `Alt+O` / `Alt+X` | Clear in / out / both |
| `M` / `Shift+M` | Add marker / remove the marker nearest to the playhead |
| `Shift+Up` / `Shift+Down` | Previous / next marker |
| `Ctrl+0` / `Ctrl+1` | Zoom picture to fit / 1:1 |
| `Ctrl+C` | Copy frame (when no text field has the focus) |
| `Ctrl+Shift+F` | Save frame as PNG |
| `F11` | Full screen (picture only); `Esc` or `F11` leaves |
| `F1` | Keyboard shortcuts |

| Mouse | Action |
|---|---|
| Click or drag (timeline) | Seek |
| Drag an in/out handle (timeline ruler) | Move the in/out point |
| Right-click (timeline) | Timeline menu |
| Hover (timeline) | Time, coverage and nearest-field quality |
| Click (audio strip) | Seek (or add a track when there is none) |
| `Ctrl` + wheel (picture) | Zoom picture |
| Click or drag (picture) | Show that line in the Line scope |
| Click (timecode) | Go to time or frame |

## Scripted and headless mode

Giving `--open` or `--selftest` runs the GUI in scripted mode: it opens the capture, performs the steps below
in this order, prints results to stdout and, with `--quit` (or `--selftest`), exits. Without `--quit` the
window stays open afterwards. A missing frame or timeout prints `script: ...` on stderr and exits with 2
(export failure: 3).

| Option | Meaning |
|---|---|
| `--open <path>` | Open an RF capture (starts scripted mode) |
| `--choose <path>` | Open a capture (or project) as if chosen in the GUI: format, rate, sidecar and HiFi RF guessed as the Source panel does; with `--format`/`--rate`, then reopen it with those values as if changed in the Source panel |
| `--format <fmt>` | `u8`, `s8`, `s16le`, `u16le`, `f32le`, `flac`; default guessed from the name |
| `--rate <mhz>` | RF sample rate in MHz; default: the rate a FLAC states ([FLAC captures](#flac-captures)), else guessed from the name, else 40 |
| `--profile <name>` | Tape profile (default `PAL_VHS`) |
| `--options <json>` | Decoder options as a JSON object, using the setting keys of the panel |
| `--set <json>` | Any GUI/export setting as JSON, applied before opening, e.g. `{"export_profile":"h264"}` |
| `--sidecar <path>` | Sidecar audio file |
| `--hifi <path>` | HiFi RF capture as an audio track (repeatable) |
| `--hifi-format <fmt>`, `--hifi-rate <hz>` | Its format and rate in Hz (e.g. `5e6`); default guessed from the name (a FLAC: the rate it states itself); a rate is required when neither states one |
| `--hifi-options <json>` | HiFi decoder options, e.g. `{"expander":false,"doc":"mute"}` (keys of the *HiFi decoding* box: `standard`, `audio_mode`, `gain`, `expander`, `deemphasis`, `head_switch_interpolation`, `doc`, ...) |
| `--picture <mode>` | `frame`, `split`, `first`, `second`, `stretched` |
| `--source <mode>` | `decoded`, `luma`, `chroma` |
| `--range <mode>` | `active`, `full` |
| `--in <sample>`, `--out <sample>` | In / out point in RF samples |
| `--seek <sample>`, `--seek-time <seconds>` | Seek and report the frame and time taken |
| `--step <n>` | Step n frames after seeking (negative: back) |
| `--enqueue <queue>` + `--output <file>` | Add an export job for the in/out range to a `.tdjobs` queue |
| `--show-jobs <png>` | Open the Jobs window (on the `--enqueue` queue) and save a screenshot |
| `--settle <ms>` | Wait after seeking, before stepping |
| `--play-seconds <n>`, `--play-buffer <s>` | Press Play for n seconds of wall-clock time (with a playback buffer of s seconds); reports the buffering, start delay, frames shown, slow-motion phases and the longest event-loop stall |
| `--export <path>` | Export the in/out range (or everything) with the current settings; prints progress and a summary |
| `--scope <n>` | Scope view 0 (Waveform), 1 (Line Scope), 2 (Vectorscope) or 3 (Waveform + Vectorscope); applied before `--play-seconds` too |
| `--scope-line <n>` | Show frame line n (1-based) in the Line Scope, as a click on the picture does |
| `--settings-burst <key:v1,v2,...>`, `--burst-interval <ms>` | Set a setting to each value in turn (default every 30 ms); reports the longest synchronous change, the longest event-loop stall and when the last value's picture is shown |
| `--repaint-bench <n>` | Repaint the whole window n times (as on window activation) and report the time |
| `--wait <ms>` | Wait before screenshots (default 300) |
| `--show-export <png>` | Open the export dialog and save its screenshot |
| `--show-audio-tracks <png>` | Open the audio tracks dialog and save its screenshot |
| `--show-preferences <png>` | Open the Preferences dialog and save its screenshot (also without `--open`) |
| `--screenshot <png>` | Save a screenshot of the main window; alone (no `--open`), of the empty window |
| `--frame-png <png>` | Save the displayed picture |
| `--quit` | Exit after the steps |
| `--selftest` | Open `$TDGUI_SAMPLE_DIR/slice_10s_3s.s16` (s16le, 40 MHz), seek to 1.5 s, step 3 frames and check the picture is not flat. Exit 0 on success, 77 if the sample is missing. |
| `-h`, `--help`, `-v`, `--version` | Help and version |

Examples (on a machine without a display, prefix with `xvfb-run -a -s '-screen 0 1920x1080x24'`, or set
`QT_QPA_PLATFORM=offscreen`):

```sh
# Open, seek to 12.5 s, save the window and the picture
xvfb-run -a tape-decode-gui --open capture.flac --seek-time 12.5 \
    --screenshot window.png --frame-png frame.png --quit

# Luma-only split-field view of a raw capture, vectorscope tab
tape-decode-gui --open tape_28msps.u8 --profile NTSC_VHS --picture split --source luma --scope 2 --screenshot s.png --quit

# Export 10 s starting at 30 s (40 MHz capture) to H.264 with sidecar audio
xvfb-run -a tape-decode-gui --open capture.flac --sidecar baseband.wav \
    --in 1200000000 --out 1600000000 --set '{"export_profile":"h264"}' --export out.mkv --quit

# Export with the HiFi audio decoded from its RF capture
xvfb-run -a tape-decode-gui --open video_rf_12-bit_40msps.flac --hifi hifi_rf_8-bit_5msps.flac \
    --in 400000000 --out 800000000 --export hifi.mkv --quit

# How long does it take to buffer 10 s, and does playback then keep up?
xvfb-run -a tape-decode-gui --open capture.flac --seek-time 60 --play-buffer 10 --play-seconds 30 --quit

# Decoder options, and the self-test
tape-decode-gui --open capture.flac --options '{"sharpness":20,"no_comb":true}' --quit
TDGUI_SAMPLE_DIR=/data/samples xvfb-run -a tape-decode-gui --selftest
```

`--options` and `--set` use the setting keys from the panel (`resources/decoder-options.json`,
`resources/settings-schema.json`); unknown keys are ignored.

## Troubleshooting

| Symptom | Check |
|---|---|
| "Cannot open ... " | Format and rate must match the file: correct them in the Source panel (it reopens). |
| Export shows "ffmpeg not found" | Install ffmpeg on `PATH` or set `TDGUI_FFMPEG`. |
| Picture is noise or "No valid fields" everywhere | Wrong profile or sample rate; try another profile or `--rate`. |
| Playback goes into slow motion | Raise *Buffer before playing* (Preferences), lower the decoder cost (Preview: luma-only preview, 2D chroma in preview), raise *Preview decode threads* (Preferences). |
| Audio is early or late | Adjust *A/V offset* (Audio Tracks); check that the sidecar was recorded on the same clock. |
| HiFi track is noise or silent | Check its RF rate and the *Standard* (PAL/NTSC) in *File > Audio tracks...*. |

## Profile Maker (fork)

The existing left settings dock starts in Profile Maker mode. The source, preview
and timeline are unchanged. All Settings restores the full decoder controls.

A (Original) is the immutable starting decoder specification of the opened capture,
project or selected tape profile. B (Modified) is always the current decoder
settings. Opening another capture/project or choosing a different tape profile
establishes a new original. Filter edits, loading a preset within the same capture
and changing panel modes do not replace A. Reset B to original restores decoder
settings, not the capture, audio or timeline. A and B share the rendering options.
Select A Original, Split or B Modified, or drag the split line. Editing from
A-only returns to Split. The checked button follows the actual visible picture. During playback only B is displayed.
When original fields cannot be aligned, B is labelled as such; an unrelated picture
is never presented as A. Screenshots and exports still use B.

### Manual FIR tuning

The manual delay, amplitude and phase controls remain live. Use B as adjustment
base to accumulate corrections at different delays without changing original A.
For a capture with no FIR coefficients, the preferred starting correction is
0.250 us delay, -10% even amplitude and +10% odd phase. Enable FIR applies
these values on first enable; the filter remains opt-in. Existing saved FIRs
are not overwritten. Apply default FIR correction sets the three controls
and applies them relative to the frozen manual seed; repeated clicks do not
accumulate the correction. Use B as adjustment base intentionally rebases
and zeroes the incremental amplitude/phase controls. The raw coefficient table and
advanced JSON editor have been removed from the Profile Maker. The generated
coefficients are retained by Save Preset As and Export Profile JSON.

### Crosshatch Remover

Choose Off, PAL Default, PAL Extreme or NTSC Default. PAL presets are for PAL
captures, NTSC Default for NTSC captures. The default is Off. Switch Off before
changing to an incompatible standard; incompatible saved presets are rejected. Factory values
are imported from vhs-crosshatch-fix at 15ea03dcc769e2f9463f65cf06be6167ee2e29da.
PAL Default exposes all six harmonic bands individually, with the original
1.254 MHz band enabled by default, plus its frequency, bandwidth, vertical
center/width, strength, order and chroma gate controls. PAL Extreme uses the
original notch, spatial and same-parity temporal stages; their strengths can
be reduced independently from the original 100%. NTSC has separate fundamental
and second-harmonic strength. Overall strength blends the correction with the
original decoded luma; 100% uses the actual algorithm output. No correction
touches the chroma TBC. Reset preset parameters restores the factory settings.

Correction is applied after RF decoding and before the existing Y/C renderer
in preview and export. The temporal stream retains four previous/four future
fields, rejects duplicate or discontinuous neighbors, and flushes at EOF.
Preview runs one RF decoding worker in PAL Extreme to bound temporal memory;
the correction itself uses Rayon. Capture/seek/export boundaries have less
temporal context than interior fields, so results there may differ from full
standalone TBC processing. Unsupported geometries are rejected. Luma-only
display still needs decoded chroma when correction is active. Save Preset As
stores these GUI options; a tape-decode profile JSON alone does not.

Tooltips remain disabled by default; View > Show pop-up tooltips restores them.
The optional Help button opens a fixed-height scrollable explanation area.

### Chroma Alignment and Luma Deringing

Both are independent, opt-in post-TBC corrections, also usable when Crosshatch
is Off. Chroma Alignment uses the existing carrier-phase-preserving fractional
shift and bounded color edge enhancement. The GUI starts at -2.75 TBC samples
(the earlier PAL measurement, not a universal correction), zero edge strength
and 0.6 us radius. Zero horizontal shift allows edge-only correction. Luma
Deringing uses the standalone factory parameters, including Default, Text
shadow and Two-sided text presets. All original numerical parameters and mode
switches are editable. Reset parameters preserves each stage's enable state.
Crosshatch runs on unshifted chroma, deringing follows its luma output, and
chroma alignment modifies only C. Both preview and export use the same path.
Save Preset As stores the settings; tape-decode profile JSON does not.

### Phase Quiet (PAL VHS LP)

Select **Phase Quiet (PAL VHS LP)** in the FIR and chroma group while the
PAL VHS LP source profile is selected. This loads the original archived full
profile (2026-12-11), including its analog correction, nonlinear/RF parameters
and 49-tap FIR at 17.8977273 MHz with anchor 24. It does not include adaptive
sub-deemphasis. The explicit selection resets B's profile-level tuning overrides
and enables FIR; post-TBC filters, Legacy AGC, audio and export settings are
preserved. Unchecking restores the standard LP profile and disables FIR. A is
unchanged until the normal source/project boundary. Manual FIR adjustments are
incremental on the selected base and remain subject to the existing energy and
tap limits. Export Profile JSON writes the resolved profile; save a GUI preset
for the additional options. Phase Quiet is ignored for non-LP formats.
