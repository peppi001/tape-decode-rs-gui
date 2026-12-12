# CI builds (GitHub Actions)

One workflow: `.github/workflows/build.yml` builds Windows portable ZIPs and optional installers, plus the other platform packages. Pushes to `feature/profile-maker` automatically build the Windows x64 portable ZIP, run ctest and the portable startup smoke test, and upload artifacts only. No push build runs on `main` or other branches. Manual builds remain available through **Actions > Build > Run workflow** (on any branch with the workflow).
New automatic pushes supersede previous automatic builds in the same branch; manual runs are independent.
Windows CTest uses verbose live output and a default 180-second timeout per test. Existing explicit
300-second timeouts for longer tests remain unchanged; `test_chromarenderer` has an explicit 180-second
limit and prints serial/configuration, worker-round and comparison progress. A timeout fails CI normally.
The extracted Windows ZIP is tested with a restricted PATH using the bundled offscreen Qt plugin.
The GUI must complete its startup and write portable INI settings within 60 seconds; diagnostic
output is printed even on failure. A running but blocked process is not considered a success.

`build.yml` runs the same scripts as a local build ([building.md](building.md)), so a local run does the same thing;
the YAML only picks the runners, restores and saves the caches, and passes the installers on:

| Step | macOS / Linux | Windows |
|---|---|---|
| Dependencies | `scripts/install-deps.sh [--tests]` | `scripts\install-deps.ps1 -Arch <x64\|arm64> -Msys2 <root> -Refresh` (after `setup-msys2` installed a bare MSYS2) |
| ffmpeg + build + installer | `scripts/package-macos.sh` / `scripts/package-linux.sh --build-ffmpeg [--skip-tests]` | `scripts\package-windows.ps1 -Arch <x64\|arm64> -Msys2 <root> -BuildFfmpeg [-SkipTests]` |
| Release | `scripts/publish-release.sh [--draft] <dir>` (and `--check` before building) | |

## Options

| Input | Default | |
|---|---|---|
| Windows x86_64 / arm64, macOS arm64, Linux x86_64 / arm64 | only Windows x86_64 on | one checkbox per platform; unticked ones don't start a runner |
| Also build Windows NSIS installers | off | Windows portable ZIPs are always produced; optionally also build setup.exe |
| Run the ctest suite | on | on: `--tests` for the dependencies (xvfb on Linux) and the tests run before packaging (a failure stops the job); off: `--skip-tests` / `-SkipTests` |
| What to do with the installers | artifacts only | `artifacts only` or `draft release` |
| Version | empty | the version of this build, like `1.1`; empty: `"version"` from `VERSION` (which stays untouched: bump it after the release is out) |

A release is titled `Jonas's Tape-decode GUI <version>` and carries `"notes"` from `VERSION`.

**Artifacts only**: each selected platform's primary package is uploaded directly (run page, bottom; kept 30 days). Windows produces a ready-to-extract portable ZIP; the optional NSIS installer is uploaded separately. Other platforms produce `.pkg` or `.deb`.

**Draft release**: after all selected platforms built, `scripts/publish-release.sh` creates the release `v<version>`
(the Version input, else `"version"` from `VERSION`) on the run's commit with the installers and a
`SHA256SUMS.txt` over them. A draft is only visible to maintainers until it is published on the Releases page,
which is also the place to edit the notes (Markdown). The run stops before building if a release for that
version already exists (drafts included) or the tag is on another commit: pick another Version, or bump `VERSION`.
Publish from a run with all six platforms: the release only holds the installers of the platforms the run built.

## Runners

Every platform is built natively on its own GitHub-hosted runner, all in parallel:

| Platform | Runner | Output |
|---|---|---|
| windows-x86_64 | `windows-2025` | `tape-decode-gui-<v>-windows-x86_64-portable.zip` (optional setup.exe) |
| windows-arm64 | `windows-11-arm` | `tape-decode-gui-<v>-windows-arm64-portable.zip` (optional setup.exe) |
| macos-arm64 | `macos-15` | `tape-decode-gui-<v>-macos-arm64.pkg` |
| linux-x86_64 | `ubuntu-22.04` | `tape-decode-gui_<v>_amd64.deb` |
| linux-arm64 | `ubuntu-22.04-arm` | `tape-decode-gui_<v>_arm64.deb` |

Linux builds on 22.04 so the `.deb`'s glibc and Qt requirements stay at 22.04's (glibc 2.35, Qt 6.2).
x86_64 builds compile the Rust core for `x86-64-v3` (the baseline of tape-decode); arm64 builds use the
toolchain default. Submodules are checked out recursively and shallow (`tbc-tools` is large).

No cross-compiling: the C++/Rust code needs the platform's Qt, FFTW and libsndfile anyway, and the parallel
native runners finish at about the same time as the slowest one.

## Caches

| Cache | Key | Saves |
|---|---|---|
| ffmpeg static build, `build/ffmpeg-<platform>` | platform + hash of `scripts/build-ffmpeg.sh` and `scripts/lib.sh` | the ffmpeg build (several minutes; the slowest step on Windows) |
| ffmpeg source tarball, `build/ffmpeg-src` | hash of `scripts/build-ffmpeg.sh`, shared by all platforms | the download, only needed when a platform's build cache misses |
| Cargo registry (`~/.cargo/registry/{index,cache}`, `~/.cargo/git/db`) | platform + hash of `rust/**/Cargo.lock`; falls back to an older entry | the crate downloads |
| Cargo target, `build/<platform>/cmake/cargo` | platform + rustc version + hash of `rust/**/Cargo.{lock,toml}`; falls back to an older entry of the same rustc | the compiled dependencies of the Rust core (the core crate itself is rebuilt). Without the rustc version a hit is never saved again, so after a toolchain update Cargo rebuilt everything on every run |
| ccache, `.ccache` | platform + run id (saved after every run); the newest entry is restored | the C/C++ objects (`CMAKE_{C,CXX}_COMPILER_LAUNCHER=ccache`, 400 MB max); `ccache -s` at the end of the job shows the hit rate |
| MSYS2 packages (pacman's download cache), Windows | platform + hash of `scripts/install-deps.ps1`; falls back to an older entry | the pacman downloads (Qt is large) |
| ONNX Runtime release archive, `build/onnxruntime` | platform + hash of `cmake/OnnxRuntime.cmake` | the download (8-80 MB); the build job sets `TDGUI_WITH_ONNXRUNTIME=ON`, so a failed download fails the build instead of shipping an installer without the NN chroma decoder |
| Homebrew downloads, macOS | platform + hash of `scripts/install-deps.sh` | the bottles |
| apt downloads, Linux (`TDGUI_APT_ARCHIVES`, in the runner's temp folder) | platform + Run the ctest suite + hash of `scripts/install-deps.sh`; falls back to an older entry | the `.deb` downloads (Qt is large); apt still unpacks them every run |

The package scripts check the cached ffmpeg themselves (`build-script.sha256` in its folder), so a stale cache is
rebuilt rather than used. Changing `scripts/build-ffmpeg.sh` rebuilds ffmpeg on every platform once. Caches unused
for 7 days are dropped by GitHub, so the first run after a pause takes longer. Unchanged C++ files come from ccache.

## Which ffmpeg is bundled

CI passes `--build-ffmpeg` (`-BuildFfmpeg` on Windows): the static ffmpeg from `scripts/build-ffmpeg.sh` is built
(or restored from the cache) and the package script refuses to fall back to a system ffmpeg. Locally, without that
flag, the package scripts accept `--ffmpeg <path>` or use an ffmpeg from `PATH`, which makes a quick test package
possible without the ffmpeg build ([building.md](building.md#ffmpeg)).
