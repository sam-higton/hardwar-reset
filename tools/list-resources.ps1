# Lists the resources inside an exe or dll and, with -OutDir, saves its bitmaps as PNG files.
param([string]$File, [string]$OutDir)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class Res {
  public delegate bool EnumNames(IntPtr h, IntPtr type, IntPtr name, IntPtr p);
  public delegate bool EnumTypes(IntPtr h, IntPtr type, IntPtr p);
  [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)] public static extern IntPtr LoadLibraryExW(string f, IntPtr z, uint flags);
  [DllImport("kernel32", CharSet=CharSet.Unicode)] public static extern bool EnumResourceNamesW(IntPtr h, IntPtr type, EnumNames cb, IntPtr p);
  [DllImport("kernel32", CharSet=CharSet.Unicode)] public static extern bool EnumResourceTypesW(IntPtr h, EnumTypes cb, IntPtr p);
  [DllImport("kernel32")] public static extern IntPtr FindResourceW(IntPtr h, IntPtr name, IntPtr type);
  [DllImport("kernel32")] public static extern uint SizeofResource(IntPtr h, IntPtr r);
  [DllImport("kernel32")] public static extern IntPtr LoadResource(IntPtr h, IntPtr r);
  [DllImport("kernel32")] public static extern IntPtr LockResource(IntPtr r);
  public static List<string> Out = new List<string>();
  public static string Id(IntPtr v) { long x = v.ToInt64(); return (x >> 16) == 0 ? "#" + x : Marshal.PtrToStringUni(v); }
  public static void List(IntPtr h) {
    EnumResourceTypesW(h, (hh, t, p) => { string ts = Id(t); EnumResourceNamesW(hh, t, (h2, t2, n, p2) => { IntPtr r = FindResourceW(h2, n, t2); Out.Add(ts + " " + Id(n) + " " + SizeofResource(h2, r)); return true; }, IntPtr.Zero); return true; }, IntPtr.Zero);
  }
  public static byte[] Get(IntPtr h, int type, int name) { IntPtr r = FindResourceW(h, (IntPtr)name, (IntPtr)type); if (r == IntPtr.Zero) return null; uint n = SizeofResource(h, r); byte[] b = new byte[n]; Marshal.Copy(LockResource(LoadResource(h, r)), b, 0, (int)n); return b; }
}
"@
$h = [Res]::LoadLibraryExW($File, [IntPtr]::Zero, 2)
if ($h -eq [IntPtr]::Zero) { "cannot open $File"; exit 1 }
[Res]::List($h)
[Res]::Out | Where-Object { $_ -notmatch '^#(6|9|16|24|12|3) ' } | ForEach-Object { $_ }
"(string tables, version, cursors and icon images not listed)"
if ($OutDir) {
  foreach ($line in [Res]::Out) {
    if ($line -match '^#2 #(\d+) (\d+)') {
      $b = [Res]::Get($h, 2, [int]$matches[1])
      $off = 14 + [BitConverter]::ToInt32($b, 0)
      $bpp = [BitConverter]::ToInt16($b, 14); $used = [BitConverter]::ToInt32($b, 32)
      if ($bpp -le 8) { if ($used -eq 0) { $used = 1 -shl $bpp }; $off += 4 * $used }
      $ms = New-Object IO.MemoryStream
      $bw = New-Object IO.BinaryWriter($ms)
      $bw.Write([byte]0x42); $bw.Write([byte]0x4D); $bw.Write([int]($b.Length + 14)); $bw.Write([int]0); $bw.Write([int]$off); $bw.Write($b)
      $ms.Position = 0
      $img = [Drawing.Image]::FromStream($ms)
      $name = Join-Path $OutDir ("res_" + [IO.Path]::GetFileNameWithoutExtension($File) + "_" + $matches[1] + ".png")
      $img.Save($name, [Drawing.Imaging.ImageFormat]::Png)
      "bitmap $($matches[1]): $($img.Width) x $($img.Height), $bpp bits -> $name"
    }
  }
}
