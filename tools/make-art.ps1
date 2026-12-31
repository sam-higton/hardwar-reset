# Draws the project's artwork: library images in the sizes Steam uses for a game's custom artwork,
# and the program's icon.
#   art\cover-600x900.png          the tall capsule
#   art\header-920x430.png         the wide capsule
#   art\background-1920x620.png    the banner behind the game's page (no lettering: Steam lays the logo over it)
#   art\logo.png                   the lettering on its own, transparent
#   art\icon-256.png               the icon as a picture
#   src\launcher\app.ico           the icon HardwarReset.exe is built with (16 to 256 pixels)
#   make-art.ps1 -Sheet <file>     also writes a sheet showing the icon at every size, enlarged
#
# Everything is drawn here from shapes and numbers; no picture file and no font is read. The scene
# (a dusk sky, crater rims, a lit settlement) is this project's own. The HARDWAR lettering and the
# skull emblem of the icon are the game's own, as its manager program shows them, redrawn as outlines
# so that they stay sharp at any size; they belong to the game's owners. RESET is in letters built
# from straight strokes. The same input always gives the same files.
param(
    [string]$Out = (Join-Path $PSScriptRoot '..\art'),
    [string]$Ico = (Join-Path $PSScriptRoot '..\src\launcher\app.ico'),
    [string]$Sheet = ''
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;

public static class Art
{
    const int SS = 2;   // scenes are drawn at twice the size and scaled down

    static Color C(int rgb) { return Color.FromArgb(255, (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
    static Color C(int rgb, int a) { return Color.FromArgb(a, (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

    // ---- noise ------------------------------------------------------------------------------
    static double Hash(int seed, int i)
    {
        unchecked
        {
            uint h = (uint)i * 374761393u + (uint)seed * 668265263u;
            h = (h ^ (h >> 13)) * 1274126177u;
            h ^= h >> 16;
            return (h & 0xFFFFFF) / 16777216.0;
        }
    }
    static double Noise(int seed, double x)
    {
        int i = (int)Math.Floor(x);
        double f = x - i;
        f = f * f * (3 - 2 * f);
        return Hash(seed, i) * (1 - f) + Hash(seed, i + 1) * f;
    }
    static double Fbm(int seed, double x, int octaves)
    {
        double a = 1, sum = 0, norm = 0;
        for (int o = 0; o < octaves; o++) { sum += a * Noise(seed + o * 17, x); norm += a; a *= 0.5; x *= 2.03; }
        return sum / norm;
    }

    // ---- pixels -----------------------------------------------------------------------------
    static byte[] GetBytes(Bitmap b)
    {
        BitmapData d = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        byte[] px = new byte[d.Stride * d.Height];
        Marshal.Copy(d.Scan0, px, 0, px.Length);
        b.UnlockBits(d);
        return px;
    }
    static void SetBytes(Bitmap b, byte[] px)
    {
        BitmapData d = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
        Marshal.Copy(px, 0, d.Scan0, px.Length);
        b.UnlockBits(d);
    }
    // one pass of a box blur over all four channels; three passes are close to a Gaussian
    static void BoxBlur(byte[] px, int w, int h, int r)
    {
        if (r < 1) return;
        byte[] tmp = new byte[px.Length];
        int win = 2 * r + 1;
        for (int y = 0; y < h; y++)
            for (int c = 0; c < 4; c++)
            {
                int row = y * w * 4 + c, sum = 0;
                for (int i = -r; i <= r; i++) { int x = i < 0 ? 0 : (i >= w ? w - 1 : i); sum += px[row + x * 4]; }
                for (int x = 0; x < w; x++)
                {
                    tmp[row + x * 4] = (byte)(sum / win);
                    int xo = x - r; if (xo < 0) xo = 0;
                    int xi = x + r + 1; if (xi >= w) xi = w - 1;
                    sum += px[row + xi * 4] - px[row + xo * 4];
                }
            }
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 4; c++)
            {
                int col = x * 4 + c, sum = 0, stride = w * 4;
                for (int i = -r; i <= r; i++) { int y = i < 0 ? 0 : (i >= h ? h - 1 : i); sum += tmp[col + y * stride]; }
                for (int y = 0; y < h; y++)
                {
                    px[col + y * stride] = (byte)(sum / win);
                    int yo = y - r; if (yo < 0) yo = 0;
                    int yi = y + r + 1; if (yi >= h) yi = h - 1;
                    sum += tmp[col + yi * stride] - tmp[col + yo * stride];
                }
            }
    }
    static void Blur(byte[] px, int w, int h, int r) { for (int i = 0; i < 3; i++) BoxBlur(px, w, h, r); }

    // ---- drawing helpers ----------------------------------------------------------------------
    // a soft blob: full colour in the middle, nothing at the edge
    static void Glow(Graphics g, float cx, float cy, float rx, float ry, Color c)
    {
        using (GraphicsPath p = new GraphicsPath())
        {
            p.AddEllipse(cx - rx, cy - ry, 2 * rx, 2 * ry);
            using (PathGradientBrush b = new PathGradientBrush(p))
            {
                b.CenterPoint = new PointF(cx, cy);
                b.CenterColor = c;
                b.SurroundColors = new Color[] { Color.FromArgb(0, c) };
                Blend bl = new Blend();
                bl.Positions = new float[] { 0f, 0.35f, 0.7f, 1f };
                bl.Factors = new float[] { 0f, 0.12f, 0.5f, 1f };
                b.Blend = bl;
                g.FillPath(b, p);
            }
        }
    }
    // a small light: drawn in the picture and in the layer that is blurred into a glow
    static void Light(Graphics g, Graphics gl, float x, float y, float w, float h, Color c)
    {
        using (SolidBrush b = new SolidBrush(c)) { g.FillRectangle(b, x, y, w, h); gl.FillRectangle(b, x, y, w, h); }
    }
    static void Lamp(Graphics g, Graphics gl, float x, float y, float r, Color c)
    {
        using (SolidBrush b = new SolidBrush(c)) { g.FillEllipse(b, x - r, y - r, 2 * r, 2 * r); gl.FillEllipse(b, x - r * 1.6f, y - r * 1.6f, 3.2f * r, 3.2f * r); }
    }

    // the top edge of a line of hills, one height for every pixel column
    static float[] Ridge(int w, float baseY, float amp, int seed, double freq, double bowl)
    {
        float[] y = new float[w + 1];
        for (int x = 0; x <= w; x++)
        {
            double t = x / (double)w;
            double n = Fbm(seed, t * freq, 6);
            double edge = Math.Pow(Math.Abs(t - 0.5) * 2, 2.2);   // a crater: higher towards the sides
            y[x] = (float)(baseY - amp * (n - 0.4) - bowl * amp * edge);
        }
        return y;
    }
    static void FillRidge(Graphics g, float[] y, int w, int h, Brush b)
    {
        List<PointF> pts = new List<PointF>();
        for (int x = 0; x <= w; x += 3) pts.Add(new PointF(x, y[x]));
        pts.Add(new PointF(w, y[w]));
        pts.Add(new PointF(w, h + 4));
        pts.Add(new PointF(0, h + 4));
        g.FillPolygon(b, pts.ToArray());
    }
    // a band of haze lying over what has been drawn so far
    static void Haze(Graphics g, int w, float top, float bottom, Color c)
    {
        using (LinearGradientBrush b = new LinearGradientBrush(new PointF(0, top - 1), new PointF(0, bottom + 1), Color.FromArgb(0, c), c))
            g.FillRectangle(b, 0, top, w, bottom - top);
    }

    // buildings standing on a ridge; denser and taller near `centre` (0..1 across the picture)
    static void City(Graphics g, Graphics gl, float[] ry, int w, double s, Random rnd, Color body, double centre, double spread, double maxH, double lit)
    {
        using (SolidBrush bb = new SolidBrush(body))
        using (Pen thin = new Pen(body, (float)(1.2 * s)))
        {
            double x = -20 * s;
            float mastX = -1, mastY = 0;
            while (x < w)
            {
                double t = x / w;
                double env = Math.Exp(-Math.Pow((t - centre) / spread, 2));
                double bw = (9 + rnd.NextDouble() * 30) * s;
                if (rnd.NextDouble() > 0.12 + 0.85 * env) { x += bw * 1.5; continue; }
                double bh = (7 + Math.Pow(rnd.NextDouble(), 1.7) * maxH * (0.18 + 0.82 * env)) * s;
                int xi = Math.Max(0, (int)x), xe = Math.Min(w, (int)(x + bw));
                if (xe <= xi) { x += bw; continue; }
                float ground = 0;
                for (int i = xi; i <= xe; i++) ground = Math.Max(ground, ry[i]);
                float top = ground - (float)bh;
                g.FillRectangle(bb, (float)x, top, (float)bw, (float)bh + (float)(30 * s));
                int kind = rnd.Next(7);
                if (kind == 0) g.FillRectangle(bb, (float)(x + bw * 0.22), top - (float)(bh * 0.22), (float)(bw * 0.56), (float)(bh * 0.22) + 1);
                else if (kind == 1) g.FillPolygon(bb, new PointF[] { new PointF((float)x, top + 1), new PointF((float)(x + bw), top + 1), new PointF((float)(x + bw), top - (float)(bw * 0.32)) });
                else if (kind == 2) g.FillEllipse(bb, (float)x, top - (float)(bw * 0.28), (float)bw, (float)(bw * 0.56));
                else if (kind == 3 || (env > 0.5 && kind == 4))
                {
                    float mx = (float)(x + bw / 2), mh = (float)((12 + rnd.NextDouble() * 44) * s);
                    g.DrawLine(thin, mx, top, mx, top - mh);
                    Lamp(g, gl, mx, top - mh, (float)(1.5 * s), C(0xFF4A30));
                    if (mastX >= 0 && mx - mastX < 300 * s && mx - mastX > 30 * s)
                    {
                        // a cable slung between two masts
                        float sag = (float)((mx - mastX) * 0.12);
                        g.DrawBezier(thin, mastX, mastY, mastX + (mx - mastX) / 3, mastY + sag, mastX + 2 * (mx - mastX) / 3, top - mh * 0.8f + sag, mx, top - mh * 0.8f);
                    }
                    mastX = mx; mastY = top - mh * 0.8f;
                }
                double cell = 4.4 * s, rowH = 5.4 * s;
                for (double wy = top + 3 * s; wy < ground - 3 * s; wy += rowH)
                    for (double wx = x + 2.2 * s; wx < x + bw - 3.4 * s; wx += cell)
                    {
                        if (rnd.NextDouble() >= lit) continue;
                        double pick = rnd.NextDouble();
                        Color c = pick < 0.8 ? C(0xFFB44A) : (pick < 0.9 ? C(0x86E6FF) : C(0xFFE8C2));
                        Light(g, gl, (float)wx, (float)wy, (float)(1.9 * s), (float)(2.1 * s), c);
                    }
                x += bw + rnd.NextDouble() * rnd.NextDouble() * 26 * s;
            }
        }
    }

    // a small craft seen from the side, with its engine light and a fading trail
    static void Craft(Graphics g, Graphics gl, float x, float y, float size, bool facingRight, Color body)
    {
        float d = facingRight ? 1 : -1;
        float[][] parts = new float[][] {
            new float[] { -1.0f, 0.05f, -0.55f, -0.22f, 0.35f, -0.25f, 1.0f, 0.02f, 0.5f, 0.22f, -0.6f, 0.25f },
            new float[] { -0.78f, -0.18f, -1.08f, -0.62f, -0.6f, -0.56f, -0.36f, -0.22f },
            new float[] { -0.25f, 0.2f, 0.3f, 0.2f, 0.16f, 0.42f, -0.28f, 0.4f },
        };
        using (SolidBrush b = new SolidBrush(body))
            foreach (float[] part in parts)
            {
                PointF[] pts = new PointF[part.Length / 2];
                for (int i = 0; i < pts.Length; i++) pts[i] = new PointF(x + d * part[2 * i] * size, y + part[2 * i + 1] * size);
                g.FillPolygon(b, pts);
            }
        float ex = x - d * 1.04f * size, ey = y + 0.08f * size, len = size * 7;
        using (LinearGradientBrush tb = new LinearGradientBrush(new PointF(ex + (d > 0 ? 1 : -1), ey), new PointF(ex - d * len, ey), C(0xFFC070, 150), C(0xFFC070, 0)))
        using (Pen tp = new Pen(tb, Math.Max(1f, size * 0.09f)))
        {
            g.DrawLine(tp, ex, ey, ex - d * len * 0.98f, ey);
            gl.DrawLine(tp, ex, ey, ex - d * len * 0.5f, ey);
        }
        Lamp(g, gl, ex, ey, size * 0.11f, C(0xFFE2A8));
    }

    // a ringed planet low in the sky. Only its sunward limb shows through the haze, so the dark
    // side is a gap in the rings rather than a disc.
    static void Planet(Graphics g, float cx, float cy, float r, float tilt, float sx, float sy)
    {
        float dx = sx - cx, dy = sy - cy, len = (float)Math.Sqrt(dx * dx + dy * dy);
        dx /= len; dy /= len;
        Color ringC = C(0xEDB98C);
        float[][] rings = new float[][] {      // inner radius, outer radius (in planet radii), opacity
            new float[] { 1.36f, 1.50f, 34 }, new float[] { 1.55f, 1.86f, 58 },
            new float[] { 1.93f, 2.10f, 40 }, new float[] { 2.17f, 2.21f, 24 } };
        const float q = 0.17f;                 // how far the rings are tipped towards us
        for (int half = 0; half < 2; half++)   // 0: the far half, behind the planet. 1: the near half, in front
        {
            if (half == 1)
                using (GraphicsPath p = new GraphicsPath())
                {
                    p.AddEllipse(cx - r, cy - r, 2 * r, 2 * r);
                    using (LinearGradientBrush lb = new LinearGradientBrush(new PointF(cx - dx * r * 1.03f, cy - dy * r * 1.03f),
                        new PointF(cx + dx * r * 1.03f, cy + dy * r * 1.03f), C(0xF2B078, 0), C(0xF2B078, 125)))
                    {
                        Blend bl = new Blend();
                        bl.Positions = new float[] { 0f, 0.42f, 0.78f, 1f };
                        bl.Factors = new float[] { 0f, 0.03f, 0.38f, 1f };
                        lb.Blend = bl;
                        g.FillPath(lb, p);
                    }
                }
            GraphicsState st = g.Save();
            g.TranslateTransform(cx, cy);
            g.RotateTransform(tilt);
            if (half == 0)
            {
                g.SetClip(new RectangleF(-r * 3, -r * 3, r * 6, r * 3), CombineMode.Intersect);
                using (GraphicsPath disc = new GraphicsPath()) { disc.AddEllipse(-r, -r, 2 * r, 2 * r); g.SetClip(disc, CombineMode.Exclude); }
            }
            else g.SetClip(new RectangleF(-r * 3, 0, r * 6, r * 3), CombineMode.Intersect);
            foreach (float[] ring in rings)
                using (GraphicsPath p = new GraphicsPath(FillMode.Alternate))
                using (SolidBrush b = new SolidBrush(Color.FromArgb((int)ring[2], ringC)))
                {
                    p.AddEllipse(-ring[1] * r, -ring[1] * r * q, 2 * ring[1] * r, 2 * ring[1] * r * q);
                    p.AddEllipse(-ring[0] * r, -ring[0] * r * q, 2 * ring[0] * r, 2 * ring[0] * r * q);
                    g.FillPath(b, p);
                }
            g.Restore(st);
        }
    }

    // a lattice mast in the foreground, to frame the picture
    static void Gantry(Graphics g, Graphics gl, float x, float baseY, float width, float height, double s, Color body)
    {
        using (Pen leg = new Pen(body, (float)(3.2 * s)))
        using (Pen brace = new Pen(body, (float)(1.5 * s)))
        using (SolidBrush b = new SolidBrush(body))
        {
            float top = baseY - height, x0 = x - width / 2, x1 = x + width / 2;
            g.DrawLine(leg, x0, baseY, x0, top);
            g.DrawLine(leg, x1, baseY, x1, top);
            int n = Math.Max(3, (int)(height / (width * 0.9f)));
            for (int i = 0; i < n; i++)
            {
                float ya = baseY - height * i / n, yb = baseY - height * (i + 1) / n;
                g.DrawLine(brace, x0, ya, x1, yb);
                g.DrawLine(brace, x1, ya, x0, yb);
                g.DrawLine(brace, x0, yb, x1, yb);
            }
            g.FillRectangle(b, x0 - width * 0.35f, top - (float)(5 * s), width * 1.7f, (float)(5 * s));
            g.DrawLine(brace, x, top - (float)(5 * s), x, top - (float)(34 * s));
            Lamp(g, gl, x, top - (float)(34 * s), (float)(2.2 * s), C(0xFF4A30));
            Lamp(g, gl, x0 - width * 0.2f, top + (float)(4 * s), (float)(1.6 * s), C(0xFFB44A));
        }
    }

    // ---- the scene ----------------------------------------------------------------------------
    // W x H: the finished size. horizon and sun: where they are, as fractions of the height and
    // width. k: how large things are drawn. city: where the settlement is densest (0..1).
    // tall: how high it is built. crafts: one { x, y, size, heading } each, x and y as fractions of
    // the picture, size in finished pixels, heading 1 for right and -1 for left.
    // planet: { x, y, radius, tilt } in the same terms, or null for none.
    static Bitmap Scene(int W, int H, double horizon, double sun, double k, int seed, double city, bool gantries, double tall, float[][] crafts, float[] planet)
    {
        int w = W * SS, h = H * SS;
        double s = k * SS;
        Random rnd = new Random(seed);
        float hy = (float)(h * horizon);
        Bitmap big = new Bitmap(w, h, PixelFormat.Format32bppArgb), lit = new Bitmap(w, h, PixelFormat.Format32bppArgb);
        using (Graphics g = Graphics.FromImage(big))
        using (Graphics gl = Graphics.FromImage(lit))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            gl.SmoothingMode = SmoothingMode.AntiAlias;
            gl.Clear(Color.Black);

            // sky: near black overhead, through rust, to a bright band at the horizon
            using (LinearGradientBrush b = new LinearGradientBrush(new PointF(0, -2), new PointF(0, hy + 2), Color.Black, Color.White))
            {
                ColorBlend cb = new ColorBlend();
                cb.Positions = new float[] { 0f, 0.30f, 0.58f, 0.80f, 0.93f, 1f };
                cb.Colors = new Color[] { C(0x08080B), C(0x170E0E), C(0x40200F), C(0x8A4418), C(0xD9792A), C(0xF2994A) };
                b.InterpolationColors = cb;
                g.FillRectangle(b, 0, 0, w, hy + 2);
            }
            using (SolidBrush b = new SolidBrush(C(0x1A0E09))) g.FillRectangle(b, 0, hy, w, h - hy);

            // the sun, small and far away, behind the haze
            float sx = (float)(w * sun), sy = hy - (float)(30 * s);
            Glow(g, sx, sy, (float)(760 * s), (float)(330 * s), C(0xFF9A48, 120));
            Glow(g, sx, sy, (float)(260 * s), (float)(170 * s), C(0xFFC480, 170));
            Glow(g, sx, sy, (float)(70 * s), (float)(60 * s), C(0xFFF0D0, 230));
            using (SolidBrush b = new SolidBrush(C(0xFFF6E2))) g.FillEllipse(b, sx - (float)(9 * s), sy - (float)(9 * s), (float)(18 * s), (float)(18 * s));
            Glow(gl, sx, sy, (float)(120 * s), (float)(90 * s), C(0xFF8A3A, 255));
            if (planet != null) Planet(g, w * planet[0], h * planet[1], planet[2] * SS, planet[3], sx, sy);

            // long streaks of haze across the sky
            for (int i = 0; i < 26; i++)
            {
                float cx = (float)(rnd.NextDouble() * w), cy = (float)(hy * (0.18 + 0.8 * Math.Pow(rnd.NextDouble(), 0.7)));
                float rx = (float)((260 + rnd.NextDouble() * 700) * s), ry = (float)((5 + rnd.NextDouble() * 20) * s);
                double depth = cy / hy;   // lower streaks catch more light
                if (rnd.NextDouble() < 0.55) Glow(g, cx, cy, rx, ry, C(0xFFB878, (int)(14 + 44 * depth * depth)));
                else Glow(g, cx, cy, rx, ry * 1.5f, C(0x140A08, (int)(60 - 30 * depth)));
            }

            // crater rims, far to near, each darker and with haze lying in front of the one behind
            float[] far = Ridge(w, hy + (float)(6 * s), (float)(95 * s), seed * 7 + 1, 3.4, 0.75);
            using (SolidBrush b = new SolidBrush(C(0xA6541F))) FillRidge(g, far, w, h, b);
            City(g, gl, far, w, s * 0.5, rnd, C(0xA6541F), city, 0.22, 60 * tall, 0.20);
            Haze(g, w, hy - (float)(70 * s), hy + (float)(70 * s), C(0xEE8A3C, 120));

            float[] mid = Ridge(w, hy + (float)(44 * s), (float)(125 * s), seed * 7 + 2, 2.5, 0.95);
            using (SolidBrush b = new SolidBrush(C(0x55270F))) FillRidge(g, mid, w, h, b);
            City(g, gl, mid, w, s, rnd, C(0x55270F), city, 0.20, 190 * tall, 0.34);
            Haze(g, w, hy + (float)(10 * s), hy + (float)(150 * s), C(0xB85A22, 105));

            // craft crossing the bright part of the sky
            foreach (float[] c in crafts) Craft(g, gl, w * c[0], h * c[1], c[2] * SS, c[3] > 0, C(0x1D0F0A));

            float[] near = Ridge(w, hy + (float)(112 * s), (float)(135 * s), seed * 7 + 3, 1.8, 1.35);
            using (SolidBrush b = new SolidBrush(C(0x1F110A))) FillRidge(g, near, w, h, b);
            City(g, gl, near, w, s * 1.25, rnd, C(0x1F110A), city - 0.18, 0.30, 120 * tall, 0.16);
            Haze(g, w, hy + (float)(90 * s), hy + (float)(250 * s), C(0x5A2A12, 80));

            float[] front = Ridge(w, hy + (float)(205 * s), (float)(120 * s), seed * 7 + 4, 1.3, 1.6);
            using (SolidBrush b = new SolidBrush(C(0x0C0808))) FillRidge(g, front, w, h, b);
            if (gantries)
            {
                int gx = (int)(w * 0.07);
                Gantry(g, gl, gx, front[gx] + (float)(20 * s), (float)(30 * s), (float)(230 * s), s, C(0x0C0808));
                gx = (int)(w * 0.945);
                Gantry(g, gl, gx, front[gx] + (float)(20 * s), (float)(24 * s), (float)(170 * s), s, C(0x0C0808));
            }
            // marker lights along the ground in front
            for (int i = 0; i < 14; i++)
            {
                int lx = (int)(rnd.NextDouble() * w);
                Lamp(g, gl, lx, front[lx] + (float)((6 + rnd.NextDouble() * 30) * s), (float)(1.4 * s), rnd.NextDouble() < 0.7 ? C(0xFF8A1F) : C(0x86E6FF));
            }
        }

        // the lights, blurred, added on top: a glow around each
        byte[] px = GetBytes(big), lp = GetBytes(lit), lb = (byte[])lp.Clone();
        Blur(lb, w, h, Math.Max(2, (int)(5 * s)));
        for (int i = 0; i < px.Length; i += 4)
            for (int c = 0; c < 3; c++)
            {
                int v = px[i + c] + lp[i + c] / 2 + lb[i + c] * 2;
                px[i + c] = (byte)(v > 255 ? 255 : v);
            }
        SetBytes(big, px);
        lit.Dispose();

        Bitmap fin = new Bitmap(W, H, PixelFormat.Format32bppArgb);
        using (Graphics g = Graphics.FromImage(fin))
        using (ImageAttributes ia = new ImageAttributes())
        {
            ia.SetWrapMode(WrapMode.TileFlipXY);
            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.CompositingMode = CompositingMode.SourceCopy;
            g.DrawImage(big, new Rectangle(0, 0, W, H), 0, 0, w, h, GraphicsUnit.Pixel, ia);
        }
        big.Dispose();
        return fin;
    }

    // darker corners, and a little grain so the sky's gradient does not show as bands
    static void Finish(Bitmap b, int seed, double vignette, double grain)
    {
        int w = b.Width, h = b.Height;
        byte[] px = GetBytes(b);
        Random rnd = new Random(seed);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                double dx = (x / (double)w - 0.5) * 2, dy = (y / (double)h - 0.5) * 2;
                double v = 1 - vignette * Math.Pow(Math.Min(1.0, dx * dx * 0.6 + dy * dy * 0.4), 1.4);
                double n = (rnd.NextDouble() + rnd.NextDouble() - 1) * grain;
                int i = (y * w + x) * 4;
                for (int c = 0; c < 3; c++)
                {
                    double val = px[i + c] * v + n;
                    px[i + c] = (byte)(val < 0 ? 0 : (val > 255 ? 255 : val));
                }
                px[i + 3] = 255;
            }
        SetBytes(b, px);
    }

    // ---- lettering ----------------------------------------------------------------------------
    // The name, after the game's logo: block letters 18 units high with strokes 6 wide, a bracket
    // above and below the second "a". Outlines are in units, x from the left of the H and y from
    // the top of the upper bracket; the whole is MarkW x MarkH.
    const float MarkW = 163, MarkH = 36;
    static readonly float[] oH = { 0, 9, 6, 9, 6, 15, 15, 15, 15, 9, 21, 9, 21, 27, 15, 27, 15, 21, 6, 21, 6, 27, 0, 27 };
    static readonly float[] oA = { 4.5f, 9, 22, 9, 22, 27, 16, 27, 16, 14, 6, 14, 6, 22, 15, 22, 15, 27, 0, 27, 0, 13.5f };
    static readonly float[] oR = { 4.5f, 9, 16, 9, 16, 14, 6, 14, 6, 27, 0, 27, 0, 13.5f };
    static readonly float[] oD = { 0, 9, 17.5f, 9, 22, 13.5f, 22, 27, 0, 27, 0, 22, 16, 22, 16, 14, 6, 14, 6, 21, 0, 21 };
    static readonly float[] oW1 = { 0, 9, 6, 9, 6, 22, 13, 22, 13, 27, 5.5f, 27, 0, 21.5f };
    static readonly float[] oW2 = { 13, 9, 19, 9, 19, 22, 26, 22, 26, 9, 32, 9, 32, 23.5f, 28.5f, 27, 18.5f, 27, 13, 21.5f };
    static readonly float[] oBracket = { 123.5f, 0, 146.5f, 0, 150, 3.5f, 150, 7, 145, 7, 145, 4, 125, 4, 125, 7, 120, 7, 120, 3.5f };

    // fills one outline at (left, top), `dx` units along; `flip` turns it over top to bottom
    static void Outline(Graphics g, Brush b, float[] o, float left, float top, float u, float dx, bool flip)
    {
        PointF[] pts = new PointF[o.Length / 2];
        for (int i = 0; i < pts.Length; i++)
            pts[i] = new PointF(left + (o[2 * i] + dx) * u, top + (flip ? MarkH - o[2 * i + 1] : o[2 * i + 1]) * u);
        g.FillPolygon(b, pts);
    }

    // RESET: each letter is a few straight strokes on a grid 6 units high (y down), corners cut at
    // 45 degrees, drawn with a pen ResetPen units wide.
    class Glyph
    {
        public float W;
        public float[][] Lines;
        public int Flat = -1;      // a stroke whose ends are cut off flat instead of reaching half a pen width further
    }
    const float ResetPen = 1.6f;
    static Dictionary<char, Glyph> glyphs = MakeGlyphs();
    static Glyph G(float w, params float[][] lines) { Glyph g = new Glyph(); g.W = w; g.Lines = lines; return g; }
    static Dictionary<char, Glyph> MakeGlyphs()
    {
        Dictionary<char, Glyph> d = new Dictionary<char, Glyph>();
        d['R'] = G(4, new float[] { 0, 6, 0, 0, 3, 0, 4, 1, 4, 2.6f, 3, 3.6f, 0, 3.6f }, new float[] { 2.0f, 3.6f, 4.08f, 6.9f });
        d['R'].Flat = 1;
        d['E'] = G(4, new float[] { 4, 0, 0, 0, 0, 6, 4, 6 }, new float[] { 0, 3, 3.1f, 3 });
        d['S'] = G(4, new float[] { 4, 0, 1, 0, 0, 1, 0, 2, 1, 3, 3, 3, 4, 4, 4, 5, 3, 6, 0, 6 });
        d['T'] = G(4, new float[] { 0, 0, 4, 0 }, new float[] { 2, 0, 2, 6 });
        return d;
    }
    static float WordWidth(string s, float u, float gap)
    {
        float w = 0;
        foreach (char ch in s) w += glyphs[ch].W * u + gap;
        return w - gap;
    }
    // x, y: the top left of the strokes' centre lines; the ink reaches half a pen width further out
    static void DrawWord(Graphics g, string s, float x, float y, float u, float gap, Brush ink)
    {
        float t = ResetPen * u, cx = x;
        foreach (char ch in s)
        {
            Glyph gl = glyphs[ch];
            GraphicsState st = g.Save();
            g.SetClip(new RectangleF(cx - t / 2, y - t / 2, gl.W * u + t, 6 * u + t), CombineMode.Intersect);
            for (int i = 0; i < gl.Lines.Length; i++)
            {
                float[] l = gl.Lines[i];
                PointF[] pts = new PointF[l.Length / 2];
                for (int j = 0; j < pts.Length; j++) pts[j] = new PointF(cx + l[2 * j] * u, y + l[2 * j + 1] * u);
                using (Pen p = new Pen(ink, t))
                {
                    p.LineJoin = LineJoin.Miter;
                    p.MiterLimit = 8;
                    p.StartCap = i == gl.Flat ? LineCap.Flat : LineCap.Square;
                    p.EndCap = i == gl.Flat ? LineCap.Flat : LineCap.Square;
                    g.DrawLines(p, pts);
                }
            }
            g.Restore(st);
            cx += gl.W * u + gap;
        }
    }

    // The whole name: the letters, the two brackets, and RESET in the band of the lower bracket
    // with a rule running from it to the bracket. u: the size of one unit.
    static void DrawBlock(Graphics g, float left, float top, float u, Brush ink, Brush accent)
    {
        Outline(g, ink, oH, left, top, u, 0, false);
        Outline(g, ink, oA, left, top, u, 23, false);
        Outline(g, ink, oR, left, top, u, 47, false);
        Outline(g, ink, oD, left, top, u, 65, false);
        Outline(g, ink, oW1, left, top, u, 89, false);
        Outline(g, ink, oW2, left, top, u, 89, false);
        Outline(g, ink, oA, left, top, u, 123, false);
        Outline(g, ink, oR, left, top, u, 147, false);
        Outline(g, accent, oBracket, left, top, u, 0, false);
        Outline(g, accent, oBracket, left, top, u, 0, true);

        float v = 7 * u / (6 + ResetPen), t = ResetPen * v, gap = 3.6f * v;   // 7 units high, as the bracket's band is
        DrawWord(g, "RESET", left + t / 2, top + 29 * u + t / 2, v, gap, accent);
        float end = WordWidth("RESET", v, gap) + t + 3.5f * u, ruleH = 0.9f * u;
        g.FillRectangle(accent, left + end, top + 32.5f * u - ruleH / 2, 116.5f * u - end, ruleH);
    }

    // the name with a soft shadow, centred on cx, `inkW` wide and starting at `top`
    static void Wordmark(Bitmap b, float cx, float top, float inkW, double shadow)
    {
        int W = b.Width, H = b.Height;
        float u = inkW / MarkW, left = cx - inkW / 2;
        if (shadow > 0)
            using (Bitmap sh = new Bitmap(W, H, PixelFormat.Format32bppArgb))
            {
                using (Graphics g = Graphics.FromImage(sh))
                using (SolidBrush k = new SolidBrush(Color.Black))
                {
                    g.SmoothingMode = SmoothingMode.AntiAlias;
                    g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                    DrawBlock(g, left, top + 0.8f * u, u, k, k);
                }
                byte[] px = GetBytes(sh);
                Blur(px, W, H, Math.Max(2, (int)(1.5f * u)));
                for (int i = 3; i < px.Length; i += 4) { int a = (int)(px[i] * shadow); px[i] = (byte)(a > 255 ? 255 : a); px[i - 1] = px[i - 2] = px[i - 3] = 0; }
                SetBytes(sh, px);
                using (Graphics g = Graphics.FromImage(b)) g.DrawImageUnscaled(sh, 0, 0);
            }
        using (Graphics g = Graphics.FromImage(b))
        using (SolidBrush ink = new SolidBrush(C(0xFFFBF0)))       // the logo's own two colours
        using (SolidBrush accent = new SolidBrush(C(0xF78421)))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            DrawBlock(g, left, top, u, ink, accent);
        }
    }

    static void SaveOpaque(Bitmap b, string path)
    {
        using (Bitmap o = new Bitmap(b.Width, b.Height, PixelFormat.Format24bppRgb))
        {
            using (Graphics g = Graphics.FromImage(o)) g.DrawImageUnscaled(b, 0, 0);
            o.Save(path, ImageFormat.Png);
        }
    }

    // ---- the four pictures --------------------------------------------------------------------
    public static void Background(string path)
    {
        float[][] crafts = new float[][] { new float[] { 0.385f, 0.315f, 14, 1 }, new float[] { 0.455f, 0.215f, 8, 1 }, new float[] { 0.84f, 0.26f, 6, -1 } };
        using (Bitmap b = Scene(1920, 620, 0.585, 0.71, 1.0, 11, 0.63, true, 1.0, crafts, new float[] { 0.175f, 0.30f, 112, -14 }))
        {
            Finish(b, 11, 0.5, 2.2);
            SaveOpaque(b, path);
        }
    }
    public static void Header(string path)
    {
        // the lettering takes the top half; the settlement is kept low and the craft fly either side of it
        float[][] crafts = new float[][] { new float[] { 0.125f, 0.60f, 11, 1 }, new float[] { 0.875f, 0.555f, 8, -1 } };
        using (Bitmap b = Scene(920, 430, 0.765, 0.76, 0.62, 23, 0.62, false, 0.75, crafts, null))
        {
            Finish(b, 23, 0.55, 2.2);
            Wordmark(b, 460, 50, 690, 0.85);
            SaveOpaque(b, path);
        }
    }
    public static void Cover(string path)
    {
        float[][] crafts = new float[][] { new float[] { 0.30f, 0.64f, 13, 1 }, new float[] { 0.47f, 0.575f, 8, 1 } };
        using (Bitmap b = Scene(600, 900, 0.725, 0.60, 0.88, 37, 0.56, true, 1.0, crafts, new float[] { 0.655f, 0.495f, 84, -16 }))
        {
            Finish(b, 37, 0.6, 2.2);
            Wordmark(b, 300, 204, 530, 0.85);
            SaveOpaque(b, path);
        }
    }
    public static void Logo(string path)
    {
        float inkW = 1200, u = inkW / MarkW;
        int H = (int)Math.Ceiling(MarkH * u) + 2 * 36;
        using (Bitmap b = new Bitmap(1280, H, PixelFormat.Format32bppArgb))
        {
            using (Graphics g = Graphics.FromImage(b)) g.Clear(Color.Transparent);
            Wordmark(b, 640, 36, inkW, 0.55);
            b.Save(path, ImageFormat.Png);
        }
    }

    // ---- the icon ---------------------------------------------------------------------------------
    // The game's emblem, a skull over two brackets, on a dark tile: the skull in the logo's cream
    // and the brackets in its orange. Outlines are in units, x from the centre line and y from the
    // top of the skull; the emblem is 97 wide and 100 high.
    static readonly float[] eSkull = { -17, 0, 17, 0, 34, 17, 34, 43, 18, 43, 12, 61, 6, 43, 0, 61, -6, 43, -12, 61, -18, 43, -34, 43, -34, 17 };
    static readonly float[] eSlot = { -5, 5, 5, 5, 5, 21, -5, 21 };
    static readonly float[] eEye = { 16.5f, 16, 22.5f, 16, 22.5f, 26.5f, 14, 35, 2, 35, 2, 26, 16.5f, 26 };
    static readonly float[] eBracket = { -48.5f, 50, -28.5f, 50, -28.5f, 65, 28.5f, 65, 28.5f, 50, 48.5f, 50, 48.5f, 59.5f, 35, 73, -35, 73, -48.5f, 59.5f };
    const float EmblemW = 97, EmblemH = 100;

    static PointF[] Shape(float[] o, float cx, float top, float u, bool mirror, bool flip)
    {
        PointF[] pts = new PointF[o.Length / 2];
        for (int i = 0; i < pts.Length; i++)
            pts[i] = new PointF(cx + (mirror ? -o[2 * i] : o[2 * i]) * u, top + (flip ? 150 - o[2 * i + 1] : o[2 * i + 1]) * u);
        return pts;
    }
    static void Emblem(Graphics g, float cx, float top, float u, Brush skull, Brush brackets, bool slot)
    {
        using (GraphicsPath p = new GraphicsPath(FillMode.Alternate))
        {
            p.AddPolygon(Shape(eSkull, cx, top, u, false, false));   // the slot and the eyes are holes in it
            if (slot) p.AddPolygon(Shape(eSlot, cx, top, u, false, false));
            p.AddPolygon(Shape(eEye, cx, top, u, false, false));
            p.AddPolygon(Shape(eEye, cx, top, u, true, false));
            g.FillPath(skull, p);
        }
        g.FillPolygon(brackets, Shape(eBracket, cx, top, u, false, false));
        g.FillPolygon(brackets, Shape(eBracket, cx, top, u, false, true));   // the lower one is the upper one turned over
    }

    // One size of the icon, drawn eight times larger and scaled down.
    static Bitmap IconImage(int size)
    {
        const int ss = 8;
        int n = size * ss;
        bool small = size < 48;                       // small sizes use every pixel: no margin round the tile
        bool tiny = size < 32;                        // and the smallest leave out the slot in the forehead, which would only be a smudge
        float inset = small ? 0 : n * 0.03f, side = n - 2 * inset, radius = side * 0.21f;
        Bitmap fin = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (Bitmap big = new Bitmap(n, n, PixelFormat.Format32bppArgb))
        {
            using (Graphics g = Graphics.FromImage(big))
            using (GraphicsPath tile = new GraphicsPath())
            {
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                g.Clear(Color.Transparent);
                float d = radius * 2, x0 = inset, y0 = inset, x1 = inset + side, y1 = inset + side;
                tile.AddArc(x0, y0, d, d, 180, 90);
                tile.AddArc(x1 - d, y0, d, d, 270, 90);
                tile.AddArc(x1 - d, y1 - d, d, d, 0, 90);
                tile.AddArc(x0, y1 - d, d, d, 90, 90);
                tile.CloseFigure();
                using (LinearGradientBrush b = new LinearGradientBrush(new PointF(0, y0 - 1), new PointF(0, y1 + 1), C(0x30211A), C(0x120D0C)))
                    g.FillPath(b, tile);
                GraphicsState st = g.Save();
                g.SetClip(tile, CombineMode.Intersect);
                Glow(g, n * 0.5f, n * 0.62f, side * 0.62f, side * 0.5f, C(0xF78421, 46));   // a little of the dusk behind the emblem
                g.Restore(st);
                using (Pen edge = new Pen(small ? C(0x46332A) : C(0x5A3F30), small ? ss * 0.5f : n / 64f))
                {
                    edge.Alignment = PenAlignment.Inset;
                    g.DrawPath(edge, tile);
                }
                float u = side * (tiny ? 0.82f : small ? 0.76f : 0.68f) / EmblemH;
                using (LinearGradientBrush skull = new LinearGradientBrush(new PointF(0, (n - EmblemH * u) / 2 - 1), new PointF(0, (n + EmblemH * u) / 2 + 1), C(0xFFFBF0), C(0xEADFCB)))
                using (SolidBrush brackets = new SolidBrush(C(0xF78421)))
                    Emblem(g, n / 2f, (n - EmblemH * u) / 2, u, skull, brackets, !tiny);
            }
            using (Graphics g = Graphics.FromImage(fin))
            using (ImageAttributes ia = new ImageAttributes())
            {
                ia.SetWrapMode(WrapMode.TileFlipXY);
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                g.CompositingMode = CompositingMode.SourceCopy;
                g.DrawImage(big, new Rectangle(0, 0, size, size), 0, 0, n, n, GraphicsUnit.Pixel, ia);
            }
        }
        return fin;
    }

    // One picture of an .ico file in the classic form: a 32-bit bitmap, bottom row first, followed
    // by a one-bit mask of the fully transparent pixels.
    static byte[] IconDib(Bitmap b)
    {
        int s = b.Width, maskStride = ((s + 31) / 32) * 4;
        byte[] px = GetBytes(b);
        using (MemoryStream m = new MemoryStream())
        using (BinaryWriter w = new BinaryWriter(m))
        {
            w.Write(40); w.Write(s); w.Write(s * 2); w.Write((short)1); w.Write((short)32);
            w.Write(0); w.Write(s * s * 4 + maskStride * s); w.Write(0); w.Write(0); w.Write(0); w.Write(0);
            for (int y = s - 1; y >= 0; y--) w.Write(px, y * s * 4, s * 4);
            byte[] mask = new byte[maskStride];
            for (int y = s - 1; y >= 0; y--)
            {
                Array.Clear(mask, 0, mask.Length);
                for (int x = 0; x < s; x++) if (px[(y * s + x) * 4 + 3] == 0) mask[x / 8] |= (byte)(0x80 >> (x % 8));
                w.Write(mask);
            }
            w.Flush();
            return m.ToArray();
        }
    }
    static readonly int[] IconSizes = { 16, 20, 24, 32, 40, 48, 64, 256 };

    // The .ico (every size; the largest stored as a PNG, as Windows expects) and the 256 pixel picture.
    public static void Icon(string icoPath, string pngPath)
    {
        List<byte[]> images = new List<byte[]>();
        foreach (int size in IconSizes)
            using (Bitmap b = IconImage(size))
            {
                if (size < 256) { images.Add(IconDib(b)); continue; }
                using (MemoryStream m = new MemoryStream()) { b.Save(m, ImageFormat.Png); images.Add(m.ToArray()); }
                b.Save(pngPath, ImageFormat.Png);
            }
        using (FileStream f = File.Create(icoPath))
        using (BinaryWriter w = new BinaryWriter(f))
        {
            w.Write((short)0); w.Write((short)1); w.Write((short)IconSizes.Length);
            int at = 6 + 16 * IconSizes.Length;
            for (int i = 0; i < IconSizes.Length; i++)
            {
                byte dim = (byte)(IconSizes[i] >= 256 ? 0 : IconSizes[i]);
                w.Write(dim); w.Write(dim); w.Write((byte)0); w.Write((byte)0); w.Write((short)1); w.Write((short)32);
                w.Write(images[i].Length); w.Write(at);
                at += images[i].Length;
            }
            foreach (byte[] image in images) w.Write(image);
        }
    }

    // Every size of the icon, enlarged without smoothing, on a dark and on a light strip.
    public static void IconSheet(string path)
    {
        const int cell = 272, zoomTo = 256;
        using (Bitmap sheet = new Bitmap(cell * IconSizes.Length, cell * 2 + 80 * 2, PixelFormat.Format24bppRgb))
        {
            using (Graphics g = Graphics.FromImage(sheet))
            {
                g.InterpolationMode = InterpolationMode.NearestNeighbor;
                g.PixelOffsetMode = PixelOffsetMode.Half;
                for (int row = 0; row < 2; row++)
                {
                    int top = row * (cell + 80);
                    using (SolidBrush back = new SolidBrush(row == 0 ? C(0x202020) : C(0xF3F3F3)))
                        g.FillRectangle(back, 0, top, sheet.Width, cell + 80);
                    for (int i = 0; i < IconSizes.Length; i++)
                        using (Bitmap b = IconImage(IconSizes[i]))
                        {
                            int zoom = Math.Max(1, zoomTo / IconSizes[i]), shown = IconSizes[i] * zoom;
                            g.DrawImage(b, new Rectangle(i * cell + (cell - shown) / 2, top + (cell - shown) / 2, shown, shown), 0, 0, b.Width, b.Height, GraphicsUnit.Pixel);
                            g.DrawImage(b, new Rectangle(i * cell + (cell - IconSizes[i]) / 2, top + cell + (80 - Math.Min(64, IconSizes[i])) / 2, Math.Min(64, IconSizes[i]), Math.Min(64, IconSizes[i])), 0, 0, b.Width, b.Height, GraphicsUnit.Pixel);
                        }
                }
            }
            sheet.Save(path, ImageFormat.Png);
        }
    }
}
'@

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
[Art]::Background((Join-Path $Out 'background-1920x620.png'))
[Art]::Header((Join-Path $Out 'header-920x430.png'))
[Art]::Cover((Join-Path $Out 'cover-600x900.png'))
[Art]::Logo((Join-Path $Out 'logo.png'))
$Ico = [System.IO.Path]::GetFullPath($Ico)
[Art]::Icon($Ico, (Join-Path $Out 'icon-256.png'))
if ($Sheet) { [Art]::IconSheet([System.IO.Path]::GetFullPath($Sheet)) }
Get-ChildItem $Out -Filter *.png | ForEach-Object {
    $img = [System.Drawing.Image]::FromFile($_.FullName)
    '{0}  {1} x {2}  {3:N0} bytes' -f $_.Name, $img.Width, $img.Height, $_.Length
    $img.Dispose()
}
'{0}  {1:N0} bytes' -f (Split-Path $Ico -Leaf), (Get-Item $Ico).Length
