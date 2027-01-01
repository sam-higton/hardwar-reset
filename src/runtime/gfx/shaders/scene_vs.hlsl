// The game transforms and lights everything itself and hands over screen-space vertices
// (x, y in pixels, z in 0..1, rhw = 1/w). This shader only turns them back into clip space so
// that the rasteriser interpolates colours and texture coordinates perspective-correctly.
#define HWRT_VERTEX_SHADER 1
#include "scene.hlsli"

struct VSIn {
    float4 pos : POSITION;      // x, y, z, rhw
    float4 diffuse : COLOR0;
    float4 specular : COLOR1;
    float2 uv : TEXCOORD0;
};

VSOut main(VSIn i) {
    VSOut o;
    float w = i.pos.w > 0.0 ? 1.0 / i.pos.w : 1.0;
    // Direct3D 6 puts pixel centres on whole coordinates, Direct3D 11 on halves: shift by half a pixel.
    float2 ndc = float2((i.pos.x + 0.5) * invFrameSize.x * 2.0 - 1.0, 1.0 - (i.pos.y + 0.5) * invFrameSize.y * 2.0);
    float z = saturate(i.pos.z - zOffset);
    o.pos = float4(ndc * w, z * w, w);
    o.diffuse = i.diffuse;
    o.specular = i.specular;
    o.diffuseFlat = i.diffuse;
    o.specularFlat = i.specular;
    o.uv = i.uv;
#ifdef HWRT_VULKAN
    o.pointSize = 1.0;
#endif
    return o;
}
