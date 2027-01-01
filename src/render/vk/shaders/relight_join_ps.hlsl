// The ray-traced picture put together (vk_rays.cpp): the light that reaches each pixel's
// surface directly (relight_ps.hlsl), plus what reaches it by way of other surfaces and what
// it mirrors (relight_bounce_ps.hlsl, settled and smoothed), each sent on toward the eye the
// way the surface does it: bounced light in the surface's own colour, mirrored light by how
// smooth it is and how flat the eye looks along it.
//
// Where the pictures of bounced and mirrored light are smaller than the view, each pixel takes
// them from the four nearest of their pixels, counting only those that show the same stretch
// of surface.

#include "relight_frame.hlsli"

[[vk::binding(1, 0)]] Texture2D g_light;      // relight_ps.hlsl's
[[vk::binding(2, 0)]] Texture2D g_bounced;    // a > 0 where there is something
[[vk::binding(3, 0)]] Texture2D g_mirrored;
[[vk::binding(4, 0)]] Texture2D g_depths;     // of the view, from relight_ps.hlsl (see relight_common.hlsli)
[[vk::binding(5, 0)]] Texture2D g_normals;
[[vk::binding(6, 0)]] Texture2D g_albedo;
[[vk::binding(7, 0)]] Texture2D g_props;

float4 main(float4 pos : SV_Position) : SV_Target {
    int3 here = int3(pos.xy, 0);
    float4 light = g_light.Load(here);
    float4 props = g_props.Load(here);
    if (props.a <= 0.0) return light;
    float z = g_depths.Load(here).g;
    float4 folded = g_normals.Load(here);
    float3 n = Unfolded(folded.rg), flat = Unfolded(folded.ba);
    float3 ray = EyeRay(float2(here.xy) + 0.5);
    float3 p = ray * z;

    float3 bounced = float3(0.0, 0.0, 0.0), mirrored = float3(0.0, 0.0, 0.0);
    bool haveB = false, haveM = false;
    int s = (int)bounce.x;
    if (s <= 1) {
        float4 b = g_bounced.Load(here), m = g_mirrored.Load(here);
        bounced = b.rgb;
        haveB = true;
        mirrored = m.rgb;
        haveM = m.a > 0.0;
    } else {
        int2 first = int2(floor(viewport.xy / (float)s)), last = int2(ceil((viewport.xy + viewport.zw) / (float)s)) - 1;
        float2 c = (float2(here.xy) - (float)(s >> 1)) / (float)s;
        int2 c0 = int2(floor(c));
        float2 f = c - float2(c0);
        float3 sumB = float3(0.0, 0.0, 0.0), sumM = float3(0.0, 0.0, 0.0);
        float weightB = 0.0, weightM = 0.0;
        float best = -1.0;
        float4 nearB = float4(0.0, 0.0, 0.0, 0.0), nearM = float4(0.0, 0.0, 0.0, 0.0);
        for (int k = 0; k < 4; ++k) {
            int2 tap = clamp(c0 + int2(k & 1, k >> 1), first, last);
            float w = (((k & 1) ? f.x : 1.0 - f.x) + 0.05) * (((k >> 1) ? f.y : 1.0 - f.y) + 0.05);
            int3 there = int3(ViewPixel(tap), 0);
            float4 other = g_props.Load(there);
            if (other.a <= 0.0) continue;
            float3 pp = EyeRay(float2(there.xy) + 0.5) * g_depths.Load(there).g;
            float3 nn = Unfolded(g_normals.Load(there).rg);
            w *= exp(-abs(dot(flat, pp - p)) / (0.004 * z + 2.0)) * pow(saturate(dot(n, nn)), 24.0);
            float4 tb = g_bounced.Load(int3(tap, 0)), tm = g_mirrored.Load(int3(tap, 0));
            if (w > best) {   // should none of the four fit, the one that fits best
                best = w;
                nearB = tb;
                nearM = tm;
            }
            if (tb.a > 0.0) {
                sumB += tb.rgb * w;
                weightB += w;
            }
            if (tm.a > 0.0) {
                sumM += tm.rgb * w * exp(-abs(other.r - props.r) * 8.0);
                weightM += w * exp(-abs(other.r - props.r) * 8.0);
            }
        }
        if (weightB > 1e-4) {
            bounced = sumB / weightB;
            haveB = true;
        } else if (nearB.a > 0.0) {
            bounced = nearB.rgb;
            haveB = true;
        }
        if (weightM > 1e-4) {
            mirrored = sumM / weightM;
            haveM = true;
        } else if (nearM.a > 0.0) {
            mirrored = nearM.rgb;
            haveM = true;
        }
    }

    float rough = props.r, metal = props.g;
    float3 albedo = g_albedo.Load(here).rgb;
    float3 toEye = -normalize(ray);
    float nv = saturate(dot(n, toEye));
    // How much of the light it mirrors a surface sends on toward the eye: more the flatter the
    // eye looks along it, less the rougher it is; a metal in its own colour. (A fit in wide use
    // in place of working it out: Karis, "Physically based shading on mobile", 2014.)
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metal);
    float4 r = rough * float4(-1.0, -0.0275, -0.572, 0.022) + float4(1.0, 0.0425, 1.04, -0.04);
    float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    float3 sendsOn = f0 * ab.x + ab.y;

    float3 c = light.rgb;
    int what = mode.x;
    if (what == 8 || what == 10) c = haveB ? bounced * 0.5 * bounce.w : float3(0.0, 0.0, 0.0);   // bounced light alone, on a world of one grey
    else if (what == 9 || what == 11) c = haveM ? mirrored * sendsOn : float3(0.0, 0.0, 0.0);   // reflections alone
    else if (what == 12) c = haveM ? mirrored : float3(0.0, 0.0, 0.0);                          // what the rays see
    else c += (haveB ? albedo * (1.0 - metal) * bounced * bounce.w : float3(0.0, 0.0, 0.0)) + (haveM ? mirrored * sendsOn : float3(0.0, 0.0, 0.0));
    return float4(c, light.a);
}
