#include "thumbnail_provider.h"
#include "preview_handler.h"
#include "../common/registry_helper.h"
#include "../common/version.h"

#include <atomic>
#include <new>

namespace bpeek {

namespace {
std::atomic<LONG> g_dllRefCount{0};
HINSTANCE g_hInstance = nullptr;
} // namespace

void DllAddRef() { ++g_dllRefCount; }
void DllRelease() { --g_dllRefCount; }

class ClassFactory final : public IClassFactory {
public:
    explicit ClassFactory(const CLSID& clsid) : clsid_(clsid) { DllAddRef(); }
    ~ClassFactory() { DllRelease(); }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refCount_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        ULONG c = --refCount_;
        if (c == 0) delete this;
        return c;
    }

    IFACEMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;

        if (IsEqualCLSID(clsid_, CLSID_PSDThumbnailProvider)) {
            auto* obj = new (std::nothrow) PSDThumbnailProvider();
            if (!obj) return E_OUTOFMEMORY;
            HRESULT hr = obj->QueryInterface(riid, ppv);
            obj->Release();
            return hr;
        }
        if (IsEqualCLSID(clsid_, CLSID_PSDPreviewHandler)) {
            auto* obj = new (std::nothrow) PSDPreviewHandler(g_hInstance);
            if (!obj) return E_OUTOFMEMORY;
            HRESULT hr = obj->QueryInterface(riid, ppv);
            obj->Release();
            return hr;
        }
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    IFACEMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) DllAddRef();
        else DllRelease();
        return S_OK;
    }

private:
    std::atomic<ULONG> refCount_{1};
    CLSID clsid_;
};

} // namespace bpeek

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReason, LPVOID /*lpReserved*/) {
    if (ulReason == DLL_PROCESS_ATTACH) {
        bpeek::g_hInstance = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return (bpeek::g_dllRefCount.load() == 0) ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, bpeek::CLSID_PSDThumbnailProvider) &&
        !IsEqualCLSID(rclsid, bpeek::CLSID_PSDPreviewHandler)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    auto* factory = new (std::nothrow) bpeek::ClassFactory(rclsid);
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH] = {};
    if (GetModuleFileNameW(bpeek::g_hInstance, path, MAX_PATH) == 0) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    return bpeek::RegisterComHandlers(path);
}

STDAPI DllUnregisterServer() {
    return bpeek::UnregisterComHandlers();
}
