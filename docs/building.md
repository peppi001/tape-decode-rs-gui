# Building

tape-decode-gui is a Qt 6 C++17 application plus a Rust static library (`rust/tdgui-core`, built with
Corrosion), built with CMake and Ninja. The scripts in `scripts/` do the same on every platform; CI
(`docs/ci.md`) runs exactly these scripts.

```sh
git clone --recurse-submodules --depth 1 --shallow-submodules <repo>   # tbc-tools is large
# or, in an existing clone:
git submodule update --init --recursive --depth 1
```

The submodules (`third_party/tape-decode-rs`, `third_party/tbc-tools`) are required.

Everything below puts its output in `build/<os>-<arch>/` (`linux-x86_64`, `linux-arm64`, `macos-arm64`,
`macos-x86_64`, `windows-x86_64`, `windows-arm64`):

| Path | What |
|---|---|
| `build/<platform>/cmake/` | the CMake/Ninja build directory (the program is `src/tape-decode-gui[.exe]`) |
| `build/<platform>/installer/` | packages (`.deb`, `.pkg`, Windows portable `.zip` and optional `-setup.exe`) |
| `build/ffmpeg-<platform>/` | the static ffmpeg from `scripts/build-ffmpeg.sh` (`bin/ffmpeg[.exe]`) |
| `build/ffmpeg-src/` | the downloaded ffmpeg source tarball |
| `build/onnxruntime/` | the pinned ONNX Runtime release archive and its extracted files ([ONNX Runtime](#onnx-runtime)) |

All of `build/` is git-ignored.

## Linux (Debian / Ubuntu)

```sh
scripts/install-deps.sh --tests     # apt: compiler, cmake, ninja, Qt 6, FFTW, libsndfile, libsamplerate,
                                    # x264/x265, dpkg-dev; --tests adds xvfb; also rustup
scripts/build.sh                    # CMake + Ninja, Release, then ctest
scripts/build.sh --skip-tests       # no ctest
scripts/build.sh --config Debug --build-dir build-debug
scripts/build.sh --rust-cpu native  # local-only build tuned for this CPU (default: x86-64-v3 on x86_64)
```

Other distributions: install the equivalents of the packages named in `scripts/install-deps.sh`
(Qt 6.2 or newer with Core, Gui, Widgets, Multimedia, Concurrent, Network and Sql; FFTW3 including the float
library; libsndfile; libsamplerate; cmake 3.22+; ninja; a recent stable Rust via rustup).

`scripts/build.sh` runs the tests under `xvfb-run` when no display is set (see
[Headless GUI checks](#headless-gui-checks)). Pass further CMake arguments after `--`:
`scripts/build.sh -- -DTDGUI_BUILD_TESTS=OFF`.

### The .deb

```sh
scripts/package-linux.sh                 # build + package; uses ffmpeg from build/ffmpeg-<platform>, else PATH
scripts/package-linux.sh --skip-build    # package the existing build
scripts/package-linux.sh --ffmpeg /usr/bin/ffmpeg    # bundle this ffmpeg
scripts/package-linux.sh --build-ffmpeg  # build the static ffmpeg first (CI does this)
sudo apt install ./build/linux-x86_64/installer/tape-decode-gui_*_amd64.deb
```

Quick local testing needs no ffmpeg build: without `--build-ffmpeg` the script bundles the first ffmpeg
it finds (an explicit `--ffmpeg`, a current build in `build/ffmpeg-<platform>`, or `ffmpeg` on PATH).
A system ffmpeg is dynamically linked, so the libraries it needs are added to the package's `Depends:`
(computed by `dpkg-shlibdeps`).

Build the release package on the oldest distribution to support (CI: Ubuntu 22.04): the minimum glibc and
Qt versions in `Depends:` follow from where it is built.

The package installs `/usr/lib/tape-decode-gui/{tape-decode-gui,ffmpeg,libonnxruntime.so.1}`, a symlink `/usr/bin/tape-decode-gui`,
the `.desktop` file, icons and a MIME type for `.tdproj` project files.

## macOS (Apple Silicon or Intel, macOS 15+)

Needs the Xcode Command Line Tools (`xcode-select --install`) and [Homebrew](https://brew.sh).

```sh
scripts/install-deps.sh            # brew: ccache, cmake, ninja, nasm, pkgconf, qtbase, qtmultimedia, qtsvg, qttools,
                                   # fftw, libsndfile, libsamplerate, x264, x265; also rustup
scripts/build.sh                   # -> build/macos-<arch>/cmake/src/tape-decode-gui.app
scripts/package-macos.sh --build-ffmpeg   # .app + macdeployqt + ffmpeg + ad-hoc codesign -> .pkg
```

`package-macos.sh` puts ffmpeg into the bundle as `Contents/MacOS/ffmpeg`, runs `macdeployqt` (Qt, FFTW,
libsndfile, libsamplerate, and ffmpeg's x264/x265 libraries are copied into `Contents/Frameworks`), checks
that nothing still points into Homebrew, signs ad hoc, and builds
`build/macos-<arch>/installer/tape-decode-gui-<version>-macos-<arch>.pkg` with `pkgbuild` and
`productbuild` (welcome, licence and conclusion pages from `packaging/macos/`). The `.pkg` is not
notarised: macOS asks for confirmation when it was downloaded.

## Windows (x64 and arm64)

Windows builds use [MSYS2](https://www.msys2.org) (x64: UCRT64 with gcc; arm64: CLANGARM64 with clang) and
PowerShell. Install MSYS2 (default `C:\msys64`), then in PowerShell:

```powershell
scripts\install-deps.ps1 -Arch x64 -Msys2 C:\msys64      # pacman packages + rustup with the GNU-ABI toolchain
scripts\build.ps1 -Arch x64                              # CMake + Ninja, Release, ctest
scripts\package-windows.ps1 -Arch x64 -BuildFfmpeg -PortableOnly # portable ZIP without NSIS
```

The Windows package script always creates `tape-decode-gui-<version>-windows-<arch>-portable.zip`.
Extract the entire archive into a writable directory and run `tape-decode-gui.exe`. The
`portable.mode` marker enables local INI settings and the default queue/project fallback in
`config/`, saved presets in `profiles/`, and disables automatic upstream update checks.
Temporary frame caches still default to the system temporary directory; project and export
files use their normal user-selected locations. No MSYS2, Qt, or FFmpeg installation is
required on the target machine. The package script smoke-tests the extracted ZIP with a
restricted PATH, bundles Qt's offscreen platform plugin, and requires the GUI to
complete its startup self-test and write an INI file beside the executable. Omit `-PortableOnly` to additionally create the NSIS installer.

`-Arch arm64` does the same with CLANGARM64 on Windows 11 on Arm. `-SkipTests`, `-SkipBuild`, `-Ffmpeg <path>`
and `-Makensis <path>` are the counterparts of the options above. The installer
(`build\windows-<arch>\installer\tape-decode-gui-<version>-windows-<arch>-setup.exe`) has a Start-menu
entry, an optional desktop shortcut, an optional `.tdproj` file association and an uninstaller.

The Rust core is built with the GNU-ABI toolchain of the MSYS2 environment (`stable-x86_64-pc-windows-gnu`,
`stable-aarch64-pc-windows-gnullvm`) so that its static library links into the MinGW-built program;
`build.ps1` selects it with `RUSTUP_TOOLCHAIN` and `-DRust_CARGO_TARGET`.

## ffmpeg

The app runs ffmpeg as a subprocess. It looks for it in this order: the *ffmpeg executable* setting
(Export group), the `TDGUI_FFMPEG` environment variable, `<app dir>/ffmpeg[.exe]`,
`<app dir>/../Resources/bin/ffmpeg` (macOS bundle), `<app dir>/../lib/tape-decode-gui/ffmpeg`, then `PATH`. The installers
put it in the first of those places that applies to the platform (Linux: `/usr/lib/tape-decode-gui/ffmpeg`,
next to the real executable; macOS: `Contents/MacOS/ffmpeg`; Windows: next to the `.exe`).

`scripts/build-ffmpeg.sh` builds the bundled one: ffmpeg 9.1 (the release gems-tools was tested with; its native AAC encoder needs >= 9.1) with only what the export profiles need
(ffv1, prores_ks, v210, rawvideo, utvideo, huffyuv, dnxhd, flac, alac, aac, PCM; Matroska, MOV/MP4, AVI,
NUT, WAV, y4m, FLAC; all filters that need no external library; `file` and `pipe` protocols). When static
libx264/libx265 are found through `pkg-config` (the install-deps scripts install them) it is a GPL build
with `libx264` and `libx265`; otherwise LGPL-only (`--lgpl` forces that, `--gpl` requires x264/x265).
On Linux x264, x265 and libnuma are linked statically even though the `-dev` packages also ship shared
libraries: a dynamic link would make the `.deb` depend on soname packages such as `libx264-163`, which
exist only on the release it was built on. `build-ffmpeg.sh` and `package-linux.sh` refuse a built ffmpeg
that still needs `libx264.so`/`libx265.so`.
macOS and Windows builds also get the OS's hardware H.264/HEVC encoders. The build takes a few minutes
(`--jobs N`), and is skipped when `build/ffmpeg-<platform>` is current (its `build-script.sha256` matches the
script).

## ONNX Runtime

tbc-tools' NTSC **NN Transform 3D** chroma decoder (`nntsc3d`, settings: *Chroma decoder*) runs a small
neural network with [ONNX Runtime](https://github.com/microsoft/onnxruntime). The build uses Microsoft's
official prebuilt **CPU** release, version 1.23.2 (the newest with a macOS x86_64 build), for each platform:
`cmake/OnnxRuntime.cmake` pins the archive names and SHA-256 sums, downloads the platform's archive from
GitHub into `build/onnxruntime/` at configure time (or `scripts/install-deps.sh|ps1` do it ahead:
`cmake -P cmake/OnnxRuntime.cmake`), verifies it and extracts the headers, the shared library, `LICENSE`
(MIT) and `ThirdPartyNotices.txt`. The model itself is embedded into the program from the tbc-tools
submodule, as upstream does.

| CMake option | Default | |
|---|---|---|
| `TDGUI_WITH_ONNXRUNTIME` | `AUTO` (or the environment variable of that name; CI sets `ON`) | `AUTO`: use it when available, else build without it with a warning; `ON`: required; `OFF`: build without |
| `TDGUI_ONNXRUNTIME_DIR` | empty | an extracted ONNX Runtime release (`include/`, `lib/`) to use instead of the download (offline builds) |
| `TDGUI_ONNXRUNTIME_CACHE` | `<source>/build/onnxruntime` | download folder, shared by all build directories |

Without ONNX Runtime everything else works the same; the NN decoder is then not offered (the *Chroma decoder*
help says why). `docs/UPSTREAM.md` D6 describes how tbc-tools' `comb.cpp` is built in both cases.

The build copies the library next to the program (`libonnxruntime.so.1` with run path `$ORIGIN` on Linux;
`onnxruntime.dll` on Windows, also next to the test programs) or into `Contents/Frameworks` of the `.app`
(run path `@executable_path/../Frameworks`), so the build-tree program runs as is. The package scripts take it
from there: the `.deb` installs it as `/usr/lib/tape-decode-gui/libonnxruntime.so.1` (its licence is in
`/usr/share/doc/tape-decode-gui/copyright`), the macOS bundle keeps it in `Contents/Frameworks` (signed with
the rest; licence in `Contents/Resources/licenses/onnxruntime`), and the Windows installer puts it next to the
`.exe` together with the Visual C++ runtime DLLs it needs (`msvcp140*.dll`, `vcruntime140*.dll`, from Visual
Studio's redistributable folder) and `licenses\onnxruntime`.

At run time the decoder uses ONNX Runtime's CPU provider (`LDDECODE_NNTRANSFORM3D_PROVIDER=cpu` unless set;
`coreml` can be tried on macOS) with its default thread count (`LDDECODE_NNTRANSFORM3D_THREADS` overrides it).

## App icon

The icon is drawn by `resources/icons/make_icons.py`, which writes the SVGs (`tape-decode-gui.svg`, and
`tape-decode-gui-small.svg` for 16-32 px, on a transparent background; `tape-decode-gui-macos.svg`, on a cream
tile as macOS icons are) and the files made from them: `png/<n>.png` (window icon, compiled in through the Qt
resources; Linux hicolor icons), `png/macos-<n>.png` (the window/Dock icon on macOS), `tape-decode-gui.ico`
(built into the Windows `.exe`, installer) and `tape-decode-gui.icns` (macOS bundle). They are committed, so builds need no SVG renderer; after changing
the design run `python3 resources/icons/make_icons.py` on a Mac (it uses `swift` and `iconutil`) and commit the
results.

## Headless GUI checks

On Linux, the GUI tests and the app itself run under a virtual X11 display, so no screen is needed:

```sh
xvfb-run -a ctest --test-dir build/linux-x86_64/cmake --output-on-failure   # what build.sh does
xvfb-run -a -s '-screen 0 1920x1080x24' build/linux-x86_64/cmake/src/tape-decode-gui --selftest
xvfb-run -a timeout 5 tape-decode-gui; test $? -eq 124      # starts and keeps running
```

A synthetic PAL VHS capture for these checks can be generated with `tests/tools/synth/gen_synth_pal_vhs.py`
(see its README).

`--selftest` (plan section 11) opens `$TDGUI_SAMPLE_DIR/slice_10s_3s.s16`, seeks, steps and checks the
rendered picture (exit code 77 = skipped when the sample is missing); add `--screenshot out.png` for a
screenshot, so a change to the GUI can be verified without a display. ctest runs it as `gui_selftest` with
`QT_QPA_PLATFORM=offscreen`. `test_previewengine` (read-ahead across segment helpers, latest-wins settings
changes, non-blocking spec/thread changes, luma-only decode) runs when `$TDGUI_SYNTH_SAMPLE` names the
synthetic PAL VHS capture (u8, 20 MHz; skipped otherwise); `test_uiperf` prints the paint/render timings
of the scopes, video view, timeline and chroma renderer ("PERF" lines). In CI, `build.yml` runs ctest when **Run the ctest suite** is ticked. For a screenshot of the
virtual screen, `xvfb-run -a sh -c 'app & sleep 3; import -window root shot.png'` (ImageMagick) works too.
On Windows, `build.ps1` runs ctest with `QT_QPA_PLATFORM=offscreen`; on macOS the runner's desktop session is used.
