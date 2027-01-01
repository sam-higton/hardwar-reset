# Builds Hardwar Reset with the Visual Studio Build Tools, CMake and Ninja: the runtime and the
# launcher as 32-bit programs (Hardwar is one), the render helper as a 64-bit one.
#   build.ps1                 build into .\build and collect the files in .\dist
#   build.ps1 -Install        also copy the files into the game folder
#   build.ps1 -Uninstall      remove our files from the game folder
#   build.ps1 -Clean          delete .\build and .\dist first
#   build.ps1 -Test           build into .\local\build and collect in .\local\dist instead: a build of
#                             its own for test runs (tools\run-game.ps1 -Runtime, tools\launcher-test.ps1
#                             -Exe), which works while a launcher from .\build or .\dist is open.
#                             With -Install it is that build that goes into the game folder.
#   build.ps1 -RequireVulkan  stop when the render helper's Vulkan renderer cannot be built (no shader
#                             compiler in .\local\tools\dxc, see README), where the build otherwise goes
#                             on without it. Releases are built this way.
# Install and uninstall only ever touch files that carry our own version resource
# (ProductName "Hardwar Reset", or "Hardwar Runtime" as it was called before); a file of the same
# name from anywhere else stops the install. Files from before the rename are carried over.
param(
    [switch]$Install,
    [switch]$Uninstall,
    [switch]$Clean,
    [switch]$Test,
    [switch]$RequireVulkan,
    [string]$Config = 'Release',
    [string]$GameDir = 'C:\Program Files (x86)\Steam\steamapps\common\Hardwar'
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$work = if ($Test) { Join-Path $root 'local' } else { $root }   # where build and dist go
$ours = 'dinput8.dll', 'dplayx.dll', 'HardwarReset.exe', 'HardwarResetRender.exe'   # binaries we own in the game folder
$oursData = 'hardwar-reset.ini', 'hardwar-reset.log', 'hardwar-reset-render.log', 'hardwar-reset-trace.txt'   # created by us, removed on uninstall
$oldBinaries = 'HardwarLauncher.exe'                            # names from before the rename to Hardwar Reset
$oldData = 'hardwar-rt.ini', 'hardwar-rt.log', 'hardwar-rt-trace.txt'

function Test-Ours([string]$path) {
    (Get-Item -LiteralPath $path).VersionInfo.ProductName -in 'Hardwar Reset', 'Hardwar Runtime'
}

# Removes one of our programs; says so plainly when it is still running.
function Remove-Ours([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return }
    if (-not (Test-Ours $path)) { "left alone (not a Hardwar Reset file): $path"; return }
    try { Remove-Item -LiteralPath $path -Force; "removed $path" }
    catch { throw "$path is in use. Close it and run this again." }
}

if ($Uninstall) {
    foreach ($f in $ours + $oldBinaries) { Remove-Ours (Join-Path $GameDir $f) }
    foreach ($f in $oursData + $oldData) {
        $p = Join-Path $GameDir $f
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force; "removed $p" }
    }
    # the launcher's own note of where the game is
    if (Test-Path 'HKCU:\Software\Hardwar Reset') { Remove-Item 'HKCU:\Software\Hardwar Reset' -Recurse -Force; 'removed the registry key HKCU\Software\Hardwar Reset' }
    return
}

# --- locate the toolchain -------------------------------------------------------------
$vs = $null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (-not $vs) { $vs = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools" }
$cmakeDir = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$startEnv = @{}
Get-ChildItem env: | ForEach-Object { $startEnv[$_.Name] = $_.Value }

# Puts the compiler environment of one of Visual Studio's vcvars files in place of whatever
# environment an earlier call set up.
function Use-Compiler([string]$bat) {
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\$bat"
    if (-not (Test-Path $vcvars)) { throw "$bat not found under $vs" }
    foreach ($v in @(Get-ChildItem env:)) { if (-not $startEnv.ContainsKey($v.Name)) { Remove-Item "env:$($v.Name)" } }
    foreach ($k in $startEnv.Keys) { Set-Item -Path "env:$k" -Value $startEnv[$k] }
    cmd /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
    }
    foreach ($d in "$cmakeDir\CMake\bin", "$cmakeDir\Ninja") { if (Test-Path $d) { $env:PATH = "$d;$env:PATH" } }
}

# Configures (once, and again whenever settings of its own are given) and builds one of the two
# builds in its own folder.
function Build-Tree([string]$bat, [string]$dir, [string[]]$settings = @()) {
    Use-Compiler $bat
    if ($settings -or -not (Test-Path (Join-Path $dir 'build.ninja'))) {
        & cmake -S $root -B $dir -G Ninja "-DCMAKE_BUILD_TYPE=$Config" @settings | Out-Host
        if ($LASTEXITCODE) { throw 'cmake configure failed' }
    }
    & cmake --build $dir | Out-Host
    if ($LASTEXITCODE) { throw 'build failed' }
}

if ($Clean) { foreach ($d in 'build', 'dist') { $p = Join-Path $work $d; if (Test-Path $p) { Remove-Item $p -Recurse -Force } } }

# --- generated sources ----------------------------------------------------------------
$inc = Join-Path $root 'src\runtime\trace\iface_names.inc'
if (-not (Test-Path $inc)) { & (Join-Path $root 'tools\gen-iface-names.ps1') | Out-Host }

# --- configure and build --------------------------------------------------------------
$build = Join-Path $work 'build'          # 32-bit: runtime and launcher
$build64 = Join-Path $build 'x64'         # 64-bit: render helper
Build-Tree 'vcvarsamd64_x86.bat' $build
Build-Tree 'vcvars64.bat' $build64 $(if ($RequireVulkan) { '-DHWRT_REQUIRE_VULKAN=ON' })
# The launcher looks for the render helper beside itself, so one started from the build folder
# gets a copy there too.
$helper = Join-Path $build64 'HardwarResetRender.exe'
if (Test-Path $helper) { Copy-Item $helper $build -Force }

# --- collect ----------------------------------------------------------------------------
$dist = Join-Path $work 'dist'
New-Item -ItemType Directory -Force $dist | Out-Null
foreach ($f in $ours) {
    foreach ($from in $build, $build64) {
        $src = Join-Path $from $f
        if (Test-Path $src) { Copy-Item $src $dist -Force }
    }
}
"$(if ($Test) { 'local\dist' } else { 'dist' }): " + ((Get-ChildItem $dist | ForEach-Object { '{0} ({1:N0} bytes)' -f $_.Name, $_.Length }) -join ', ')

if ($Install) {
    if (-not (Test-Path -LiteralPath (Join-Path $GameDir 'HardwarW.exe'))) { throw "HardwarW.exe not found in $GameDir" }
    # refuse before copying anything if a same-named file in the game folder is not ours
    foreach ($f in $ours) {
        $dst = Join-Path $GameDir $f
        if ((Test-Path (Join-Path $dist $f)) -and (Test-Path -LiteralPath $dst) -and -not (Test-Ours $dst)) {
            throw "$dst exists and is not a Hardwar Reset file. Nothing was installed; move that file away first if you want to go on."
        }
    }
    foreach ($f in $ours) {
        $src = Join-Path $dist $f
        if (-not (Test-Path $src)) { continue }
        try { Copy-Item $src (Join-Path $GameDir $f) -Force; "installed $f" }
        catch { throw "$f in the game folder is in use. Close the game and Hardwar Reset, then run this again." }
    }
    # settings: keep what is there; carry the file over from before the rename; otherwise the defaults
    $ini = Join-Path $GameDir 'hardwar-reset.ini'
    $oldIni = Join-Path $GameDir 'hardwar-rt.ini'
    if (-not (Test-Path -LiteralPath $ini)) {
        if (Test-Path -LiteralPath $oldIni) { Move-Item -LiteralPath $oldIni $ini; 'carried hardwar-rt.ini over as hardwar-reset.ini' }
        else { Copy-Item (Join-Path $root 'config\hardwar-reset.default.ini') $ini; 'installed hardwar-reset.ini (defaults)' }
    }
    foreach ($f in $oldBinaries) { Remove-Ours (Join-Path $GameDir $f) }
    foreach ($f in $oldData) {
        $p = Join-Path $GameDir $f
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force; "removed $p" }
    }
}
