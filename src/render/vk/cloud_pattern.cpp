#include "vk/cloud_pattern.h"

#include <algorithm>
#include <cmath>

namespace hw::render {

namespace {

inline uint32_t Hash(uint32_t x, uint32_t y, uint32_t z, uint32_t seed) {
    uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u ^ z * 0xcb1ab31fu ^ seed * 0x165667b1u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return h;
}

inline int Wrap(int v, int period) {
    v %= period;
    return v < 0 ? v + period : v;
}

// Smooth noise from -1 to 1 that repeats every `period` cells: at each corner of a cell a slope
// in some direction, blended between the corners ("gradient noise").
float Slopes(float x, float y, float z, int period, uint32_t seed) {
    const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const int x0 = (int)fx, y0 = (int)fy, z0 = (int)fz;
    const float u = x - fx, v = y - fy, w = z - fz;
    const auto ease = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
    const float eu = ease(u), ev = ease(v), ew = ease(w);
    float corner[8];
    for (int k = 0; k < 8; ++k) {
        const int dx = k & 1, dy = (k >> 1) & 1, dz = k >> 2;
        const uint32_t h = Hash((uint32_t)Wrap(x0 + dx, period), (uint32_t)Wrap(y0 + dy, period), (uint32_t)Wrap(z0 + dz, period), seed);
        // one of twelve directions: along the edges of a cube
        const float px = u - dx, py = v - dy, pz = w - dz;
        const uint32_t g = h % 12u;
        const float a = g < 8 ? px : py, b = g < 4 ? py : pz;
        corner[k] = ((h >> 8) & 1 ? -a : a) + ((h >> 9) & 1 ? -b : b);
    }
    const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    return mix(mix(mix(corner[0], corner[1], eu), mix(corner[2], corner[3], eu), ev), mix(mix(corner[4], corner[5], eu), mix(corner[6], corner[7], eu), ev), ew);
}

// One point scattered into every cell; the distance to the nearest of them, 0 to about 1,
// repeating every `period` cells ("cell noise": round blobs with creases between them).
float Cells(float x, float y, float z, int period, uint32_t seed) {
    const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const int x0 = (int)fx, y0 = (int)fy, z0 = (int)fz;
    float best = 1e9f;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const uint32_t h = Hash((uint32_t)Wrap(x0 + dx, period), (uint32_t)Wrap(y0 + dy, period), (uint32_t)Wrap(z0 + dz, period), seed);
                const float px = x0 + dx + (h & 1023) / 1024.0f - x, py = y0 + dy + ((h >> 10) & 1023) / 1024.0f - y, pz = z0 + dz + ((h >> 20) & 1023) / 1024.0f - z;
                best = std::min(best, px * px + py * py + pz * pz);
            }
        }
    }
    return std::min(std::sqrt(best), 1.0f);
}

// Spreads the values evenly from 0 to 1: each becomes the share of all values below it.
void Even(std::vector<float>& v) {
    const int kBins = 4096;
    float lo = 1e30f, hi = -1e30f;
    for (float f : v) {
        lo = std::min(lo, f);
        hi = std::max(hi, f);
    }
    const float scale = hi > lo ? (kBins - 1) / (hi - lo) : 0.0f;
    std::vector<uint32_t> count(kBins, 0);
    for (float f : v) ++count[(int)((f - lo) * scale)];
    std::vector<float> below(kBins);
    uint64_t sum = 0;
    for (int i = 0; i < kBins; ++i) {
        below[i] = (float)((sum + count[i] / 2) / (double)v.size());
        sum += count[i];
    }
    for (float& f : v) f = below[(int)((f - lo) * scale)];
}

}  // namespace

void MakeCloudPattern(int n, std::vector<uint8_t>* out) {
    const size_t total = (size_t)n * n * n;
    std::vector<float> shape(total), grain(total), cover(total);
    size_t at = 0;
    for (int z = 0; z < n; ++z) {
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x, ++at) {
                const float u = (x + 0.5f) / n, v = (y + 0.5f) / n, w = (z + 0.5f) / n;
                // smooth swells, finer ones on top of coarser
                float swell = 0.0f, amp = 1.0f;
                for (int o = 0; o < 3; ++o, amp *= 0.5f) {
                    const int f = 4 << o;
                    swell += amp * Slopes(u * f, v * f, w * f, f, 11u + o);
                }
                swell = std::clamp(swell * 0.75f + 0.5f, 0.0f, 1.0f);
                // billows: round blobs, finer ones on top of coarser
                const float blobs = 0.625f * (1.0f - Cells(u * 4, v * 4, w * 4, 4, 21u)) + 0.25f * (1.0f - Cells(u * 8, v * 8, w * 8, 8, 22u)) +
                                    0.125f * (1.0f - Cells(u * 16, v * 16, w * 16, 16, 23u));
                // the swells, lifted wherever a blob is: clouds with rounded heads
                shape[at] = blobs + swell * (1.0f - blobs);
                grain[at] = 0.625f * (1.0f - Cells(u * 6, v * 6, w * 6, 6, 31u)) + 0.25f * (1.0f - Cells(u * 12, v * 12, w * 12, 12, 32u)) +
                            0.125f * (1.0f - Cells(u * 24, v * 24, w * 24, 24, 33u));
                float slow = 0.0f;
                amp = 1.0f;
                for (int o = 0; o < 3; ++o, amp *= 0.5f) {
                    const int f = 2 << o;
                    slow += amp * Slopes(u * f, v * f, w * f, f, 41u + o);
                }
                cover[at] = slow;
            }
        }
    }
    Even(shape);
    Even(cover);
    float lo = 1e30f, hi = -1e30f;
    for (float f : grain) {
        lo = std::min(lo, f);
        hi = std::max(hi, f);
    }
    out->resize(total * 4);
    for (size_t i = 0; i < total; ++i) {
        const auto byte = [](float f) { return (uint8_t)std::clamp((int)std::lround(f * 255.0f), 0, 255); };
        (*out)[i * 4 + 0] = byte(shape[i]);
        (*out)[i * 4 + 1] = byte(hi > lo ? (grain[i] - lo) / (hi - lo) : 0.5f);
        (*out)[i * 4 + 2] = byte(cover[i]);
        (*out)[i * 4 + 3] = 255;
    }
}

}  // namespace hw::render
