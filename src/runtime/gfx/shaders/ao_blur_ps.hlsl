// Smooths the occlusion picture along one direction (run once across and once down), without
// letting it spread over edges: a neighbour counts only as far as its distance fits the surface
// this pixel is on, going by that surface's own slope.
#include "post.hlsli"

Texture2D<float> aoTex : register(t0);
Texture2D<float> distTex : register(t1);

float Dist(int2 p) { return distTex.Load(int3(clamp(p, int2(0, 0), int2(outSize.xy) - 1), 0)); }
float Occ(int2 p) { return aoTex.Load(int3(clamp(p, int2(0, 0), int2(outSize.xy) - 1), 0)); }

float4 main(QuadIn i) : SV_Target {
    int2 p = int2(i.pos.xy);
    int2 step = int2(blurDir.xy);
    float a0 = Occ(p);
    float d0 = Dist(p);
    if (d0 >= aoParams.w) return float4(a0, a0, a0, 1.0);

    float back = d0 - Dist(p - step), ahead = Dist(p + step) - d0;
    float slope = abs(back) < abs(ahead) ? back : ahead;

    static const float kWeights[4] = {0.923, 0.726, 0.487, 0.278};
    float sum = a0, total = 1.0;
    for (int k = 1; k <= 4; ++k) {
        for (int s = -1; s <= 1; s += 2) {
            int2 q = p + step * (k * s);
            float expected = d0 + slope * (k * s);
            float tolerance = 0.004 * d0 + 0.5 * abs(slope) * k + 1.0e-6;
            float w = kWeights[k - 1] * saturate(1.0 - abs(Dist(q) - expected) / tolerance);
            sum += Occ(q) * w;
            total += w;
        }
    }
    float a = sum / total;
    return float4(a, a, a, 1.0);
}
