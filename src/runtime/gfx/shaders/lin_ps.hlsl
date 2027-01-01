// Turns the depth buffer into distance from the viewer, at the size the frame is shown at.
// The game's depth values are the square root of a scaled distance; the two numbers that undo
// that are measured from each frame's own vertices (see FinishScene in d3d11_backend.cpp).
#include "post.hlsli"

#ifdef MSAA
Texture2DMS<float> depthTex : register(t0);
#else
Texture2D<float> depthTex : register(t0);
#endif

float Distance(int2 p) {
    p = clamp(p, int2(0, 0), int2(sceneSize.xy) - 1);
#ifdef MSAA
    float z = depthTex.Load(p, 0);
#else
    float z = depthTex.Load(int3(p, 0));
#endif
    if (z >= 0.99999) return 1.0e6;   // nothing drawn here: sky
    return max(depthFit.x + z * z * depthFit.y, 1.0e-4);
}

float4 main(QuadIn i) : SV_Target {
    // The frame pixel's centre lies between depth values when the view is drawn larger than it is
    // shown. Taking the nearest one would put neighbouring pixels' distances a fraction of a
    // pixel off, now one way and now the other, and a smooth wall would come out rippled. So the
    // distance is worked out for the very centre, from the four values around it: 1 / distance
    // runs in a straight line across a flat surface, and that is what is blended.
    float2 at = i.uv * sceneSize.xy - 0.5;
    int2 p = int2(floor(at));
    float2 f = at - floor(at);
    float d00 = Distance(p), d10 = Distance(p + int2(1, 0)), d01 = Distance(p + int2(0, 1)), d11 = Distance(p + int2(1, 1));
    float nearest = f.y < 0.5 ? (f.x < 0.5 ? d00 : d10) : (f.x < 0.5 ? d01 : d11);
    float lo = min(min(d00, d10), min(d01, d11)), hi = max(max(d00, d10), max(d01, d11));
    // across an edge between a near thing and a far one there is nothing to blend: the nearest value stands
    float d = hi > lo * 1.03 ? nearest : 1.0 / lerp(lerp(1.0 / d00, 1.0 / d10, f.x), lerp(1.0 / d01, 1.0 / d11, f.x), f.y);
    return float4(d, 0.0, 0.0, 0.0);
}
