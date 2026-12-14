#include "registry_helper.h"
#include "version.h"

#ifdef _WIN32
#include <shlobj.h>

namespace bpeek {
namespace {

LONG SetRegString(HKEY root, const std::wstring& subKey, const wchar_t* valueName, const std::wstring& value) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                               KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, valueName, 0, REG_SZ,
                         reinterpret_cast<const BYTE*>(value.c_str()),
                         static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hKey);
    return res;
}

LONG SetRegDword(HKEY root, const std::wstring& subKey, const wchar_t* valueName, DWORD value) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                               KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, valueName, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(DWORD));
    RegCloseKey(hKey);
    return res;
}

std::wstring ReadRegString(HKEY root, const std::wstring& subKey, const wchar_t* valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) {
        return L"";
    }
    DWORD type = 0, cb = 0;
    std::wstring result;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && cb >= sizeof(wchar_t)) {
        result.resize(cb / sizeof(wchar_t));
        if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<BYTE*>(&result[0]), &cb) == ERROR_SUCCESS) {
            while (!result.empty() && result.back() == L'\0') result.pop_back();
        } else {
            result.clear();
        }
    }
    RegCloseKey(hKey);
    return result;
}

void DeleteRegValue(HKEY root, const std::wstring& subKey, const wchar_t* valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &hKey) == ERROR_SUCCESS) {
        RegDeleteValueW(hKey, valueName);
        RegCloseKey(hKey);
    }
}

void DeleteRegTree(HKEY root, const std::wstring& subKey) {
    RegDeleteTreeW(root, subKey.c_str());
}

void DeleteShellExIfOurs(const std::wstring& ext, const wchar_t* shellExGuid, const wchar_t* ourClsid) {
    std::wstring key = std::wstring(L"Software\\Classes\\") + ext + L"\\ShellEx\\" + shellExGuid;
    std::wstring cur = ReadRegString(HKEY_LOCAL_MACHINE, key, nullptr);
    if (_wcsicmp(cur.c_str(), ourClsid) == 0) {
        DeleteRegTree(HKEY_LOCAL_MACHINE, key);
    }
}

} // namespace

bool IsSystemDarkMode() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS) {
        DWORD val = 1, cb = sizeof(val);
        if (RegQueryValueExW(hKey, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<BYTE*>(&val), &cb) == ERROR_SUCCESS) {
            RegCloseKey(hKey);
            return val == 0;
        }
        RegCloseKey(hKey);
    }
    return false;
}

HRESULT RegisterComHandlers(const std::wstring& dllPath, const RegistrationOptions& opts) {
    LONG r = ERROR_SUCCESS;

    // 1. Thumbnail Provider CLSID
    std::wstring thumbClsidKey = std::wstring(L"Software\\Classes\\CLSID\\") + BPEEK_CLSID_THUMBNAIL_WSTR;
    r = SetRegString(HKEY_LOCAL_MACHINE, thumbClsidKey, nullptr, BPEEK_DISPLAY_NAME_WSTR);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    SetRegDword(HKEY_LOCAL_MACHINE, thumbClsidKey, L"DisableProcessIsolation", 0);

    std::wstring thumbInproc = thumbClsidKey + L"\\InprocServer32";
    r = SetRegString(HKEY_LOCAL_MACHINE, thumbInproc, nullptr, dllPath);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    SetRegString(HKEY_LOCAL_MACHINE, thumbInproc, L"ThreadingModel", L"Apartment");

    // 2. Preview Handler CLSID (hosted in prevhost.exe via standard AppID)
    std::wstring prevClsidKey = std::wstring(L"Software\\Classes\\CLSID\\") + BPEEK_CLSID_PREVIEW_WSTR;
    r = SetRegString(HKEY_LOCAL_MACHINE, prevClsidKey, nullptr, BPEEK_PREVIEW_NAME_WSTR);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    SetRegString(HKEY_LOCAL_MACHINE, prevClsidKey, L"DisplayName", BPEEK_PREVIEW_NAME_WSTR);
    SetRegString(HKEY_LOCAL_MACHINE, prevClsidKey, L"AppID", BPEEK_PREVHOST_APPID_WSTR);

    std::wstring prevInproc = prevClsidKey + L"\\InprocServer32";
    r = SetRegString(HKEY_LOCAL_MACHINE, prevInproc, nullptr, dllPath);
    if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
    SetRegString(HKEY_LOCAL_MACHINE, prevInproc, L"ThreadingModel", L"Apartment");

    // 3. Approved Shell Extensions & PreviewHandlers
    SetRegString(HKEY_LOCAL_MACHINE,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                 BPEEK_CLSID_THUMBNAIL_WSTR, BPEEK_DISPLAY_NAME_WSTR);
    SetRegString(HKEY_LOCAL_MACHINE,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                 BPEEK_CLSID_PREVIEW_WSTR, BPEEK_PREVIEW_NAME_WSTR);
    SetRegString(HKEY_LOCAL_MACHINE,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers",
                 BPEEK_CLSID_PREVIEW_WSTR, BPEEK_PREVIEW_NAME_WSTR);

    // 4. Per-extension registrations
    auto regExt = [](const wchar_t* ext, bool thumb, bool prev) {
        std::wstring base = std::wstring(L"Software\\Classes\\") + ext;
        if (thumb || prev) {
            SetRegString(HKEY_LOCAL_MACHINE, base, L"PerceivedType", L"image");
        }
        if (thumb) {
            SetRegString(HKEY_LOCAL_MACHINE, base + L"\\ShellEx\\" + BPEEK_SHELLEX_THUMBNAIL_WSTR,
                         nullptr, BPEEK_CLSID_THUMBNAIL_WSTR);
        } else {
            DeleteShellExIfOurs(ext, BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
        }
        if (prev) {
            SetRegString(HKEY_LOCAL_MACHINE, base + L"\\ShellEx\\" + BPEEK_SHELLEX_PREVIEW_WSTR,
                         nullptr, BPEEK_CLSID_PREVIEW_WSTR);
        } else {
            DeleteShellExIfOurs(ext, BPEEK_SHELLEX_PREVIEW_WSTR, BPEEK_CLSID_PREVIEW_WSTR);
        }
    };

    regExt(L".psd", opts.registerPsd, opts.registerPsd);
    regExt(L".psb", opts.registerPsb, opts.registerPsb);
    regExt(L".tif", opts.registerTiffThumb, opts.registerTiffPreview);
    regExt(L".tiff", opts.registerTiffThumb, opts.registerTiffPreview);
    regExt(L".ai", opts.registerAi, opts.registerAi);
    regExt(L".eps", opts.registerEps, opts.registerEps);
    regExt(L".svg", opts.registerSvg, opts.registerSvg);
    regExt(L".indd", opts.registerIndd, opts.registerIndd);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

HRESULT UnregisterComHandlers() {
    const wchar_t* exts[] = {L".psd", L".psb", L".tif", L".tiff", L".ai", L".eps", L".svg", L".indd"};
    for (const wchar_t* ext : exts) {
        DeleteShellExIfOurs(ext, BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
        DeleteShellExIfOurs(ext, BPEEK_SHELLEX_PREVIEW_WSTR, BPEEK_CLSID_PREVIEW_WSTR);
    }

    DeleteRegValue(HKEY_LOCAL_MACHINE,
                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                   BPEEK_CLSID_THUMBNAIL_WSTR);
    DeleteRegValue(HKEY_LOCAL_MACHINE,
                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                   BPEEK_CLSID_PREVIEW_WSTR);
    DeleteRegValue(HKEY_LOCAL_MACHINE,
                   L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers",
                   BPEEK_CLSID_PREVIEW_WSTR);

    DeleteRegTree(HKEY_LOCAL_MACHINE, std::wstring(L"Software\\Classes\\CLSID\\") + BPEEK_CLSID_THUMBNAIL_WSTR);
    DeleteRegTree(HKEY_LOCAL_MACHINE, std::wstring(L"Software\\Classes\\CLSID\\") + BPEEK_CLSID_PREVIEW_WSTR);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

InstallationStatus QueryInstallationStatus() {
    InstallationStatus st;
    std::wstring uninstKey = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + BPEEK_UNINSTALL_KEY_WSTR;
    st.version = ReadRegString(HKEY_LOCAL_MACHINE, uninstKey, L"DisplayVersion");
    st.installLocation = ReadRegString(HKEY_LOCAL_MACHINE, uninstKey, L"InstallLocation");

    std::wstring thumbInproc = std::wstring(L"Software\\Classes\\CLSID\\") + BPEEK_CLSID_THUMBNAIL_WSTR + L"\\InprocServer32";
    st.registeredDllPath = ReadRegString(HKEY_LOCAL_MACHINE, thumbInproc, nullptr);
    if (!st.registeredDllPath.empty()) {
        DWORD attr = GetFileAttributesW(st.registeredDllPath.c_str());
        st.dllExists = (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
    }

    auto hasHandler = [](const wchar_t* ext, const wchar_t* shellEx, const wchar_t* clsid) {
        std::wstring k = std::wstring(L"Software\\Classes\\") + ext + L"\\ShellEx\\" + shellEx;
        return _wcsicmp(ReadRegString(HKEY_LOCAL_MACHINE, k, nullptr).c_str(), clsid) == 0;
    };

    st.psdThumbRegistered = hasHandler(L".psd", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
    st.psbThumbRegistered = hasHandler(L".psb", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
    st.psdPreviewRegistered = hasHandler(L".psd", BPEEK_SHELLEX_PREVIEW_WSTR, BPEEK_CLSID_PREVIEW_WSTR);
    st.tiffPreviewRegistered = hasHandler(L".tif", BPEEK_SHELLEX_PREVIEW_WSTR, BPEEK_CLSID_PREVIEW_WSTR);
    st.tiffThumbRegistered = hasHandler(L".tif", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
    st.aiRegistered = hasHandler(L".ai", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
    st.epsRegistered = hasHandler(L".eps", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
    st.svgRegistered = hasHandler(L".svg", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);
    st.inddRegistered = hasHandler(L".indd", BPEEK_SHELLEX_THUMBNAIL_WSTR, BPEEK_CLSID_THUMBNAIL_WSTR);

    st.isInstalled = !st.registeredDllPath.empty() && st.dllExists &&
                     (st.psdThumbRegistered || st.psdPreviewRegistered || st.tiffPreviewRegistered ||
                      st.aiRegistered || st.epsRegistered || st.svgRegistered || st.inddRegistered);
    return st;
}

} // namespace bpeek
#endif
