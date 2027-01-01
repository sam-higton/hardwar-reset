#pragma once
// The pattern the cloud volume is filled from (shaders/relight_common.hlsli's CloudAt): worked
// out here, so that no picture file is needed for it.
#include <cstdint>
#include <vector>

namespace hw::render {

// Fills `out` with n * n * n texels of four bytes each, x fastest: a pattern that repeats in
// every direction without a seam.
//   red    the clouds' large shapes: billows, made so that every value from 0 to 255 is as
//          common as every other (so "more than 200" is true of the same share of space each time)
//   green  fine grain, for wearing the shapes' edges
//   blue   a slow rise and fall, for more cloud in some parts of the sky than in others (as
//          evenly spread as red)
//   alpha  255
void MakeCloudPattern(int n, std::vector<uint8_t>* out);

}  // namespace hw::render
