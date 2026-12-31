# Drives the launcher's real window with posted keys and clicks and saves a picture of it.
#   -Keys  TAB,DOWN,RIGHT     keys in order (UP DOWN LEFT RIGHT ENTER ESC TAB F5 SPACE, or one character to type)
#   -Click 100,236            a left click at this point (in the launcher's own 1060 x 704 units)
#   -Shot  out.png            picture of the window after the input
#   -WaitGame 90              after the input, wait up to this many seconds for the game to start and end
#   -Keep                     leave the launcher open (default: close it)
#   -TestIni file.ini         the launcher, and a game it starts, use this settings file instead of the
#                             player's own (tools/run-game.ps1 does the same)
# The game's registry settings that the launcher writes (resolution, windowed, skip videos) are saved
# first and put back at the end.
param([string]$Exe = (Join-Path $PSScriptRoot '..\dist\HardwarReset.exe'), [string[]]$Keys = @(), [string]$Click = '', [string]$Shot = '', [switch]$Keep, [int]$WaitGame = 0, [string]$TestIni = '')
$Keys = @($Keys | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class LT {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
  [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
}
'@
[void][LT]::SetProcessDpiAwarenessContext([IntPtr]-4)
$reg = 'HKCU:\Software\Refinery\hardman\Config'
$names = 'ResolutionX', 'ResolutionY', 'Windowed', 'SkipAllVideo'
$saved = @{}
foreach ($n in $names) { $saved[$n] = (Get-ItemProperty -Path $reg -Name $n -ErrorAction SilentlyContinue).$n }
if ($TestIni) { $env:HARDWAR_RESET_TEST_INI = $TestIni }
try {
$p = Start-Process -FilePath $Exe -PassThru
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 100 -and $h -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 100; $h = [LT]::FindWindowW('HardwarResetWindow', [NullString]::Value) }
if ($h -eq [IntPtr]::Zero) { throw 'the launcher window did not appear' }
Start-Sleep -Milliseconds 500
$vk = @{ UP = 0x26; DOWN = 0x28; LEFT = 0x25; RIGHT = 0x27; ENTER = 0x0D; ESC = 0x1B; TAB = 0x09; F5 = 0x74; SPACE = 0x20; BACK = 0x08 }
foreach ($k in $Keys) {
    if ($vk.ContainsKey($k)) {
        [void][LT]::PostMessageW($h, 0x0100, [IntPtr]$vk[$k], [IntPtr]0)
        if ($k -eq 'BACK') { [void][LT]::PostMessageW($h, 0x0102, [IntPtr]8, [IntPtr]0) }
    } else { foreach ($c in $k.ToCharArray()) { [void][LT]::PostMessageW($h, 0x0102, [IntPtr][int]$c, [IntPtr]0) } }
    Start-Sleep -Milliseconds 120
}
$Click2 = @($Click -split '[ ,]+' | Where-Object { $_ } | ForEach-Object { [double]$_ })
if ($Click2.Count -ge 2) {
    $scale = [LT]::GetDpiForWindow($h) / 96.0
    $lp = ([int]($Click2[1] * $scale) -shl 16) -bor ([int]($Click2[0] * $scale) -band 0xFFFF)
    [void][LT]::PostMessageW($h, 0x0200, [IntPtr]0, [IntPtr]$lp)
    [void][LT]::PostMessageW($h, 0x0201, [IntPtr]1, [IntPtr]$lp)
    [void][LT]::PostMessageW($h, 0x0202, [IntPtr]0, [IntPtr]$lp)
    Start-Sleep -Milliseconds 200
}
if ($WaitGame -gt 0) {
    $game = $null
    for ($i = 0; $i -lt 100 -and -not $game; $i++) { Start-Sleep -Milliseconds 100; $game = Get-Process HardwarW -ErrorAction SilentlyContinue | Select-Object -First 1 }
    if (-not $game) { 'the game did not start' }
    else {
        "game started (process $($game.Id)); launcher window visible: $([LT]::IsWindowVisible($h))"
        if (-not $game.WaitForExit($WaitGame * 1000)) { Stop-Process -Id $game.Id -Force; "the game was still running after $WaitGame s: stopped it" }
        else { "game ended" }
        Start-Sleep -Milliseconds 800
        "launcher window visible again: $([LT]::IsWindowVisible($h))"
    }
}
if ($Shot) {
    Start-Sleep -Milliseconds 300
    $r = New-Object LT+RECT
    [void][LT]::GetClientRect($h, [ref]$r)
    $bmp = New-Object System.Drawing.Bitmap $r.r, $r.b
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc()
    [void][LT]::PrintWindow($h, $dc, 3)
    $g.ReleaseHdc($dc); $g.Dispose()
    $bmp.Save($Shot, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
    "saved $Shot ($($r.r) x $($r.b))"
}
if (-not $Keep) {
    [void][LT]::PostMessageW($h, 0x0010, [IntPtr]0, [IntPtr]0)
    if (-not $p.WaitForExit(5000)) { Stop-Process -Id $p.Id -Force; 'the launcher did not close by itself: stopped it' } else { "launcher closed, exit code $($p.ExitCode)" }
}
} finally {
    $env:HARDWAR_RESET_TEST_INI = $null
    foreach ($n in $names) { if ($null -ne $saved[$n]) { Set-ItemProperty -Path $reg -Name $n -Value ([int]$saved[$n]) -Type DWord } }
}
