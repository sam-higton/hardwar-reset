// Lays the game's own 2D drawing (HUD, text, menus) over the frame when the two differ in size
// or the drawing only goes into part of the frame. Pixels the game did not write hold the fill
// value (top byte FF) and count as empty; the four nearest pixels are blended by how much of them
// is drawn, so edges come out smooth without a halo. Output is premultiplied.
cbuffer OverlayCB : register(b0) {
    float4 dstRect;    // where the whole overlay goes in the frame: x0, y0, x1, y1 in frame pixels
    float2 texSize;    // overlay size in its own pixels
    float sharpness;   // 0 = bilinear, 1 = each source pixel stays crisp, blended only at its edges
    float pad0;
};
Texture2D tex0 : register(t0);

float4 Texel(int2 p) {
    int2 size = int2(texSize);
    if (p.x < 0 || p.y < 0 || p.x >= size.x || p.y >= size.y) return float4(0.0, 0.0, 0.0, 0.0);
    float4 t = tex0.Load(int3(p, 0));
    float covered = t.a > 0.5 ? 0.0 : 1.0;
    return float4(t.rgb * covered, covered);
}

float4 main(float4 pos : SV_Position) : SV_Target {
    float2 scale = (dstRect.zw - dstRect.xy) / texSize;   // frame pixels per overlay pixel
    float2 t = (pos.xy - dstRect.xy) / scale - 0.5;       // in overlay pixels, measured from pixel centres
    float2 base = floor(t);
    float2 f = t - base;
    float2 k = lerp(float2(1.0, 1.0), max(scale, float2(1.0, 1.0)), sharpness);
    f = saturate((f - 0.5) * k + 0.5);
    int2 p = int2(base);
    float4 c = lerp(lerp(Texel(p), Texel(p + int2(1, 0)), f.x), lerp(Texel(p + int2(0, 1)), Texel(p + int2(1, 1)), f.x), f.y);
    if (c.a <= 0.0) discard;
    return c;
}
