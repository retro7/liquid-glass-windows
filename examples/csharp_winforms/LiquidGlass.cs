// C# bindings for liquidglass.dll (the C API in lib/include/liquidglass_c.h).
// Copy this file into your project and put liquidglass.dll next to your exe (x64).
// https://github.com/retro7/liquid-glass-windows - MIT License

using System;
using System.Runtime.InteropServices;

namespace LiquidGlass
{
    /// <summary>One piece of glass. Positions and sizes are in window pixels.
    /// Always start from <see cref="Default"/>.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Shape
    {
        public float X, Y;                  // centre
        public float HalfWidth, HalfHeight;
        public float Radius;                // corner radius
        public float CornerExponent;        // 2 = circular corners, larger = squarer
        public float Merge;                 // flows into other shapes closer than this
        public float Frost;                 // 0 sharp, 0.5 lightly blurred, 1 fully frosted
        public float Tint;                  // multiplies Material.Tint (small = clear glass)
        public float Refraction;            // multiplies Material.Refraction; negative = lens
        public float Magnify;               // magnification of the middle, e.g. 0.15
        public float Press;                 // 0..1 glow under Material.Pointer
        public float Bezel;                 // rim width; 0 = Material.Bezel
        public float Polarity;              // +1 dark glass, -1 light glass
        public float Rim;                   // edge highlight strength
        public float Dispersion;            // extra rainbow along the rim

        public static Shape Default
        {
            get { Native.lg_shape_init(out Shape s); return s; }
        }

        public static Shape Capsule(float x, float y, float width, float height)
        {
            var s = Default;
            s.X = x; s.Y = y; s.HalfWidth = width / 2; s.HalfHeight = height / 2; s.Radius = height / 2;
            return s;
        }
    }

    /// <summary>Settings shared by all shapes. Always start from <see cref="Default"/>.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Material
    {
        public float Refraction, Falloff, Dispersion, Bezel, Tint, Saturation, Specular, Shadow;
        public float AccentR, AccentG, AccentB, AccentAmount;  // linear RGB tint colour + amount
        public float InkR, InkG, InkB;                         // linear RGB of the overlay seen through a lens
        public float LightX, LightY;                           // direction of the key light
        public float PointerX, PointerY;                       // pointer position, for Shape.Press
        // since 1.2.0
        public RefractionModel Refraction_Model;               // Profile (default) or Snell
        public float Ior;                                      // Snell: index of refraction (1.5)
        public float Thickness;                                // Snell: glass thickness at the rim, in bezel widths
        public float EdgeDarkening;                            // dark band just inside the rim
        public float DarkTintR, DarkTintG, DarkTintB;          // glass colour of dark glass, sRGB 0..1
        public float LightTintR, LightTintG, LightTintB;       // glass colour of light glass, sRGB 0..1

        public static Material Default
        {
            get { Native.lg_material_init(out Material m); return m; }
        }

        /// <summary>Defaults for a version of Apple's design. <paramref name="frostFactor"/> is what to
        /// multiply frost values tuned for iOS 27 by. Ios26 is an estimate.</summary>
        public static Material ForLook(Look look, out float frostFactor)
        {
            frostFactor = Native.lg_material_init_look(out Material m, (int)look);
            return m;
        }
    }

    public enum RefractionModel : int
    {
        Profile = 0,  // tuned to the reference recordings
        Snell = 1,    // physically based convex rim
    }

    public enum Look : int
    {
        Ios27 = 0,    // measured from iOS 27 recordings (glass slider near More Clear)
        Ios26 = 1,    // estimate
    }

    [Flags]
    public enum HostFlags : uint
    {
        None = 0,
        IntegratedGpu = 1,  // use the power-saving GPU instead of the discrete one
        NoVSync = 2,
    }

    /// <summary>Draws Liquid Glass into a window. Create it once the window handle exists.</summary>
    public sealed class Host : IDisposable
    {
        IntPtr _h;

        public Host(IntPtr hwnd, HostFlags flags = HostFlags.None)
        {
            _h = Native.lg_host_create(hwnd, (uint)flags);
            if (_h == IntPtr.Zero) throw new InvalidOperationException("Liquid Glass: " + Native.LastError());
        }

        public string AdapterName => Marshal.PtrToStringUTF8(Native.lg_host_adapter_name(_h)) ?? "";

        /// <summary>Image behind the glass: 32-bit BGRA rows (Format32bppArgb / Format32bppRgb).</summary>
        public void SetBackdrop(IntPtr pixels, int width, int height, int stride) =>
            Check(Native.lg_host_set_backdrop_bgra(_h, pixels, width, height, stride));

        /// <summary>Text and icons drawn on the glass: premultiplied BGRA (Format32bppPArgb),
        /// window-sized. Pass IntPtr.Zero to remove.</summary>
        public void SetOverlay(IntPtr pixels, int width, int height, int stride) =>
            Check(Native.lg_host_set_overlay_bgra(_h, pixels, width, height, stride));

        /// <summary>Draws one frame: <paramref name="shapes"/> as glass, then
        /// <paramref name="lenses"/> as clear lenses on top.</summary>
        public void Render(Shape[] shapes, Shape[]? lenses, Material material, float frost = 0.4f, float scale = 1)
        {
            lenses ??= Array.Empty<Shape>();
            Check(Native.lg_host_render(_h, shapes, shapes.Length, lenses, lenses.Length, ref material, frost, scale));
        }

        public void Dispose()
        {
            if (_h != IntPtr.Zero) Native.lg_host_destroy(_h);
            _h = IntPtr.Zero;
        }

        static void Check(int result)
        {
            if (result < 0) throw new InvalidOperationException("Liquid Glass: " + Native.LastError());
        }
    }

    static class Native
    {
        const string Dll = "liquidglass.dll";

        [DllImport(Dll)] public static extern uint lg_version();
        [DllImport(Dll)] public static extern IntPtr lg_last_error();
        [DllImport(Dll)] public static extern void lg_shape_init(out Shape shape);
        [DllImport(Dll)] public static extern void lg_material_init(out Material material);
        [DllImport(Dll)] public static extern float lg_material_init_look(out Material material, int look);
        [DllImport(Dll)] public static extern IntPtr lg_host_create(IntPtr hwnd, uint flags);
        [DllImport(Dll)] public static extern void lg_host_destroy(IntPtr host);
        [DllImport(Dll)] public static extern IntPtr lg_host_adapter_name(IntPtr host);
        [DllImport(Dll)] public static extern int lg_host_set_backdrop_bgra(IntPtr host, IntPtr pixels, int width, int height, int stride);
        [DllImport(Dll)] public static extern int lg_host_set_overlay_bgra(IntPtr host, IntPtr pixels, int width, int height, int stride);
        [DllImport(Dll)]
        public static extern int lg_host_render(IntPtr host, Shape[] shapes, int shapeCount, Shape[] lenses, int lensCount,
                                                ref Material material, float frost, float scale);

        public static string LastError() => Marshal.PtrToStringUTF8(lg_last_error()) ?? "";
    }
}
