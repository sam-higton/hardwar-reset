// Shared by the scene vertex and pixel shaders: per-batch constants and the vertex-to-pixel layout.
cbuffer DrawCB : register(b0) {
    float4 fogColor;
    float4 texFactor;
    float2 invFrameSize;   // 1 / frame width, 1 / frame height
    float zOffset;         // depth pulled towards the viewer for the current ZBIAS
    float alphaRef;        // 0..1
    int colorOp, colorArg1, colorArg2, alphaOp;
    int alphaArg1, alphaArg2, alphaFunc, flags;
    float4 texSize;        // the texture's width, height, 1 / width, 1 / height
};

#define FLAG_TEXTURE   1
#define FLAG_FOG       2
#define FLAG_SPECULAR  4
#define FLAG_FLAT      8
#define FLAG_ALPHATEST 16
#define FLAG_COLORKEY  32
#define FLAG_SMOOTHMAG 64

struct VSOut {
    float4 pos : SV_Position;
    float4 diffuse : COLOR0;
    float4 specular : COLOR1;
    nointerpolation float4 diffuseFlat : COLOR2;
    nointerpolation float4 specularFlat : COLOR3;
    float2 uv : TEXCOORD0;
#if defined(HWRT_VULKAN) && defined(HWRT_VERTEX_SHADER)
    // Vulkan leaves the size of a point undefined unless the vertex shader gives one
    [[vk::builtin("PointSize")]] float pointSize : PSIZE;
#endif
};
