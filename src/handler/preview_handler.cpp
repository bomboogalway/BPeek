#include "preview_handler.h"
#include "thumbnail_provider.h"
#include "../common/image_decoder.h"

namespace bpeek {

PSDPreviewHandler::PSDPreviewHandler(HINSTANCE hInst) : hInst_(hInst) {
    DllAddRef();
}

PSDPreviewHandler::~PSDPreviewHandler() {
    Unload();
    if (site_) {
        site_->Release();
        site_ = nullptr;
    }
    DllRelease();
}

IFACEMETHODIMP PSDPreviewHandler::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IPreviewHandler)) {
        *ppv = static_cast<IPreviewHandler*>(this);
    } else if (IsEqualIID(riid, IID_IInitializeWithStream)) {
        *ppv = static_cast<IInitializeWithStream*>(this);
    } else if (IsEqualIID(riid, IID_IPreviewHandlerVisuals)) {
        *ppv = static_cast<IPreviewHandlerVisuals*>(this);
    } else if (IsEqualIID(riid, IID_IOleWindow)) {
        *ppv = static_cast<IOleWindow*>(this);
    } else if (IsEqualIID(riid, IID_IObjectWithSite)) {
        *ppv = static_cast<IObjectWithSite*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

IFACEMETHODIMP_(ULONG) PSDPreviewHandler::AddRef() { return ++refCount_; }

IFACEMETHODIMP_(ULONG) PSDPreviewHandler::Release() {
    ULONG c = --refCount_;
    if (c == 0) delete this;
    return c;
}

IFACEMETHODIMP PSDPreviewHandler::Initialize(IStream* pstream, DWORD /*grfMode*/) {
    if (!pstream) return E_INVALIDARG;
    if (stream_) {
        stream_->Release();
        stream_ = nullptr;
    }
    stream_ = pstream;
    stream_->AddRef();
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::SetWindow(HWND hwnd, const RECT* prc) {
    if (!hwnd || !prc) return E_INVALIDARG;
    parentHwnd_ = hwnd;
    bounds_ = *prc;
    if (previewWnd_.hwnd()) {
        SetParent(previewWnd_.hwnd(), parentHwnd_);
        previewWnd_.SetBounds(bounds_);
    }
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::SetRect(const RECT* prc) {
    if (!prc) return E_INVALIDARG;
    bounds_ = *prc;
    if (previewWnd_.hwnd()) {
        previewWnd_.SetBounds(bounds_);
    }
    return S_OK;
}

void PSDPreviewHandler::DecodeAndDisplayPage(uint32_t pageIndex) {
    if (!stream_) {
        previewWnd_.SetError(L"No file stream provided.");
        return;
    }
    DecodeOptions opts;
    opts.maxDimension = 4096;
    opts.preferEmbeddedThumb = false;
    opts.pageIndex = pageIndex;

    DecodedImage img;
    if (DecodeImageFromStream(stream_, img, opts) && img.valid()) {
        previewWnd_.SetImage(std::move(img));
    } else {
        previewWnd_.SetError(L"Unable to decode preview for this file.");
    }
}

IFACEMETHODIMP PSDPreviewHandler::DoPreview() {
    if (!parentHwnd_ || !stream_) return E_FAIL;

    if (!previewWnd_.hwnd()) {
        if (!previewWnd_.CreateChild(parentHwnd_, bounds_, hInst_)) {
            return E_FAIL;
        }
        previewWnd_.SetPageChangeCallback([this](uint32_t newPage) {
            DecodeAndDisplayPage(newPage);
        });
    }

    previewWnd_.SetLoading(L"Decoding PSD/PSB/TIFF...");
    previewWnd_.SetVisible(true);
    UpdateWindow(previewWnd_.hwnd());

    DecodeAndDisplayPage(0);
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::Unload() {
    previewWnd_.Destroy();
    if (stream_) {
        stream_->Release();
        stream_ = nullptr;
    }
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::SetFocus() {
    if (previewWnd_.hwnd()) {
        ::SetFocus(previewWnd_.hwnd());
        return S_OK;
    }
    return S_FALSE;
}

IFACEMETHODIMP PSDPreviewHandler::QueryFocus(HWND* phwnd) {
    if (!phwnd) return E_POINTER;
    *phwnd = ::GetFocus();
    return (*phwnd != nullptr) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

IFACEMETHODIMP PSDPreviewHandler::TranslateAccelerator(MSG* pmsg) {
    if (!pmsg) return E_INVALIDARG;
    if (site_) {
        IPreviewHandlerFrame* frame = nullptr;
        if (SUCCEEDED(site_->QueryInterface(IID_IPreviewHandlerFrame, reinterpret_cast<void**>(&frame))) && frame) {
            HRESULT hr = frame->TranslateAccelerator(pmsg);
            frame->Release();
            return hr;
        }
    }
    return S_FALSE;
}

IFACEMETHODIMP PSDPreviewHandler::SetBackgroundColor(COLORREF color) {
    previewWnd_.SetHostBackgroundColor(color);
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::SetFont(const LOGFONTW* /*plf*/) {
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::SetTextColor(COLORREF color) {
    previewWnd_.SetHostTextColor(color);
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::GetWindow(HWND* phwnd) {
    if (!phwnd) return E_POINTER;
    *phwnd = previewWnd_.hwnd();
    return (*phwnd != nullptr) ? S_OK : E_FAIL;
}

IFACEMETHODIMP PSDPreviewHandler::ContextSensitiveHelp(BOOL /*fEnterMode*/) {
    return E_NOTIMPL;
}

IFACEMETHODIMP PSDPreviewHandler::SetSite(IUnknown* pUnkSite) {
    if (site_) {
        site_->Release();
        site_ = nullptr;
    }
    site_ = pUnkSite;
    if (site_) site_->AddRef();
    return S_OK;
}

IFACEMETHODIMP PSDPreviewHandler::GetSite(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!site_) return E_FAIL;
    return site_->QueryInterface(riid, ppv);
}

} // namespace bpeek
