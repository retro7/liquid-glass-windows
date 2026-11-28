// Liquid Glass for Windows - fidelity tools: frame extraction, backdrop reconstruction, metrics.
// Loaded by compare.ps1 with Add-Type (Windows PowerShell 5.1, so C# 5: no string interpolation).
// https://github.com/retro7/liquid-glass-windows - MIT License

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace LgFidelity
{
    // An 8-bit sRGB image, RGB order, rows top to bottom.
    public class Img
    {
        public int W, H;
        public byte[] P;

        public Img(int w, int h) { W = w; H = h; P = new byte[w * h * 3]; }

        public static Img Load(string path)
        {
            using (var b = new Bitmap(path))
            {
                var img = new Img(b.Width, b.Height);
                var d = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
                var row = new byte[d.Stride];
                for (int y = 0; y < b.Height; y++)
                {
                    Marshal.Copy(d.Scan0 + y * d.Stride, row, 0, d.Stride);
                    for (int x = 0; x < b.Width; x++)
                    {
                        int o = (y * b.Width + x) * 3;
                        img.P[o] = row[x * 3 + 2]; img.P[o + 1] = row[x * 3 + 1]; img.P[o + 2] = row[x * 3];
                    }
                }
                b.UnlockBits(d);
                return img;
            }
        }

        public void Save(string path)
        {
            using (var b = new Bitmap(W, H, PixelFormat.Format24bppRgb))
            {
                var d = b.LockBits(new Rectangle(0, 0, W, H), ImageLockMode.WriteOnly, PixelFormat.Format24bppRgb);
                var row = new byte[d.Stride];
                for (int y = 0; y < H; y++)
                {
                    for (int x = 0; x < W; x++)
                    {
                        int o = (y * W + x) * 3;
                        row[x * 3 + 2] = P[o]; row[x * 3 + 1] = P[o + 1]; row[x * 3] = P[o + 2];
                    }
                    Marshal.Copy(row, 0, d.Scan0 + y * d.Stride, d.Stride);
                }
                b.UnlockBits(d);
                b.Save(path, ImageFormat.Png);
            }
        }

        public Img Crop(int x0, int y0, int w, int h)
        {
            var r = new Img(w, h);
            for (int y = 0; y < h; y++) Buffer.BlockCopy(P, ((y0 + y) * W + x0) * 3, r.P, y * w * 3, w * 3);
            return r;
        }

        public float Luma(int x, int y)
        {
            int o = (y * W + x) * 3;
            return 0.2126f * P[o] + 0.7152f * P[o + 1] + 0.0722f * P[o + 2];
        }

        public float[] LumaPlane()
        {
            var l = new float[W * H];
            for (int i = 0; i < W * H; i++) l[i] = 0.2126f * P[i * 3] + 0.7152f * P[i * 3 + 1] + 0.0722f * P[i * 3 + 2];
            return l;
        }
    }

    public class Registration
    {
        public double Time;      // time of the source frame, seconds
        public int Shift;        // target row y shows what the source showed at row y - Shift
        public double Error;     // mean absolute luma difference over the matched rows (0-255)
        public Img Source;
    }

    public static class Tools
    {
        // Decodes frames from a video with ffmpeg as raw RGB24. `vf` is the filter chain that turns the
        // recording into display-referred sRGB (the recordings are HDR); the frame size is W x H.
        static Process StartFfmpeg(string ffmpeg, string video, double start, double duration, double fps, string vf)
        {
            var args = new StringBuilder();
            args.Append("-v error -ss ").Append(start.ToString("0.###", CultureInfo.InvariantCulture));
            if (duration > 0) args.Append(" -t ").Append(duration.ToString("0.###", CultureInfo.InvariantCulture));
            args.Append(" -i \"").Append(video).Append("\" -vf \"");
            if (fps > 0) args.Append("fps=").Append(fps.ToString("0.###", CultureInfo.InvariantCulture)).Append(",");
            args.Append(vf).Append("\"");
            if (duration <= 0) args.Append(" -frames:v 1");
            args.Append(" -f rawvideo -pix_fmt rgb24 pipe:1");
            var psi = new ProcessStartInfo(ffmpeg, args.ToString());
            psi.UseShellExecute = false;
            psi.RedirectStandardOutput = true;
            psi.CreateNoWindow = true;
            return Process.Start(psi);
        }

        static bool ReadFrame(Stream s, Img img)
        {
            int got = 0;
            while (got < img.P.Length)
            {
                int n = s.Read(img.P, got, img.P.Length - got);
                if (n <= 0) return false;
                got += n;
            }
            return true;
        }

        public static Img ExtractFrame(string ffmpeg, string video, double t, string vf, int w, int h)
        {
            using (var p = StartFfmpeg(ffmpeg, video, t, 0, 0, vf))
            {
                var img = new Img(w, h);
                bool ok = ReadFrame(p.StandardOutput.BaseStream, img);
                p.WaitForExit();
                if (!ok) throw new Exception("ffmpeg returned no frame at " + t.ToString(CultureInfo.InvariantCulture) + " s");
                return img;
            }
        }

        // Mean absolute luma difference between target rows [y0, y1) and source rows shifted by `shift`,
        // sampled every `step` pixels.
        static double RowError(float[] tl, float[] sl, int w, int y0, int y1, int shift, int step)
        {
            double sum = 0;
            long n = 0;
            for (int y = y0; y < y1; y += step)
            {
                int ty = y * w, sy = (y - shift) * w;
                for (int x = 0; x < w; x += step) { sum += Math.Abs(tl[ty + x] - sl[sy + x]); n++; }
            }
            return n > 0 ? sum / n : 1e9;
        }

        // Finds, among the frames between t0 and t1, the one whose content (scrolled by some vertical
        // shift) best matches the target's rows [matchY0, matchY1). Only shifts that move the rows
        // [needY0, H) of the target into the clean part of the source [cleanY0, cleanY1) are accepted:
        // those rows are what lies behind the glass in the target and must be visible in the source.
        public static Registration FindSource(string ffmpeg, string video, Img target, double t0, double t1, double fps,
                                              string vf, int matchY0, int matchY1, int needY0, int cleanY0, int cleanY1)
        {
            int w = target.W, h = target.H;
            var tl = target.LumaPlane();
            int minShift = h - cleanY1, maxShift = Math.Min(needY0 - cleanY0, matchY0);
            if (minShift > maxShift) throw new Exception("no shift can expose the rows behind the glass");
            Registration best = null;
            using (var p = StartFfmpeg(ffmpeg, video, Math.Max(0, t0), t1 - Math.Max(0, t0), fps, vf))
            {
                var s = p.StandardOutput.BaseStream;
                int index = 0;
                while (true)
                {
                    var img = new Img(w, h);
                    if (!ReadFrame(s, img)) break;
                    double time = Math.Max(0, t0) + index / fps;
                    index++;
                    var sl = img.LumaPlane();
                    // coarse search, then refine around the best coarse shift at full resolution
                    int bestShift = -1;
                    double bestErr = 1e9;
                    for (int d = minShift; d <= maxShift; d += 2)
                    {
                        double e = RowError(tl, sl, w, matchY0, matchY1, d, 6);
                        if (e < bestErr) { bestErr = e; bestShift = d; }
                    }
                    for (int d = Math.Max(minShift, bestShift - 3); d <= Math.Min(maxShift, bestShift + 3); d++)
                    {
                        double e = RowError(tl, sl, w, matchY0, matchY1, d, 1);
                        if (d == Math.Max(minShift, bestShift - 3) || e < bestErr) { bestErr = e; bestShift = d; }
                    }
                    if (best == null || bestErr < best.Error)
                    {
                        best = new Registration();
                        best.Time = time; best.Shift = bestShift; best.Error = bestErr; best.Source = img;
                    }
                }
                p.WaitForExit();
            }
            if (best == null) throw new Exception("ffmpeg returned no frames");
            return best;
        }

        // The target with rows [splitY, H) replaced by the source's rows shifted by the registration.
        public static Img Reconstruct(Img target, Registration r, int splitY)
        {
            var o = new Img(target.W, target.H);
            Buffer.BlockCopy(target.P, 0, o.P, 0, splitY * target.W * 3);
            for (int y = splitY; y < target.H; y++)
                Buffer.BlockCopy(r.Source.P, (y - r.Shift) * target.W * 3, o.P, y * target.W * 3, target.W * 3);
            return o;
        }

        // ------------------------------------------------------------------ metrics

        // Signed distance to a capsule-cornered box (radius = half the smaller side), in pixels.
        static float SdBar(float px, float py, float cx, float cy, float hw, float hh, float r)
        {
            float qx = Math.Abs(px - cx) - hw + r, qy = Math.Abs(py - cy) - hh + r;
            float ox = Math.Max(qx, 0), oy = Math.Max(qy, 0);
            return (float)Math.Sqrt(ox * ox + oy * oy) + Math.Min(Math.Max(qx, qy), 0) - r;
        }

        static float[] Blur(float[] src, int w, int h)
        {
            // separable Gaussian, sigma 1.5, radius 5 (the usual SSIM window)
            var k = new float[11];
            float ks = 0;
            for (int i = -5; i <= 5; i++) { k[i + 5] = (float)Math.Exp(-i * i / (2 * 1.5 * 1.5)); ks += k[i + 5]; }
            for (int i = 0; i < 11; i++) k[i] /= ks;
            var tmp = new float[w * h];
            var dst = new float[w * h];
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    float a = 0;
                    for (int i = -5; i <= 5; i++) a += k[i + 5] * src[y * w + Math.Min(Math.Max(x + i, 0), w - 1)];
                    tmp[y * w + x] = a;
                }
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    float a = 0;
                    for (int i = -5; i <= 5; i++) a += k[i + 5] * tmp[Math.Min(Math.Max(y + i, 0), h - 1) * w + x];
                    dst[y * w + x] = a;
                }
            return dst;
        }

        static float[] Ssim(float[] a, float[] b, int w, int h)
        {
            int n = w * h;
            var aa = new float[n]; var bb = new float[n]; var ab = new float[n];
            for (int i = 0; i < n; i++) { aa[i] = a[i] * a[i]; bb[i] = b[i] * b[i]; ab[i] = a[i] * b[i]; }
            var ma = Blur(a, w, h); var mb = Blur(b, w, h);
            var saa = Blur(aa, w, h); var sbb = Blur(bb, w, h); var sab = Blur(ab, w, h);
            const float c1 = 6.5025f, c2 = 58.5225f; // (0.01 * 255)^2, (0.03 * 255)^2
            var s = new float[n];
            for (int i = 0; i < n; i++)
            {
                float va = saa[i] - ma[i] * ma[i], vb = sbb[i] - mb[i] * mb[i], cov = sab[i] - ma[i] * mb[i];
                s[i] = ((2 * ma[i] * mb[i] + c1) * (2 * cov + c2)) / ((ma[i] * ma[i] + mb[i] * mb[i] + c1) * (va + vb + c2));
            }
            return s;
        }

        // Compares `ours` with `real` (same size) inside three regions around the bar given in pixels:
        //   rim  : inside the bar, within rimWidth of its edge
        //   body : inside the bar, deeper than rimWidth
        //   ring : outside the bar, within ringWidth (shadow, outline, scroll edge effect)
        // Rectangles in `exclude` (x, y, w, h, repeated) are left out of every region (icons, labels).
        // Writes a difference heat map and a picture of the regions, returns JSON.
        public static string Compare(Img real, Img ours, float bx, float by, float bw, float bh, float rimWidth,
                                     float ringWidth, int[] exclude, string diffPath, string regionsPath)
        {
            if (real.W != ours.W || real.H != ours.H) throw new Exception("image sizes differ");
            int w = real.W, h = real.H;
            var la = real.LumaPlane();
            var lb = ours.LumaPlane();
            var ssim = Ssim(la, lb, w, h);
            string[] names = { "rim", "body", "ring" };
            var sumAbs = new double[3]; var sumBias = new double[3]; var sumSsim = new double[3]; var count = new long[3];
            var region = new int[w * h];
            var diff = new Img(w, h);
            var reg = new Img(w, h);
            float cx = bx + bw * 0.5f, cy = by + bh * 0.5f, r = Math.Min(bw, bh) * 0.5f;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    int i = y * w + x;
                    float d = SdBar(x + 0.5f, y + 0.5f, cx, cy, bw * 0.5f, bh * 0.5f, r);
                    int k = d < -rimWidth ? 1 : d < 0 ? 0 : d < ringWidth ? 2 : -1;
                    for (int e = 0; e + 3 < exclude.Length && k >= 0; e += 4)
                        if (x >= exclude[e] && x < exclude[e] + exclude[e + 2] && y >= exclude[e + 1] && y < exclude[e + 1] + exclude[e + 3]) k = -1;
                    region[i] = k;
                    int o = i * 3;
                    float dl = lb[i] - la[i];
                    // heat map: blue = ours darker, red = ours brighter, 4x amplified, over a dim copy
                    byte g0 = (byte)(real.P[o + 1] / 4);
                    float m = Math.Min(Math.Abs(dl) * 4, 255);
                    diff.P[o] = (byte)(dl > 0 ? m : g0 / 2); diff.P[o + 1] = g0; diff.P[o + 2] = (byte)(dl < 0 ? m : g0 / 2);
                    reg.P[o] = (byte)(real.P[o] / 3 + (k == 0 ? 160 : 0)); reg.P[o + 1] = (byte)(real.P[o + 1] / 3 + (k == 1 ? 160 : 0));
                    reg.P[o + 2] = (byte)(real.P[o + 2] / 3 + (k == 2 ? 160 : 0));
                    if (k < 0) continue;
                    int ad = Math.Abs(real.P[o] - ours.P[o]) + Math.Abs(real.P[o + 1] - ours.P[o + 1]) + Math.Abs(real.P[o + 2] - ours.P[o + 2]);
                    sumAbs[k] += ad / 3.0; sumBias[k] += dl; sumSsim[k] += ssim[i]; count[k]++;
                }
            if (diffPath != null) diff.Save(diffPath);
            if (regionsPath != null) reg.Save(regionsPath);
            var sb = new StringBuilder("{");
            for (int k = 0; k < 3; k++)
            {
                double c = Math.Max(count[k], 1);
                if (k > 0) sb.Append(",");
                sb.AppendFormat(CultureInfo.InvariantCulture, "\"{0}\":{{\"mae\":{1:0.00},\"bias\":{2:0.00},\"ssim\":{3:0.0000},\"pixels\":{4}}}",
                                names[k], sumAbs[k] / c, sumBias[k] / c, sumSsim[k] / c, count[k]);
            }
            sb.Append("}");
            return sb.ToString();
        }

        // How the glass maps the brightness of what is behind it: over 16 x 16 blocks of the body (deeper
        // than `inset` from the edge, outside `exclude`), the mean luma of `glass` against the mean luma of
        // `backdrop`, as a least-squares line plus averages per backdrop brightness band. Returns JSON.
        public static string ToneFit(Img backdrop, Img glass, float bx, float by, float bw, float bh, float inset, int[] exclude)
        {
            var xs = new List<double>(); var ys = new List<double>();
            float cx = bx + bw * 0.5f, cy = by + bh * 0.5f, r = Math.Min(bw, bh) * 0.5f;
            for (int y = (int)by; y + 16 <= (int)(by + bh); y += 16)
                for (int x = (int)bx; x + 16 <= (int)(bx + bw); x += 16)
                {
                    bool ok = SdBar(x, y, cx, cy, bw * 0.5f, bh * 0.5f, r) < -inset && SdBar(x + 16, y + 16, cx, cy, bw * 0.5f, bh * 0.5f, r) < -inset
                           && SdBar(x + 16, y, cx, cy, bw * 0.5f, bh * 0.5f, r) < -inset && SdBar(x, y + 16, cx, cy, bw * 0.5f, bh * 0.5f, r) < -inset;
                    for (int e = 0; e + 3 < exclude.Length && ok; e += 4)
                        if (x + 16 > exclude[e] && x < exclude[e] + exclude[e + 2] && y + 16 > exclude[e + 1] && y < exclude[e + 1] + exclude[e + 3]) ok = false;
                    if (!ok) continue;
                    double sb = 0, sg = 0;
                    for (int yy = y; yy < y + 16; yy++)
                        for (int xx = x; xx < x + 16; xx++) { sb += backdrop.Luma(xx, yy); sg += glass.Luma(xx, yy); }
                    xs.Add(sb / 256); ys.Add(sg / 256);
                }
            int n = xs.Count;
            if (n < 2) return "{\"blocks\":0}";
            double mx = 0, my = 0;
            for (int i = 0; i < n; i++) { mx += xs[i]; my += ys[i]; }
            mx /= n; my /= n;
            double sxy = 0, sxx = 0;
            for (int i = 0; i < n; i++) { sxy += (xs[i] - mx) * (ys[i] - my); sxx += (xs[i] - mx) * (xs[i] - mx); }
            double a = sxx > 0 ? sxy / sxx : 0, c = my - a * mx;
            var sb2 = new StringBuilder();
            sb2.AppendFormat(CultureInfo.InvariantCulture, "{{\"blocks\":{0},\"gain\":{1:0.0000},\"offset\":{2:0.00},\"bands\":[", n, a, c);
            double[] edges = { 0, 8, 20, 40, 70, 110, 160, 256 };
            for (int b = 0; b + 1 < edges.Length; b++)
            {
                double s1 = 0, s2 = 0; int k = 0;
                for (int i = 0; i < n; i++) if (xs[i] >= edges[b] && xs[i] < edges[b + 1]) { s1 += xs[i]; s2 += ys[i]; k++; }
                if (b > 0) sb2.Append(",");
                sb2.AppendFormat(CultureInfo.InvariantCulture, "{{\"from\":{0},\"to\":{1},\"n\":{2},\"backdrop\":{3:0.0},\"glass\":{4:0.0}}}",
                                 edges[b], edges[b + 1], k, k > 0 ? s1 / k : 0, k > 0 ? s2 / k : 0);
            }
            sb2.Append("]}");
            return sb2.ToString();
        }

        // Real above, ours below, then the heat map; for looking at by eye.
        public static void Stack(string[] paths, string outPath)
        {
            var imgs = new List<Img>();
            int w = 0, h = 0;
            foreach (var p in paths) { var i = Img.Load(p); imgs.Add(i); w = Math.Max(w, i.W); h += i.H + 6; }
            var o = new Img(w, h);
            int y0 = 0;
            foreach (var i in imgs)
            {
                for (int y = 0; y < i.H; y++) Buffer.BlockCopy(i.P, y * i.W * 3, o.P, (y0 + y) * w * 3, i.W * 3);
                y0 += i.H + 6;
            }
            o.Save(outPath);
        }
    }
}
