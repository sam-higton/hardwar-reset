# Drives the launcher's real window with posted keys and clicks and saves a picture of it.
#   -Keys  TAB,DOWN,RIGHT     keys in order (UP DOWN LEFT RIGHT ENTER ESC TAB F5 SPACE BACK, or one character to type)
#   -Click 100,236            a left click at this point (in the launcher's own 1060 x 704 units)
#   -Shot  out.png            picture of the window after the input
#   -WaitGame 90              after the input, wait up to this many seconds for the game to start and end
#   -Keep                     leave the launcher open (default: close it)
#   -Exe   file.exe           the launcher to test (default: .\dist\HardwarReset.exe)
#   -TestIni file.ini         the settings file for the run (default: a fresh copy of the shipped
#                             defaults in .\local\test\launcher-test.ini)
#   -Extra section.key=value  more settings for that file, e.g. testreg.ResolutionX=1280
#   -Hidden 0                 show the window (default 1: see below)
#
# A run stays out of the player's way and out of the player's things, like tools\run-game.ps1:
#   - The launcher, and a game it starts, are on a desktop of their own that is never shown, so no
#     window comes up on the screen and the run takes no keys, clicks or focus. It also works while
#     the player has the real launcher open, which lives on the desktop that is shown.
#   - Its settings are in the test file, never the player's hardwar-reset.ini: the launcher and the
#     runtime are pointed at it through the environment.
#   - The registry is not written. The test file stands in for it ([testreg] enabled=1): what the
#     launcher reads or writes of the game's settings, and of its own note of where the game is,
#     goes to the file's [testreg], [testreg.text] and [testreg.own] sections, and the runtime gives
#     the game its settings from there. Saved worlds are looked for and kept in .\local\saves.
#   - A game it starts is silent ([debug] mute).
param([string]$Exe = '', [string[]]$Keys = @(), [string]$Click = '', [string]$Shot = '', [switch]$Keep, [int]$WaitGame = 0, [string]$TestIni = '',
      [string[]]$Extra = @(), [int]$Hidden = 1)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Exe) { $Exe = Join-Path $root 'dist\HardwarReset.exe' }
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Keys = @($Keys | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Extra = @($Extra | ForEach-Object { $_ -split ',' } | Where-Object { $_ })

Add-Type @'
using System; using System.ComponentModel; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class LT {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct STARTUPINFO {
    public int cb; public string lpReserved; public string lpDesktop; public string lpTitle;
    public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError; }
  [StructLayout(LayoutKind.Sequential)] struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr CreateDesktopW(string name, IntPtr device, IntPtr devmode, int flags, uint access, IntPtr sa);
  [DllImport("user32.dll", SetLastError=true)] static extern bool SetThreadDesktop(IntPtr desk);
  [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr desk);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowW(string cls, string title);
  [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern uint RegisterWindowMessageW(string name);
  [DllImport("user32.dll")] static extern IntPtr SendMessageTimeoutW(IntPtr h, uint m, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr result);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern ushort GlobalAddAtomW(string name);
  [DllImport("kernel32.dll")] static extern ushort GlobalDeleteAtom(ushort atom);
  [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool CreateProcessW(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string cwd, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
  [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr h, uint ms);
  [DllImport("kernel32.dll")] static extern bool GetExitCodeProcess(IntPtr h, out uint code);
  [DllImport("kernel32.dll")] static extern bool TerminateProcess(IntPtr h, uint code);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] public static extern bool WritePrivateProfileStringW(string section, string key, string value, string file);

  const string DeskName = "HardwarResetTest";
  static IntPtr desk = IntPtr.Zero;   // the test desktop; zero = work on the one that is shown

  public static void Setup(bool hidden) {
    SetProcessDpiAwarenessContext((IntPtr)(-4));   // real pixels, as the launcher counts them
    if (!hidden) return;
    // A desktop is a separate set of windows with its own focus; only one is shown and gets the
    // keyboard and mouse. This one is never switched to, so nothing of the run is seen or felt.
    desk = CreateDesktopW(DeskName, IntPtr.Zero, IntPtr.Zero, 0, 0x10000000, IntPtr.Zero);
    if (desk == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot create the test desktop");
  }
  public static void Done() { if (desk != IntPtr.Zero) { CloseDesktop(desk); desk = IntPtr.Zero; } }

  // Windows can only be found and sent messages from a thread on their own desktop, and a thread
  // can only move to another desktop while it owns no windows: so each call gets a thread of its own.
  static T On<T>(Func<T> f) {
    if (desk == IntPtr.Zero) return f();
    T result = default(T);
    Exception error = null;
    Thread t = new Thread(delegate() {
      try {
        if (!SetThreadDesktop(desk)) throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot work on the test desktop");
        result = f();
      } catch (Exception e) { error = e; }
    });
    t.Start();
    t.Join();
    if (error != null) throw error;
    return result;
  }

  // Starts a program on the desktop in use; returns its process handle.
  public static IntPtr Start(string exe, out int pid) {
    STARTUPINFO si = new STARTUPINFO();
    si.cb = Marshal.SizeOf(typeof(STARTUPINFO));
    if (desk != IntPtr.Zero) si.lpDesktop = "WinSta0\\" + DeskName;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, new StringBuilder("\"" + exe + "\""), IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, System.IO.Path.GetDirectoryName(exe), ref si, out pi))
      throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot start " + exe);
    CloseHandle(pi.hThread);
    pid = pi.dwProcessId;
    return pi.hProcess;
  }
  public static bool Wait(IntPtr process, int ms) { return WaitForSingleObject(process, (uint)ms) == 0; }
  public static uint ExitCode(IntPtr process) { uint code; GetExitCodeProcess(process, out code); return code; }
  public static void Stop(IntPtr process) { TerminateProcess(process, 1); WaitForSingleObject(process, 5000); }
  public static void Close(IntPtr process) { CloseHandle(process); }

  public static IntPtr Find(string cls) { return On(() => FindWindowW(cls, null)); }
  public static bool Post(IntPtr h, uint m, long w, long l) { return On(() => PostMessageW(h, m, (IntPtr)w, (IntPtr)l)); }
  public static bool Visible(IntPtr h) { return On(() => IsWindowVisible(h)); }
  public static uint Dpi(IntPtr h) { return On(() => GetDpiForWindow(h)); }
  // A picture of the launcher as it is now. The launcher draws it into the file itself when asked
  // (a window on a desktop that is not shown cannot be photographed from outside); the file's name
  // goes over as a global atom.
  public static bool Shot(IntPtr h, string path) {
    ushort atom = GlobalAddAtomW(path);
    if (atom == 0) throw new Win32Exception(Marshal.GetLastWin32Error(), "cannot pass the picture's file name");
    try {
      return On(() => {
        IntPtr answer;
        IntPtr sent = SendMessageTimeoutW(h, RegisterWindowMessageW("HardwarResetTestShot"), (IntPtr)atom, IntPtr.Zero, 2, 5000, out answer);
        return sent != IntPtr.Zero && answer != IntPtr.Zero;
      });
    } finally { GlobalDeleteAtom(atom); }
  }
}
'@

# --- the run's settings file ---------------------------------------------------------------
$defaults = Join-Path $root 'config\hardwar-reset.default.ini'
if ($TestIni) {
    $ini = [IO.Path]::GetFullPath((Join-Path (Get-Location).Path $TestIni))
    if (-not (Test-Path -LiteralPath $ini)) { Copy-Item -LiteralPath $defaults $ini }
} else {
    $ini = Join-Path $root 'local\test\launcher-test.ini'
    New-Item -ItemType Directory -Force (Split-Path $ini -Parent) | Out-Null
    Copy-Item -LiteralPath $defaults $ini -Force
}
if (Test-Path -LiteralPath (Join-Path (Split-Path $ini -Parent) 'HardwarW.exe')) { throw "$ini is in a game folder: that is the player's own settings file, not one for a test." }
$saves = Join-Path $root 'local\saves'
New-Item -ItemType Directory -Force $saves | Out-Null
function Set-Ini([string]$section, [string]$key, [string]$value) {
    if (-not [LT]::WritePrivateProfileStringW($section, $key, $value, $ini)) { throw "cannot write [$section] $key to $ini" }
}
Set-Ini 'testreg' 'enabled' '1'
Set-Ini 'testreg.text' 'SavePath' $saves
Set-Ini 'debug' 'mute' '1'
foreach ($e in $Extra) {
    # section.key=value; the section may itself have a dot in it (testreg.text)
    if ($e -notmatch '^(?<s>[^=]+)\.(?<k>[^.=]+)=(?<v>.*)$') { throw "-Extra '$e' is not section.key=value" }
    Set-Ini $Matches.s $Matches.k $Matches.v
}

$launcher = [IntPtr]::Zero
$env:HARDWAR_RESET_TEST_INI = $ini
try {
[LT]::Setup($Hidden -ge 1)
$launcherId = 0
$launcher = [LT]::Start($Exe, [ref]$launcherId)
"started $Exe (process $launcherId)$(if ($Hidden -ge 1) { ' on the hidden test desktop' }), settings in $ini"
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 100 -and $h -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 100; $h = [LT]::Find('HardwarResetWindow') }
if ($h -eq [IntPtr]::Zero) { throw 'the launcher window did not appear' }
Start-Sleep -Milliseconds 500
$vk = @{ UP = 0x26; DOWN = 0x28; LEFT = 0x25; RIGHT = 0x27; ENTER = 0x0D; ESC = 0x1B; TAB = 0x09; F5 = 0x74; SPACE = 0x20; BACK = 0x08 }
foreach ($k in $Keys) {
    if ($vk.ContainsKey($k)) {
        [void][LT]::Post($h, 0x0100, $vk[$k], 0)
        if ($k -eq 'BACK') { [void][LT]::Post($h, 0x0102, 8, 0) }
    } else { foreach ($c in $k.ToCharArray()) { [void][LT]::Post($h, 0x0102, [int]$c, 0) } }
    Start-Sleep -Milliseconds 120
}
$Click2 = @($Click -split '[ ,]+' | Where-Object { $_ } | ForEach-Object { [double]$_ })
if ($Click2.Count -ge 2) {
    $scale = [LT]::Dpi($h) / 96.0
    $lp = ([int]($Click2[1] * $scale) -shl 16) -bor ([int]($Click2[0] * $scale) -band 0xFFFF)
    [void][LT]::Post($h, 0x0200, 0, $lp)
    [void][LT]::Post($h, 0x0201, 1, $lp)
    [void][LT]::Post($h, 0x0202, 0, $lp)
    Start-Sleep -Milliseconds 200
}
if ($WaitGame -gt 0) {
    # only a game that this launcher started: the player may have one of their own running
    $game = $null
    for ($i = 0; $i -lt 100 -and -not $game; $i++) {
        Start-Sleep -Milliseconds 100
        $game = Get-CimInstance Win32_Process -Filter "Name = 'HardwarW.exe' AND ParentProcessId = $launcherId" | Select-Object -First 1
    }
    if (-not $game) { 'the game did not start' }
    else {
        $gp = Get-Process -Id $game.ProcessId
        "game started (process $($gp.Id)); launcher window visible: $([LT]::Visible($h))"
        if (-not $gp.WaitForExit($WaitGame * 1000)) { Stop-Process -Id $gp.Id -Force; "the game was still running after $WaitGame s: stopped it" }
        else { "game ended" }
        Start-Sleep -Milliseconds 800
        "launcher window visible again: $([LT]::Visible($h))"
    }
}
if ($Shot) {
    Start-Sleep -Milliseconds 300
    $Shot = [IO.Path]::GetFullPath((Join-Path (Get-Location).Path $Shot))
    if ([LT]::Shot($h, $Shot)) { "saved $Shot" } else { "the launcher did not save $Shot" }
}
if (-not $Keep) {
    [void][LT]::Post($h, 0x0010, 0, 0)
    if (-not [LT]::Wait($launcher, 5000)) { [LT]::Stop($launcher); 'the launcher did not close by itself: stopped it' } else { "launcher closed, exit code $([LT]::ExitCode($launcher))" }
}
} finally {
    $env:HARDWAR_RESET_TEST_INI = $null
    if ($launcher -ne [IntPtr]::Zero) { [LT]::Close($launcher) }
    [LT]::Done()
}
