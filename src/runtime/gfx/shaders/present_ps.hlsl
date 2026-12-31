// Scales the finished frame into the window.
Texture2D tex0 : register(t0);
SamplerState samp0 : register(s0);

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    return float4(tex0.Sample(samp0, uv).rgb, 1.0);
}
