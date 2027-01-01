// Glow around bright things. Three kinds of pass, chosen by bloomParams.w:
//   0  picks the bright parts out of the 3D view, at half size
//   1  halves a level again (run down a chain of ever smaller pictures)
//   2  enlarges a level onto the one above it, added to what is there (run back up the chain)
// Small pictures enlarged are wide, soft blurs; the sum of all levels is a glow that is tight
// around a light and fades out a long way from it. (The two blur kernels are the "dual filter"
// ones from Marius Bjorge's 2015 SIGGRAPH talk.)
#include "post.hlsli"

Texture2D srcTex : register(t0);
SamplerState linearClamp : register(s0);

float3 Tap(float2 uv) { return srcTex.SampleLevel(linearClamp, uv, 0).rgb; }

float4 main(QuadIn i) : SV_Target {
    float2 t = srcSize.zw;
    if (bloomParams.w < 0.5) {
        // four taps, each the average of four pixels; a tap counts for less the brighter it is, so a single glinting pixel does not flicker
        float3 a = Tap(i.uv + float2(-t.x, -t.y)), b = Tap(i.uv + float2(t.x, -t.y)), c = Tap(i.uv + float2(-t.x, t.y)), d = Tap(i.uv + float2(t.x, t.y));
        float wa = 1.0 / (1.0 + Luma(a)), wb = 1.0 / (1.0 + Luma(b)), wc = 1.0 / (1.0 + Luma(c)), wd = 1.0 / (1.0 + Luma(d));
        float3 col = (a * wa + b * wb + c * wc + d * wd) / (wa + wb + wc + wd);
        // Bright enough to glow? Going by the strongest of red, green and blue, so that a pure
        // red or blue light counts as much as a white one. The two limits follow the colour of
        // the haze (FinishScene), so that the sky itself stays out at any time of day.
        float brightest = max(col.r, max(col.g, col.b));
        return float4(col * smoothstep(bloomParams.x, bloomParams.y, brightest), 1.0);
    }
    if (bloomParams.w < 1.5) {
        float3 s = Tap(i.uv) * 4.0 + Tap(i.uv + float2(-t.x, -t.y)) + Tap(i.uv + float2(t.x, -t.y)) + Tap(i.uv + float2(-t.x, t.y)) + Tap(i.uv + float2(t.x, t.y));
        return float4(s / 8.0, 1.0);
    }
    float2 h = t * 0.5;
    float3 s = Tap(i.uv + float2(-2.0 * h.x, 0.0)) + Tap(i.uv + float2(2.0 * h.x, 0.0)) + Tap(i.uv + float2(0.0, 2.0 * h.y)) + Tap(i.uv + float2(0.0, -2.0 * h.y)) +
               2.0 * (Tap(i.uv + float2(-h.x, h.y)) + Tap(i.uv + float2(h.x, h.y)) + Tap(i.uv + float2(h.x, -h.y)) + Tap(i.uv + float2(-h.x, -h.y)));
    return float4(s / 12.0 * blurDir.z, 1.0);   // the wider the blur, the more it counts: what glows here is never brighter than white
}
