// A rectangle given in clip space with matching texture coordinates; drawn as a 4-vertex strip.
cbuffer QuadCB : register(b0) {
    float4 dstRect;   // x0, y0, x1, y1 in clip space
    float4 srcRect;   // u0, v0, u1, v1
};

struct QuadOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

QuadOut main(uint id : SV_VertexID) {
    float2 t = float2(id & 1, id >> 1);
    QuadOut o;
    o.pos = float4(lerp(dstRect.xy, dstRect.zw, t), 0.0, 1.0);
    o.uv = lerp(srcRect.xy, srcRect.zw, t);
    return o;
}
