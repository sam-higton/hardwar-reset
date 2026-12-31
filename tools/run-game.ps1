# Test runner: starts the game with test settings, waits for it to end (or stops it after a
# timeout), and prints the end of the log. Captures go to .\local\shots.
#
# The player's own settings are left alone: the run's settings go to .\local\test\hardwar-reset.ini
# (the runtime is pointed at it through the environment, and writes its log beside it), and the
# game's registry settings are saved before the run and put back after it.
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
    debug   = [ordered]@{ trace = $Trace; trace_frames = 2; script = $Script; capture_dir = $shots; capture_max = 1600 }
}
foreach ($e in ($Extra | ForEach-Object { $_ -split "," })) {   # several settings may come as one comma-separated argument
    if ($e -match '^([\w.]+)\.(\w+)=(.*)$') {
        if (-not $sections.Contains($matches[1])) { $sections[$matches[1]] = [ordered]@{} }
        $sections[$matches[1]][$matches[2]] = $matches[3]
    }
}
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

$reg = 'HKCU:\Software\Refinery\hardman\Config'
$names = 'ResolutionX', 'ResolutionY', 'Windowed', 'SkipAllVideo'
$saved = @{}
foreach ($n in $names) { $saved[$n] = (Get-ItemProperty -Path $reg -Name $n -ErrorAction SilentlyContinue).$n }
try {
    if ($Res -match '^(\d+)x(\d+)$') {
        Set-ItemProperty -Path $reg -Name ResolutionX -Value ([int]$matches[1]) -Type DWord
        Set-ItemProperty -Path $reg -Name ResolutionY -Value ([int]$matches[2]) -Type DWord
    }
    if ($Windowed -ge 0) { Set-ItemProperty -Path $reg -Name Windowed -Value $Windowed -Type DWord }
    if ($SkipVideo -ge 0) { Set-ItemProperty -Path $reg -Name SkipAllVideo -Value $SkipVideo -Type DWord }

    $env:HARDWAR_RESET_TEST_INI = $iniPath
    $psi = @{ FilePath = (Join-Path $GameDir 'HardwarW.exe'); WorkingDirectory = $GameDir; PassThru = $true }
    if ($New) { $GameArgs = "/t:new `"$New`"" } elseif ($Load) { $GameArgs = "/t:load `"$Load`"" }
    if ($GameArgs) { $psi.ArgumentList = $GameArgs }
    $p = Start-Process @psi
    "started HardwarW.exe pid $($p.Id)"
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        "timeout after $TimeoutSec s: stopping pid $($p.Id)"
        Stop-Process -Id $p.Id -Force
    } else {
        "exited with code $($p.ExitCode)"
    }
} finally {
    $env:HARDWAR_RESET_TEST_INI = $null
    foreach ($n in $names) {
        if ($null -ne $saved[$n]) { Set-ItemProperty -Path $reg -Name $n -Value ([int]$saved[$n]) -Type DWord }
        else { Remove-ItemProperty -Path $reg -Name $n -ErrorAction SilentlyContinue }
    }
}
Start-Sleep -Milliseconds 300
if (Test-Path -LiteralPath $logPath) {
    "--- log (last $Tail lines of $((Get-Content -LiteralPath $logPath).Count)) ---"
    Get-Content -LiteralPath $logPath -Tail $Tail
} else { '--- no log written ---' }
