// What the shaders of the ray-traced picture share: the scene as the graphics card holds it
// (gfx/ray_scene.h), the frame's numbers, and the small tools all of them use.
//
// Everything is in "scene space": the world's directions, with the eye at the origin.

#include "relight_frame.hlsli"

struct Corner {
    float3 p;
    float3 n;
    float2 uv;
};
struct TriInfo {
    uint material;
    uint skin;      // 0 = the material's own; all bits set = none, whatever the material's
};
struct Skin {       // one of the game's textures, which lies somewhere in a sheet with others
    uint texture;   // the sheet; 0 = not known yet
    uint flags;
    float2 offset;  // place in the sheet = offset + scale * the model's own coordinate (0..1)
    float2 scale;
    float2 reserved;
};
struct Material {
    float3 base;    // its colour where it has no texture, as the game holds it (for the screen, not linear)
    float glow;     // how strongly it shines by itself
    float rough;
    float metal;
    uint skin;      // 0 = none
    uint flags;
    uint2 detail;   // two skins of fine grain laid under the surface's own; 0 = none
    float detailRepeat;
    uint reserved;
};
struct Light {
    float3 pos;
    float range;    // where its light has faded to nothing
    float3 colour;
    float size;     // its radius as a thing: softens its shadows a little and keeps its light finite close up
};

[[vk::binding(1, 0)]] RaytracingAccelerationStructure g_scene;
[[vk::binding(2, 0)]] StructuredBuffer<Corner> g_corners;
[[vk::binding(3, 0)]] StructuredBuffer<TriInfo> g_tris;
[[vk::binding(4, 0)]] StructuredBuffer<Material> g_materials;
[[vk::binding(5, 0)]] StructuredBuffer<Light> g_lights;
[[vk::binding(6, 0)]] StructuredBuffer<uint> g_grid;
[[vk::binding(7, 0)]] SamplerState g_sampler;
[[vk::binding(8, 0)]] Texture2D g_textures[2048];
[[vk::binding(9, 0)]] StructuredBuffer<Skin> g_skins;
[[vk::binding(10, 0)]] Texture2D g_seenBefore;   // PSOut::seen of the frame before
// What relight_ps.hlsl found at each pixel of the view, for the steps after it.
[[vk::binding(11, 0)]] Texture2D g_depths;       // r: depth as the game counts it; g: distance straight ahead (0 = nothing there)
[[vk::binding(12, 0)]] Texture2D g_normals;      // rg: the surface's direction as shaded; ba: the triangle's own (both folded, see Folded)
[[vk::binding(13, 0)]] Texture2D g_albedo;       // the surface's own colour
[[vk::binding(15, 0)]] Texture2D g_adapt;        // one pixel: r: the exposure; g: how bright the view was, the frames before (relight_adapt_ps.hlsl)
[[vk::binding(14, 0)]] Texture2D g_props;        // r: roughness; g: metal; b: 1 = part of what the eye sits inside; a: 1 = something is there
// The clouds' pattern, made when the renderer starts (vk_rays.cpp): it repeats in every direction.
// r: the large shapes; g: fine grain that wears their edges; b: how much cloud there is hereabouts; a: spare.
[[vk::binding(16, 0)]] Texture3D g_noise;
[[vk::binding(17, 0)]] Texture2D g_airClouds;    // relight_air_ps.hlsl's own results of the frame before
[[vk::binding(18, 0)]] Texture2D g_airHaze;

static const uint kMaskSeen = 1;      // what the eye sees: what the game placed in this frame
static const uint kMaskShadow = 2;    // what stands in the way of light
static const uint kFlagCutout = 1;    // Material::flags: texels the game leaves out are holes
static const uint kFlagNoTexture = 2; // show the material's colour, never a texture
static const int kModeFlipFront = 1;  // mode.w: which way round a triangle's front is

static const uint kMaskAll = 3;
static const float kSettleFrames = 12.0;   // over how many frames what a point sees of the sun and the sky is averaged

// Which skin a triangle wears; 0 = none.
uint SkinOf(TriInfo info, Material m) {
    uint k = info.skin == 0xFFFFFFFF ? 0 : info.skin != 0 ? info.skin : m.skin;
    return k < (uint)skyReach.z ? k : 0;
}

// A coordinate over a skin, brought into 0..1 (beyond that the skin repeats).
float2 Wrapped(float2 uv) {
    return float2(uv.x >= 0.0 && uv.x <= 1.0 ? uv.x : frac(uv.x), uv.y >= 0.0 && uv.y <= 1.0 ? uv.y : frac(uv.y));
}

// The texel a ray's hit shows. dx, dy: how far the coordinate moves from this pixel to the
// next, for the blur a texture needs when seen from afar or at a slant (several taps along the
// slant). A skin shares its sheet with others: no tap leaves it, and it is never blurred so far
// that its neighbours would show. `known` is false while the sheet is not known yet.
float4 Texel(uint skin, float2 uv, float2 dx, float2 dy, float sharper, out bool known) {
    // One way through, with no early way out, and the sheet named in full at each use: written
    // otherwise, one maker's cards were seen to read some other sheet than the one meant.
    uint sheet = skin != 0 ? g_skins[skin].texture : 0;
    known = sheet != 0 && sheet < (uint)mode.z;
    if (!known) sheet = 0;   // (sheet 0 is always there: a blank)
    float2 offset = g_skins[skin].offset, scale = g_skins[skin].scale;
    float w, h;
    g_textures[NonUniformResourceIndex(sheet)].GetDimensions(w, h);
    float2 span = max(abs(scale) * float2(w, h), 1.0);     // the skin's size in texels
    float2 gx = dx * span, gy = dy * span;                 // the pixel's footprint, in texels
    float lx = length(gx), ly = length(gy);
    float major = max(lx, ly), minor = max(min(lx, ly), 1e-6);
    float2 along = (lx >= ly ? dx : dy);                   // the long way of the footprint, in the skin's 0..1
    float taps = clamp(ceil(major / minor), 1.0, 16.0);
    float maxLod = max(log2(min(span.x, span.y)) - 2.0, 0.0);
    float lod = clamp(log2(max(major / taps, 1e-6)) - sharper, 0.0, maxLod);
    float2 edge = min(0.5 * exp2(lod) / span, 0.5);        // half a blurred texel, in the skin's 0..1
    float2 at = Wrapped(uv);
    // the taps' reach, shortened when the blur had to be held back
    float reach = min(major, exp2(lod) * taps) / max(major, 1e-6);
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (float i = 0.0; i < taps; i += 1.0) {
        float2 p = clamp(at + along * reach * ((i + 0.5) / taps - 0.5), edge, 1.0 - edge);
        sum += g_textures[NonUniformResourceIndex(sheet)].SampleLevel(g_sampler, offset + scale * p, lod);
    }
    return known ? sum / taps : float4(1.0, 1.0, 1.0, 1.0);
}

// Whether the texel there is one the game leaves out (a hole).
bool Hole(uint skin, float2 uv) {
    uint sheet = skin != 0 ? g_skins[skin].texture : 0;
    bool known = sheet != 0 && sheet < (uint)mode.z;
    if (!known) sheet = 0;
    float2 offset = g_skins[skin].offset, scale = g_skins[skin].scale;
    float w, h;
    g_textures[NonUniformResourceIndex(sheet)].GetDimensions(w, h);
    float2 edge = min(0.5 / max(abs(scale) * float2(w, h), 1.0), 0.5);
    float2 p = clamp(Wrapped(uv), edge, 1.0 - edge);
    return known && g_textures[NonUniformResourceIndex(sheet)].SampleLevel(g_sampler, offset + scale * p, 0.0).a < 0.5;
}

float3 Bary(float3 p, float3 a, float3 b, float3 c) {
    float3 v0 = b - a, v1 = c - a, v2 = p - a;
    float d00 = dot(v0, v0), d01 = dot(v0, v1), d11 = dot(v1, v1), d20 = dot(v2, v0), d21 = dot(v2, v1);
    float inv = 1.0 / max(d00 * d11 - d01 * d01, 1e-20);
    float v = (d11 * d20 - d01 * d21) * inv, w = (d00 * d21 - d01 * d20) * inv;
    return float3(1.0 - v - w, v, w);
}

// Whether nothing stands between a point and somewhere `reach` away in a direction.
bool Clear(float3 from, float3 dir, float reach) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(g_scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE, kMaskShadow, ray);
    q.Proceed();
    return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

// How much cloud there is at a point of the scene: 0 none, 1 thick. `fine`: with the edges worn
// by fine grain, as the eye sees them; without, the shape is rounder (enough for shadows).
float CloudAt(float3 p, bool fine) {
    float h = (p.y - cloud.x) / max(cloud.y - cloud.x, 1.0);
    if (h <= 0.0 || h >= 1.0) return 0.0;
    float3 q = (p + cloudAt.xyz) / cloudAt.w;
    float4 n = g_noise.SampleLevel(g_sampler, q, 0.0);
    // flat underneath, heaped up in the middle, thinning out toward the top
    float shape = saturate(h * 6.0) * saturate((1.0 - h) * 1.6);
    // more cloud in some parts of the sky than in others (the pattern, read much larger)
    float cover = cloud.z * lerp(0.45, 1.45, g_noise.SampleLevel(g_sampler, q * float3(0.25, 0.5, 0.25) + 0.37, 0.0).b);
    float d = n.r * shape - (1.0 - cover);
    if (d <= -0.11) return 0.0;
    if (fine) {
        // the edge moved in and out by fine grain: wisps underneath, cauliflower on top
        float grain = g_noise.SampleLevel(g_sampler, q * 5.0 + 0.5, 0.0).g;
        grain = lerp(grain, 1.0 - grain, saturate(h * 4.0));
        float finer = g_noise.SampleLevel(g_sampler, q * 19.0 + 0.25, 0.0).g;
        d += 0.105 - grain * 0.2 - finer * 0.08;
    }
    return saturate(d * (fine ? 16.0 : 3.0));
}

// How much of the sun's light gets through the clouds to a point: 1 all of it.
float SunThroughClouds(float3 p) {
    if (cloud.z <= 0.0 || sunDir.y <= 0.02 || p.y >= cloud.y) return 1.0;
    // the stretch of the way to the sun that lies in the clouds' layer (a low sun's way is long: not all of it)
    float t0 = max((cloud.x - p.y) / sunDir.y, 0.0), t1 = (cloud.y - p.y) / sunDir.y;
    float len = min(t1 - t0, (cloud.y - cloud.x) * 3.0);
    if (len <= 0.0) return 1.0;
    float sum = 0.0;
    for (int i = 0; i < 4; ++i) sum += CloudAt(p + sunDir.xyz * (t0 + len * (i + 0.5) * 0.25), false);
    // (a cloud's shadow from so high up has no sharp edge: it deepens with how much cloud the light met)
    return lerp(1.0, airWas.z, 1.0 - exp(-sum * 0.25 * 5.0));
}

// Two directions square to n and to each other.
void Frame(float3 n, out float3 t, out float3 b) {
    float3 up = abs(n.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

