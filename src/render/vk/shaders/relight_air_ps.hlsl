// The air of the ray-traced picture (vk_rays.cpp): clouds as a volume, and haze that catches
// light. For every pixel of a smaller picture, the pixel's ray is walked from the eye to what
// it shows (or as far as the game's haze lets anything be seen).
//
// Clouds. The game has flat layers of cloud; here the lowest of them is a layer with thickness,
// filled from a pattern that repeats (relight_common.hlsli's CloudAt), drifting as the game's
// layers drift. Each sample that finds cloud asks how much cloud lies between it and the sun,
// and is lit by what is left of the sun and by the sky. Their colours are worked out as the
// screen shows them, in the measure of the game's haze colour, which is the colour of the
// game's sky: so the clouds sit in that sky whatever the exposure is, and fade into the haze
// with distance exactly as everything else does.
//
// Haze. The game's haze is a colour laid over things by their distance, and stays. On top of
// it the air catches light: the sun's, where the sun reaches that bit of air (past crater
// walls, buildings and clouds: so shadows show in the air as shafts), and the lamps', as a
// glow round each. The sun's share is kept in the measure of the game's sky, like the clouds,
// so that sky and lit air stay in step; the lamps' is shown by the picture's exposure, like
// the light the same lamps throw on the things around them.
//
// Both are grainy from one frame's samples: each pixel is averaged with what the frames before
// found for the same place (as relight_settle_ps.hlsl does for bounced light).

#include "relight_common.hlsli"

struct PSOut {
    float4 clouds : SV_Target0;   // rgb: the clouds in front of what the pixel shows, as the screen shows them, times a; a: how much of it they hide
    float4 haze : SV_Target1;     // rgb: the light the air in front of it catches, as the screen shows it (linear; below 0 where it is darker than the game's haze has it); a: log2 of how far the pixel's ray goes (the sky: 24)
};

static const float kSkyFar = 24.0;

// How much light is sent on at an angle (its cosine) to where it came from; g: how strongly forward.
float Phase(float c, float g) {
    float k = 1.0 + g * g - 2.0 * g * c;
    return (1.0 - g * g) / (k * sqrt(k));
}

// Bright parts roll off below 1 instead of clipping.
float3 Shoulder(float3 c) {
    float3 over = max(c - 0.7, 0.0);
    return min(c, 0.7) + 0.3 * (1.0 - exp(-over / 0.3));
}

// The pixel of the view that a pixel of the air's picture stands for.
int2 AirViewPixel(int2 q) {
    int s = (int)air.x;
    return clamp(q * s + (s >> 1), int2(viewport.xy), int2(viewport.xy + viewport.zw) - 1);
}

// How much of the game's haze lies in front of a point that far straight ahead.
float HazeAt(float z) { return haze.z > 0.0 ? saturate((z - haze.x) / max(haze.y - haze.x, 1.0)) : 0.0; }

// What the air's picture of the frame before holds for a place (given from where the eye was
// then), if the same thing was seen there (far: log2 of how far the pixel's ray went).
bool Before(float3 p, float far, out float4 clouds, out float3 caught) {
    clouds = float4(0.0, 0.0, 0.0, 0.0);
    caught = float3(0.0, 0.0, 0.0);
    float zBefore = dot(p, prevForward.xyz);
    if (zBefore <= camForward.w) return false;
    float2 g = centre.xy + float2(prevRight.w * dot(p, prevRight.xyz), prevUp.w * dot(p, prevUp.xyz)) / zBefore;
    float2 was = (g + 0.5) / frame.xy * viewport.zw + viewport.xy;
    if (any(was < viewport.xy + 0.5) || any(was > viewport.xy + viewport.zw - 0.5)) return false;
    int s = (int)air.x;
    float2 c = (was - (float)(s >> 1) - 0.5) / (float)s;
    int2 c0 = int2(floor(c));
    float2 f = c - float2(c0);
    float weight = 0.0;
    float w2, h2;
    g_airHaze.GetDimensions(w2, h2);
    for (int k = 0; k < 4; ++k) {
        int2 tap = c0 + int2(k & 1, k >> 1);
        float w = ((k & 1) ? f.x : 1.0 - f.x) * ((k >> 1) ? f.y : 1.0 - f.y);
        if (any(tap < int2(0, 0)) || any(tap >= int2(w2, h2)) || w <= 0.0) continue;
        float4 hz = g_airHaze.Load(int3(tap, 0));
        if (abs(hz.a - far) > 0.12) continue;   // something else was there
        clouds += g_airClouds.Load(int3(tap, 0)) * w;
        caught += hz.rgb * w;
        weight += w;
    }
    if (weight <= 0.05) return false;
    clouds /= weight;
    caught /= weight;
    return true;
}

PSOut main(float4 pos : SV_Position) {
    PSOut o;
    int2 q = int2(pos.xy);
    int2 here = AirViewPixel(q);
    float2 at = float2(here) + 0.5;
    float3 ray = EyeRay(at);
    float rayLen = length(ray);
    float3 dir = ray / rayLen;
    float z = g_depths.Load(int3(here, 0)).g;
    bool sky = z <= 0.0;
    float reach = sky ? 1e30 : z * rayLen;
    float salt = (float)(mode.y & 63);
    float jitter = Noise(pos.xy, salt);
    float cosSun = dot(dir, sunDir.xyz);
    bool sunUp = dot(sunColour.rgb, float3(1, 1, 1)) > 0.0;

    // ---- clouds
    float4 cl = float4(0.0, 0.0, 0.0, 0.0);
    if (cloud.z > 0.0 && cloudSun.w > 0.0) {
        // the stretch of the ray inside the layer, no farther than what the pixel shows or the haze lets through
        float t0 = 0.0, t1 = -1.0;
        if (abs(dir.y) > 1e-5) {
            float a = cloud.x / dir.y, b = cloud.y / dir.y;
            t0 = max(min(a, b), 0.0);
            t1 = max(a, b);
        } else if (cloud.x < 0.0 && cloud.y > 0.0) {
            t1 = 1e30;
        }
        t1 = min(t1, min(reach, (haze.z > 0.0 ? haze.y : 4.0e6) * rayLen));
        if (t1 > t0) {
            int steps = (int)cloudSun.w, sunSteps = (int)cloudSky.w;
            float span = t1 - t0;
            float thick = cloud.y - cloud.x;
            // light goes on through a cloud mostly forward, some of it back: bright rims toward the sun
            float phase = lerp(Phase(cosSun, 0.55), Phase(cosSun, -0.25), 0.45);
            float through = 1.0;
            float3 sum = float3(0.0, 0.0, 0.0);
            for (int i = 0; i < steps; ++i) {
                // (samples closer together at the near end, where a cloud is largest in the picture)
                float fa = (float)i / steps, fb = (float)(i + 1) / steps;
                float ta = t0 + span * fa * sqrt(fa), tb = t0 + span * fb * sqrt(fb);
                float t = lerp(ta, tb, jitter), dt = tb - ta;
                float3 p = dir * t;
                float d = CloudAt(p, true);
                if (d <= 0.002) continue;
                float h = saturate((p.y - cloud.x) / thick);
                // how much cloud lies toward the sun: a few samples, each reaching farther than the last
                float lit = 0.0;
                if (sunUp) {
                    float depth = 0.0, stepS = thick * 0.04, along = 0.0;
                    for (int k = 0; k < sunSteps; ++k) {
                        depth += CloudAt(p + sunDir.xyz * (along + stepS * 0.5), false) * stepS;
                        along += stepS;
                        stepS *= 1.8;
                    }
                    depth *= cloud.w;
                    // (light that has been scattered about inside gets much farther than the straight beam does)
                    lit = 0.7 * exp(-depth * 0.45) + 0.3 * exp(-depth * 0.05);
                }
                // the sky lights it from all round, less so underneath
                float3 c = cloudSky.rgb * lerp(0.6, 1.0, h) + cloudSun.rgb * (lit * phase);
                c = lerp(Shoulder(c), Linear(fogShown.rgb), HazeAt(t / rayLen));
                float a = 1.0 - exp(-d * cloud.w * dt);
                sum += through * a * c;
                through *= 1.0 - a;
                if (through < 0.01) break;
            }
            float hides = 1.0 - through;
            if (hides > 0.0) cl = float4(pow(sum / hides, 1.0 / 2.2) * hides, hides);
        }
    }

    // ---- the light the air catches
    float3 caught = float3(0.0, 0.0, 0.0);
    if (air.y > 0.0) {
        float end = min(reach, air.w);
        int steps = (int)air.y;
        // samples closer together near the eye
        float sunLength = 0.0, allLength = 0.0;
        float3 lamps = float3(0.0, 0.0, 0.0);
        bool sunHere = sunUp && haze.z > 0.0 && air.z > 0.0;
        for (int i = 0; i < steps; ++i) {
            float f0 = (float)i / steps, f1 = (float)(i + 1) / steps;
            float tA = end * f0 * f0, tB = end * f1 * f1;
            float t = lerp(tA, tB, frac(jitter + i * 0.618034));
            float3 p = dir * t;
            if (sunHere) {
                // the sun, where it reaches this bit of air; and what lies farther off shows less through the game's haze
                float lit = Clear(p, sunDir.xyz, centre.z * 4.0) ? SunThroughClouds(p) : 0.0;
                float counts = (tB - tA) * (1.0 - HazeAt(t / rayLen));
                sunLength += lit * counts;
                allLength += counts;
            }
            // the lamps hereabouts: each one's light along this stretch of the ray, worked out exactly
            if (gridDims.w > 0 && airSun.w > 0.0) {
                int3 cell = (int3)floor((p - gridMin.xyz) / gridMin.w);
                if (all(cell >= int3(0, 0, 0)) && all(cell < gridDims.xyz)) {
                    uint slot = (uint)(cell.x + gridDims.x * (cell.y + gridDims.y * cell.z)) * 2;
                    uint first = g_grid[slot], count = min(g_grid[slot + 1], 24u);
                    for (uint k = 0; k < count; ++k) {
                        Light l = g_lights[g_grid[first + k]];
                        float tc = dot(l.pos, dir);                                       // where the ray passes the lamp
                        float side2 = max(dot(l.pos, l.pos) - tc * tc, 0.0);              // and how far to the side, squared
                        float tn = clamp(tc, tA, tB);
                        float dist = sqrt(side2 + (tn - tc) * (tn - tc));
                        if (dist >= l.range) continue;
                        // The glow is the lamp's own: it is the lamp's size across at its heart and
                        // gone some of those sizes away. (One of the game's own lights is a ball
                        // a good part of its reach across: its glow is taken from a smaller heart.)
                        // The air near the eye is clear, as the game's haze has it: a lamp close
                        // by has no glow (it would be a coloured fog over the picture, and all
                        // round the eye if the eye were inside it); it comes with distance.
                        float heart = min(l.size, l.range * 0.08);
                        float h = sqrt(side2 + heart * heart);
                        float fade = 1.0 - dist / l.range;
                        float away = length(l.pos);
                        float own = exp(-h / (heart * airWas.w)) * saturate((away / heart - 4.0) * 0.25) * saturate((away / cloudWas.w - 1.0) / 3.0);
                        float amount = own * fade * fade * heart / h * (atan((tB - tc) / h) - atan((tA - tc) / h));
                        float3 got = l.colour * amount;
                        if (dot(got, float3(1, 1, 1)) < 2e-3) continue;
                        // (if the lamp cannot be seen from the nearest bit of the stretch, its light does not get there)
                        float3 from = dir * tn, to = l.pos - from;
                        float len = length(to);
                        if (len > l.size && !Clear(from, to / len, len - l.size)) continue;
                        lamps += got;
                    }
                }
            }
        }
        if (sunHere) {
            // The air sends the sun's light on mostly forward: brighter looking toward the sun.
            // The game's haze colour already stands for air in full sun seen from the side, so
            // that much is taken off again: air in the sun seen from the side changes nothing,
            // toward the sun it glows, and air in shadow is darker than the game has it.
            float phase = lerp(1.0, Phase(cosSun, 0.45), 0.4);
            float fromTheSide = lerp(1.0, Phase(0.0, 0.45), 0.4);
            caught += airSun.rgb * (air.z * (phase * sunLength - fromTheSide * allLength));
        }
        // (the lamps' is light like the light on the things around them, and is shown by the same exposure)
        caught += lamps * (airSun.w / kPi) * (fogShown.w > 0.0 ? fogShown.w : g_adapt.Load(int3(0, 0, 0)).r);
    }

    float far = sky ? kSkyFar : log2(max(reach, 2.0));
    o.clouds = cl;
    o.haze = float4(caught, far);
    if (airWas.x <= 0.0) return o;

    // ---- settle: each pixel is averaged with what the frames before found for the same place.
    float keep = 1.0 - 1.0 / max(airWas.y, 1.0);
    // The place the pixel shows, where it was in the picture before. (The sky is far away: it is
    // where it was unless the eye has turned.)
    float3 p = sky ? dir * 4.0e6 : ray * z + prevMoved.xyz;
    float4 wasC;
    float3 wasH;
    if (Before(p, sky ? kSkyFar : log2(max(length(p), 2.0)), wasC, wasH)) {
        o.clouds = lerp(cl, wasC, keep);
        o.haze.rgb = lerp(caught, wasH, keep);
    }
    if (!sky || cloud.z <= 0.0) return o;

    // The clouds of the open sky are not where they were: they drift, and the eye moves under
    // them. The bit of cloud this pixel shows (taken at the middle of the layer) was elsewhere
    // in the picture before: its clouds are carried over from there.
    float mid = 0.5 * (cloud.x + cloud.y);
    float tc = abs(dir.y) > 1e-4 && mid / dir.y > 0.0 ? min(mid / dir.y, 4.0e6) : 4.0e6;
    o.clouds = Before(dir * tc + cloudWas.xyz, kSkyFar, wasC, wasH) ? lerp(cl, wasC, keep) : cl;
    return o;
}
