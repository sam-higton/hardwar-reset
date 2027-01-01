// Bounced light and reflections settled over time (vk_rays.cpp): one or two rays a pixel give
// a grainy answer, but the same point of the world is asked again every frame, each time with
// other rays. So each pixel's answer is averaged with what the frames before found for the
// same point, which is looked up where that point was in the picture then.
//
// What was found before counts only where the same thing was there (by its distance): where
// something has moved in front, or the point has only just come into view, the pixel starts
// again from this frame's answer alone, and relight_smooth_ps.hlsl smooths it harder.

#include "relight_frame.hlsli"

[[vk::binding(1, 0)]] Texture2D g_rawBounced;    // this frame's, from relight_bounce_ps.hlsl
[[vk::binding(2, 0)]] Texture2D g_rawMirrored;
[[vk::binding(3, 0)]] Texture2D g_wasBounced;    // this shader's own results of the frame before
[[vk::binding(4, 0)]] Texture2D g_wasMirrored;
[[vk::binding(5, 0)]] Texture2D g_depths;        // of the view, from relight_ps.hlsl (see relight_common.hlsli)
[[vk::binding(6, 0)]] Texture2D g_props;
[[vk::binding(7, 0)]] Texture2D g_seenBefore;    // relight_ps.hlsl's PSOut::seen of the frame before: b = log2 of the distance then

struct PSOut {
    float4 bounced : SV_Target0;    // rgb: the light; a: over how many frames it has settled (0 = nothing there)
    float4 mirrored : SV_Target1;   // the same; a = 0 also where this surface's reflection is not traced
};

// This frame's answer held to a few times what the frames before found: see Held in
// relight_bounce_ps.hlsl.
float3 Near(float3 now, float3 before) {
    float most = max(now.r, max(now.g, now.b)), limit = 4.0 * max(before.r, max(before.g, before.b)) + 0.02 * smooth.w;
    return most > limit ? now * (limit / most) : now;
}

// This frame's answer held to a few times what the rays of the pixels around it found. A small
// lamp is met by one ray in many, which then comes back with more light than all its neighbours
// together: a spark. Something large that shines (a sign, a window, the sky) is met by the
// neighbours too, and is let be. (A lamp's own highlight is not from these rays: relight_ps.hlsl.)
float3 Calm(Texture2D raw, int2 q, float3 now) {
    float most = max(now.r, max(now.g, now.b));
    if (most <= 0.0) return now;
    float w, h;
    raw.GetDimensions(w, h);
    static const int2 kAround[12] = {int2(-1, -1), int2(0, -1), int2(1, -1), int2(-1, 0), int2(1, 0), int2(-1, 1), int2(0, 1), int2(1, 1),
                                     int2(-2, -2), int2(2, -2), int2(-2, 2), int2(2, 2)};
    float sum = 0.0, count = 0.0;
    for (int k = 0; k < 12; ++k) {
        int2 t = q + kAround[k];
        if (any(t < int2(0, 0)) || t.x >= (int)w || t.y >= (int)h) continue;
        float4 v = raw.Load(int3(t, 0));
        if (v.a < 0.0) continue;   // (no ray there)
        sum += max(v.r, max(v.g, v.b));
        count += 1.0;
    }
    if (count < 1.0) return now;
    float limit = 4.0 * sum / count + 0.01 * smooth.w;
    return most > limit ? now * (limit / most) : now;
}

PSOut main(float4 pos : SV_Position) {
    PSOut o;
    o.bounced = o.mirrored = float4(0.0, 0.0, 0.0, 0.0);
    int2 q = int2(pos.xy);
    int3 here = int3(ViewPixel(q), 0);
    float4 props = g_props.Load(here);
    if (props.a <= 0.0) return o;
    float4 rawB = g_rawBounced.Load(int3(q, 0)), rawM = g_rawMirrored.Load(int3(q, 0));
    bool mirror = rawM.a >= 0.0;
    rawB.rgb = Calm(g_rawBounced, q, rawB.rgb);
    if (mirror) rawM.rgb = Calm(g_rawMirrored, q, rawM.rgb);
    o.bounced = float4(rawB.rgb, 1.0);
    o.mirrored = float4(rawM.rgb, mirror ? 1.0 : 0.0);
    if (prevMoved.w <= 0.0) return o;

    // where this point was in the view's picture of the frame before, and how far away
    float z = g_depths.Load(here).g;
    float2 at = float2(here.xy) + 0.5;
    float zBefore = z;
    if (props.b < 0.5) {
        // (what the eye sits inside moves with it, and stays where it was in the picture)
        float3 p = EyeRay(at) * z + prevMoved.xyz;
        zBefore = dot(p, prevForward.xyz);
        if (zBefore <= camForward.w) return o;
        float2 g = centre.xy + float2(prevRight.w * dot(p, prevRight.xyz), prevUp.w * dot(p, prevUp.xyz)) / zBefore;
        at = (g + 0.5) / frame.xy * viewport.zw + viewport.xy;
        if (any(at < viewport.xy + 0.5) || any(at > viewport.xy + viewport.zw - 0.5)) return o;
    }

    // the four pixels of the smaller pictures around that place, each only if the same thing was there
    int s = (int)bounce.x;
    float2 c = (at - (float)(s >> 1) - 0.5) / (float)s;
    int2 c0 = int2(floor(c));
    float2 f = c - float2(c0);
    float want = log2(max(zBefore, 1.0));
    float4 sumB = float4(0.0, 0.0, 0.0, 0.0), sumM = float4(0.0, 0.0, 0.0, 0.0);
    float weightB = 0.0, weightM = 0.0;
    for (int k = 0; k < 4; ++k) {
        int2 tap = c0 + int2(k & 1, k >> 1);
        float w = ((k & 1) ? f.x : 1.0 - f.x) * ((k >> 1) ? f.y : 1.0 - f.y);
        if (any(tap < int2(0, 0)) || w <= 0.0) continue;
        float was = g_seenBefore.Load(int3(ViewPixel(tap), 0)).b;
        if (was <= 0.0 || abs(was - want) > 0.06) continue;
        float4 hb = g_wasBounced.Load(int3(tap, 0)), hm = g_wasMirrored.Load(int3(tap, 0));
        if (hb.a > 0.0) {
            sumB += hb * w;
            weightB += w;
        }
        if (hm.a > 0.0) {
            sumM += hm * w;
            weightM += w;
        }
    }
    if (weightB > 0.05) {
        float4 h = sumB / weightB;
        float age = min(h.a + 1.0, smooth.y);
        o.bounced = float4(lerp(h.rgb, Near(rawB.rgb, h.rgb), 1.0 / age), age);
    }
    if (mirror && weightM > 0.05) {
        float4 h = sumM / weightM;
        // a smooth surface's reflection moves across it as the eye moves: it is kept for less long
        float age = min(h.a + 1.0, lerp(3.0, smooth.z, saturate(props.r * 2.0)));
        o.mirrored = float4(lerp(h.rgb, Near(rawM.rgb, h.rgb), 1.0 / age), age);
    }
    return o;
}
