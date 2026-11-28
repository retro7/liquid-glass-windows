// Liquid Glass from C# (WinForms), through liquidglass.dll.
//
// A tab bar along the bottom: press and drag on it and the selection lifts off as a clear lens
// that follows the pointer; release to pick an item. The round glass follows the mouse when you
// drag it and flows into the bar when it gets close. Background and labels are drawn with
// ordinary System.Drawing code and handed to the library as images.

using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.Windows.Forms;
using LiquidGlass;

static class Program
{
    [STAThread]
    static void Main()
    {
        Application.SetHighDpiMode(HighDpiMode.PerMonitorV2);
        Application.EnableVisualStyles();
        Application.Run(new GlassForm());
    }
}

sealed class GlassForm : Form
{
    static readonly string[] Items = { "Home", "Browse", "Library", "Search" };
    const float ItemWidth = 92, BarHeight = 64, BarPad = 8;

    Host? _host;
    readonly System.Windows.Forms.Timer _timer = new() { Interval = 15 };
    int _selected;
    float _lensX, _lensAmount, _lensTarget;   // selection lens position and how lifted it is
    bool _onBar;
    PointF _blob = new(220, 200);
    bool _dragBlob;
    PointF _grab, _mouse;
    float _press;

    float Dpi => DeviceDpi / 96f;
    RectangleF Bar
    {
        get
        {
            float w = (Items.Length * ItemWidth + 2 * BarPad) * Dpi, h = BarHeight * Dpi;
            return new RectangleF((ClientSize.Width - w) / 2, ClientSize.Height - h - 28 * Dpi, w, h);
        }
    }
    float ItemX(int i) => Bar.X + (BarPad + ItemWidth * (i + 0.5f)) * Dpi;

    public GlassForm()
    {
        Text = "Liquid Glass from C#";
        ClientSize = new Size(960, 600);
        MinimumSize = new Size(560, 400);
        // the library draws every pixel of the window; WinForms must not paint over it
        SetStyle(ControlStyles.Opaque | ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint, true);
        _timer.Tick += (_, _) => RenderFrame();
    }

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        _host = new Host(Handle);
        Text += " - " + _host.AdapterName;
        _lensX = ItemX(_selected);
        UpdateImages();
        _timer.Start();
    }

    protected override void OnHandleDestroyed(EventArgs e)
    {
        _timer.Stop();
        _host?.Dispose();
        _host = null;
        base.OnHandleDestroyed(e);
    }

    protected override void OnResize(EventArgs e)
    {
        base.OnResize(e);
        if (_host != null && ClientSize.Width > 0 && ClientSize.Height > 0)
        {
            _lensX = ItemX(_selected);
            UpdateImages();
        }
    }

    // ---------------------------------------------------------------- images

    void UpdateImages()
    {
        if (_host == null || ClientSize.Width <= 0 || ClientSize.Height <= 0) return;
        using (var bmp = MakeBackdrop(ClientSize.Width, ClientSize.Height)) Upload(bmp, overlay: false);
        UpdateOverlay();
    }

    void UpdateOverlay()
    {
        if (_host == null) return;
        using var bmp = new Bitmap(ClientSize.Width, ClientSize.Height, PixelFormat.Format32bppPArgb);
        using var g = Graphics.FromImage(bmp);
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        using var font = new Font("Segoe UI Semibold", 11f * Dpi, GraphicsUnit.Pixel);
        using var iconFont = new Font("Segoe UI Emoji", 19f * Dpi, GraphicsUnit.Pixel);
        string[] icons = { "⌂", "◎", "▤", "⌕" };
        var bar = Bar;
        for (int i = 0; i < Items.Length; i++)
        {
            // labels are grey; the selected one is blue unless the lens is up (the lens colours
            // whatever it covers with its ink colour instead)
            bool sel = i == _selected && _lensTarget == 0;
            using var brush = new SolidBrush(sel ? Color.FromArgb(10, 132, 255) : Color.FromArgb(150, 255, 255, 255));
            var fmt = new StringFormat { Alignment = StringAlignment.Center };
            g.DrawString(icons[i], iconFont, brush, ItemX(i), bar.Y + 6 * Dpi, fmt);
            g.DrawString(Items[i], font, brush, ItemX(i), bar.Y + 40 * Dpi, fmt);
        }
        Upload(bmp, overlay: true);
    }

    static Bitmap MakeBackdrop(int w, int h)
    {
        var bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb);
        using var g = Graphics.FromImage(bmp);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAlias;
        using (var bg = new LinearGradientBrush(new Rectangle(0, 0, w, h), Color.FromArgb(40, 20, 90), Color.FromArgb(10, 90, 140), 35f))
            g.FillRectangle(bg, 0, 0, w, h);
        var rnd = new Random(7);
        Color[] cols = { Color.FromArgb(255, 55, 95), Color.FromArgb(255, 159, 10), Color.FromArgb(48, 209, 88), Color.FromArgb(10, 132, 255), Color.FromArgb(191, 90, 242) };
        for (int i = 0; i < 26; i++)
        {
            float r = rnd.Next(30, 140), x = rnd.Next(0, w), y = rnd.Next(0, h);
            using var b = new SolidBrush(cols[i % cols.Length]);
            g.FillEllipse(b, x - r, y - r, 2 * r, 2 * r);
        }
        using var big = new Font("Segoe UI", Math.Max(24, w / 9f), FontStyle.Bold, GraphicsUnit.Pixel);
        using var white = new SolidBrush(Color.White);
        g.DrawString("Liquid Glass", big, white, w * 0.06f, h * 0.18f);
        using var small = new Font("Segoe UI", Math.Max(12, w / 42f), GraphicsUnit.Pixel);
        g.DrawString("from C# through liquidglass.dll", small, white, w * 0.065f, h * 0.18f + big.Height);
        return bmp;
    }

    void Upload(Bitmap bmp, bool overlay)
    {
        var data = bmp.LockBits(new Rectangle(0, 0, bmp.Width, bmp.Height), ImageLockMode.ReadOnly, bmp.PixelFormat);
        try
        {
            if (overlay) _host!.SetOverlay(data.Scan0, bmp.Width, bmp.Height, data.Stride);
            else _host!.SetBackdrop(data.Scan0, bmp.Width, bmp.Height, data.Stride);
        }
        finally { bmp.UnlockBits(data); }
    }

    // ---------------------------------------------------------------- input

    protected override void OnMouseDown(MouseEventArgs e)
    {
        base.OnMouseDown(e);
        _mouse = e.Location;
        if (Bar.Contains(e.Location))
        {
            _onBar = true;
            _lensTarget = 1;
            UpdateOverlay();
        }
        else if (Math.Abs(e.X - _blob.X) < 70 * Dpi && Math.Abs(e.Y - _blob.Y) < 70 * Dpi)
        {
            _dragBlob = true;
            _grab = new PointF(_blob.X - e.X, _blob.Y - e.Y);
        }
        Capture = true;
    }

    protected override void OnMouseMove(MouseEventArgs e)
    {
        base.OnMouseMove(e);
        _mouse = e.Location;
        if (_dragBlob) _blob = new PointF(e.X + _grab.X, e.Y + _grab.Y);
    }

    protected override void OnMouseUp(MouseEventArgs e)
    {
        base.OnMouseUp(e);
        if (_onBar)
        {
            _selected = Math.Clamp((int)((e.X - Bar.X - BarPad * Dpi) / (ItemWidth * Dpi)), 0, Items.Length - 1);
            _lensTarget = 0;
            UpdateOverlay();
        }
        _onBar = _dragBlob = false;
        Capture = false;
    }

    // ---------------------------------------------------------------- frame

    void RenderFrame()
    {
        if (_host == null || ClientSize.Width <= 0 || ClientSize.Height <= 0) return;
        float s = Dpi;
        var bar = Bar;

        // simple easing towards where things should be
        float wantX = _onBar ? Math.Clamp(_mouse.X, ItemX(0), ItemX(Items.Length - 1)) : ItemX(_selected);
        _lensX += (wantX - _lensX) * 0.35f;
        _lensAmount += (_lensTarget - _lensAmount) * 0.25f;
        _press += ((_dragBlob ? 1f : 0f) - _press) * 0.2f;

        var barShape = Shape.Capsule(bar.X + bar.Width / 2, bar.Y + bar.Height / 2, bar.Width, bar.Height);
        barShape.Merge = 40 * s;
        barShape.Frost = 0.42f;
        barShape.Bezel = 11 * s;
        barShape.Rim = 0.1f;

        var blob = Shape.Capsule(_blob.X, _blob.Y, 140 * s, 140 * s);
        blob.Merge = 44 * s;
        blob.Tint = 0.1f;          // clear glass
        blob.Bezel = 30 * s;       // wide lens-like rim
        blob.Rim = 0.6f;
        blob.Press = _press;

        Shape[]? lenses = null;
        if (_lensAmount > 0.01f)
        {
            // the selection lifts off as a clear lens, taller than the bar. Its rim pulls the
            // surroundings in (negative refraction), so the bar looks narrower under it. The
            // labels are not bent: the host draws the overlay on the lens, a touch larger, in
            // the ink colour
            float a = _lensAmount;
            var lens = Shape.Capsule(_lensX, bar.Y + bar.Height / 2, (83 + 23 * a) * s, (58 + 22 * a) * s);
            lens.CornerExponent = 2 + 0.5f * a;   // a soft pebble rather than a capsule
            lens.Tint = 0;
            lens.Refraction = -0.15f * a;
            lens.Magnify = 0.07f * a;
            lens.Bezel = 26 * s;
            lens.Rim = 0.1f;
            lens.Dispersion = 0.32f;
            lenses = new[] { lens };
        }

        var material = Material.Default;
        material.Tint = 0.8f;
        material.Bezel = 11 * s;
        material.PointerX = _mouse.X;
        material.PointerY = _mouse.Y;

        try
        {
            _host.Render(new[] { barShape, blob }, lenses, material, frost: 0.42f, scale: s);
        }
        catch (InvalidOperationException ex)
        {
            _timer.Stop();
            MessageBox.Show(this, ex.Message, "Liquid Glass");
        }
    }
}
