// Liquid Glass demo - the demo's own shaders (vs_5_0 / ps_5_0).
// The glass and the blur live in the library: lib/src/liquidglass_shaders.hlsl.
// All positions are in physical pixels, all colour math is linear.

cbuffer Frame : register(b0)
{
    float4 fView;      // w, h, 1/w, 1/h
    float4 fTime;      // seconds, dpiScale, bgMode (0 = wallpaper, 1 = aurora), _
    float4 fWall;      // wallpaper uv = p * xy + zw
    float4 fContent;   // content rect x, y, w, h
};

cbuffer RectCB : register(b1)
{
    float4 rBounds;    // min.xy, max.xy in pixels
};

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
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

// A rectangle in pixels, drawn as a 4-vertex triangle strip.
float4 VS_Rect(uint id : SV_VertexID) : SV_Position
{
    float2 c = float2(id & 1, id >> 1);
    float2 p = lerp(rBounds.xy, rBounds.zw, c);
    return float4(p * fView.zw * float2(2, -2) + float2(-1, 1), 0, 1);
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

// ---------------------------------------------------------------- scene

float3 Aurora(float2 p)
{
    float2 uv = (p - 0.5 * fView.xy) / fView.y;
    float t = fTime.x * 0.22;
    uv += 0.14 * float2(sin(uv.y * 3.1 + t * 1.3), cos(uv.x * 2.7 - t * 1.1));
    uv += 0.07 * float2(sin(uv.y * 6.3 - t * 0.9), cos(uv.x * 5.9 + t * 1.4));
    static const float3 pal[5] =
    {
        float3(1.00, 0.22, 0.40), float3(1.00, 0.60, 0.08), float3(0.10, 0.48, 1.00),
        float3(0.52, 0.22, 1.00), float3(0.04, 0.82, 0.72)
    };
    float3 col = 0;
    float wsum = 0;
    for (int i = 0; i < 5; i++)
    {
        float a = i * 1.2566;
        float2 c = float2(1.25, 0.75) * 0.55 * float2(cos(a + t * (0.50 + 0.13 * i)), sin(a * 1.3 - t * (0.40 + 0.10 * i)));
        float d = dot(uv - c, uv - c);
        float w = 1.0 / (0.04 + d * (1.0 + 6.0 * d));
        col += pal[i] * w;
        wsum += w;
    }
    col /= wsum;
    return col * col * 1.15;
}

float4 PS_Scene(VSOut i) : SV_Target
{
    float2 p = i.pos.xy;
    float3 col = tex0.Sample(sLin, p * fWall.xy + fWall.zw).rgb;
    if (fTime.z > 0.5)
        col = Aurora(p);

    float2 cuv = (p - fContent.xy) / fContent.zw;
    float4 c = tex1.SampleLevel(sLin, cuv, 0);
    if (cuv.x >= 0 && cuv.x <= 1 && cuv.y >= 0 && cuv.y <= 1)
        col = ToLinear(c.rgb + ToSrgb(col) * (1 - c.a)); // composite like Direct2D does (gamma space)
    return float4(col, 1);
}

// ---------------------------------------------------------------- desktop change detection

// Drawn over the glass rectangles inside an occlusion query: a pixel survives only if the
// newest desktop image differs from the one the glass is currently showing.
float4 PS_Diff(float4 sp : SV_Position) : SV_Target
{
    int3 p = int3(sp.xy, 0);
    float3 a = tex0.Load(p).rgb;
    float3 b = tex1.Load(p).rgb;
    if (all(a == b))
        discard;
    return 0;
}
