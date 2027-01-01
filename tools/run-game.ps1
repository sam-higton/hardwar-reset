# Test runner: starts the game with test settings, waits for it to end (or stops it after a
# timeout), and prints the end of the log. Captures go to .\local\shots.
#
# A run stays out of the player's way and out of the player's things:
#   - It is started on a desktop of its own that is never shown (-Hidden), so no window comes up
#     on the screen and the run takes no keys, clicks or focus. Pictures of it come from the
#     runtime's own captures, not from the screen.
#   - It is silent (-Mute).
#   - Its settings go to .\local\test\hardwar-reset.ini (the runtime is pointed at it through the
#     environment, and writes its log beside it). The game's own settings, which it keeps in the
#     registry, are given to it from that file's [testreg] section by the runtime; the registry
#     is not written, by this script or by the game.
#   - The game is started from .\local\testgame: a copy of its program files with the runtime
#     from .\dist beside them, and the game folder as the working folder so that it finds its
#     data. Nothing in the game folder is replaced, so a run works while the game or the launcher
#     is open there, and a build can be tested before it is installed.
param(
    [string]$GameArgs = '',
    [string]$New = '',                    # start a new world saved under this path
    [string]$Load = '',                   # continue this saved world
    [string]$Script = '',                 # path of an input script (see src/runtime/input/script.cpp)
    [string]$Renderer = 'd3d11',
    [int]$Trace = 0,
    [int]$Log = 2,
    [int]$TimeoutSec = 60,
    [int]$Tail = 40,
    [string[]]$Extra = @(),               # extra ini lines as "section.key=value"
    [string]$Res = '',                    # game resolution for this run as WxH
    [int]$Windowed = -1,                  # the game's own Windowed setting for this run (0 or 1)
    [int]$SkipVideo = 1,                  # skip the intro videos for this run
    [int]$Mute = 1,                       # run silent: the game's sound settings off and its sound system not started (0 = as the player has them)
    [int]$Hidden = 1,                     # on a desktop of its own that is never shown (0 = on the desktop in front of you)
    [string]$Runtime = '',                # folder with the dinput8.dll and dplayx.dll to test (default: .\dist)
    [string]$GameDir = 'C:\Program Files (x86)\Steam\steamapps\common\Hardwar'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$shots = Join-Path $root 'local\shots'
$test = Join-Path $root 'local\test'
New-Item -ItemType Directory -Force $shots, $test | Out-Null

$sections = [ordered]@{
    runtime = [ordered]@{ renderer = $Renderer; log = $Log }
    display = [ordered]@{ dpi_aware = 1 }
    debug   = [ordered]@{ trace = $Trace; trace_frames = 2; script = $Script; capture_dir = $shots; capture_max = 1600; mute = [int]($Mute -ge 1) }
}
foreach ($e in ($Extra | ForEach-Object { $_ -split "," })) {   # several settings may come as one comma-separated argument
    if ($e -match '^([\w.]+)\.(\w+)=(.*)$') {
        if (-not $sections.Contains($matches[1])) { $sections[$matches[1]] = [ordered]@{} }
        $sections[$matches[1]][$matches[2]] = $matches[3]
    }
}
# the game's own settings for this run, in place of the registry's (see dllmain.cpp)
$testreg = [ordered]@{ enabled = 1 }
if ($Res -match '^(\d+)x(\d+)$') { $testreg.ResolutionX = [int]$matches[1]; $testreg.ResolutionY = [int]$matches[2] }
if ($Windowed -ge 0) { $testreg.Windowed = $Windowed }
if ($SkipVideo -ge 0) { $testreg.SkipAllVideo = $SkipVideo }
if ($Mute -ge 1) { foreach ($n in 'SoundEnabled', 'Music', 'HangarSounds', 'SoundCompVoice') { $testreg[$n] = 0 } }
if ($sections.Contains('testreg')) { foreach ($k in $sections.testreg.Keys) { $testreg[$k] = $sections.testreg[$k] } }   # -Extra may set the game's own options too ("testreg.Clouds=0")
$sections.testreg = $testreg

$ini = New-Object System.Text.StringBuilder
foreach ($s in $sections.Keys) {
    [void]$ini.AppendLine("[$s]")
    foreach ($k in $sections[$s].Keys) { [void]$ini.AppendLine("$k=$($sections[$s][$k])") }
    [void]$ini.AppendLine('')
}
$iniPath = Join-Path $test 'hardwar-reset.ini'
$logPath = Join-Path $test 'hardwar-reset.log'
[IO.File]::WriteAllText($iniPath, $ini.ToString(), [Text.Encoding]::Unicode)
if (Test-Path -LiteralPath $logPath) { Remove-Item -LiteralPath $logPath -Force }

# The folder the game is started from: the game's program and the DLLs beside it, as they are in
# the game folder, with the runtime under test in place of the installed one.
$run = Join-Path $root 'local\testgame'
New-Item -ItemType Directory -Force $run | Out-Null
if (-not $Runtime) { $Runtime = Join-Path $root 'dist' }
$ours = 'dinput8.dll', 'dplayx.dll', 'HardwarResetRender.exe'
foreach ($src in (Get-ChildItem -LiteralPath $GameDir -File | Where-Object { ($_.Extension -ieq '.dll' -or $_.Name -ieq 'HardwarW.exe' -or $_.Name -ieq 'dxwrapper.ini') -and $ours -notcontains $_.Name })) {
    $dst = Join-Path $run $src.Name
    $have = Get-Item -LiteralPath $dst -ErrorAction SilentlyContinue
    if (-not $have -or $have.Length -ne $src.Length -or $have.LastWriteTimeUtc -ne $src.LastWriteTimeUtc) { Copy-Item -LiteralPath $src.FullName $dst -Force }
}
foreach ($f in $ours) {
    $from = Join-Path $Runtime $f
    if (Test-Path -LiteralPath $from) { Copy-Item -LiteralPath $from (Join-Path $run $f) -Force }
    elseif ($f -like '*.dll') { throw "$f is not in $Runtime" }
    elseif (Test-Path -LiteralPath (Join-Path $run $f)) { Remove-Item -LiteralPath (Join-Path $run $f) -Force }   # not one from an earlier build
}

Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class HwRun {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct STARTUPINFO {
    public int cb; public string lpReserved; public string lpDesktop; public string lpTitle;
    public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError; }
  [StructLayout(LayoutKind.Sequential)] public struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern IntPtr CreateDesktopW(string name, IntPtr device, IntPtr devmode, int flags, uint access, IntPtr sa);
  [DllImport("user32.dll")] public static extern bool CloseDesktop(IntPtr h);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern bool CreateProcessW(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string cwd, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
  [DllImport("kernel32.dll")] public static extern uint WaitForSingleObject(IntPtr h, uint ms);
  [DllImport("kernel32.dll")] public static extern bool GetExitCodeProcess(IntPtr h, out uint code);
  [DllImport("kernel32.dll")] public static extern bool TerminateProcess(IntPtr h, uint code);
  [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
}
'@

$desk = [IntPtr]::Zero
$pi = New-Object HwRun+PROCESS_INFORMATION
try {
    $env:HARDWAR_RESET_TEST_INI = $iniPath
    $exe = Join-Path $run 'HardwarW.exe'
    if ($New) { $GameArgs = "/t:new `"$New`"" } elseif ($Load) { $GameArgs = "/t:load `"$Load`"" }
    $cmd = New-Object System.Text.StringBuilder ("`"$exe`" $GameArgs".TrimEnd())
    $si = New-Object HwRun+STARTUPINFO
    $si.cb = [Runtime.InteropServices.Marshal]::SizeOf($si)
    if ($Hidden -ge 1) {
        # A desktop is a separate set of windows with its own focus; only one is shown and gets the
        # keyboard and mouse. This one is never switched to, so nothing of the run is seen or felt.
        $desk = [HwRun]::CreateDesktopW('HardwarResetTest', [IntPtr]::Zero, [IntPtr]::Zero, 0, 0x10000000, [IntPtr]::Zero)
        if ($desk -eq [IntPtr]::Zero) { throw "cannot create the test desktop (error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))" }
        $si.lpDesktop = 'WinSta0\HardwarResetTest'
    }
    if (-not [HwRun]::CreateProcessW($exe, $cmd, [IntPtr]::Zero, [IntPtr]::Zero, $false, 0, [IntPtr]::Zero, $GameDir, [ref]$si, [ref]$pi)) {
        throw "cannot start $exe (error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
    }
    "started HardwarW.exe pid $($pi.dwProcessId)$(if ($Hidden -ge 1) { ' on the hidden test desktop' })"
    if ([HwRun]::WaitForSingleObject($pi.hProcess, [uint32]($TimeoutSec * 1000)) -ne 0) {
        "timeout after $TimeoutSec s: stopping pid $($pi.dwProcessId)"
        [void][HwRun]::TerminateProcess($pi.hProcess, 1)   # the process this script started, by its own handle
        [void][HwRun]::WaitForSingleObject($pi.hProcess, 5000)
    } else {
        $code = [uint32]0
        [void][HwRun]::GetExitCodeProcess($pi.hProcess, [ref]$code)
        "exited with code $code"
    }
} finally {
    $env:HARDWAR_RESET_TEST_INI = $null
    if ($pi.hThread -ne [IntPtr]::Zero) { [void][HwRun]::CloseHandle($pi.hThread) }
    if ($pi.hProcess -ne [IntPtr]::Zero) { [void][HwRun]::CloseHandle($pi.hProcess) }
    if ($desk -ne [IntPtr]::Zero) { [void][HwRun]::CloseDesktop($desk) }
}
Start-Sleep -Milliseconds 300
if (Test-Path -LiteralPath $logPath) {
    "--- log (last $Tail lines of $((Get-Content -LiteralPath $logPath).Count)) ---"
    Get-Content -LiteralPath $logPath -Tail $Tail
} else { '--- no log written ---' }
