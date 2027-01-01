// Shared by the passes that finish the 3D view before the HUD is laid over it (see FinishScene in
// d3d11_backend.cpp). Each pass draws one rectangle over its whole target with quad_vs.
cbuffer PostCB : register(b0) {
    float4 sceneSize;     // the 3D view as drawn: width, height, 1/width, 1/height
    float4 outSize;       // the frame it is shown in: width, height, 1/width, 1/height
    float4 srcSize;       // this pass's first texture: width, height, 1/width, 1/height
    float4 viewRect;      // where the 3D view sits in the frame, in frame pixels: x0, y0, x1, y1
    float4 depthFit;      // distance = x + z * z * y for a depth value z; z, w: focal lengths across and down, in frame pixels
    float4 aoParams;      // strength, radius (distance units), fade start, fade end (distance)
    float4 bloomParams;   // brightness where the glow starts, where it is full, strength, pass (0 pick bright parts, 1 smaller, 2 larger)
    float4 colorParams;   // 1 / brightness, contrast, saturation, sharpening
    float4 misc;          // x: the view is drawn larger than shown, y: debanding threshold (0 = off), z: dither, w: show one layer alone (1 occlusion, 2 glow)
    float4 blurDir;       // occlusion blur: step in pixels (x, y); z: glow, enlarging pass: weight of the smaller level
};

struct QuadIn {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

// Noise with no visible pattern that differs from pixel to pixel (interleaved gradient noise).
float Noise(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
