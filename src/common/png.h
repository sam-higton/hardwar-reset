#pragma once
// PNG writer on top of Windows Imaging Component, used for frame captures.
namespace hw {

// Writes 32-bit BGRA pixels (alpha ignored) as a PNG. If maxDim > 0 and the image's longer
// side exceeds it, the image is scaled down to fit. Returns false on failure.
bool SavePngBGRA(const wchar_t* path, int width, int height, const void* pixels, int stride, int maxDim = 0);

}  // namespace hw
