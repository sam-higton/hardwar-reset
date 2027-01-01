// Light that reaches a surface by way of another, and reflections: the second step of the
// ray-traced picture (vk_rays.cpp). relight_ps.hlsl has written down what surface each pixel
// of the view shows; from there, for every pixel of this (possibly smaller) picture:
//
//   bounced    one or two rays into the half of the world the surface faces, thicker toward
//              where it faces straight. Where a ray meets something, that thing is lit (by the
//              sun, the sky and one lamp, each with a ray to see whether it is in the open),
//              and what it sends back is the light this surface gets from there.
//   mirrored   for a surface smooth enough or of metal: one ray where the surface mirrors the
//              eye's ray to, spread by the surface's roughness; what it meets, lit the same
//              way, or the sky.
//
// One or two rays a pixel make a grainy picture. relight_settle_ps.hlsl and
// relight_smooth_ps.hlsl take the grain out, over time and across the picture, before
// relight_join_ps.hlsl adds the result to the light that arrives directly.

#include "relight_common.hlsli"

struct PSIn {
    float4 pos : SV_Position;
};
struct PSOut {
    float4 bounced : SV_Target0;    // rgb: the light arriving from other surfaces; a: how far those are (0 = none met)
    float4 mirrored : SV_Target1;   // rgb: the light arriving from where the surface mirrors to; a: how far that is; -1 = not traced here
};

struct Met {            // what a ray met
    bool hit;
    float t;
    float3 pos;
    float3 normal;      // as shaded, toward the side the ray came from
    float3 flat;        // the triangle's own, the same
    float3 albedo;      // linear
    float glow;
};

// One tap of a skin, blurred to `width` (in the skin's own width): what a ray that has spread
// that far sees of it. Written as Texel is, one way through.
float4 Blurred(uint skin, float2 uv, float width, out bool known) {
    uint sheet = skin != 0 ? g_skins[skin].texture : 0;
    known = sheet != 0 && sheet < (uint)mode.z;
    if (!known) sheet = 0;
    float2 offset = g_skins[skin].offset, scale = g_skins[skin].scale;
    float w, h;
    g_textures[NonUniformResourceIndex(sheet)].GetDimensions(w, h);
    float2 span = max(abs(scale) * float2(w, h), 1.0);
    float maxLod = max(log2(min(span.x, span.y)) - 2.0, 0.0);
    float lod = clamp(log2(max(width * max(span.x, span.y), 1e-6)), 0.0, maxLod);
    float2 edge = min(0.5 * exp2(lod) / span, 0.5);
    float2 p = clamp(Wrapped(uv), edge, 1.0 - edge);
    float4 c = g_textures[NonUniformResourceIndex(sheet)].SampleLevel(g_sampler, offset + scale * p, lod);
    return known ? c : float4(1.0, 1.0, 1.0, 1.0);
}

// The nearest thing along a ray, whichever way round its triangles are and whether the eye
// sees it or not. holes: texels the game leaves out let the ray through (costlier). spread: how
// fast the ray widens, for the blur of what it shows.
Met Meet(float3 from, float3 dir, float reach, bool holes, float spread) {
    Met m;
    m.hit = false;
    m.t = 0.0;
    m.pos = m.normal = m.flat = m.albedo = float3(0.0, 0.0, 0.0);
    m.glow = 0.0;

    RayDesc ray;
    ray.Origin = from;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_scene, holes ? RAY_FLAG_NONE : RAY_FLAG_FORCE_OPAQUE, kMaskAll, ray);
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint tri = q.CandidateInstanceID() + q.CandidatePrimitiveIndex();
        TriInfo info = g_tris[tri];
        Material mt = g_materials[info.material];
        float2 b = q.CandidateTriangleBarycentrics();
        float2 uv = g_corners[tri * 3].uv * (1.0 - b.x - b.y) + g_corners[tri * 3 + 1].uv * b.x + g_corners[tri * 3 + 2].uv * b.y;
        if (!(mt.flags & kFlagCutout) || !Hole(SkinOf(info, mt), uv)) q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return m;

    m.hit = true;
    m.t = q.CommittedRayT();
    uint tri = q.CommittedInstanceID() + q.CommittedPrimitiveIndex();
    float3x4 toScene = q.CommittedObjectToWorld3x4();
    Corner c0 = g_corners[tri * 3], c1 = g_corners[tri * 3 + 1], c2 = g_corners[tri * 3 + 2];
    float3 p0 = mul(toScene, float4(c0.p, 1.0)), p1 = mul(toScene, float4(c1.p, 1.0)), p2 = mul(toScene, float4(c2.p, 1.0));
    float2 b = q.CommittedTriangleBarycentrics();
    float3 w = float3(1.0 - b.x - b.y, b.x, b.y);
    m.pos = p0 * w.x + p1 * w.y + p2 * w.z;
    float3 across = cross(p1 - p0, p2 - p0);
    float area = max(length(across), 1e-6);
    float3 flat = across / area;
    if (dot(flat, dir) > 0.0) flat = -flat;
    m.flat = flat;
    float3 n = mul((float3x3)toScene, c0.n * w.x + c1.n * w.y + c2.n * w.z);
    n = dot(n, n) > 1e-12 ? normalize(n) : flat;
    if (dot(n, flat) < 0.0) n = -n;
    m.normal = n;

    TriInfo info = g_tris[tri];
    Material mt = g_materials[info.material];
    uint skin = (mt.flags & kFlagNoTexture) ? 0 : SkinOf(info, mt);
    float2 uv = c0.uv * w.x + c1.uv * w.y + c2.uv * w.z;
    // how wide the ray is where it arrives, in the skin's own width
    float2 e1 = c1.uv - c0.uv, e2 = c2.uv - c0.uv;
    float width = spread * m.t * sqrt(abs(e1.x * e2.y - e1.y * e2.x) / area);
    float3 plain = dot(mt.base, float3(1.0, 1.0, 1.0)) > 0.05 ? mt.base : float3(0.5, 0.5, 0.5);
    float3 colour = plain;
    if (skin != 0) {
        bool known;
        float4 texel = Blurred(skin, uv, width, known);
        // (a skin the game has not drawn yet is not known here: most of what the eye cannot see)
        colour = known ? texel.rgb : plain;
    }
    if ((mt.detail.x != 0 || mt.detail.y != 0) && !(mt.flags & kFlagNoTexture)) {
        // the layers of grain under some surfaces, as in relight_ps.hlsl
        float rep = mt.detailRepeat;
        bool knownA, knownB;
        float3 ga = Blurred(mt.detail.x < (uint)skyReach.z ? mt.detail.x : 0, uv * rep, width * rep, knownA).rgb;
        float3 gb = Blurred(mt.detail.y < (uint)skyReach.z ? mt.detail.y : 0, uv * rep, width * rep, knownB).rgb;
        float3 grain = (knownA ? ga : float3(0.0, 0.0, 0.0)) + (knownB ? gb : float3(0.0, 0.0, 0.0));
        if (knownA || knownB) colour = saturate(2.0 * colour * saturate(grain));
    }
    m.albedo = Linear(colour);
    m.glow = mt.glow;
    return m;
}

// The light of the lamps on a point, by one of them: the one picked, by chance, in proportion
// to how much each would give with nothing in the way, and one ray to see whether it is.
float3 LampsAt(float3 pos, float3 flat, float3 normal, float3 from, float pick) {
    if (gridDims.w <= 0) return float3(0.0, 0.0, 0.0);
    int3 cell = (int3)floor((pos - gridMin.xyz) / gridMin.w);
    if (any(cell < int3(0, 0, 0)) || any(cell >= gridDims.xyz)) return float3(0.0, 0.0, 0.0);
    uint at = (uint)(cell.x + gridDims.x * (cell.y + gridDims.y * cell.z)) * 2;
    uint first = g_grid[at], count = g_grid[at + 1];
    float total = 0.0, chosenWeight = 0.0, chosenReach = 0.0;
    float3 chosen = float3(0.0, 0.0, 0.0), chosenDir = float3(0.0, 1.0, 0.0);
    for (uint i = 0; i < count; ++i) {
        Light l = g_lights[g_grid[first + i]];
        float3 to = l.pos - pos;
        float dist = length(to);
        if (dist >= l.range) continue;
        float3 dir = to / max(dist, 1e-3);
        if (dot(dir, flat) <= 0.0) continue;
        float fade = 1.0 - dist / l.range;
        float3 lit = l.colour * (fade * fade * l.size * l.size / (dist * dist + l.size * l.size) * saturate(dot(normal, dir)));
        float weight = dot(lit, float3(1.0, 1.0, 1.0));
        if (weight <= 1e-6) continue;
        total += weight;
        float chance = weight / total;
        if (pick < chance) {
            chosen = lit;
            chosenWeight = weight;
            chosenDir = dir;
            chosenReach = max(dist - l.size, 0.0);
            pick = pick / chance;
        } else {
            pick = (pick - chance) / (1.0 - chance);
        }
    }
    if (chosenWeight <= 0.0 || !Clear(from, chosenDir, chosenReach)) return float3(0.0, 0.0, 0.0);
    return chosen * (total / chosenWeight);
}

// What a ray that meets nothing sees in a direction: the sky, brighter overhead.
float3 SkyAlong(float3 d) {
    return skyShown.rgb * lerp(skyReach.y, 1.0, saturate(d.y * 0.5 + 0.5));
}

// Light no brighter than a limit, in the same colour. One ray in thousands lands right beside a
// lamp and comes back with more light than all its neighbours together; left as it is, it
// shows as a spark that no amount of smoothing takes out.
float3 Held(float3 c, float limit) {
    float most = max(c.r, max(c.g, c.b));
    return most > limit ? c * (limit / most) : c;
}

// The light a met surface sends back along the ray: what the sun, the sky and the lamps give
// it, in its own colour. shining: how much of what it gives off by itself counts too. (The
// lamps are counted as lamps already: on a dull surface as their light, on a smooth one as
// their highlight. So only a surface smooth enough to show a lamp's picture sees it here, and
// otherwise only what is too faint to be a lamp is added.)
float3 Sent(Met m, float3 along, float2 q, float salt, float shining) {
    float3 from = m.pos + m.flat * (0.75 + length(m.pos) * 2.5e-4);
    float3 e = ambient.rgb;
    if (dot(sunColour.rgb, float3(1, 1, 1)) > 0.0 && dot(m.flat, sunDir.xyz) > 0.0) {
        float nl = saturate(dot(m.normal, sunDir.xyz));
        if (nl > 0.0 && Clear(from, sunDir.xyz, centre.z * 4.0)) e += sunColour.rgb * (nl * SunThroughClouds(from));
    }
    {
        float3 t, b;
        Frame(m.normal, t, b);
        float u = Noise(q + 91.0, salt + 3.0), ang = Chance(q, salt + 5.0) * 2.0 * kPi;
        float3 d = normalize((t * cos(ang) + b * sin(ang)) * sqrt(u) + m.normal * sqrt(1.0 - u));
        float open = dot(d, m.flat) > 0.0 && Clear(from, d, skyReach.x) ? lerp(skyReach.y, 1.0, saturate(d.y * 0.5 + 0.5)) : 0.0;
        e += skyColour.rgb * lerp(open, lerp(skyReach.y, 1.0, saturate(m.normal.y * 0.5 + 0.5)), skyReach.w);
    }
    e += LampsAt(m.pos, m.flat, m.normal, from, Noise(q + 7.0, salt + 9.0));
    float3 c = m.albedo * e;
    c += m.albedo * m.glow * ambient.w * (m.glow < skyShown.w ? 1.0 : shining);
    // the game's haze between here and there
    if (haze.z > 0.0) c = lerp(c, SkyAlong(along), saturate((m.t - haze.x) / max(haze.y - haze.x, 1.0)));
    return Held(c, smooth.w);
}

// A direction a surface of roughness `a` (squared already) mirrors the eye's ray by: one of the
// tiny facets it is thought of as made of, picked among those the eye can see. ve: toward the
// eye, in the surface's own frame (z = its direction). (Heitz, "Sampling the GGX distribution
// of visible normals", 2018.)
float3 Facet(float3 ve, float a, float u1, float u2) {
    float3 vh = normalize(float3(a * ve.x, a * ve.y, ve.z));
    float lensq = vh.x * vh.x + vh.y * vh.y;
    float3 t1 = lensq > 1e-12 ? float3(-vh.y, vh.x, 0.0) / sqrt(lensq) : float3(1.0, 0.0, 0.0);
    float3 t2 = cross(vh, t1);
    float r = sqrt(u1), phi = 2.0 * kPi * u2;
    float p1 = r * cos(phi), p2 = r * sin(phi);
    float s = 0.5 * (1.0 + vh.z);
    p2 = (1.0 - s) * sqrt(max(0.0, 1.0 - p1 * p1)) + s * p2;
    float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
    return normalize(float3(a * nh.x, a * nh.y, max(0.0, nh.z)));
}

PSOut main(PSIn i) {
    PSOut o;
    o.bounced = float4(0.0, 0.0, 0.0, 0.0);
    o.mirrored = float4(0.0, 0.0, 0.0, -1.0);

    int2 q = int2(i.pos.xy);
    int3 at = int3(ViewPixel(q), 0);
    float4 props = g_props.Load(at);
    if (props.a <= 0.0) return o;   // nothing there
    float z = g_depths.Load(at).g;
    float4 folded = g_normals.Load(at);
    float3 n = Unfolded(folded.rg), flat = Unfolded(folded.ba);
    float3 ray = EyeRay(float2(at.xy) + 0.5);
    float3 pos = ray * z;
    float3 toEye = -normalize(ray);
    float rough = props.r, metal = props.g;
    float3 from = pos + flat * (0.75 + z * 2.5e-4);
    float salt = (float)(mode.y & 63);
    float2 px = float2(q);
    float3 t, b;
    Frame(n, t, b);

    // bounced light
    int rays = (int)bounce.y;
    if (rays > 0 && mode.x != 12) {
        float3 sum = float3(0.0, 0.0, 0.0);
        float far = 0.0, met = 0.0;
        for (int k = 0; k < rays; ++k) {
            float u = (k + Noise(px + 41.0, salt + k * 7.0)) / rays, ang = Chance(px, salt + 13.0 + k * 3.0) * 2.0 * kPi;
            float3 d = normalize((t * cos(ang) + b * sin(ang)) * sqrt(u) + n * sqrt(1.0 - u));
            if (dot(d, flat) <= 0.0) d = reflect(d, flat);   // (the shaded direction leans away from the triangle's own)
            Met m = Meet(from, d, haze.w, false, 0.35);
            if (m.hit) {
                sum += Sent(m, d, px + k * 19.0, salt, 0.0);
                far += m.t;
                met += 1.0;
            }
        }
        o.bounced = float4(sum / rays, met > 0.0 ? far / met : 0.0);
    }

    // reflections
    bool everything = mode.x == 12;   // for looking into it: every surface a perfect mirror
    if ((bounce.z > 0.0 && (metal > 0.05 || rough < 0.75)) || everything) {
        float a = everything ? 0.0 : rough * rough;
        float3 ve = float3(dot(toEye, t), dot(toEye, b), max(dot(toEye, n), 1e-3));
        float3 h = a > 1e-4 ? Facet(normalize(ve), a, Noise(px + 67.0, salt + 21.0), Chance(px, salt + 29.0)) : float3(0.0, 0.0, 1.0);
        float3 d = reflect(-toEye, normalize(t * h.x + b * h.y + n * h.z));
        if (dot(d, flat) <= 0.0) d = reflect(-toEye, n);
        if (dot(d, flat) <= 0.0) d = reflect(d, flat);
        float reach = max(haze.w, centre.z * 2.0);
        Met m = Meet(from, d, reach, true, 0.004 + a * 0.6);
        o.mirrored = m.hit ? float4(Sent(m, d, px + 53.0, salt + 2.0, everything ? 1.0 : 1.0 - smoothstep(0.1, 0.25, rough)), m.t) : float4(haze.z > 0.0 ? SkyAlong(d) : skyShown.rgb, reach);
    }
    return o;
}
