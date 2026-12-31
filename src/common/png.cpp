#include "common/png.h"

#include <windows.h>
#include <wincodec.h>
#include <vector>

namespace hw {

template <class T>
struct ComPtrLite {
    T* p = nullptr;
    ~ComPtrLite() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    operator T*() const { return p; }
};

bool SavePngBGRA(const wchar_t* path, int width, int height, const void* pixels, int stride, int maxDim) {
    if (!path || width <= 0 || height <= 0 || !pixels) return false;
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    {
        // force alpha to opaque in a private copy (the game's buffers carry garbage or zero there)
        std::vector<BYTE> copy((size_t)width * height * 4);
        for (int y = 0; y < height; ++y) {
            const DWORD* s = (const DWORD*)((const BYTE*)pixels + (size_t)y * stride);
            DWORD* d = (DWORD*)&copy[(size_t)y * width * 4];
            for (int x = 0; x < width; ++x) d[x] = s[x] | 0xFF000000u;
        }
        ComPtrLite<IWICImagingFactory> factory;
        ComPtrLite<IWICBitmap> bitmap;
        ComPtrLite<IWICStream> stream;
        ComPtrLite<IWICBitmapEncoder> encoder;
        ComPtrLite<IWICBitmapFrameEncode> frame;
        ComPtrLite<IWICBitmapScaler> scaler;
        ComPtrLite<IWICFormatConverter> conv;
        do {
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) break;
            if (FAILED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGRA, width * 4,
                                                       (UINT)copy.size(), copy.data(), &bitmap))) break;
            IWICBitmapSource* src = bitmap;
            UINT ow = width, oh = height;
            int longer = width > height ? width : height;
            if (maxDim > 0 && longer > maxDim) {
                ow = (UINT)((long long)width * maxDim / longer);
                oh = (UINT)((long long)height * maxDim / longer);
                if (ow < 1) ow = 1;
                if (oh < 1) oh = 1;
                if (FAILED(factory->CreateBitmapScaler(&scaler))) break;
                if (FAILED(scaler->Initialize(bitmap, ow, oh, WICBitmapInterpolationModeFant))) break;
                src = scaler;
            }
            if (FAILED(factory->CreateFormatConverter(&conv))) break;
            if (FAILED(conv->Initialize(src, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0,
                                        WICBitmapPaletteTypeCustom))) break;
            if (FAILED(factory->CreateStream(&stream))) break;
            if (FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE))) break;
            if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) break;
            if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
            if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) break;
            if (FAILED(frame->Initialize(nullptr))) break;
            if (FAILED(frame->SetSize(ow, oh))) break;
            WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
            if (FAILED(frame->SetPixelFormat(&fmt))) break;
            if (FAILED(frame->WriteSource(conv, nullptr))) break;
            if (FAILED(frame->Commit())) break;
            if (FAILED(encoder->Commit())) break;
            ok = true;
        } while (false);
    }
    if (SUCCEEDED(hrInit)) CoUninitialize();
    return ok;
}

}  // namespace hw
