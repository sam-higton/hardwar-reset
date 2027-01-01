// How bright the ray-traced picture is, for its exposure (vk_rays.cpp): the light of
// relight_ps.hlsl made into a small picture, each pixel two averages over its part of the
// view: of the brightness itself, and of its logarithm (which a few glaring points do not
// outweigh, but which a dark cockpit frame pulls far down). Pixels where nothing of the scene
// was hit do not count.
cbuffer MeterCB : register(b0) {
    float4 rect;   // the 3D view inside the light's picture: u0, v0, u1, v1
    float4 cell;   // the size of one pixel of this picture in the light's, in u and v
};
Texture2D texLight : register(t0);
SamplerState samp0 : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 centre = lerp(rect.xy, rect.zw, uv);
    float sum = 0.0, plain = 0.0, weight = 0.0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            float2 at = centre + (float2(x, y) - 1.5) * 0.25 * cell.xy;
            float4 light = texLight.SampleLevel(samp0, at, 0.0);
            float luminance = dot(light.rgb, float3(0.2126, 0.7152, 0.0722));
            sum += log2(max(luminance, 1e-4)) * light.a;
            plain += min(luminance, 64.0) * light.a;
            weight += light.a;
        }
    }
    return float4(sum / 16.0, weight / 16.0, plain / 16.0, 1.0);
}
