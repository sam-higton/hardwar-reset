// The ray-traced picture of the captured scene (gfx/ray_scene.h), for every pixel of the 3D view:
// what the eye sees there (one ray through the pixel, by the game's own projection), and the
// light that reaches it directly: from the sun and the sky, and from everything that shines
// (lamps, signs, shots), each with a ray of its own to see whether something stands between.
//
// The result is light, not yet a colour for the screen: relight_out_ps.hlsl sets the exposure
// and lays the game's haze over it. The second output is the depth the game itself would have
// given the pixel, so that what the game still draws itself (smoke, glows, shots) fits in.
//
// Light that reaches a surface by way of another, and reflections, are not worked out here
// but in relight_bounce_ps.hlsl, from what this shader writes down about each pixel's surface
// (the last three outputs); relight_join_ps.hlsl then adds them to this shader's light.

#include "relight_common.hlsli"

struct PSIn {
    float4 pos : SV_Position;
};
struct PSOut {
    float4 light : SV_Target0;   // rgb: light toward the eye; a: 1 where something was hit
    float2 depth : SV_Target1;   // r: as the game hands it to Direct3D; g: the distance straight ahead
    // For the next frame. r: how much of the sun the pixel's point sees; g: how much of the sky
    // (both settled over several frames); b: log2 of its distance, 0 where nothing was hit;
    // a: over how many frames they have settled.
    float4 seen : SV_Target2;
    // The surface at the pixel (the first of them, where several rays go through it); see the
    // bindings in relight_common.hlsli.
    float4 normals : SV_Target3;
    float4 albedo : SV_Target4;
    float4 props : SV_Target5;
};

struct Surface {
    bool hit;
    float t;            // along the ray, which is also the depth in view space (the ray is not of length 1)
    float3 pos;
    float3 normal;      // as shaded
    float3 flat;        // the triangle's own, toward the side the ray came from
    float3 albedo;      // linear
    float glow;
    float rough, metal;
    uint tri;
    bool cabin;         // part of what the eye sits inside
};

Surface See(float3 dir, float3 dirX, float3 dirY) {
    Surface s;
    s.hit = false;
    s.t = 0.0;
    s.pos = s.normal = s.flat = s.albedo = float3(0.0, 0.0, 0.0);
    s.glow = 0.0;
    s.rough = 1.0;
    s.metal = 0.0;
    s.tri = 0;
    s.cabin = false;

    RayDesc ray;
    ray.Origin = float3(0.0, 0.0, 0.0);
    ray.Direction = dir;
    ray.TMin = camForward.w;
    ray.TMax = centre.z;
    // Like the game, a triangle is seen from its front only.
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_scene, (mode.w & kModeFlipFront) ? RAY_FLAG_CULL_FRONT_FACING_TRIANGLES : RAY_FLAG_CULL_BACK_FACING_TRIANGLES, kMaskSeen, ray);
    while (q.Proceed()) {
        // only triangles of materials with holes come by here
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint tri = q.CandidateInstanceID() + q.CandidatePrimitiveIndex();
        TriInfo info = g_tris[tri];
        Material m = g_materials[info.material];
        float2 b = q.CandidateTriangleBarycentrics();
        float2 uv = g_corners[tri * 3].uv * (1.0 - b.x - b.y) + g_corners[tri * 3 + 1].uv * b.x + g_corners[tri * 3 + 2].uv * b.y;
        if (!(m.flags & kFlagCutout) || !Hole(SkinOf(info, m), uv)) q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return s;

    s.hit = true;
    s.t = q.CommittedRayT();
    s.tri = q.CommittedInstanceID() + q.CommittedPrimitiveIndex();
    s.cabin = q.CommittedInstanceContributionToHitGroupIndex() != 0;
    float3x4 toScene = q.CommittedObjectToWorld3x4();
    Corner c0 = g_corners[s.tri * 3], c1 = g_corners[s.tri * 3 + 1], c2 = g_corners[s.tri * 3 + 2];
    float3 p0 = mul(toScene, float4(c0.p, 1.0)), p1 = mul(toScene, float4(c1.p, 1.0)), p2 = mul(toScene, float4(c2.p, 1.0));
    float2 b = q.CommittedTriangleBarycentrics();
    float3 w = float3(1.0 - b.x - b.y, b.x, b.y);
    s.pos = p0 * w.x + p1 * w.y + p2 * w.z;

    float3 flat = normalize(cross(p1 - p0, p2 - p0));
    if (dot(flat, dir) > 0.0) flat = -flat;
    s.flat = flat;
    float3 n = mul((float3x3)toScene, c0.n * w.x + c1.n * w.y + c2.n * w.z);
    n = dot(n, n) > 1e-12 ? normalize(n) : flat;
    if (dot(n, flat) < 0.0) n = -n;
    s.normal = n;

    // where the neighbouring pixels' rays meet this triangle's plane, for the texture's blur
    float2 uv = c0.uv * w.x + c1.uv * w.y + c2.uv * w.z;
    float planeD = dot(p0, flat);
    float3 bx = Bary(dirX * (planeD / min(dot(dirX, flat), -1e-9)), p0, p1, p2), by = Bary(dirY * (planeD / min(dot(dirY, flat), -1e-9)), p0, p1, p2);
    float2 dx = c0.uv * bx.x + c1.uv * bx.y + c2.uv * bx.z - uv, dy = c0.uv * by.x + c1.uv * by.y + c2.uv * by.z - uv;

    TriInfo info = g_tris[s.tri];
    Material m = g_materials[info.material];
    uint skin = (m.flags & kFlagNoTexture) ? 0 : SkinOf(info, m);
    float3 colour = m.base;
    if (skin != 0) {
        bool known;
        float4 texel = Texel(skin, uv, dx, dy, 0.0, known);
        colour = known ? texel.rgb : float3(0.5, 0.5, 0.5);
    }
    if ((m.detail.x != 0 || m.detail.y != 0) && !(m.flags & kFlagNoTexture)) {
        // the game paints these surfaces in layers: the grain first, then the surface's own
        // texture multiplied into it and doubled
        float rep = m.detailRepeat;
        bool knownA, knownB;
        // (the game shows the grain unblurred at any distance, which is what makes these
        // surfaces gritty; some of that is kept)
        float3 a = Texel(m.detail.x < (uint)skyReach.z ? m.detail.x : 0, uv * rep, dx * rep, dy * rep, 1.5, knownA).rgb;
        float3 b = Texel(m.detail.y < (uint)skyReach.z ? m.detail.y : 0, uv * rep, dx * rep, dy * rep, 1.5, knownB).rgb;
        float3 grain = (knownA ? a : float3(0.0, 0.0, 0.0)) + (knownB ? b : float3(0.0, 0.0, 0.0));
        if (knownA || knownB) colour = saturate(2.0 * colour * saturate(grain));
    }
    s.albedo = Linear(colour);
    s.glow = m.glow;
    s.rough = m.rough;
    s.metal = m.metal;
    return s;
}

// How much of the light from direction l (of colour 1) leaves toward the eye: the surface's own
// colour scattered evenly, and a highlight whose size goes with its roughness (highlight: how
// much of that one counts).
float3 Reflect(Surface s, float3 toEye, float3 l, float highlight) {
    float nl = saturate(dot(s.normal, l));
    if (nl <= 0.0) return float3(0.0, 0.0, 0.0);
    float3 h = normalize(l + toEye);
    float nv = max(dot(s.normal, toEye), 1e-3), nh = saturate(dot(s.normal, h)), vh = saturate(dot(toEye, h));
    float a = max(s.rough * s.rough, 0.02), a2 = a * a;
    float d = a2 / (kPi * pow(nh * nh * (a2 - 1.0) + 1.0, 2.0));
    float k = a * 0.5;
    float vis = 1.0 / (4.0 * (nl * (1.0 - k) + k) * (nv * (1.0 - k) + k));
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), s.albedo, s.metal);
    float3 f = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
    float3 diffuse = s.albedo * (1.0 - s.metal);
    return (diffuse + min(d * vis, 40.0) * f * kPi * highlight) * nl;
}

struct Lit {
    float3 sun, sky, lamps;
    float sunSeen, skySeen;
    float clouds;   // how much of the sun the clouds let through to it
};

// What the picture before this one knew of a point: PSOut::seen there. False when the point was
// not in that picture, or something else was in front of it then.
bool Before(Surface s, float2 pixel, out float4 seen) {
    seen = float4(0.0, 0.0, 0.0, 0.0);
    if (prevMoved.w <= 0.0) return false;
    float w, h;
    g_seenBefore.GetDimensions(w, h);
    float2 at = pixel;
    float z = s.t;
    if (!s.cabin) {
        // (what the eye sits inside moves with it, and stays where it was in the picture)
        float3 q = s.pos + prevMoved.xyz;
        z = dot(q, prevForward.xyz);
        if (z <= camForward.w) return false;
        float2 g = centre.xy + float2(prevRight.w * dot(q, prevRight.xyz), prevUp.w * dot(q, prevUp.xyz)) / z;
        at = (g + 0.5) / frame.xy * viewport.zw + viewport.xy;
        if (any(at < viewport.xy + 0.5) || any(at > viewport.xy + viewport.zw - 0.5)) return false;
    }
    seen = g_seenBefore.SampleLevel(g_sampler, at / float2(w, h), 0.0);
    // the same thing, by its distance (mixed with a neighbour at another distance it is neither)
    return seen.b > 0.0 && abs(seen.b - log2(max(z, 1.0))) < 0.06;
}

// The light on a surface. was, keep: what the frame before knew of the sun and the sky at this
// point, and how much of that to keep (0 = nothing known).
Lit LightOn(Surface s, float3 toEye, float2 px, float2 was, float keep) {
    Lit r;
    r.sun = r.sky = r.lamps = float3(0.0, 0.0, 0.0);
    r.sunSeen = r.skySeen = r.clouds = 1.0;
    // start a little off the surface, more so far from the eye where numbers are coarser
    float3 from = s.pos + s.flat * (0.75 + s.t * 2.5e-4);
    float salt = (float)(mode.y & 63);
    float turn = Noise(px, salt) * 2.0 * kPi;

    // the sun
    if (dot(sunColour.rgb, float3(1, 1, 1)) > 0.0 && dot(s.flat, sunDir.xyz) > 0.0) {
        int rays = (int)sunColour.w;
        float seen = 1.0;
        if (rays > 0) {
            float3 t, b;
            Frame(sunDir.xyz, t, b);
            seen = 0.0;
            for (int i = 0; i < rays; ++i) {
                // spread evenly over the sun's disc. A lone ray goes to its middle (hard shadows, and
                // none of the grain), unless it is this pixel's share of several: then to a point of
                // the disc picked by chance, and the pixels it is averaged with have picked others.
                float part = rays == 1 ? (prevForward.w > 0.5 ? Chance(px, salt) : 0.0) : (i + 0.5) / rays;
                float rad = sqrt(part) * sunDir.w, ang = turn + i * 2.399963;
                float3 d = normalize(sunDir.xyz + (t * cos(ang) + b * sin(ang)) * rad);
                seen += Clear(from, d, centre.z * 4.0) ? 1.0 : 0.0;
            }
            seen = lerp(seen / rays, was.x, keep);
        }
        r.sunSeen = seen;
        r.clouds = SunThroughClouds(s.pos);
        r.sun = Reflect(s, toEye, sunDir.xyz, 1.0) * sunColour.rgb * (seen * r.clouds);
    } else if (dot(sunColour.rgb, float3(1, 1, 1)) > 0.0) {
        r.sunSeen = 0.0;
    }

    // the sky: from every direction above the surface, more from overhead than from below
    {
        int rays = (int)skyColour.w;
        float3 t, b;
        Frame(s.normal, t, b);
        float3 sum = float3(0.0, 0.0, 0.0);
        float open = 0.0;
        int n = max(rays, 1);
        for (int i = 0; i < n; ++i) {
            // directions spread over the half-sphere, thicker near the surface's own direction
            float u = (i + Chance(px, salt + 1.0)) / n, ang = turn + i * 2.399963;
            float sinT = sqrt(u), cosT = sqrt(1.0 - u);
            float3 d = rays > 0 ? normalize((t * cos(ang) + b * sin(ang)) * sinT + s.normal * cosT) : s.normal;
            float from_above = lerp(skyReach.y, 1.0, saturate(d.y * 0.5 + 0.5));
            bool clear = rays > 0 ? (dot(d, s.flat) > 0.0 && Clear(from, d, skyReach.x)) : true;
            if (clear) {
                sum += from_above;
                open += 1.0;
            }
        }
        r.skySeen = rays > 0 ? lerp(sum.x / n, was.y, keep) : sum.x / n;
        // (some of it gets everywhere: it stands in for light that has bounced off other things)
        r.sky = s.albedo * (1.0 - s.metal * (1.0 - cabinLight.w)) * skyColour.rgb * lerp(r.skySeen, lerp(skyReach.y, 1.0, saturate(s.normal.y * 0.5 + 0.5)), skyReach.w);
    }

    // things that shine: those near enough, by the grid
    if (gridDims.w > 0) {
        float3 cellf = (s.pos - gridMin.xyz) / gridMin.w;
        int3 cell = (int3)floor(cellf);
        if (all(cell >= int3(0, 0, 0)) && all(cell < gridDims.xyz)) {
            uint at = (uint)(cell.x + gridDims.x * (cell.y + gridDims.y * cell.z)) * 2;
            uint first = g_grid[at], count = g_grid[at + 1];
            for (uint i = 0; i < count; ++i) {
                Light l = g_lights[g_grid[first + i]];
                float3 to = l.pos - s.pos;
                float dist = length(to);
                if (dist >= l.range) continue;
                float3 dir = to / max(dist, 1e-3);
                if (dot(dir, s.flat) <= 0.0) continue;
                // fades with the square of the distance, and to nothing at its range
                float fade = 1.0 - dist / l.range;
                float strength = fade * fade * l.size * l.size / (dist * dist + l.size * l.size);
                // (where reflections are traced, a smooth surface shows the lamp itself: see Sent in relight_bounce_ps.hlsl)
                float3 lit = Reflect(s, toEye, dir, bounce.z > 0.0 ? smoothstep(0.1, 0.25, s.rough) : 1.0) * l.colour * strength;
                if (dot(lit, float3(1, 1, 1)) < 1e-4) continue;
                float3 origin = s.pos + s.flat * (0.75 + s.t * 2.5e-4);
                if (Clear(origin, dir, max(dist - l.size, 0.0))) r.lamps += lit;
            }
        }
    }
    return r;
}

PSOut main(PSIn i) {
    PSOut o;
    o.light = float4(0.0, 0.0, 0.0, 0.0);
    o.depth = float2(1.0, 0.0);
    o.seen = float4(0.0, 0.0, 0.0, 0.0);
    o.normals = o.albedo = o.props = float4(0.0, 0.0, 0.0, 0.0);

    // the pixel in the game's own numbering, in which a pixel's centre is a whole number
    float2 g = (i.pos.xy - viewport.xy) / viewport.zw * frame.xy - 0.5;
    float2 step = frame.xy / viewport.zw;
    int n = clamp((int)frame.w, 1, 4);
    static const float2 kOffsets[4] = {float2(0.125, -0.375), float2(-0.375, -0.125), float2(0.375, 0.125), float2(-0.125, 0.375)};

    float3 sum = float3(0.0, 0.0, 0.0);
    float2 seenSum = float2(0.0, 0.0);
    float hits = 0.0, nearest = 1e30, settled = kSettleFrames;
    bool lit = false;
    for (int k = 0; k < n; ++k) {
        float2 at = g + (n == 1 ? float2(0.0, 0.0) : kOffsets[n == 2 ? k * 2 + 1 : k] * step);
        float2 v = (at - centre.xy) / float2(camRight.w, camUp.w);
        float2 vx = (at + float2(step.x, 0.0) - centre.xy) / float2(camRight.w, camUp.w), vy = (at + float2(0.0, step.y) - centre.xy) / float2(camRight.w, camUp.w);
        float3 dir = camRight.xyz * v.x + camUp.xyz * v.y + camForward.xyz;
        float3 dirX = camRight.xyz * vx.x + camUp.xyz * vx.y + camForward.xyz, dirY = camRight.xyz * vy.x + camUp.xyz * vy.y + camForward.xyz;
        Surface s = See(dir, dirX, dirY);
        if (!s.hit) continue;
        hits += 1.0;
        nearest = min(nearest, s.t);
        float3 toEye = -normalize(dir);
        float3 c;
        if (mode.x == 1) {
            c = s.albedo;                                        // the surfaces' own colour
        } else if (mode.x == 2) {
            c = Linear(s.normal * 0.5 + 0.5);                    // which way they face
        } else if (mode.x == 7) {
            // the same plain shading as the helper's own "clay" picture of the capture, to lay the two side by side
            float3 l = float3(-0.4479, 0.7465, -0.4927);
            float lit = saturate(0.36 + 0.14 * s.normal.y + 0.62 * max(0.0, dot(s.normal, l)));
            Material m = g_materials[g_tris[s.tri].material];
            c = Linear((dot(m.base, float3(1, 1, 1)) > 0.0 ? m.base : float3(0.78, 0.78, 0.78)) * lit);
        } else {
            if (mode.x == 6) {
                s.albedo = float3(0.5, 0.5, 0.5);
                s.metal = 0.0;
            }
            if (!lit) {
                o.depth.g = s.t;
                o.normals = float4(Folded(s.normal), Folded(s.flat));
                o.albedo = float4(s.albedo, 1.0);
                o.props = float4(s.rough, s.metal, s.cabin ? 1.0 : 0.0, 1.0);
            }
            float2 was = float2(0.0, 0.0);
            float keep = 0.0, age = 1.0;
            float4 before;
            if (Before(s, i.pos.xy, before)) {
                age = min(before.a + 1.0, kSettleFrames);
                keep = 1.0 - 1.0 / age;
                was = before.rg;
            }
            settled = min(settled, age);
            lit = true;
            Lit l = LightOn(s, toEye, i.pos.xy + k * 31.0, was, keep);
            seenSum += float2(l.sunSeen, l.skySeen);
            float3 own = s.albedo * s.glow * ambient.w;
            // (the cockpit is lit by what comes in through its windows: in the measure of how bright the view is)
            float3 floor_ = s.albedo * (ambient.rgb + (s.cabin ? cabinLight.rgb * g_adapt.Load(int3(0, 0, 0)).g : float3(0.0, 0.0, 0.0)));
            if (mode.x == 3) c = float3(l.sunSeen, l.sunSeen, l.sunSeen) * l.clouds; // where the sun reaches, and how much of it the clouds let through
            else if (mode.x == 4) c = float3(l.skySeen, l.skySeen, l.skySeen);       // how much sky each point sees
            else if (mode.x == 5) c = l.lamps;                                       // the light of things that shine
            else if (mode.x == 6) c = l.sun + l.sky + l.lamps + floor_;                 // all the light, on a world of one grey
            else c = l.sun + l.sky + l.lamps + own + floor_;
        }
        sum += c;
    }
    if (hits == 0.0) discard;
    o.light = float4(sum / hits, hits / n);
    o.depth.r = min(sqrt(max(0.0, (nearest - centre.w) * frame.z)), 0.9999);
    if (lit) o.seen = float4(seenSum / hits, log2(max(nearest, 2.0)), settled);
    return o;
}
