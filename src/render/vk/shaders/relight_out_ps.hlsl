// The last step of the ray-traced picture (vk_rays.cpp): the light that relight_ps.hlsl worked
// out is brought into the range a screen can show, the game's haze is laid over it, and the
// result goes into the 3D view with a depth, so that what the game still draws itself
// afterwards (glass, smoke, shots) fits in front of and behind it. The air goes in here too
// (relight_air_ps.hlsl): the light the haze catches, and the clouds in front of each pixel,
// over the game's sky as well.
//
// That depth is not the game's own. The game hands Direct3D the square root of the distance at
// each corner, which Direct3D then spreads evenly over the triangle on the screen: right at
// the corners, but well off inside a large triangle. Against a picture that knows every
// pixel's distance exactly that would put smoke behind walls it is in front of. So in a
// ray-traced frame everything uses 1 - near / distance instead, which is exact at every pixel
// of a flat triangle: here, and for the game's triangles (SceneView::GameDraw converts their
// corners).

#include "relight_frame.hlsli"

[[vk::binding(1, 0)]] Texture2D g_light;       // rgb: the light; a: how much of the pixel something covers
[[vk::binding(2, 0)]] Texture2D g_depths;      // r: depth as the game counts it; g: distance straight ahead
[[vk::binding(3, 0)]] Texture2D g_adapt;       // one pixel: r: the exposure
[[vk::binding(4, 0)]] Texture2D g_airClouds;   // relight_air_ps.hlsl's two pictures, smaller than this one by air.x
[[vk::binding(5, 0)]] Texture2D g_airHaze;

struct PSOut {
    float4 colour : SV_Target;
    float depth : SV_Depth;
};

// Light of any strength to 0..1, with bright parts rolling off softly instead of clipping
// (the curve widely used as a fit to the film industry's "ACES" one).
float3 Tonemap(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// A colour (linear) with the light the air catches laid over it: more light brightens, never
// past white; where the air is darker than the game's haze has it, the colour is dimmed.
float3 Lit(float3 c, float3 caught) {
    return (1.0 - (1.0 - c) * exp(-max(caught, 0.0))) * exp(min(caught, 0.0));
}

float Grain(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

// The air's pictures at a pixel of the view: from the pixels of the smaller pictures around it,
// those whose ray went as far as this pixel's does (so that the air in front of a near thing
// does not spill over its edge onto the far thing behind, or the other way round).
void Air(float2 at, float far, out float4 clouds, out float3 caught) {
    int s = (int)air.x;
    float2 c = (at - (float)(s >> 1) - 0.5) / (float)s;
    int2 c0 = int2(floor(c));
    float2 f = c - float2(c0);
    float w2, h2;
    g_airHaze.GetDimensions(w2, h2);
    float4 sumC = float4(0.0, 0.0, 0.0, 0.0), anyC = float4(0.0, 0.0, 0.0, 0.0);
    float3 sumH = float3(0.0, 0.0, 0.0), anyH = float3(0.0, 0.0, 0.0);
    float weight = 0.0, anyWeight = 0.0;
    for (int k = 0; k < 4; ++k) {
        int2 tap = clamp(c0 + int2(k & 1, k >> 1), int2(0, 0), int2(w2, h2) - 1);
        float w = ((k & 1) ? f.x : 1.0 - f.x) * ((k >> 1) ? f.y : 1.0 - f.y) + 1e-4;
        float4 hz = g_airHaze.Load(int3(tap, 0)), cl = g_airClouds.Load(int3(tap, 0));
        anyC += cl * w;
        anyH += hz.rgb * w;
        anyWeight += w;
        if (abs(hz.a - far) > 0.25) continue;
        sumC += cl * w;
        sumH += hz.rgb * w;
        weight += w;
    }
    clouds = weight > 0.0 ? sumC / weight : anyC / anyWeight;
    caught = weight > 0.0 ? sumH / weight : anyH / anyWeight;
}

PSOut main(float4 pos : SV_Position) {
    PSOut o;
    int3 at = int3(pos.xy, 0);
    float4 light = g_light.Load(at);
    float2 depths = g_depths.Load(at).rg;
    int what = mode.x;
    bool airDrawn = cloudSun.w > 0.0 || air.y > 0.0;
    bool sky = light.a <= 0.0;
    // (where nothing is: out of doors the sky, which the air is laid over; else what the game drew)
    if (sky && (!airDrawn || haze.z <= 0.0 || (what != 0 && what < 13))) discard;

    float4 clouds = float4(0.0, 0.0, 0.0, 0.0);
    float3 caught = float3(0.0, 0.0, 0.0);
    if (airDrawn) Air(pos.xy, sky ? 24.0 : log2(max(depths.g * length(EyeRay(pos.xy)), 2.0)), clouds, caught);
    float exposure = fogShown.w > 0.0 ? fogShown.w : g_adapt.Load(int3(0, 0, 0)).r;

    float z = depths.r * depths.r / frame.z + centre.w;   // the distance straight ahead, from the depth as the game counts it
    float3 c = light.rgb;
    bool picture = what == 0, lightOnly = what == 5 || what == 6 || (what >= 8 && what < 13);
    if (picture || lightOnly) c = Tonemap(c * exposure);
    c = pow(saturate(c), 1.0 / 2.2);
    float covers = light.a;
    if (picture) {
        // the haze, as the game lays it over its own triangles: by distance straight ahead
        if (sky) c = fogShown.rgb;
        else if (haze.z > 0.0) c = lerp(c, fogShown.rgb, saturate((z - haze.x) / max(haze.y - haze.x, 1.0)));
        // the clouds in front
        c = c * (1.0 - clouds.a) + clouds.rgb;
        // and the light the air catches, over all of it (that air is down here, below the clouds)
        c = pow(Lit(pow(c, 2.2), caught), 1.0 / 2.2);
        c += (Grain(pos.xy) - 0.5) / 255.0;   // the step to 8 bits must not show as bands
        // (the sky is the game's own where neither clouds nor lit air change it)
        if (sky) covers = 1.0;
    } else if (what == 13) {
        c = clouds.rgb;                       // the clouds alone
        covers = 1.0;
    } else if (what == 14) {
        c = pow(Lit(float3(0.18, 0.18, 0.18), caught), 1.0 / 2.2);   // the light the air catches, alone: over a middling grey
        covers = 1.0;
    }
    o.colour = float4(c, covers);
    o.depth = sky ? 1.0 : 1.0 - camForward.w / max(z, camForward.w);
    return o;
}
