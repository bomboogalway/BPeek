#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <propsys.h>
#include <thumbcache.h>
#include <atomic>

namespace bpeek {

void DllAddRef();
void DllRelease();

class PSDThumbnailProvider final : public IInitializeWithStream, public IThumbnailProvider {
public:
    PSDThumbnailProvider();
    ~PSDThumbnailProvider();

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;

    // IInitializeWithStream
    IFACEMETHODIMP Initialize(IStream* pstream, DWORD grfMode) override;

    // IThumbnailProvider
    IFACEMETHODIMP GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha) override;

private:
    std::atomic<ULONG> refCount_{1};
    IStream* stream_ = nullptr;
};

} // namespace bpeek
