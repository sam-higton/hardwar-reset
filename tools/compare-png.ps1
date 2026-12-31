# Compares two captures pixel by pixel and prints how much they differ.
# Optional -Diff writes an image where differing pixels are bright.
param([Parameter(Mandatory)][string]$A, [Parameter(Mandatory)][string]$B, [string]$Diff = '', [int]$Threshold = 24)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class PngCompare {
    public static string Run(string a, string b, string diff, int threshold) {
        using (var ba = new Bitmap(a)) using (var bb = new Bitmap(b)) {
            if (ba.Width != bb.Width || ba.Height != bb.Height) return "sizes differ: " + ba.Width + "x" + ba.Height + " vs " + bb.Width + "x" + bb.Height;
            int w = ba.Width, h = ba.Height;
            var r = new Rectangle(0, 0, w, h);
            var da = ba.LockBits(r, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            var db = bb.LockBits(r, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            var pa = new byte[w * h * 4]; var pb = new byte[w * h * 4];
            Marshal.Copy(da.Scan0, pa, 0, pa.Length); Marshal.Copy(db.Scan0, pb, 0, pb.Length);
            ba.UnlockBits(da); bb.UnlockBits(db);
            long sum = 0; int over = 0, exact = 0, max = 0;
            var pd = new byte[w * h * 4];
            for (int i = 0; i < w * h; ++i) {
                int d = Math.Max(Math.Abs(pa[i*4] - pb[i*4]), Math.Max(Math.Abs(pa[i*4+1] - pb[i*4+1]), Math.Abs(pa[i*4+2] - pb[i*4+2])));
                sum += d; if (d > threshold) ++over; if (d == 0) ++exact; if (d > max) max = d;
                byte v = (byte)Math.Min(255, d * 4);
                pd[i*4] = v; pd[i*4+1] = v; pd[i*4+2] = v; pd[i*4+3] = 255;
            }
            if (!string.IsNullOrEmpty(diff)) {
                using (var bd = new Bitmap(w, h, PixelFormat.Format32bppArgb)) {
                    var dd = bd.LockBits(r, ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
                    Marshal.Copy(pd, 0, dd.Scan0, pd.Length); bd.UnlockBits(dd); bd.Save(diff, ImageFormat.Png);
                }
            }
            double n = (double)w * h;
            return string.Format("{0}x{1}: identical {2:F1}%  mean difference {3:F2}/255  over {4}: {5:F2}%  max {6}", w, h, 100.0 * exact / n, sum / n, threshold, 100.0 * over / n, max);
        }
    }
}
'@
[PngCompare]::Run((Resolve-Path $A).Path, (Resolve-Path $B).Path, $Diff, $Threshold)
