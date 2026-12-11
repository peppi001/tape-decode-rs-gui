<#
.SYNOPSIS
  Configures and builds tape-decode-gui (Qt 6 app + the Rust core via Corrosion) with CMake and
  Ninja in MSYS2 (x64: UCRT64 gcc, arm64: CLANGARM64 clang), and runs the ctest suite.

.DESCRIPTION
  Output goes to build\windows-<arch>\cmake (windows-x86_64 or windows-arm64); the package
  script (package-windows.ps1) looks there by default. The Rust core is built with the GNU-ABI
  toolchain that matches the MSYS2 environment (see install-deps.ps1), so it links into the
  MinGW-built application.

  Requires MSYS2 with the packages of scripts\install-deps.ps1 and rustup. See docs\building.md.

.PARAMETER Config     Release (default) or Debug.
.PARAMETER SkipTests  Don't run ctest.
.PARAMETER Clean      Delete the build directory first.
.PARAMETER Arch       x64 or arm64 (default: this machine's).
.PARAMETER Msys2      MSYS2 root (default C:\msys64).
.PARAMETER BuildDir   Default build\windows-<arch>\cmake.
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')] [string]$Config = 'Release',
    [switch]$SkipTests,
    [switch]$Clean,
    [string]$Msys2 = 'C:\msys64',
    [ValidateSet('x64', 'arm64')] [string]$Arch = $(if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }),
    [string]$BuildDir
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if ($Arch -eq 'arm64') {
    $platform = 'windows-arm64'; $msysEnv = 'clangarm64'; $msystem = 'CLANGARM64'; $cc = 'clang'; $cxx = 'clang++'
    $rustToolchain = 'stable-aarch64-pc-windows-gnullvm'; $rustTarget = 'aarch64-pc-windows-gnullvm'
    $rustCpu = ''       # arm64: the toolchain default
} else {
    $platform = 'windows-x86_64'; $msysEnv = 'ucrt64'; $msystem = 'UCRT64'; $cc = 'gcc'; $cxx = 'g++'
    $rustToolchain = 'stable-x86_64-pc-windows-gnu'; $rustTarget = 'x86_64-pc-windows-gnu'
    $rustCpu = 'x86-64-v3'   # tape-decode's baseline (plan section 10)
}
if (-not $BuildDir) { $BuildDir = Join-Path $root "build\$platform\cmake" }

function Step($msg) { Write-Host "`n== $msg" -ForegroundColor Cyan }
function Run {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}

$envBin = Join-Path $Msys2 "$msysEnv\bin"
if (-not (Test-Path (Join-Path $envBin "$cc.exe"))) {
    throw "MSYS2 $msystem $cc not found in $envBin (use -Msys2 <root>; run scripts\install-deps.ps1; see docs\building.md)"
}
$cargoBin = Join-Path $env:USERPROFILE '.cargo\bin'
$env:PATH = "$envBin;$cargoBin;$env:PATH"
$env:CC = $cc
$env:CXX = $cxx
$env:RUSTUP_TOOLCHAIN = $rustToolchain
foreach ($tool in 'cmake', 'ninja', 'cargo') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "'$tool' not found (run scripts\install-deps.ps1)" }
}
if (-not ((Test-Path (Join-Path $root 'third_party\tape-decode-rs\Cargo.toml')) -and (Test-Path (Join-Path $root 'third_party\tbc-tools\src')))) {
    throw 'the submodules are missing: git submodule update --init --recursive --depth 1'
}

if ($Clean -and (Test-Path $BuildDir)) {
    Step "Cleaning $BuildDir"
    Remove-Item -Recurse -Force $BuildDir
}

Step "Configuring ($Config, $platform) in $BuildDir"
Run cmake @('-G', 'Ninja', '-S', $root, '-B', $BuildDir, "-DCMAKE_BUILD_TYPE=$Config",
            "-DTDGUI_RUST_TARGET_CPU=$rustCpu", "-DRust_CARGO_TARGET=$rustTarget")
Step 'Building'
Run cmake @('--build', $BuildDir)
# Qt plugins + MSYS2 runtime DLLs next to the program, so it also starts without MSYS2 on PATH
Run powershell @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'deploy-build-windows.ps1'),
                 '-BuildDir', $BuildDir, '-EnvBin', $envBin, '-Config', $Config)

if (-not $SkipTests) {
    Step 'Running tests'
    # no desktop session is guaranteed (CI service accounts): the offscreen platform plugin needs none
    if (-not $env:QT_QPA_PLATFORM) { $env:QT_QPA_PLATFORM = 'offscreen' }
    $queueTestLog = Join-Path $BuildDir 'test_jobqueue-results.txt'
    if (Test-Path $queueTestLog) { Remove-Item -LiteralPath $queueTestLog -Force }
    try {
        Run ctest @('--test-dir', $BuildDir, '--verbose', '--output-on-failure', '--timeout', '180')
    } finally {
        if (Test-Path $queueTestLog) {
            Write-Host "`n== Job queue test details"
            Get-Content -LiteralPath $queueTestLog
        }
    }
}

Write-Host "`nDone: $BuildDir" -ForegroundColor Green
