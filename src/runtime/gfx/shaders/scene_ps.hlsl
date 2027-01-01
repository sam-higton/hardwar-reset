// Direct3D 6 single-stage texture blending, vertex fog (factor in specular alpha), specular add,
// alpha test and colour key, driven by constants.
#include "scene.hlsli"

Texture2D tex0 : register(t0);
SamplerState samp0 : register(s0);

float4 Arg(int a, float4 texel, float4 diffuse, float4 current) {
    float4 v;
    int sel = a & 0xF;
    if (sel == 2) v = texel;            // D3DTA_TEXTURE
    else if (sel == 3) v = texFactor;   // D3DTA_TFACTOR
    else if (sel == 1) v = current;     // D3DTA_CURRENT (the diffuse colour at stage 0)
    else v = diffuse;                   // D3DTA_DIFFUSE
    if (a & 0x10) v = 1.0 - v;          // D3DTA_COMPLEMENT
    if (a & 0x20) v = v.aaaa;           // D3DTA_ALPHAREPLICATE
    return v;
}

float4 Op(int op, float4 a1, float4 a2, float4 diffuse, float4 texel) {
    if (op == 2) return a1;                                   // SELECTARG1
    if (op == 3) return a2;                                   // SELECTARG2
    if (op == 4) return a1 * a2;                              // MODULATE
    if (op == 5) return saturate(a1 * a2 * 2.0);              // MODULATE2X
    if (op == 6) return saturate(a1 * a2 * 4.0);              // MODULATE4X
    if (op == 7) return saturate(a1 + a2);                    // ADD
    if (op == 8) return saturate(a1 + a2 - 0.5);              // ADDSIGNED
    if (op == 9) return saturate((a1 + a2 - 0.5) * 2.0);      // ADDSIGNED2X
    if (op == 10) return saturate(a1 - a2);                   // SUBTRACT
    if (op == 11) return saturate(a1 + a2 - a1 * a2);         // ADDSMOOTH
    if (op == 12) return lerp(a2, a1, diffuse.a);             // BLENDDIFFUSEALPHA
    if (op == 13) return lerp(a2, a1, texel.a);               // BLENDTEXTUREALPHA
    if (op == 14) return lerp(a2, a1, texFactor.a);           // BLENDFACTORALPHA
    return diffuse;                                           // DISABLE and anything unknown
}

bool Compare(int func, float a, float ref) {
    if (func == 1) return false;       // NEVER
    if (func == 2) return a < ref;     // LESS
    if (func == 3) return a == ref;    // EQUAL
    if (func == 4) return a <= ref;    // LESSEQUAL
    if (func == 5) return a > ref;     // GREATER
    if (func == 6) return a != ref;    // NOTEQUAL
    if (func == 7) return a >= ref;    // GREATEREQUAL
    return true;                       // ALWAYS
}

// The texture enlarged along a smooth curve through its pixels (Catmull-Rom) instead of straight
// lines between them, which is what shows as blur and diamond shapes on a surface seen close up.
// Sixteen pixels go into each result, read as nine taps that each blend up to four of them.
float4 SampleSmooth(float2 uv) {
    float2 st = uv * texSize.xy;
    float2 tc = floor(st - 0.5) + 0.5;
    float2 f = st - tc;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 t0 = (tc - 1.0) * texSize.zw;
    float2 t12 = (tc + w2 / w12) * texSize.zw;
    float2 t3 = (tc + 2.0) * texSize.zw;
    float4 r = tex0.SampleLevel(samp0, float2(t0.x, t0.y), 0) * (w0.x * w0.y) + tex0.SampleLevel(samp0, float2(t12.x, t0.y), 0) * (w12.x * w0.y) +
               tex0.SampleLevel(samp0, float2(t3.x, t0.y), 0) * (w3.x * w0.y) + tex0.SampleLevel(samp0, float2(t0.x, t12.y), 0) * (w0.x * w12.y) +
               tex0.SampleLevel(samp0, float2(t12.x, t12.y), 0) * (w12.x * w12.y) + tex0.SampleLevel(samp0, float2(t3.x, t12.y), 0) * (w3.x * w12.y) +
               tex0.SampleLevel(samp0, float2(t0.x, t3.y), 0) * (w0.x * w3.y) + tex0.SampleLevel(samp0, float2(t12.x, t3.y), 0) * (w12.x * w3.y) +
               tex0.SampleLevel(samp0, float2(t3.x, t3.y), 0) * (w3.x * w3.y);
    return saturate(r);   // the curve overshoots a little at hard edges
}

float4 main(VSOut i) : SV_Target {
    bool flat = (flags & FLAG_FLAT) != 0;
    float4 diffuse = flat ? i.diffuseFlat : i.diffuse;
    float4 specular = flat ? i.specularFlat : i.specular;

    float4 texel = float4(1.0, 1.0, 1.0, 1.0);
    if (flags & FLAG_TEXTURE) {
        texel = tex0.Sample(samp0, i.uv);
        if (flags & FLAG_SMOOTHMAG) {
            // only where the texture is enlarged in every direction; seen smaller or at a slant, the sampler's own filtering is the right one
            float2 st = i.uv * texSize.xy;
            float2 dx = ddx(st), dy = ddy(st);
            float perPixel = max(dot(dx, dx), dot(dy, dy));   // texture pixels per screen pixel, squared, along the busier direction
            if (perPixel < 1.0) texel = lerp(SampleSmooth(i.uv), texel, smoothstep(0.36, 1.0, perPixel));
        }
        if ((flags & FLAG_COLORKEY) && texel.a < 0.5) discard;
    }

    float4 c = Op(colorOp, Arg(colorArg1, texel, diffuse, diffuse), Arg(colorArg2, texel, diffuse, diffuse), diffuse, texel);
    float a = colorOp == 1 ? diffuse.a
                           : Op(alphaOp, Arg(alphaArg1, texel, diffuse, diffuse), Arg(alphaArg2, texel, diffuse, diffuse), diffuse, texel).a;

    if ((flags & FLAG_ALPHATEST) && !Compare(alphaFunc, a, alphaRef)) discard;

    float3 rgb = c.rgb;
    if (flags & FLAG_SPECULAR) rgb = saturate(rgb + specular.rgb);
    if (flags & FLAG_FOG) rgb = lerp(fogColor.rgb, rgb, specular.a);
    return float4(rgb, a);
}
