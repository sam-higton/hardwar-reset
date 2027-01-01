#pragma once
// What every implementation of the rendering backend shares: the constant blocks their shaders
// read (one set of HLSL sources is compiled for each), and the numbers the optional picture
// passes are tuned with, so that the same settings give the same picture whichever draws it.
#include <cstdint>

namespace hw::gfx {

// Matches cbuffer DrawCB in shaders/scene.hlsli.
struct DrawCB {
    float fogColor[4];
    float texFactor[4];
    float invFrameSize[2];
    float zOffset;
    float alphaRef;
    int32_t colorOp, colorArg1, colorArg2, alphaOp;
    int32_t alphaArg1, alphaArg2, alphaFunc, flags;
    float texSize[4];
};
static_assert(sizeof(DrawCB) == 96, "DrawCB layout");

// Matches cbuffer QuadCB in shaders/quad_vs.hlsl.
struct QuadCB {
    float dstRect[4];
    float srcRect[4];
};

// Matches cbuffer OverlayCB in shaders/overlay_scaled_ps.hlsl.
struct OverlayCB {
    float dstRect[4];
    float texSize[2];
    float sharpness;
    float pad0;
};

// Matches cbuffer PostCB in shaders/post.hlsli.
struct PostCB {
    float sceneSize[4], outSize[4], srcSize[4], viewRect[4], depthFit[4], aoParams[4], bloomParams[4], colorParams[4], misc[4], blurDir[4];
};
static_assert(sizeof(PostCB) == 160, "PostCB layout");

enum : int32_t { FLAG_TEXTURE = 1, FLAG_FOG = 2, FLAG_SPECULAR = 4, FLAG_FLAT = 8, FLAG_ALPHATEST = 16, FLAG_COLORKEY = 32, FLAG_SMOOTHMAG = 64 };

// How the optional picture passes are set (see FinishScene); the launcher's sliders scale these.
const float kDebandThreshold = 0.006f;   // colour steps up to this size (white = 1) count as banding and are smoothed
// The glow. Its levels (tight to wide blurs of the bright parts) are weighted to add up to kBloomGain
// at full strength, so a large bright area gets at most that much of its own brightness laid over
// it and its surroundings, however many levels the frame's size gives. (Summed unweighted, a big
// light in the dark came out several times brighter than white, as a solid blob.)
const float kBloomGain = 1.2f;
const float kBloomSpread = 1.0f;         // each smaller (wider) level counts this much more than the one before
const float kBloomFloor = 0.6f;          // nothing darker than this glows, even where there is no haze (night, indoors)
const float kBloomKnee = 0.3f;           // from where the glow starts to where a pixel glows in full
const float kAoRadius = 0.3f;            // in the game's distance units; one is roughly 25 metres, going by the size of a moth

inline void SizeOf(float out[4], int w, int h) {
    out[0] = (float)w;
    out[1] = (float)h;
    out[2] = 1.0f / (float)w;
    out[3] = 1.0f / (float)h;
}

const int kVertexBufferVertices = 1 << 17;   // 4 MB of 32-byte vertices
const int kMaxBatchVertices = 1 << 15;

inline void ColorToFloat(uint32_t argb, float out[4]) {
    out[0] = ((argb >> 16) & 0xFF) / 255.0f;
    out[1] = ((argb >> 8) & 0xFF) / 255.0f;
    out[2] = (argb & 0xFF) / 255.0f;
    out[3] = ((argb >> 24) & 0xFF) / 255.0f;
}

}  // namespace hw::gfx
