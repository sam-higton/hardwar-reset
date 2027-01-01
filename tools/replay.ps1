# Plays a recording of the renderer's commands back through the render helper, without the game,
# and compares the pictures it saves with reference pictures.
#
# A recording is made by running the game with  [debug] record=<file>  (tools\run-game.ps1 ...
# debug.record=<file>). It holds everything the renderer was told to draw; wherever the game's
# script took a picture ("shot name"), the replay saves the same frame under the same name. No
# window is shown and nothing is played: a replay can run while the computer is in use.
#
#   tools\replay.ps1 -Recording local\rec\flight.hwr -Out local\shots\replay
#   tools\replay.ps1 -Recording local\rec\flight.hwr -Out local\shots\vk -Backend vulkan -Compare local\shots\d3d11
#
#   -Recording file      the recording
#   -Out       folder    where the replay's pictures go (made if missing)
#   -Backend   name      d3d11 (default) or vulkan
#   -Compare   folder    reference pictures of the same names; each pair is compared
#   -Tolerance n         a pixel counts as different when a colour channel is off by more than n of 255 (default 8)
#   -Allowed   percent   share of different pixels a picture may have and still pass (default 0.5)
#   -Options   a=b,...   picture options in place of the recorded ones (msaa=8, glow=0.5, supersampling=2, ...)
#   -Frames    n         stop after n frames
#   -Window    WxH       the replay's window, instead of the size the game's window had
#   -SceneView which     a debug picture of the captured scene: clay, textured or outside (recordings made with scene capture)
#   -Resize    n:WxH,... change the window to that size as frame n is about to be shown
#   -MaxDim    n         longest side of the saved pictures (default 1600, as the game's own captures)
#   -Helper    file      the helper to use (default: .\dist\HardwarResetRender.exe)
#
# Ends with exit code 0 when the replay ran and every compared picture passed, 1 otherwise.
[CmdletBinding(PositionalBinding = $false)]
param(
    [Parameter(Mandatory = $true)][string]$Recording,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Backend = 'd3d11',
    [string]$Compare = '',
    [int]$Tolerance = 8,
    [double]$Allowed = 0.5,
    [string[]]$Options = @(),
    [int]$Frames = 0,
    [string]$Window = '',
    [string]$SceneView = '',
    [string[]]$Resize = @(),
    [int]$MaxDim = 1600,
    [string]$Helper = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Helper) { $Helper = Join-Path $root 'dist\HardwarResetRender.exe' }
if (-not (Test-Path -LiteralPath $Helper)) { throw "the render helper is not at $Helper (build.ps1 makes it)" }
$Recording = (Resolve-Path -LiteralPath $Recording).Path
if (-not (Test-Path -LiteralPath $Out)) { New-Item -ItemType Directory -Path $Out | Out-Null }
$Out = (Resolve-Path -LiteralPath $Out).Path

$arguments = @('--replay', $Recording, '--backend', $Backend, '--shots', $Out, '--max-dim', $MaxDim)
if ($Frames -gt 0) { $arguments += @('--frames', $Frames) }
if ($Window) { $arguments += @('--window', $Window) }
if ($SceneView) { $arguments += @('--scene-view', $SceneView) }
foreach ($r in ($Resize | ForEach-Object { $_ -split ',' })) { if ($r.Trim()) { $arguments += @('--resize', $r.Trim()) } }
foreach ($o in ($Options | ForEach-Object { $_ -split ',' })) { if ($o.Trim()) { $arguments += @('--opt', $o.Trim()) } }   # a,b also when it arrived as one piece of text
$started = Get-Date
# started as a plain process: the helper writes its log lines to the error stream, which
# Windows PowerShell would report as errors of this script
$info = New-Object System.Diagnostics.ProcessStartInfo
$info.FileName = (Resolve-Path -LiteralPath $Helper).Path
$info.Arguments = ($arguments | ForEach-Object { '"' + "$_" + '"' }) -join ' '
$info.UseShellExecute = $false
$info.CreateNoWindow = $true
$info.RedirectStandardOutput = $true
$info.RedirectStandardError = $true
$process = [System.Diagnostics.Process]::Start($info)
$errors = $process.StandardError.ReadToEndAsync()
$said = $process.StandardOutput.ReadToEnd()
$process.WaitForExit()
foreach ($line in ($errors.Result -split "`r?`n")) { if ($line -match '^[EW] ') { Write-Host $line } }   # errors and warnings; the rest is in the helper's log
foreach ($line in ($said -split "`r?`n")) { if ($line) { Write-Host $line } }
if ($process.ExitCode) { Write-Host "the replay failed (exit code $($process.ExitCode))"; exit 1 }

$pictures = @(Get-ChildItem -LiteralPath $Out -Filter *.png | Where-Object { $_.LastWriteTime -ge $started.AddSeconds(-2) } | Sort-Object Name)
if ($pictures.Count -eq 0) { Write-Host 'the replay saved no pictures: there is no "shot" in the frames it played'; exit 1 }
if (-not $Compare) { $pictures | ForEach-Object { Write-Host "  $($_.Name)" }; exit 0 }

Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

public static class HwrtPictures {
    static byte[] Pixels(Bitmap b) {
        Rectangle r = new Rectangle(0, 0, b.Width, b.Height);
        BitmapData d = b.LockBits(r, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        byte[] p = new byte[b.Width * b.Height * 4];
        for (int y = 0; y < b.Height; ++y) Marshal.Copy(d.Scan0 + y * d.Stride, p, y * b.Width * 4, b.Width * 4);
        b.UnlockBits(d);
        return p;
    }

    // { different pixels (by more than tolerance), pixels differing at all, largest difference, pixels }; null when the sizes differ
    public static long[] Compare(string a, string b, int tolerance) {
        using (Bitmap x = new Bitmap(a)) using (Bitmap y = new Bitmap(b)) {
            if (x.Width != y.Width || x.Height != y.Height) return null;
            byte[] p = Pixels(x), q = Pixels(y);
            long over = 0, any = 0, max = 0;
            for (int i = 0; i < p.Length; i += 4) {
                int d = Math.Max(Math.Abs(p[i] - q[i]), Math.Max(Math.Abs(p[i + 1] - q[i + 1]), Math.Abs(p[i + 2] - q[i + 2])));
                if (d > 0) { ++any; if (d > max) max = d; if (d > tolerance) ++over; }
            }
            return new long[] { over, any, max, p.Length / 4 };
        }
    }
}
'@

$failed = 0
foreach ($p in $pictures) {
    $ref = Join-Path $Compare $p.Name
    if (-not (Test-Path -LiteralPath $ref)) { Write-Host ("  {0,-24} no reference picture" -f $p.Name); $failed++; continue }
    $r = [HwrtPictures]::Compare($ref, $p.FullName, $Tolerance)
    if ($null -eq $r) { Write-Host ("  {0,-24} FAIL: not the size of the reference" -f $p.Name); $failed++; continue }
    $share = 100.0 * $r[0] / $r[3]
    $ok = $share -le $Allowed
    if (-not $ok) { $failed++ }
    Write-Host ("  {0,-24} {1}: {2:F3}% of pixels off by more than {3}; {4} differ at all, by {5} of 255 at most" -f $p.Name, $(if ($ok) { 'same' } else { 'FAIL' }), $share, $Tolerance, $r[1], $r[2])
}
if ($failed) { Write-Host "$failed of $($pictures.Count) pictures did not pass"; exit 1 }
Write-Host "all $($pictures.Count) pictures pass"
exit 0
