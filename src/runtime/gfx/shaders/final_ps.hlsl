// Last finishing pass: sharpening, occlusion, glow, brightness / contrast / saturation, and a
// grain of noise below what the eye sees that keeps gradual colour changes from showing as bands.
// The HUD is laid over the result afterwards, so none of this touches it.
#include "post.hlsli"

Texture2D sceneTex : register(t0);        // the 3D view at the size it is shown at
Texture2D<float> aoTex : register(t1);
Texture2D bloomTex : register(t2);
SamplerState linearClamp : register(s0);

// neighbours are taken from inside the view only: beside it lies something else (black bars, a menu screen)
float3 Scene(int2 p) { return sceneTex.Load(int3(clamp(p, int2(viewRect.xy), int2(ceil(viewRect.zw)) - 1), 0)).rgb; }

float4 main(QuadIn i) : SV_Target {
    int2 p = int2(i.pos.xy);
    float3 c = Scene(p);

    float sharpen = colorParams.w;
    if (sharpen > 0.0) {
        // Contrast-adaptive: the pixel is pushed away from the average of its four neighbours, by
        // as much as it can be without any of them overshooting black or white, so edges that
        // are already hard are left alone. (The "RCAS" pass of AMD's FidelityFX Super Resolution 1.)
        float3 n = Scene(p + int2(0, -1)), s = Scene(p + int2(0, 1)), w = Scene(p + int2(-1, 0)), e = Scene(p + int2(1, 0));
        float3 lo = min(min(n, s), min(w, e)), hi = max(max(n, s), max(w, e));
        float3 hitMin = min(lo, c) / max(4.0 * hi, 1.0e-5);
        float3 hitMax = (1.0 - max(hi, c)) / min(4.0 * lo - 4.0, -1.0e-5);
        float3 lobes = max(-hitMin, hitMax);
        float lobe = max(-0.1875, min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * sharpen;
        c = (lobe * (n + s + w + e) + c) / (4.0 * lobe + 1.0);
    }

    float occlusion = aoParams.x > 0.0 ? lerp(1.0, aoTex.Load(int3(p, 0)), aoParams.x) : 1.0;
    float3 glow = bloomParams.z > 0.0 ? bloomTex.SampleLevel(linearClamp, i.pos.xy * outSize.zw, 0).rgb * bloomParams.z : float3(0.0, 0.0, 0.0);
    if (misc.w > 0.5) return float4(misc.w < 1.5 ? occlusion.xxx : glow, 1.0);   // [debug] picture_view
    // The glow is laid over like light on a screen: it brightens what is darker than itself and
    // leaves what is already bright alone, so a light keeps its own shape inside its halo
    // instead of growing into a white blob.
    c = saturate(c * occlusion);
    c += saturate(glow) * (1.0 - c);

    c = pow(saturate(c), colorParams.x);               // brightness: lifts or lowers the middle, black and white stay
    c = (c - 0.5) * colorParams.y + 0.5;               // contrast: around mid grey
    c = lerp(Luma(c).xxx, c, colorParams.z);           // saturation
    if (misc.z > 0.5) c += (Noise(i.pos.xy) + Noise(i.pos.yx + 61.3) - 1.0) / 255.0;
    return float4(saturate(c), 1.0);
}
