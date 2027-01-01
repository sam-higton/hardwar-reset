// Bounced light and reflections smoothed across the picture (vk_rays.cpp), after
// relight_settle_ps.hlsl has settled them over time: each pixel is averaged with the eight
// around it, but only with those that show the same stretch of surface (near its plane, facing
// the same way), so light does not creep round corners or from one thing onto another. The
// step runs several times with the neighbours taken ever further apart (smooth.x), which
// reaches far for little work.
//
// A pixel that has settled over many frames needs little of this and gets little; one that
// has only just come into view gets all of it. Reflections are smoothed less the smoother the
// surface is, since a smooth surface's reflection is a sharp picture.

#include "relight_frame.hlsli"

[[vk::binding(1, 0)]] Texture2D g_bounced;
[[vk::binding(2, 0)]] Texture2D g_mirrored;
[[vk::binding(3, 0)]] Texture2D g_depths;     // of the view, from relight_ps.hlsl (see relight_common.hlsli)
[[vk::binding(4, 0)]] Texture2D g_normals;
[[vk::binding(5, 0)]] Texture2D g_props;

struct PSOut {
    float4 bounced : SV_Target0;
    float4 mirrored : SV_Target1;
};

PSOut main(float4 pos : SV_Position) {
    PSOut o;
    int2 q = int2(pos.xy);
    float4 centreB = g_bounced.Load(int3(q, 0)), centreM = g_mirrored.Load(int3(q, 0));
    o.bounced = centreB;
    o.mirrored = centreM;
    int3 here = int3(ViewPixel(q), 0);
    float4 props = g_props.Load(here);
    if (props.a <= 0.0) return o;
    float z = g_depths.Load(here).g;
    float4 folded = g_normals.Load(here);
    float3 n = Unfolded(folded.rg), flat = Unfolded(folded.ba);
    float3 p = EyeRay(float2(here.xy) + 0.5) * z;

    int s = (int)bounce.x, step = (int)smooth.x;
    int2 first = int2(floor(viewport.xy / (float)s)), last = int2(ceil((viewport.xy + viewport.zw) / (float)s)) - 1;
    // how much the neighbours count: less once the pixel has settled
    float needB = lerp(1.0, 0.3, saturate((centreB.a - 1.0) / max(smooth.y - 1.0, 1.0)));
    float needM = lerp(1.0, 0.4, saturate((centreM.a - 1.0) / max(smooth.z - 1.0, 1.0)));
    // and for a reflection, less the further off they are, the smoother the surface
    float tight = 3.0 * (1.0 - saturate(props.r * 1.4)) * saturate(centreM.a * 0.25);
    float3 sumB = centreB.rgb, sumM = centreM.rgb;
    float weightB = 1.0, weightM = 1.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            int2 tap = q + int2(dx, dy) * step;
            if (any(tap < first) || any(tap > last)) continue;
            int3 there = int3(ViewPixel(tap), 0);
            float4 other = g_props.Load(there);
            if (other.a <= 0.0) continue;
            float3 pp = EyeRay(float2(there.xy) + 0.5) * g_depths.Load(there).g;
            float3 nn = Unfolded(g_normals.Load(there).rg);
            float w = (dx == 0 || dy == 0 ? 0.5 : 0.25);
            w *= exp(-abs(dot(flat, pp - p)) / (0.004 * z + 2.0));   // off the pixel's own plane
            w *= pow(saturate(dot(n, nn)), 24.0);                    // facing another way
            float4 tb = g_bounced.Load(int3(tap, 0)), tm = g_mirrored.Load(int3(tap, 0));
            if (tb.a > 0.0) {
                sumB += tb.rgb * (w * needB);
                weightB += w * needB;
            }
            if (centreM.a > 0.0 && tm.a > 0.0) {
                float wm = w * needM * exp(-(float)(dx * dx + dy * dy) * tight - abs(other.r - props.r) * 8.0);
                sumM += tm.rgb * wm;
                weightM += wm;
            }
        }
    }
    o.bounced = float4(sumB / weightB, centreB.a);
    o.mirrored = float4(sumM / weightM, centreM.a);
    return o;
}
