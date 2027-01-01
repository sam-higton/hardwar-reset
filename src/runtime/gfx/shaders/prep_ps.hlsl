// First finishing pass: brings the 3D view to the size it is shown at (supersampling) and smooths
// the steps out of gradual colour changes (debanding).
#include "post.hlsli"

Texture2D sceneTex : register(t0);
SamplerState linearClamp : register(s0);

// The view's picture at uv, and never what lies beside the view in it (black bars, or an older
// picture around a small view inside a menu screen).
float3 View(float2 uv) {
    float2 lo = viewRect.xy * outSize.zw + 0.5 * sceneSize.zw, hi = viewRect.zw * outSize.zw - 0.5 * sceneSize.zw;
    return sceneTex.SampleLevel(linearClamp, clamp(uv, lo, max(lo, hi)), 0).rgb;
}

// The part of the view that one frame pixel covers, around uv.
float3 Fetch(float2 uv) {
    float3 c = View(uv);
    if (misc.x < 0.5) return c;
    float2 o = outSize.zw * 0.25;
    return 0.25 * (View(uv + float2(-o.x, -o.y)) + View(uv + float2(o.x, -o.y)) + View(uv + float2(-o.x, o.y)) + View(uv + float2(o.x, o.y)));
}

float4 main(QuadIn i) : SV_Target {
    float3 c = Fetch(i.uv);
    float threshold = misc.y;
    if (threshold > 0.0) {
        // Four points around the pixel, at a distance and angle that vary from pixel to pixel. Where
        // all of them are within a small step of the pixel's own colour, the area is a gradual
        // change that shows as bands; there the pixel takes their average. Anywhere with real
        // detail the difference is larger and the pixel is left as it is.
        float angle = Noise(i.pos.xy) * 6.2831853;
        float reach = 6.0 + 18.0 * Noise(i.pos.yx + 37.0);
        float2 d1 = float2(cos(angle), sin(angle)) * reach * outSize.zw;
        float2 d2 = float2(-sin(angle), cos(angle)) * reach * outSize.zw;
        float3 a = View(i.uv + d1), b = View(i.uv - d1), e = View(i.uv + d2), f = View(i.uv - d2);
        float3 dmax = max(max(abs(a - c), abs(b - c)), max(abs(e - c), abs(f - c)));
        float m = max(dmax.r, max(dmax.g, dmax.b));
        c = lerp((a + b + e + f) * 0.25, c, smoothstep(threshold * 0.6, threshold, m));
    }
    return float4(c, 1.0);
}
