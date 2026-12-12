<#
.SYNOPSIS
  Builds a portable ZIP and optionally the Windows installer:
  build\windows-<arch>\installer\tape-decode-gui-<version>-windows-<arch>-setup.exe
  (<arch> = x86_64 or arm64).

.DESCRIPTION
  1. Runs scripts\build.ps1 (skip with -SkipBuild to reuse build\windows-<arch>\cmake).
  2. -BuildFfmpeg: builds the static ffmpeg (scripts/build-ffmpeg.sh in MSYS2's bash; a no-op
     when build\ffmpeg-windows-<arch> is current). Otherwise ffmpeg.exe comes from -Ffmpeg <path>,
     or the build\ffmpeg-windows-<arch> output of an earlier run, or ffmpeg.exe on PATH.
  3. Stages build\windows-<arch>\stage:
       tape-decode-gui.exe, ffmpeg.exe (next to it: the app looks for "<app dir>\ffmpeg.exe"),
       onnxruntime.dll (NN Transform 3D chroma decoder; when the build has it, the build put it
       next to the .exe) with its licence and notices in licenses\onnxruntime,
       windeployqt's Qt DLLs and plugins, and every MSYS2 runtime DLL they import (a dependency
       walk with objdump over all .exe and .dll files, repeated until nothing new turns up).
  4. Runs makensis on packaging\windows\TapeDecodeGui.nsi (Start menu entry, optional desktop
     shortcut, optional .tdproj file association, uninstaller).

  Requires, besides what build.ps1 needs: NSIS 3.x (MSYS2's mingw-w64-ucrt-x86_64-nsis, see
  install-deps.ps1, or the official installer).

.PARAMETER Config       Release (default) or Debug; passed to build.ps1.
.PARAMETER PortableOnly  Produce the portable ZIP without requiring NSIS.
.PARAMETER SkipBuild    Don't run build.ps1; package the existing build.
.PARAMETER SkipTests    Passed to build.ps1.
.PARAMETER BuildFfmpeg  Build the static ffmpeg first and use only that one (CI).
.PARAMETER Ffmpeg       ffmpeg.exe to bundle.
.PARAMETER Msys2        MSYS2 root (default C:\msys64).
.PARAMETER Makensis     Path of makensis.exe (default: search PATH, NSIS and MSYS2 locations).
.PARAMETER Arch         x64 or arm64 (default: this machine's); passed to build.ps1.
.PARAMETER BuildDir     CMake build directory (default build\windows-<arch>\cmake).
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')] [string]$Config = 'Release',
    [switch]$PortableOnly,
    [switch]$SkipBuild,
    [switch]$SkipTests,
    [switch]$BuildFfmpeg,
    [string]$Ffmpeg,
    [string]$Msys2 = 'C:\msys64',
    [string]$Makensis,
    [ValidateSet('x64', 'arm64')] [string]$Arch = $(if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }),
    [string]$BuildDir
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if ($Arch -eq 'arm64') {
    $platform = 'windows-arm64'; $msysEnv = 'clangarm64'; $msystem = 'CLANGARM64'
} else {
    $platform = 'windows-x86_64'; $msysEnv = 'ucrt64'; $msystem = 'UCRT64'
}
$build = Join-Path $root "build\$platform"
if (-not $BuildDir) { $BuildDir = Join-Path $build 'cmake' }
$stage = Join-Path $build 'stage'
$outDir = Join-Path $build 'installer'
$envBin = Join-Path $Msys2 "$msysEnv\bin"
$ffPrefix = Join-Path $root "build\ffmpeg-$platform"
$src = Join-Path $root 'packaging\windows'

function Step($msg) { Write-Host "`n== $msg" -ForegroundColor Cyan }
function Run {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}
function Get-Sha256Lower($file) { (Get-FileHash $file -Algorithm SHA256).Hash.ToLower() }

# --- version ---------------------------------------------------------------------
$version = [string](Get-Content (Join-Path $root 'VERSION') -Raw | ConvertFrom-Json).version
if ($version -notmatch '^\d+(\.\d+){0,3}$') { throw "VERSION's ""version"" must look like 1.2 or 1.2.3 (got '$version')" }
# four-part for the file version resource
$versionNum = (@($version.Split('.')) + @('0', '0', '0'))[0..3] -join '.'
$exeName = "tape-decode-gui-$version-$platform-setup.exe"
Write-Host "Jonas's Tape-decode GUI $version ($platform)"

# --- makensis (optional) ---------------------------------------------------------
if (-not $PortableOnly) {
$nsis = $null
if ($Makensis) {
    $nsis = $Makensis
} else {
    $cands = @()
    $cmd = Get-Command makensis.exe -ErrorAction SilentlyContinue
    if ($cmd) { $cands += $cmd.Source }
    $cands += (Join-Path ${env:ProgramFiles(x86)} 'NSIS\makensis.exe')
    $cands += (Join-Path $env:ProgramFiles 'NSIS\makensis.exe')
    $cands += (Join-Path $Msys2 'ucrt64\bin\makensis.exe')
    $cands += (Join-Path $Msys2 'clangarm64\bin\makensis.exe')
    $nsis = $cands | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
}
if (-not $nsis -or -not (Test-Path $nsis)) {
    throw @"
makensis.exe (NSIS 3.x) not found. Install it with one of:
  * the official installer from https://nsis.sourceforge.io/Download (default path
    C:\Program Files (x86)\NSIS is searched), or
  * MSYS2:  pacman -S mingw-w64-ucrt-x86_64-nsis   (found in $Msys2\ucrt64\bin)
or pass -Makensis <path>.
"@
}
$nsisVer = (& $nsis /VERSION) -join ''
Write-Host "makensis: $nsis ($nsisVer)"
if ($nsisVer -match 'v(\d+)\.' -and [int]$Matches[1] -lt 3) { throw "NSIS 3.x is required (found $nsisVer)" }
}

# --- 1. application build ----------------------------------------------------------
if (-not $SkipBuild) {
    Step 'Building the application (scripts\build.ps1)'
    $a = @{ Config = $Config; Msys2 = $Msys2; Arch = $Arch; BuildDir = $BuildDir }
    if ($SkipTests) { $a.SkipTests = $true }
    & (Join-Path $PSScriptRoot 'build.ps1') @a
    if (-not $?) { throw 'build.ps1 failed' }
}
$appExe = Get-ChildItem $BuildDir -Recurse -Filter 'tape-decode-gui.exe' -File | Select-Object -First 1
if (-not $appExe) { throw "tape-decode-gui.exe not found under $BuildDir (run without -SkipBuild)" }

# --- 2. ffmpeg -----------------------------------------------------------------------
$sh = Join-Path $Msys2 'usr\bin\bash.exe'
$ffScript = Join-Path $root 'scripts\build-ffmpeg.sh'
if ($BuildFfmpeg -and -not $Ffmpeg) {
    Step 'ffmpeg (scripts/build-ffmpeg.sh)'
    $env:MSYSTEM = $msystem
    $env:CHERE_INVOKING = '1'
    Push-Location $root
    try { Run $sh @('-lc', 'scripts/build-ffmpeg.sh') } finally { Pop-Location }
}
$ffBuilt = Join-Path $ffPrefix 'bin\ffmpeg.exe'
$ffStamp = Join-Path $ffPrefix 'build-script.sha256'
$ffCurrent = (Test-Path $ffBuilt) -and (Test-Path $ffStamp) -and ((Get-Content $ffStamp -Raw).Trim() -eq (Get-Sha256Lower $ffScript))
if ($Ffmpeg) {
    if (-not (Test-Path $Ffmpeg)) { throw "-Ffmpeg $Ffmpeg not found" }
    $ffmpegExe = (Resolve-Path $Ffmpeg).Path; $ffKind = 'explicit'
} elseif ($ffCurrent) {
    $ffmpegExe = $ffBuilt; $ffKind = 'built'
} elseif ($BuildFfmpeg) {
    throw "no current static ffmpeg in $ffPrefix after scripts/build-ffmpeg.sh"
} else {
    $c = Get-Command ffmpeg.exe -ErrorAction SilentlyContinue
    if (-not $c) { $c = Get-Command (Join-Path $envBin 'ffmpeg.exe') -ErrorAction SilentlyContinue }
    if (-not $c) { throw 'no ffmpeg.exe: use -BuildFfmpeg, or -Ffmpeg <path>' }
    $ffmpegExe = $c.Source; $ffKind = 'system'
    Write-Warning "no static ffmpeg built (scripts/build-ffmpeg.sh); bundling $ffmpegExe from PATH together with the DLLs it imports"
}
Write-Host "ffmpeg: $ffmpegExe ($ffKind)"

# --- 3. stage ---------------------------------------------------------------------------
Step 'Staging'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item $appExe.FullName $stage
Copy-Item $ffmpegExe (Join-Path $stage 'ffmpeg.exe')

# ONNX Runtime (Microsoft's prebuilt DLL, cmake/OnnxRuntime.cmake): next to the .exe, where it is
# found before the older onnxruntime.dll that Windows 11 has in System32.
$ortDll = Join-Path $appExe.DirectoryName 'onnxruntime.dll'
if (Test-Path $ortDll) {
    Copy-Item $ortDll $stage
    $ortDoc = Join-Path $BuildDir 'third-party\onnxruntime'
    if (-not (Test-Path (Join-Path $ortDoc 'LICENSE'))) { throw "$ortDoc\LICENSE is missing (reconfigure the build)" }
    $ortLic = Join-Path $stage 'licenses\onnxruntime'
    New-Item -ItemType Directory -Force $ortLic | Out-Null
    Copy-Item (Join-Path $ortDoc 'LICENSE') (Join-Path $ortLic 'LICENSE.txt')
    Copy-Item (Join-Path $ortDoc 'ThirdPartyNotices.txt') $ortLic
    Write-Host "ONNX Runtime: $ortDll"
    # It is built with MSVC and imports the Visual C++ runtime, which a clean Windows may lack:
    # deploy it app-locally (redistributable files of Visual Studio's VC\Redist\MSVC\<ver>\<arch>\
    # Microsoft.VC14x.CRT folder; fall back to this machine's System32 copies).
    $crtNames = @('msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll')
    if ($Arch -eq 'x64') { $crtNames += 'vcruntime140_1.dll' }
    $crtDirs = @()
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        foreach ($vs in @(& $vswhere -all -products * -property installationPath)) {
            $redist = Join-Path $vs 'VC\Redist\MSVC'
            if (Test-Path $redist) {
                $crtDirs += Get-ChildItem $redist -Directory | Sort-Object Name -Descending |
                    ForEach-Object { Get-ChildItem (Join-Path $_.FullName $Arch) -Directory -Filter 'Microsoft.VC14*.CRT' -ErrorAction SilentlyContinue } |
                    ForEach-Object { $_.FullName }
            }
        }
    }
    $crtDirs += (Join-Path $env:SystemRoot 'System32')
    foreach ($dll in $crtNames) {
        $from = $crtDirs | ForEach-Object { Join-Path $_ $dll } | Where-Object { Test-Path $_ } | Select-Object -First 1
        if (-not $from) { throw "$dll (Visual C++ runtime, needed by onnxruntime.dll) not found; install the Visual Studio C++ build tools or the VC++ redistributable" }
        Copy-Item $from $stage
        Write-Host "  $dll <- $from"
    }
} else {
    Write-Host '(built without ONNX Runtime: no NN Transform 3D chroma decoder)'
}

$deployqt = @('windeployqt6.exe', 'windeployqt-qt6.exe', 'windeployqt.exe') |
    ForEach-Object { Join-Path $envBin $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $deployqt) { throw "windeployqt not found in $envBin (pacman -S qt6-tools of the MSYS2 environment)" }
$env:PATH = "$envBin;$env:PATH"
$deployMode = if ($Config -eq 'Debug') { '--debug' } else { '--release' }
Run $deployqt @($deployMode, '--no-translations', '--dir', $stage, (Join-Path $stage 'tape-decode-gui.exe'))

# windeployqt normally ships qwindows only. The portable smoke test uses
# offscreen on the headless runner; deploy it before walking DLL imports.
$offscreen = Join-Path $envBin '..\share\qt6\plugins\platforms\qoffscreen.dll'
if (-not (Test-Path -LiteralPath $offscreen -PathType Leaf)) {
    throw "Qt offscreen platform plugin not found: $offscreen"
}
Copy-Item -LiteralPath $offscreen -Destination (Join-Path $stage 'platforms\qoffscreen.dll') -Force
Write-Host "Deployed Qt offscreen platform plugin: $offscreen"

# MSYS2 runtime DLLs: every DLL imported by something in the stage that is not in the stage
# yet but is in the toolchain's bin folder (Windows' own DLLs are not, and are left alone).
$objdump = @('objdump.exe', 'llvm-objdump.exe') | ForEach-Object { Join-Path $envBin $_ } |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $objdump) { throw "objdump.exe / llvm-objdump.exe not found in $envBin" }
function Get-DllImports($file) {
    & $objdump -p $file 2>$null | ForEach-Object { if ($_ -match 'DLL Name:\s*(\S+)') { $Matches[1] } }
}
$have = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
Get-ChildItem $stage -Recurse -Filter *.dll | ForEach-Object { [void]$have.Add($_.Name) }
$queue = New-Object 'System.Collections.Generic.Queue[string]'
Get-ChildItem $stage -Recurse -File | Where-Object { $_.Extension -in '.exe', '.dll' } | ForEach-Object { $queue.Enqueue($_.FullName) }
$copied = 0
while ($queue.Count -gt 0) {
    $f = $queue.Dequeue()
    foreach ($dll in (Get-DllImports $f)) {
        if ($have.Contains($dll)) { continue }
        $path = Join-Path $envBin $dll
        if (Test-Path $path) {
            Copy-Item $path $stage
            [void]$have.Add($dll)
            $queue.Enqueue((Join-Path $stage $dll))
            $copied++
        }
    }
}
Write-Host "copied $copied MSYS2 runtime DLLs"
# the plugins that load at run time: Qt SQLite driver and a platform plugin must be there
foreach ($need in 'platforms\qwindows.dll', 'platforms\qoffscreen.dll', 'sqldrivers\qsqlite.dll') {
    if (-not (Test-Path (Join-Path $stage $need))) { throw "$need missing from the stage (windeployqt did not deploy it)" }
}

# --- 4. portable ZIP -----------------------------------------------------------------------
Step 'Building the portable ZIP'
New-Item -ItemType Directory -Force $outDir | Out-Null
$zip = Join-Path $outDir "tape-decode-gui-$version-$platform-portable.zip"
$marker = Join-Path $stage 'portable.mode'
$portableLicense = Join-Path $stage 'LICENSE.txt'
$portableReadme = Join-Path $stage 'README-portable.txt'
$licSrc = Join-Path $root 'LICENSE'
if (-not (Test-Path $licSrc)) { throw "Missing application license: $licSrc" }
try {
    Set-Content -LiteralPath $marker -Value 'Portable mode' -Encoding ascii
    Copy-Item $licSrc $portableLicense
    Set-Content -LiteralPath $portableReadme -Encoding utf8 -Value @'
Extract the entire archive into a writable folder and run tape-decode-gui.exe.
Keep all DLLs and plugin folders alongside the executable.
Settings and the default job queue are stored in config; saved presets in profiles.
Temporary frame caches still use the system temporary directory unless configured.
Do not run the executable directly from the ZIP. Keep portable.mode next to it.
Automatic upstream update checks are disabled in portable mode.
'@
    if (Test-Path $zip) { Remove-Item -LiteralPath $zip -Force }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)
} finally {
    Remove-Item -LiteralPath $marker, $portableLicense, $portableReadme -Force -ErrorAction SilentlyContinue
}
Write-Host "Portable ZIP: $zip"
Write-Host "sha256: $(Get-Sha256Lower $zip)"

# Smoke test the actual archive, with no build-tool directories on PATH.
# Require a positive completion signal from the GUI, not merely a live process.
$smoke = Join-Path ([IO.Path]::GetTempPath()) ("tdgui-portable-" + [guid]::NewGuid().ToString('N'))
$oldPath = $env:PATH
$oldQtPlatform = $env:QT_QPA_PLATFORM
$oldQtDebug = $env:QT_DEBUG_PLUGINS
$oldQtStderr = $env:QT_FORCE_STDERR_LOGGING
$stdout = Join-Path $smoke 'smoke-stdout.log'
$stderr = Join-Path $smoke 'smoke-stderr.log'
$proc = $null
try {
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $smoke)
    foreach ($required in 'portable.mode', 'tape-decode-gui.exe', 'ffmpeg.exe', 'platforms\qwindows.dll', 'platforms\qoffscreen.dll', 'sqldrivers\qsqlite.dll') {
        if (-not (Test-Path -LiteralPath (Join-Path $smoke $required) -PathType Leaf)) {
            throw "Portable ZIP is missing $required"
        }
    }
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    Run (Join-Path $smoke 'ffmpeg.exe') @('-version')
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_DEBUG_PLUGINS = '1'
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $proc = Start-Process -FilePath (Join-Path $smoke 'tape-decode-gui.exe') -ArgumentList '--portable-smoke-test' -WorkingDirectory $smoke -RedirectStandardOutput $stdout -RedirectStandardError $stderr -PassThru
    if (-not $proc.WaitForExit(60000)) {
        throw 'Portable GUI did not complete its startup self-test within 60 seconds'
    }
    if ($proc.ExitCode -ne 0) {
        throw "Portable GUI startup self-test failed (exit code $($proc.ExitCode))"
    }
    foreach ($folder in 'config', 'profiles') {
        if (-not (Test-Path -LiteralPath (Join-Path $smoke $folder) -PathType Container)) { throw "Portable GUI did not create $folder" }
    }
    $ini = Join-Path $smoke 'config\tape-decode-gui\tape-decode-gui.ini'
    if (-not (Test-Path -LiteralPath $ini -PathType Leaf)) { throw "Portable settings file missing: $ini" }
    if (-not (Select-String -LiteralPath $ini -Pattern '^smokeTest=true$' -Quiet)) { throw 'Portable startup settings write was not verified' }
    Write-Host 'Portable startup smoke test passed (GUI event loop, local INI and profile directory)'
} finally {
    if ($proc) {
        if (-not $proc.HasExited) { $proc.Kill(); $proc.WaitForExit() }
        $proc.Dispose()
    }
    foreach ($log in $stdout, $stderr) {
        if (Test-Path -LiteralPath $log) {
            Write-Host "`n== $(Split-Path -Leaf $log)"
            Get-Content -LiteralPath $log
        }
    }
    $env:PATH = $oldPath
    $env:QT_QPA_PLATFORM = $oldQtPlatform
    $env:QT_DEBUG_PLUGINS = $oldQtDebug
    $env:QT_FORCE_STDERR_LOGGING = $oldQtStderr
    if (Test-Path -LiteralPath $smoke) { Remove-Item -LiteralPath $smoke -Recurse -Force }
}
if ($PortableOnly) { return }

# --- 5. installer -------------------------------------------------------------------------
Step 'Building the installer'
New-Item -ItemType Directory -Force $outDir | Out-Null
$out = Join-Path $outDir $exeName
if (Test-Path $out) { Remove-Item -Force $out }

# the licence page wants CRLF line endings
$licSrc = @((Join-Path $root 'LICENSE'), (Join-Path $root 'third_party\tape-decode-rs\COPYING')) | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $licSrc) { throw 'no LICENSE file in the repository root (the GPL-3.0 text is needed for the installer)' }
$lic = Join-Path $outDir 'LICENSE.txt'
$licText = [IO.File]::ReadAllText($licSrc) -replace "`r?`n", "`r`n"
[IO.File]::WriteAllText($lic, $licText, (New-Object Text.UTF8Encoding($false)))

# the installer's icon (the .exe has the same one built in: src/CMakeLists.txt)
$ico = Join-Path $root 'resources\icons\tape-decode-gui.ico'

# The uninstaller removes exactly the files the installer puts down (NSIS "File /r" has no list of
# its own), so a folder the user chose and filled with other files keeps everything else.
$ulist = Join-Path $outDir 'uninstall-files.nsh'
$ufiles = New-Object Collections.Generic.List[string]
$udirs = New-Object Collections.Generic.HashSet[string]
$stageFull = (Resolve-Path $stage).Path.TrimEnd('\')
foreach ($f in Get-ChildItem $stage -Recurse -File) { $ufiles.Add($f.FullName.Substring($stageFull.Length + 1)) }
$ufiles.Add('uninstall.exe')
foreach ($rel in $ufiles) {
    if ($rel -match '["\r\n]') { throw "cannot list $rel in the uninstaller" }
    $d = Split-Path $rel -Parent
    while ($d) { [void]$udirs.Add($d); $d = Split-Path $d -Parent }
}
$lines = New-Object Collections.Generic.List[string]
foreach ($rel in $ufiles) { $lines.Add('  Delete "$INSTDIR\' + $rel.Replace('$', '$$') + '"') }
# deepest first; RMDir without /r leaves a folder that still holds something else
foreach ($d in ($udirs | Sort-Object { $_.Length } -Descending)) { $lines.Add('  RMDir "$INSTDIR\' + $d.Replace('$', '$$') + '"') }
[IO.File]::WriteAllLines($ulist, $lines, (New-Object Text.UTF8Encoding($false)))

$nsisArgs = @(
    '/V2',
    "/DVERSION=$version",
    "/DVERSION_NUM=$versionNum",
    "/DARCH=$Arch",
    "/DSTAGE=$stage",
    "/DLICENSE_FILE=$lic",
    "/DOUTFILE=$out",
    "/DUNINSTALL_LIST=$ulist"
)
$nsisArgs += "/DICON_FILE=$ico"
$nsisArgs += (Join-Path $src 'TapeDecodeGui.nsi')
Run $nsis $nsisArgs

if (-not (Test-Path $out)) { throw "installer not produced: $out" }
$hash = Get-Sha256Lower $out
$mb = [math]::Round((Get-Item $out).Length / 1MB, 1)
Write-Host "`nDone: $out ($mb MB)" -ForegroundColor Green
Write-Host "sha256: $hash"
