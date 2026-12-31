# Small reverse-engineering helpers for HardwarW.exe (read-only; uses dumpbin from the Build Tools).
#   re.ps1 -Imports GetCursorPos,SetCursorPos     where each imported function is called from
#   re.ps1 -Disasm 0x4B6200 -Len 0x120            disassemble a range
#   re.ps1 -Callers 0x4B62A0                      direct call/jmp sites that target an address
#   re.ps1 -Refs 0x4D5064                         every place the 32-bit value appears in code
#   re.ps1 -Str 0x4EB374                          zero-terminated string at an address
param(
    [string[]]$Imports,
    [string]$Disasm,
    [string]$Len = '0x100',
    [string[]]$Callers,
    [string[]]$Refs,
    [string[]]$Str,
    [string]$Exe = 'C:\Program Files (x86)\Steam\steamapps\common\Hardwar\HardwarW.exe'
)
$ErrorActionPreference = 'Stop'
# with -File an array argument arrives as one comma-joined string
foreach ($n in 'Imports', 'Callers', 'Refs', 'Str') { $v = Get-Variable $n -ValueOnly; if ($v) { Set-Variable $n (@($v | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) } }
$db = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\dumpbin.exe'
$base = 0x400000
$textEnd = 0xD0000     # file offset == RVA in this exe; code ends before the import section
$b = [IO.File]::ReadAllBytes($Exe)

function Find-Value([uint32]$value, [int]$from, [int]$to) {
    $p = [BitConverter]::GetBytes($value)
    $out = New-Object System.Collections.Generic.List[int]
    $i = $from
    while ($true) {
        $i = [Array]::IndexOf($b, $p[0], $i, $to - $i)
        if ($i -lt 0) { break }
        if ($b[$i + 1] -eq $p[1] -and $b[$i + 2] -eq $p[2] -and $b[$i + 3] -eq $p[3]) { $out.Add($i) }
        $i++
        if ($i -ge $to) { break }
    }
    , $out
}

if ($Imports) {
    $map = @{}
    $iatBase = 0; $idx = 0
    foreach ($line in (& $db /nologo /imports $Exe)) {
        if ($line -match '^\s+([0-9A-F]+) Import Address Table') { $iatBase = [Convert]::ToUInt32($matches[1], 16); $idx = 0; continue }
        if ($line -match '^\s+([0-9A-F]+)\s+(\w+)\s*$' -and $iatBase) { $map[$matches[2]] = $iatBase + 4 * $idx; $idx++ }
        elseif ($line -match '^\s+Ordinal\s+(\d+)' -and $iatBase) { $idx++ }
    }
    foreach ($name in $Imports) {
        if (-not $map.ContainsKey($name)) { "$name : not imported"; continue }
        $slot = $map[$name]
        $sites = (Find-Value $slot 0x1000 $textEnd) | ForEach-Object { '0x{0:X6}' -f ($base + $_ - 2) }
        '{0} : slot 0x{1:X6} used at {2}' -f $name, $slot, ($sites -join ', ')
    }
}
if ($Disasm) {
    $from = [Convert]::ToUInt32($Disasm, 16); $to = $from + [Convert]::ToUInt32($Len, 16)
    (& $db /nologo /disasm:nobytes "/range:0x$('{0:X}' -f $from),0x$('{0:X}' -f $to)" $Exe) |
        Where-Object { $_ -match '^\s+00[0-9A-F]{6}:' } | ForEach-Object { $_.Trim() }
}
foreach ($c in $Callers) {
    $target = [Convert]::ToUInt32($c, 16)
    $r = @()
    for ($i = 0x1000; $i -lt $textEnd; $i++) {
        if ($b[$i] -eq 0xE8 -or $b[$i] -eq 0xE9) {
            $rel = [BitConverter]::ToInt32($b, $i + 1)
            if (($base + $i + 5 + $rel) -eq $target) { $r += ('0x{0:X6}' -f ($base + $i)) }
        }
    }
    "callers of ${c}: " + ($r -join ', ')
}
foreach ($r in $Refs) {
    $v = [Convert]::ToUInt32($r, 16)
    "refs to ${r}: " + (((Find-Value $v 0x1000 $textEnd) | ForEach-Object { '0x{0:X6}' -f ($base + $_) }) -join ', ')
}
foreach ($s in $Str) {
    $o = [Convert]::ToUInt32($s, 16) - $base; $e = $o
    while ($b[$e] -ne 0 -and $e -lt $o + 200) { $e++ }
    '{0}: "{1}"' -f $s, [Text.Encoding]::ASCII.GetString($b, $o, $e - $o)
}
