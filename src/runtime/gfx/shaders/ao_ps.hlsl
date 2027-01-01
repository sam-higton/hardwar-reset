// Ambient occlusion: how much of the open space around each visible point is taken up by nearby
// surfaces, worked out from the distance picture alone. Crevices, and the places where things
// meet, come out darker. (The estimate is the one from "Scalable Ambient Obscurance", McGuire et
// al. 2012.) The result is rough from pixel to pixel; ao_blur_ps smooths it.
#include "post.hlsli"

Texture2D<float> distTex : register(t0);

float Dist(int2 p) { return distTex.Load(int3(clamp(p, int2(0, 0), int2(outSize.xy) - 1), 0)); }

// Where a frame pixel at a given distance is, in the game's own view space (x right, y down, z away).
float3 ViewPos(float2 px, float d) {
    float2 centre = (viewRect.xy + viewRect.zw) * 0.5;
    return float3((px - centre) / depthFit.zw * d, d);
}

float4 main(QuadIn i) : SV_Target {
    int2 p = int2(i.pos.xy);
    float d0 = Dist(p);
    if (d0 >= aoParams.w) return float4(1.0, 1.0, 1.0, 1.0);   // sky, and anything beyond the fade
    float3 P = ViewPos(i.pos.xy, d0);

    // which way the surface faces: from the neighbour whose distance is closer to this pixel's, each way, so that edges do not bend it
    float dl = Dist(p + int2(-1, 0)), dr = Dist(p + int2(1, 0)), du = Dist(p + int2(0, -1)), dd = Dist(p + int2(0, 1));
    float3 ax = abs(dl - d0) < abs(dr - d0) ? P - ViewPos(i.pos.xy + float2(-1.0, 0.0), dl) : ViewPos(i.pos.xy + float2(1.0, 0.0), dr) - P;
    float3 ay = abs(du - d0) < abs(dd - d0) ? P - ViewPos(i.pos.xy + float2(0.0, -1.0), du) : ViewPos(i.pos.xy + float2(0.0, 1.0), dd) - P;
    float3 n = cross(ay, ax);   // towards the viewer
    float len = length(n);
    if (len < 1.0e-20) return float4(1.0, 1.0, 1.0, 1.0);
    n /= len;

    // the radius that is looked at, on screen; very near surfaces would need a huge one, so it is capped
    float radius = aoParams.y;
    float rpx = radius * depthFit.w / d0;
    float maxPx = 0.12 * outSize.y;
    if (rpx > maxPx) {
        radius *= maxPx / rpx;
        rpx = maxPx;
    }
    if (rpx < 1.0) return float4(1.0, 1.0, 1.0, 1.0);

    const int COUNT = 16;
    float r2 = radius * radius;
    float bias = 0.03 * radius;
    float turn = Noise(i.pos.xy) * 6.2831853;
    float sum = 0.0;
    for (int k = 0; k < COUNT; ++k) {
        float t = (k + 0.5) / COUNT;
        float angle = turn + k * 2.3999632;   // the golden angle: an even spiral
        int2 q = int2(i.pos.xy + float2(cos(angle), sin(angle)) * max(sqrt(t) * rpx, 1.0));
        float3 v = ViewPos(float2(q) + 0.5, Dist(q)) - P;
        float vv = dot(v, v), vn = dot(v, n);
        float f = max(r2 - vv, 0.0);
        sum += f * f * f * max((vn - bias) / (vv + 1.0e-4 * r2), 0.0);
    }
    float a = max(0.0, 1.0 - sum * radius / (r2 * r2 * r2) * (5.0 / COUNT));

    a = lerp(1.0, a, saturate(rpx - 1.0));                                                     // nothing to see at under a pixel
    a = lerp(1.0, a, saturate((aoParams.w - d0) / max(aoParams.w - aoParams.z, 1.0e-4)));   // fades out into the haze
    return float4(a, a, a, 1.0);
}
