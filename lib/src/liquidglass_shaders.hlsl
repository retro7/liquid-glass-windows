R"LGHLSL(
// Liquid Glass for Windows - library shaders (vs_5_0 / ps_5_0)
// https://github.com/retro7/liquid-glass-windows - MIT License
//
// This file is embedded into the library as a C++ raw string; the first and last lines are the
// string delimiters. Renderer::Initialize(device, source) accepts the file as it is, so it can
// also be loaded at run time for tuning. All positions are in pixels, all colour math is linear.

cbuffer Frame : register(b0)
{
    float4 fView;      // w, h, 1/w, 1/h
    float4 fScale;     // dpi scale, _, _, _
    float4 fPointer;   // pointer x, y, light direction x, y
    float4 fOptics;    // rim displacement strength, falloff exponent, _, dispersion
    float4 fMaterial;  // tint amount, saturation, specular, shadow
    float4 fAccent;    // accent rgb (linear), accent amount
    float4 fInk;       // ink rgb (linear) for the overlay mask under a lens, _
    float4 fModel;     // refraction model (0 profile, 1 Snell), index of refraction, Snell thickness in
                       // bezel widths, edge darkening
    float4 fDarkTint;  // glass colour of dark glass (sRGB), _
    float4 fLightTint; // glass colour of light glass (sRGB), _
};

Texture2D tex0 : register(t0); // backdrop
Texture2D tex1 : register(t1); // frosted backdrop
Texture2D tex2 : register(t2); // overlay (base layer) or content mask (lens layer)
Texture2D tex3 : register(t3); // lightly blurred backdrop
SamplerState sLin : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VS_Full(uint id : SV_VertexID)
{
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float3 ToSrgb(float3 c)
{
    c = saturate(c);
    return lerp(c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055, step(0.0031308, c));
}

float3 ToLinear(float3 c)
{
    c = saturate(c);
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4), step(0.04045, c));
}

// ---------------------------------------------------------------- dual-Kawase blur, blit

cbuffer PassCB : register(b1)
{
    float4 bParams; // blur: halfpixel.xy, offset, _      blit: uv scale.xy, uv offset.zw
};

float4 PS_Down(VSOut i) : SV_Target
{
    float2 hp = bParams.xy * bParams.z;
    float3 s = tex0.SampleLevel(sLin, i.uv, 0).rgb * 4.0;
    s += tex0.SampleLevel(sLin, i.uv - hp, 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv + hp, 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv + float2(hp.x, -hp.y), 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv - float2(hp.x, -hp.y), 0).rgb;
    return float4(s / 8.0, 1);
}

float4 PS_Up(VSOut i) : SV_Target
{
    float2 hp = bParams.xy * bParams.z;
    float3 s = tex0.SampleLevel(sLin, i.uv + float2(-hp.x * 2, 0), 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv + float2(-hp.x, hp.y), 0).rgb * 2.0;
    s += tex0.SampleLevel(sLin, i.uv + float2(0, hp.y * 2), 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv + float2(hp.x, hp.y), 0).rgb * 2.0;
    s += tex0.SampleLevel(sLin, i.uv + float2(hp.x * 2, 0), 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv + float2(hp.x, -hp.y), 0).rgb * 2.0;
    s += tex0.SampleLevel(sLin, i.uv + float2(0, -hp.y * 2), 0).rgb;
    s += tex0.SampleLevel(sLin, i.uv + float2(-hp.x, -hp.y), 0).rgb * 2.0;
    return float4(s / 12.0, 1);
}

// Draws an image to fill the target (used by the C API's window host).
float4 PS_Blit(VSOut i) : SV_Target
{
    return float4(tex0.SampleLevel(sLin, i.uv * bParams.xy + bParams.zw, 0).rgb, 1);
}

// ---------------------------------------------------------------- glass

#define MAX_SHAPES 8

struct Shape
{
    float4 box; // centre.xy, half-size.xy
    float4 a;   // corner radius, corner exponent, merge k, frost mix
    float4 b;   // tint mul, refraction mul, magnification, press
    float4 c;   // bezel width px, polarity (+1 dark glass .. -1 light glass), rim strength, extra dispersion
};

cbuffer Cluster : register(b1)
{
    float4 cBounds; // min.xy, max.xy
    float4 cInfo;   // shape count, opacity, layer (0 = base, 1 = lens), 1 = write premultiplied sRGB
    Shape  cShapes[MAX_SHAPES];
};

float4 VS_Glass(uint id : SV_VertexID) : SV_Position
{
    float2 c = float2(id & 1, id >> 1);
    float2 p = lerp(cBounds.xy, cBounds.zw, c);
    return float4(p * fView.zw * float2(2, -2) + float2(-1, 1), 0, 1);
}

// Rounded box with a superellipse corner (n = 2 is a circular arc, n > 2 approaches
// Apple's continuous-curvature corner). Returns distance and its unit gradient.
float SdShape(float2 p, Shape s, out float2 g)
{
    float2 q0 = p - s.box.xy;
    float2 sg = float2(q0.x < 0 ? -1.0 : 1.0, q0.y < 0 ? -1.0 : 1.0);
    float r = s.a.x;
    float n = s.a.y;
    float2 q = abs(q0) - s.box.zw + r;
    g = float2(0, 1);
    if (q.x > 0 && q.y > 0)
    {
        float2 qa = max(q, 1e-5);
        float l = pow(pow(qa.x, n) + pow(qa.y, n), 1.0 / n);
        float2 gr = pow(qa / l, n - 1.0);
        g = sg * gr / max(length(gr), 1e-5);
        return l - r;
    }
    if (q.x > q.y)
    {
        g = float2(sg.x, 0);
        return q.x - r;
    }
    g = float2(0, sg.y);
    return q.y - r;
}

// Smooth union of every shape in the cluster. Gradient and material are blended with
// the same weight as the distance, which is exact for the polynomial smooth-min.
float Field(float2 p, out float2 g, out float4 m, out float4 mc, out float2 lensOff)
{
    float d = 1e5;
    g = float2(0, 1);
    m = 0;
    mc = 0;
    lensOff = 0;
    int n = (int)cInfo.x;
    [loop]
    for (int i = 0; i < n; i++)
    {
        Shape s = cShapes[i];
        float2 gi;
        float di = SdShape(p, s, gi);
        float4 mi = float4(s.a.w, s.b.x, s.b.y, s.b.w);
        float2 li = (s.box.xy - p) * s.b.z;
        if (i == 0)
        {
            d = di; g = gi; m = mi; mc = s.c; lensOff = li;
        }
        else
        {
            float k = max(s.a.z, 1e-3);
            float h = saturate(0.5 + 0.5 * (d - di) / k);
            d = lerp(d, di, h) - k * h * (1 - h);
            g = lerp(g, gi, h);
            m = lerp(m, mi, h);
            mc = lerp(mc, s.c, h);
            lensOff = lerp(lensOff, li, h);
        }
    }
    g /= max(length(g), 1e-5);
    return d;
}

// Snell model: the rim is a convex squircle of glass, as high as it is wide, on top of a slab
// fModel.z bezel widths thick, seen straight on. A ray entering the curved top bends towards
// the normal and travels inward on its way down to the backdrop. Returns that inward offset in
// pixels for a point `t` pixels in from the edge of a rim `w` pixels wide.
float SnellOffset(float t, float w)
{
    float x = saturate(t / w);              // 0 at the edge, 1 where the flat top begins
    float a = 1.0 - x;
    float q = max(1.0 - a * a * a * a, 1e-6);
    float h = pow(q, 0.25);                 // height of the rim, in bezel widths
    float slope = a * a * a * pow(q, -0.75); // its slope (the rim is as high as it is wide)
    float ti = atan(slope);                 // angle of incidence
    float tt = asin(sin(ti) / fModel.y);    // angle of refraction
    return (fModel.z + h) * w * tan(ti - tt);
}

float Hash(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

// c1 is the same glass without the overlay, which is what a lens drawn afterwards should
// refract (the labels are then drawn on the lens, not bent by it). PS_Glass2 writes it to a
// second render target; PS_Glass drops it.
struct GlassOut
{
    float4 c0 : SV_Target0;
    float4 c1 : SV_Target1;
};

GlassOut Glass(float4 sp)
{
    float2 p = sp.xy;
    float dpi = fScale.x;

    float2 g, lo;
    float4 m;  // frost, tint mul, refraction mul, press
    float4 mc; // bezel px, polarity, rim strength, extra dispersion
    float d = Field(p, g, m, mc, lo);

    // soft drop shadow + a tight contact shadow, evaluated from the same field
    float2 g2, lo2;
    float4 m2, mc2;
    float ds = Field(p - float2(0, 6.0 * dpi), g2, m2, mc2, lo2);
    float sb = 20.0 * dpi;
    float sh = 1.0 - smoothstep(-sb, sb, ds);
    float shadowA = fMaterial.w * (sh * sh + 0.45 * exp(-max(d, 0) / (3.5 * dpi)));

    float cov = saturate(0.5 - d);
    float3 col = 0, plain = 0;

    if (cov > 0)
    {
        // ---- refraction ----
        // The sample point is pushed inward along the edge normal. The push is largest at the
        // rim and fades to nothing one bezel-width in, so with a strength near 2 the rim band
        // shows a mirror image of what lies just inside it. That flipped band is the signature
        // of the real material (seen along the edges of the iOS 26 and 27 tab bars). A negative strength
        // pushes outward instead: the rim then pulls the surroundings in, as a lifted lens does.
        float t = max(-d, 0);
        float w = max(mc.x, 1.0);
        float u = 1.0 - saturate(t / w);
        float mag = fOptics.x * m.z * w * pow(u, fOptics.y);
        if (fModel.x > 0.5 && m.z > 0)
            mag = 0.5 * fOptics.x * m.z * SnellOffset(t, w);
        // A lens (negative strength) leaves its very edge where it is: the bend peaks a little
        // way in and the magnification only builds up across the rim. An outline that passes
        // under the lens therefore stays joined to itself at the rim and steps inward over a
        // short distance, instead of breaking at the edge.
        float2 loContent = lo;
        if (m.z < 0)
        {
            mag *= smoothstep(0.0, 0.3 * w, t);
            lo *= smoothstep(0.0, w, t);
        }
        float dsp = fOptics.w + mc.w;
        float2 inward = -g;
        if (cInfo.z > 0.5)
        {
            // Lens layer: nothing is blurred, but the colours are spread over a short spectrum
            // (eight samples from the red end to the blue end) so the fringe along the rim is
            // a soft rainbow instead of three hard copies.
            float3 acc = 0, wsum = 0;
            for (int i = 0; i < 8; i++)
            {
                float s = (i + 0.5) / 8.0;
                float3 wgt = float3(saturate(1.0 - 2.0 * s), 1.0 - abs(2.0 * s - 1.0), saturate(2.0 * s - 1.0));
                // the whole offset (magnification and rim together) is dispersed, weighted towards
                // the rim, so the fringe sits on the edge and the middle stays clean
                float2 uv = (p + (lo + inward * mag) * (1.0 + dsp * u * u * (2.0 * s - 1.0))) * fView.zw;
                acc += tex0.SampleLevel(sLin, uv, 0).rgb * wgt;
                wsum += wgt;
            }
            // The content mask (icons, labels) lies on the lens rather than behind it: it is
            // magnified with the middle but never bent by the rim, and takes the ink colour.
            float content = tex2.SampleLevel(sLin, (p + loContent) * fView.zw, 0).a;
            col = lerp(acc / wsum, fInk.rgb, content);
        }
        else
        {
            float2 pr = p + lo + inward * mag * (1.0 - dsp);
            float2 pg = p + lo + inward * mag;
            float2 pb = p + lo + inward * mag * (1.0 + dsp);

            // three levels of softness: sharp, lightly blurred (half-res), fully frosted
            float fr = saturate(m.x);
            float wl = saturate(fr * 2.0), wh = saturate(fr * 2.0 - 1.0);
            col.r = tex0.SampleLevel(sLin, pr * fView.zw, 0).r;
            col.g = tex0.SampleLevel(sLin, pg * fView.zw, 0).g;
            col.b = tex0.SampleLevel(sLin, pb * fView.zw, 0).b;
            if (wl > 0.002)
            {
                float3 cl;
                cl.r = tex3.SampleLevel(sLin, pr * fView.zw, 0).r;
                cl.g = tex3.SampleLevel(sLin, pg * fView.zw, 0).g;
                cl.b = tex3.SampleLevel(sLin, pb * fView.zw, 0).b;
                col = lerp(col, cl, wl);
            }
            if (wh > 0.002)
            {
                float3 ch;
                ch.r = tex1.SampleLevel(sLin, pr * fView.zw, 0).r;
                ch.g = tex1.SampleLevel(sLin, pg * fView.zw, 0).g;
                ch.b = tex1.SampleLevel(sLin, pb * fView.zw, 0).b;
                col = lerp(col, ch, wh);
            }
        }

        // ---- material ----
        // polarity: 1 = dark glass (light labels), 0 = light glass (dark labels)
        float pol = saturate(mc.y * 0.5 + 0.5);
        float lum = dot(col, float3(0.2126, 0.7152, 0.0722));
        col = max(lerp(lum.xxx, col, lerp(1.0, fMaterial.y, saturate(m.y + 0.35))), 0);
        // The tint is mixed in display (gamma) space, like a translucent layer in a UI
        // compositor. Fitted to an iOS 27 tab bar in dark mode (glass slider near More Clear): 72% of a grey of 0.124.
        float3 tintCol = lerp(fLightTint.rgb, fDarkTint.rgb, pol);
        tintCol = lerp(tintCol, ToSrgb(fAccent.rgb), fAccent.a);
        // a touch more over backdrops that would fight the labels
        float need = lerp(smoothstep(0.70, 0.08, lum), smoothstep(0.12, 0.80, lum), pol);
        float amt = fMaterial.x * m.y * lerp(0.85, 1.0, pol) * (1.0 + 0.12 * need);
        col = ToLinear(lerp(ToSrgb(col), tintCol, min(amt, 0.94)));

        // ---- lighting ----
        // Measured on the real tab bar: a hairline on the outermost pixel that fades within about
        // 2 pt, equally bright on the sides facing towards and away from the light (two highlights
        // at opposite angles), nothing where the edge runs along the light; a faint sheen inside.
        float2 L = fPointer.zw;
        float nd = dot(g, L);
        float dirT = pow(abs(nd), 2.5);
        float rim = exp(-t / (0.7 * dpi));
        float sheen = u * u * u;
        float spec = fMaterial.z * mc.z;
        col += spec * rim * (0.02 + 0.60 * dirT);
        col += spec * sheen * (0.015 + 0.042 * dirT);
        // faint dark band just inside the rim gives the edge its thickness
        col *= 1.0 - fModel.w * spec * saturate(1.0 - abs(t - 3.0 * dpi) / (2.5 * dpi)) * (1.0 - dirT);
        // a lens on light glass has no rim light to show its outline (white on white), so it
        // gets a hairline of shade instead, as the real one does
        if (cInfo.z > 0.5)
            col *= 1.0 - 0.30 * (1.0 - pol) * saturate(1.0 - abs(t - 0.75 * dpi) / (0.9 * dpi));

        // ---- touch glow ----
        float2 dp = (p - fPointer.xy) / (110.0 * dpi);
        col += m.w * 0.07 * exp(-dot(dp, dp)); // a faint glow under the pointer, nothing elsewhere

        // ---- overlay (text / icons) sits on top of the base glass ----
        // Composited in display space like Direct2D would, and dithered there too: one
        // 8-bit step of noise in linear light would show as grain on dark glass.
        float3 disp8 = ToSrgb(col);
        float dither = (Hash(p) - 0.5) / 255.0;
        plain = ToLinear(disp8 + dither);
        if (cInfo.z < 0.5)
        {
            float4 ui = tex2.Load(int3(p, 0));
            disp8 = ui.rgb + disp8 * (1.0 - ui.a);
        }
        col = ToLinear(disp8 + dither);
    }

    float a = cov + shadowA * (1.0 - cov);
    float3 outc = max(col, 0) * cov, outp = max(plain, 0) * cov;
    if (cInfo.w > 0.5)
    {
        outc = ToSrgb(col) * cov; // the desktop compositor blends premultiplied sRGB values
        outp = ToSrgb(plain) * cov;
    }
    GlassOut o;
    o.c0 = float4(outc, a) * cInfo.y;
    o.c1 = float4(outp, a) * cInfo.y;
    return o;
}

float4 PS_Glass(float4 sp : SV_Position) : SV_Target
{
    return Glass(sp).c0;
}

GlassOut PS_Glass2(float4 sp : SV_Position)
{
    return Glass(sp);
}
)LGHLSL"
