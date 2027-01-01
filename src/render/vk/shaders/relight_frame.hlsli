// The numbers of one frame of the ray-traced picture, as every one of its shaders is given
// them (vk_rays.cpp), and small tools that need nothing else.
//
// Everything is in "scene space": the world's directions, with the eye at the origin.

[[vk::binding(0, 0)]] cbuffer RayCB {
    float4 camRight;       // xyz: the eye's right;   w: the game's horizontal scale
    float4 camUp;          // xyz: its up;            w: the vertical scale (negative)
    float4 camForward;     // xyz: its forward;       w: the near plane
    float4 centre;         // xy: the picture's centre in the game's pixels; z: the far plane; w: depth bias
    float4 viewport;       // where the game's frame lies in this picture: x, y, width, height in its pixels
    float4 frame;          // xy: the game's frame size; z: depth scale; w: rays through each pixel (1, 2 or 4)
    float4 sunDir;         // xyz: toward the sun;    w: the tangent of half its width
    float4 sunColour;      // rgb;                    w: rays toward it per pixel (0 = no shadows)
    float4 skyColour;      // light from the sky;     w: rays into the sky per pixel (0 = nothing in the way)
    float4 skyReach;       // x: how far a sky ray looks for something in the way; y: how much light comes from below; z: how many skins; w: the share of the sky's light that gets everywhere
    float4 ambient;        // light that is everywhere, so nothing is ever black; w: strength of things that shine by themselves
    float4 gridMin;        // the lights' grid: its corner; w: a cell's size
    int4 gridDims;         // cells each way; w: how many lights there are
    int4 mode;             // x: what to show (0 the picture, see below); y: frame number; z: textures in the array; w: flags
    float4 cabinLight;     // rgb: more light on what the eye sits inside (the instances marked so), for a view as bright as 1; w: the share of the sky's light a metal scatters like a dull thing (none where reflections are traced)
    float4 prevRight;      // the picture before this one: the eye's right then; w: the horizontal scale then
    float4 prevUp;         // its up;      w: the vertical scale
    float4 prevForward;    // its forward; w: 1 = a lone ray toward the sun is one pixel's share of several, and is spread over the sun's disc like them
    float4 prevMoved;      // xyz: how far the eye has moved since; w: 1 when there is such a picture to carry over from
    // Light that has bounced off another surface first, and reflections (relight_bounce_ps.hlsl).
    float4 bounce;         // x: their picture is this many times smaller each way than the view's; y: rays per pixel for bounced light; z: for reflections (0 = none); w: how much of the bounced light counts
    float4 haze;           // x: the distance where the game's haze starts; y: where it is complete; z: 1 out of doors; w: how far a bounced ray looks
    float4 skyShown;       // rgb: what a ray that meets nothing sees (the sky, as light); w: what is shown there of things that shine by themselves
    float4 smooth;         // for the steps that settle and smooth those pictures: x: the step between taps; y: over how many frames bounced light settles; z: reflections; w: the most light one ray may bring back
    // The air (relight_air_ps.hlsl): clouds as a volume, and haze that catches light.
    float4 cloud;          // x: the clouds' underside, as a height above the eye; y: their top; z: how much of the sky they cover (0 = there are none); w: how fast they dim what is behind them, per unit of length
    float4 cloudAt;        // xyz: where the eye is in the clouds' pattern; w: the pattern's size (it repeats)
    float4 cloudSun;       // rgb: a cloud in the full light of the sun, as the screen shows it (linear); w: samples through the clouds along a pixel's ray (0 = none are drawn)
    float4 cloudSky;       // rgb: a cloud in the sky's light alone; w: samples from each of those toward the sun
    float4 air;            // x: the air's picture is this many times smaller each way than the view's; y: samples through the haze (0 = the haze is the game's alone); z: how much of the sun's light the air catches per unit of length; w: how far it is followed
    float4 airSun;         // rgb: the sun's light as the air scatters it; w: how bright the air right beside a lamp is, against the lamp
    float4 fogShown;       // rgb: the game's haze colour as the screen shows it (not linear); w: a fixed exposure (0 = the adapted one)
    float4 airWas;         // x: 1 when the air's picture of the frame before can be carried over; y: over how many frames it settles; z: how much of the sun's light gets through the thickest cloud; w: how many of its own sizes a lamp's glow in the air reaches
    float4 cloudWas;       // xyz: how far the clouds' pattern has moved against the eye since the frame before; w: a lamp nearer the eye than this has no glow in the air, one four times as far has all of it
};

static const float kPi = 3.14159265;

float3 Linear(float3 c) { return pow(max(c, 0.0), 2.2); }

// A direction folded into two numbers from -1 to 1 (an octahedron laid flat), and back.
float2 Folded(float3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 o = n.y >= 0.0 ? n.xz : (1.0 - abs(n.zx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
    return o;
}
float3 Unfolded(float2 o) {
    float3 n = float3(o.x, 1.0 - abs(o.x) - abs(o.y), o.y);
    float t = saturate(-n.y);
    n.x += n.x >= 0.0 ? -t : t;
    n.z += n.z >= 0.0 ? -t : t;
    return normalize(n);
}

// The ray from the eye through a point of the view's picture (in its pixels; a pixel's centre
// is at a half). Not of length 1: a point at distance z straight ahead is the ray times z.
float3 EyeRay(float2 at) {
    float2 g = (at - viewport.xy) / viewport.zw * frame.xy - 0.5;
    float2 v = (g - centre.xy) / float2(camRight.w, camUp.w);
    return camRight.xyz * v.x + camUp.xyz * v.y + camForward.xyz;
}

// A number from 0 to 1 that differs from pixel to pixel (and from frame to frame) without
// clumping: "interleaved gradient noise".
float Noise(float2 px, float salt) {
    px += salt * 5.588238;
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

// A second number from 0 to 1 for a pixel and a frame, which does not follow from the first.
// (Two of Noise's numbers for one pixel differ by a fixed amount, whatever their salts: a ray
// whose two angles were both taken from it would only ever go along one spiral line of
// directions.) A ray's first angle comes from Noise, its second from here.
uint Scramble(uint x) {
    x = (x ^ 61u) ^ (x >> 16);
    x *= 9u;
    x ^= x >> 4;
    x *= 0x27d4eb2du;
    x ^= x >> 15;
    return x;
}
float Chance(float2 px, float salt) {
    uint x = Scramble((uint)px.x + Scramble((uint)px.y + Scramble((uint)(salt * 8.0 + 0.5))));
    return (float)(x & 0xFFFFFFu) * (1.0 / 16777216.0);
}

// The pictures of bounced light and reflections are smaller than the view's by a whole factor
// (bounce.x). Pixel q of such a picture stands for this pixel of the view.
int2 ViewPixel(int2 q) {
    int s = (int)bounce.x;
    return clamp(q * s + (s >> 1), int2(viewport.xy), int2(viewport.xy + viewport.zw) - 1);
}
