# Sets values in the game folder's hardwar-reset.ini:  set-ini.ps1 display.mode=window debug.script=
# (an empty value removes the key).
param([Parameter(Position = 0, ValueFromRemainingArguments)][string[]]$Set, [Parameter()][string]$GameDir = 'C:\Program Files (x86)\Steam\steamapps\common\Hardwar')
Add-Type @'
using System.Runtime.InteropServices;
public static class IniW { [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] public static extern bool WritePrivateProfileStringW(string s, string k, string v, string f); }
'@
$ini = Join-Path $GameDir 'hardwar-reset.ini'
foreach ($item in ($Set | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) {
    if ($item -notmatch '^([^.=]+(?:\.[a-z]+)?)\.([^.=]+)=(.*)$') { throw "expected section.key=value, got '$item'" }
    $value = if ($matches[3] -eq '') { [NullString]::Value } else { $matches[3] }
    [void][IniW]::WritePrivateProfileStringW($matches[1], $matches[2], $value, $ini)
}
