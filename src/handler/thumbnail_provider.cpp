#include "thumbnail_provider.h"
#include "../common/image_decoder.h"

#include <cstring>

namespace bpeek {

PSDThumbnailProvider::PSDThumbnailProvider() {
    DllAddRef();
}

PSDThumbnailProvider::~PSDThumbnailProvider() {
    if (stream_) {
        stream_->Release();
        stream_ = nullptr;
    }
    DllRelease();
}

IFACEMETHODIMP PSDThumbnailProvider::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    static constexpr IID kIID_IThumbnailProvider = {
        0xe357fccd, 0xa995, 0x4576, {0xb0, 0x1f, 0x23, 0x46, 0x30, 0x15, 0x4e, 0x96}
    };
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIID_IThumbnailProvider)) {
        *ppv = static_cast<IThumbnailProvider*>(this);
    } else if (IsEqualIID(riid, IID_IInitializeWithStream)) {
        *ppv = static_cast<IInitializeWithStream*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

IFACEMETHODIMP_(ULONG) PSDThumbnailProvider::AddRef() {
    return ++refCount_;
}

IFACEMETHODIMP_(ULONG) PSDThumbnailProvider::Release() {
    ULONG c = --refCount_;
    if (c == 0) delete this;
    return c;
}

IFACEMETHODIMP PSDThumbnailProvider::Initialize(IStream* pstream, DWORD /*grfMode*/) {
    if (!pstream) return E_INVALIDARG;
    if (stream_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
    stream_ = pstream;
    stream_->AddRef();
    return S_OK;
}

IFACEMETHODIMP PSDThumbnailProvider::GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha) {
    if (!phbmp || !pdwAlpha) return E_POINTER;
    *phbmp = nullptr;
    *pdwAlpha = WTSAT_UNKNOWN;
    if (!stream_) return E_UNEXPECTED;

    DecodeOptions opts;
    opts.maxDimension = (cx > 0 && cx <= 2048) ? cx : 256;
    // Use fast embedded JPEG thumbnail for small Explorer tiles when available
    opts.preferEmbeddedThumb = (opts.maxDimension <= 256);

    DecodedImage img;
    if (!DecodeImageFromStream(stream_, img, opts) || !img.valid()) {
        return E_FAIL;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(img.width);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(img.height); // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        return E_OUTOFMEMORY;
    }

    // Explorer expects non-premultiplied 32bpp BGRA with WTSAT_ARGB when alpha is present
    std::memcpy(bits, img.bgra.data(), img.bgra.size());
    *phbmp = hbmp;
    *pdwAlpha = img.meta.hasAlpha ? WTSAT_ARGB : WTSAT_RGB;
    return S_OK;
}

} // namespace bpeek
