// The exposure of the ray-traced picture (vk_rays.cpp): one number, in a picture of one pixel
// (r). Beside it (g) how bright the view is, followed the same way: the light that comes in
// through the windscreen is what lights the cockpit (relight_ps.hlsl).
// It follows how bright the view is (relight_meter_ps.hlsl), a step at a time, the way an eye
// takes a moment coming out of a tunnel. A dark scene is brightened, but not all the way: night
// stays darker than day.
cbuffer AdaptCB : register(b0) {
    float4 params;   // x: how far to move toward the target this frame (1 = all the way); y: the target brightness; z, w: the least and the most exposure
};
Texture2D texMeter : register(t0);
Texture2D texBefore : register(t1);
SamplerState samp0 : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float sum = 0.0, plain = 0.0, weight = 0.0;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            float3 m = texMeter.Load(int3(x, y, 0)).rgb;
            // the middle of the view counts for more than its edges
            float2 d = (float2(x, y) + 0.5) / 64.0 - 0.5;
            float w = 1.0 - 0.6 * saturate(dot(d, d) * 4.0);
            sum += m.r * w;
            plain += m.b * w;
            weight += m.g * w;
        }
    }
    float before = texBefore.Load(int3(0, 0, 0)).r;
    float viewBefore = texBefore.Load(int3(0, 0, 0)).g;
    if (weight < 1.0) return float4(before, viewBefore, 0.0, 1.0);   // next to nothing of the scene in view: stay
    // Mostly the plain average, which the lit parts of the view decide: they are what must not
    // glare. Partly the other, which lets a view that is dark nearly all over come up a little.
    float luminance = exp2(0.3 * sum / weight + 0.7 * log2(max(plain / weight, 1e-4)));
    // Down to the light of a lamp-lit room the picture is brought most of the way to one
    // brightness; darker than that it is mostly left dark, as it is to an eye.
    const float kRoom = 0.02;
    float gain = luminance >= kRoom ? pow(luminance, -0.9) : pow(kRoom, -0.9) * pow(luminance / kRoom, -0.3);
    float target = clamp(params.y * gain, params.z, params.w);
    // in steps of equal ratio, so that brightening and darkening take the same time
    float now = exp2(lerp(log2(max(before, 1e-4)), log2(target), params.x));
    float view = exp2(lerp(log2(max(viewBefore, 1e-4)), log2(max(plain / weight, 1e-4)), params.x));
    return float4(now, view, 0.0, 1.0);
}
