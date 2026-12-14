#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <windowsx.h>

#include "../common/image_decoder.h"
#include "../common/registry_helper.h"
#include "../common/version.h"
#include "../handler/preview_window.h"
#include "resource.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

namespace {

using namespace bpeek;
using namespace Gdiplus;

constexpr wchar_t kSetupWindowClass[] = L"BPeekHardwareSetupWindowClass";
constexpr UINT_PTR kTimerMarquee = 1;

// Exact Industrial Matte Olive-Charcoal Hardware Palette (from Fix-Illustrator-SaveAs)
namespace HwTheme {
    inline Color Chassis()          { return Color(255, 47, 48, 44); }
    inline Color ChassisDark()      { return Color(255, 34, 35, 32); }
    inline Color ChassisHighlight() { return Color(255, 68, 70, 65); }
    inline Color Seam()             { return Color(255, 24, 25, 22); }

    inline Color OledBg()           { return Color(255, 12, 13, 12); }
    inline Color OledGrid()         { return Color(255, 24, 26, 24); }
    inline Color OledPanel()        { return Color(255, 20, 21, 19); }

    inline Color Orange()           { return Color(255, 218, 84, 26); }
    inline Color OrangeHover()      { return Color(255, 236, 102, 42); }

    inline Color TextPrimary()      { return Color(255, 240, 240, 234); }
    inline Color TextMuted()        { return Color(255, 138, 140, 132); }
    inline Color TextEngraved()     { return Color(255, 110, 112, 105); }
    inline Color Green()            { return Color(255, 202, 251, 52); } // #CAFB34
    inline Color Amber()            { return Color(255, 230, 168, 58); }

    void AddRoundRect(GraphicsPath& path, const RectF& r, float radius) {
        float d = radius * 2.0f;
        if (d > r.Width) d = r.Width;
        if (d > r.Height) d = r.Height;
        path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
        path.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
        path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
        path.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
        path.CloseFigure();
    }

    std::wstring ResolveDisplayFont() {
        static std::wstring cached;
        if (!cached.empty()) return cached;
        InstalledFontCollection ifc;
        int count = ifc.GetFamilyCount();
        if (count > 0) {
            std::vector<FontFamily> fams(count);
            int found = 0;
            if (ifc.GetFamilies(count, fams.data(), &found) == Ok) {
                for (int i = 0; i < found; ++i) {
                    wchar_t name[LF_FACESIZE] = {};
                    fams[i].GetFamilyName(name);
                    if (_wcsicmp(name, L"OCR A Extended") == 0) {
                        cached = L"OCR A Extended";
                        return cached;
                    }
                }
            }
        }
        cached = L"Consolas";
        return cached;
    }
}

struct CliArgs {
    bool doInstall = false;
    bool doUninstall = false;
    bool silent = false;
    bool clearCache = false;
    bool showStatus = false;
    bool showHelp = false;
    bool tiffThumb = false;
    std::wstring customDir;
    std::wstring previewFile;
};

bool IsProcessElevated() {
    BOOL elevated = FALSE;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION te{};
        DWORD cb = sizeof(te);
        if (GetTokenInformation(token, TokenElevation, &te, sizeof(te), &cb)) {
            elevated = te.TokenIsElevated;
        }
        CloseHandle(token);
    }
    return elevated != FALSE;
}

std::wstring GetSelfExePath() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return buf;
}

std::wstring TrimQuotes(const std::wstring& s) {
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

bool EqualsNoCase(const std::wstring& a, const wchar_t* b) {
    return _wcsicmp(a.c_str(), b) == 0;
}

CliArgs ParseCommandLine() {
    CliArgs args;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return args;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (EqualsNoCase(a, L"/install") || EqualsNoCase(a, L"-install") || EqualsNoCase(a, L"--install")) {
            args.doInstall = true;
        } else if (EqualsNoCase(a, L"/uninstall") || EqualsNoCase(a, L"-uninstall") || EqualsNoCase(a, L"--uninstall")) {
            args.doUninstall = true;
        } else if (EqualsNoCase(a, L"/silent") || EqualsNoCase(a, L"-silent") || EqualsNoCase(a, L"--silent")) {
            args.silent = true;
        } else if (EqualsNoCase(a, L"/clearcache") || EqualsNoCase(a, L"-clearcache") || EqualsNoCase(a, L"--clearcache")) {
            args.clearCache = true;
        } else if (EqualsNoCase(a, L"/tiffthumb") || EqualsNoCase(a, L"-tiffthumb") || EqualsNoCase(a, L"--tiffthumb")) {
            args.tiffThumb = true;
        } else if (EqualsNoCase(a, L"/status") || EqualsNoCase(a, L"-status") || EqualsNoCase(a, L"--status")) {
            args.showStatus = true;
        } else if (EqualsNoCase(a, L"/help") || EqualsNoCase(a, L"-help") || EqualsNoCase(a, L"--help") || a == L"/?") {
            args.showHelp = true;
        } else if (_wcsnicmp(a.c_str(), L"/dir=", 5) == 0) {
            args.customDir = TrimQuotes(a.substr(5));
        } else if (_wcsnicmp(a.c_str(), L"--dir=", 6) == 0) {
            args.customDir = TrimQuotes(a.substr(6));
        } else if ((EqualsNoCase(a, L"/preview") || EqualsNoCase(a, L"-preview") || EqualsNoCase(a, L"--preview")) && i + 1 < argc) {
            args.previewFile = TrimQuotes(argv[++i]);
        } else if (a.size() > 2 && a[0] != L'/' && a[0] != L'-') {
            DWORD attr = GetFileAttributesW(a.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                args.previewFile = a;
            }
        }
    }
    LocalFree(argv);
    return args;
}

void TerminatePrevhostProcesses() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"prevhost.exe") == 0) {
                HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hp) {
                    TerminateProcess(hp, 0);
                    CloseHandle(hp);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

bool EnsureDirectoryRecursive(const std::wstring& dir) {
    if (dir.empty()) return false;
    int res = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return (res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS || res == ERROR_FILE_EXISTS);
}

void ClearExplorerThumbnailCache() {
    wchar_t localAppData[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData))) {
        std::wstring explorerDir = std::wstring(localAppData) + L"\\Microsoft\\Windows\\Explorer";
        std::wstring pattern = explorerDir + L"\\thumbcache_*.db";
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                std::wstring full = explorerDir + L"\\" + fd.cFileName;
                DeleteFileW(full.c_str());
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

void RestartExplorerAndClearCache() {
    TerminatePrevhostProcesses();

    // Stop explorer.exe so locked thumbcache_*.db files can actually be deleted
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
                    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (hp) {
                        TerminateProcess(hp, 0);
                        CloseHandle(hp);
                    }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    Sleep(450);
    ClearExplorerThumbnailCache();

    // Relaunch Windows Explorer
    wchar_t winDir[MAX_PATH] = {};
    GetWindowsDirectoryW(winDir, MAX_PATH);
    std::wstring explorerExe = std::wstring(winDir) + L"\\explorer.exe";
    ShellExecuteW(nullptr, L"open", explorerExe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

bool ExtractEmbeddedDll(const std::wstring& destPath, bool& scheduledOldCleanup, std::wstring& errOut) {
    scheduledOldCleanup = false;
    HRSRC hRes = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_HANDLER_DLL), RT_RCDATA);
    if (!hRes) { errOut = L"Embedded handler DLL resource is missing."; return false; }
    HGLOBAL hMem = LoadResource(nullptr, hRes);
    if (!hMem) { errOut = L"Failed to load embedded handler DLL resource."; return false; }
    DWORD sz = SizeofResource(nullptr, hRes);
    const void* data = LockResource(hMem);
    if (!data || sz == 0) { errOut = L"Embedded handler DLL resource is empty."; return false; }

    TerminatePrevhostProcesses();

    if (GetFileAttributesW(destPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (!DeleteFileW(destPath.c_str())) {
            wchar_t oldPath[MAX_PATH] = {};
            swprintf_s(oldPath, L"%s.old.%lu", destPath.c_str(), GetTickCount());
            if (MoveFileExW(destPath.c_str(), oldPath, MOVEFILE_REPLACE_EXISTING)) {
                MoveFileExW(oldPath, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
                scheduledOldCleanup = true;
            }
        }
    }

    HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        errOut = L"Could not write " + destPath + L" (Error code " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(hFile, data, sz, &written, nullptr);
    CloseHandle(hFile);
    if (!ok || written != sz) {
        errOut = L"Failed while writing " + destPath;
        return false;
    }
    return true;
}

bool WriteUninstallRegistry(const std::wstring& installDir, const std::wstring& exePath, DWORD estimatedSizeKB) {
    std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + BPEEK_UNINSTALL_KEY_WSTR;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    auto setStr = [&](const wchar_t* name, const std::wstring& val) {
        RegSetValueExW(hKey, name, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(val.c_str()),
                       static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };
    auto setDw = [&](const wchar_t* name, DWORD val) {
        RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
    };

    setStr(L"DisplayName", BPEEK_DISPLAY_NAME_WSTR);
    setStr(L"DisplayVersion", BPEEK_VERSION_WSTR);
    setStr(L"Publisher", BPEEK_COMPANY_WSTR);
    setStr(L"Comments", L"Native Windows Explorer thumbnails & full-window Preview Pane for .psd, .psb, and .tif/.tiff files.");
    setStr(L"InstallLocation", installDir);
    setStr(L"DisplayIcon", exePath);
    setStr(L"UninstallString", L"\"" + exePath + L"\" /uninstall");
    setStr(L"QuietUninstallString", L"\"" + exePath + L"\" /uninstall /silent");
    setDw(L"NoModify", 1);
    setDw(L"NoRepair", 0);
    setDw(L"EstimatedSize", estimatedSizeKB);

    RegCloseKey(hKey);
    return true;
}

bool PerformInstall(const std::wstring& targetDir, const RegistrationOptions& regOpts, bool clearCache, std::wstring& msgOut) {
    if (targetDir.size() < 3 || targetDir[1] != L':') {
        msgOut = L"Invalid folder path (e.g. C:\\Program Files\\PSDThumbnailProvider).";
        return false;
    }
    if (!EnsureDirectoryRecursive(targetDir)) {
        msgOut = L"Failed to create " + targetDir;
        return false;
    }

    std::wstring cleanDir = targetDir;
    while (cleanDir.size() > 3 && (cleanDir.back() == L'\\' || cleanDir.back() == L'/')) cleanDir.pop_back();

    std::wstring dllPath = cleanDir + L"\\" + BPEEK_DLL_NAME_WSTR;
    std::wstring exeDest = cleanDir + L"\\" + BPEEK_EXE_NAME_WSTR;
    std::wstring selfPath = GetSelfExePath();

    bool scheduledCleanup = false;
    if (!ExtractEmbeddedDll(dllPath, scheduledCleanup, msgOut)) {
        return false;
    }

    if (_wcsicmp(selfPath.c_str(), exeDest.c_str()) != 0) {
        CopyFileW(selfPath.c_str(), exeDest.c_str(), FALSE);
    }

    HRESULT hr = RegisterComHandlers(dllPath, regOpts);
    if (FAILED(hr)) {
        wchar_t buf[128];
        swprintf_s(buf, L"Failed to register COM handlers (HRESULT 0x%08X).", static_cast<unsigned>(hr));
        msgOut = buf;
        return false;
    }

    WriteUninstallRegistry(cleanDir, exeDest, 1400);

    if (clearCache) ClearExplorerThumbnailCache();
    else SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    msgOut = L"BPEEK v" BPEEK_VERSION_WSTR L" INSTALLED TO " + cleanDir;
    if (scheduledCleanup) msgOut += L" (OLD DLL SCHEDULED FOR REBOOT CLEANUP)";
    return true;
}

bool PerformUninstall(bool clearCache, std::wstring& msgOut) {
    InstallationStatus st = QueryInstallationStatus();
    TerminatePrevhostProcesses();
    UnregisterComHandlers();

    std::wstring uninstKey = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + BPEEK_UNINSTALL_KEY_WSTR;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, uninstKey.c_str());

    bool lockedDll = false;
    std::wstring dir = st.installLocation.empty() ? BPEEK_DEFAULT_DIR_WSTR : st.installLocation;
    std::wstring dllPath = dir + L"\\" + BPEEK_DLL_NAME_WSTR;
    std::wstring exePath = dir + L"\\" + BPEEK_EXE_NAME_WSTR;

    if (GetFileAttributesW(dllPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (!DeleteFileW(dllPath.c_str())) {
            wchar_t delPath[MAX_PATH] = {};
            swprintf_s(delPath, L"%s.del.%lu", dllPath.c_str(), GetTickCount());
            if (MoveFileExW(dllPath.c_str(), delPath, MOVEFILE_REPLACE_EXISTING)) {
                MoveFileExW(delPath, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            } else {
                MoveFileExW(dllPath.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            }
            lockedDll = true;
        }
    }

    std::wstring selfPath = GetSelfExePath();
    if (_wcsicmp(selfPath.c_str(), exePath.c_str()) == 0) {
        std::wstring cmd = L"/c ping 127.0.0.1 -n 2 >nul & del /f /q \"" + exePath + L"\" & rmdir \"" + dir + L"\"";
        ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
    } else {
        DeleteFileW(exePath.c_str());
        RemoveDirectoryW(dir.c_str());
    }

    if (clearCache) ClearExplorerThumbnailCache();

    msgOut = lockedDll
        ? L"UNREGISTERED CLEANLY. LOCKED DLL SCHEDULED FOR REBOOT DELETE."
        : L"UNINSTALLED CLEANLY. ALL FILES AND REGISTRY KEYS REMOVED.";
    return true;
}

bool ElevateAndRun(const std::wstring& params, DWORD& exitCodeOut) {
    std::wstring self = GetSelfExePath();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = self.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        exitCodeOut = GetLastError();
        return false;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &exitCodeOut);
        CloseHandle(sei.hProcess);
    }
    return true;
}

int RunStandalonePreview(const std::wstring& filePath, HINSTANCE hInst) {
    std::wstring title = L"BPEEK v" BPEEK_VERSION_WSTR L" // QUICK VIEWER — " + filePath;
    PreviewWindow viewer;
    if (!viewer.CreateStandalone(title, hInst)) return 1;

    auto loadPage = [&](uint32_t pageIdx) {
        viewer.SetLoading(L"DECODING " + filePath + L"...");
        DecodeOptions opts;
        opts.maxDimension = 4096;
        opts.pageIndex = pageIdx;
        DecodedImage img;
        if (DecodeImageFromFile(filePath, img, opts) && img.valid()) {
            viewer.SetImage(std::move(img));
        } else {
            viewer.SetError(L"DECODE FAILED: " + filePath);
        }
    };

    viewer.SetPageChangeCallback(loadPage);
    loadPage(0);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

std::wstring BrowseForFolder(HWND owner, const std::wstring& initial) {
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = L"Choose BPeek Installation Folder";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return initial;
    wchar_t path[MAX_PATH] = {};
    if (SHGetPathFromIDListW(pidl, path)) {
        CoTaskMemFree(pidl);
        return path;
    }
    CoTaskMemFree(pidl);
    return initial;
}

// === INDUSTRIAL HARDWARE UI STATE ===
enum HitId {
    HIT_NONE = 0,
    HIT_MINIMIZE,
    HIT_CLOSE,
    HIT_TAB_TELEMETRY,
    HIT_TAB_LOG,
    HIT_BROWSE_DIR,
    HIT_SW_PSD,
    HIT_SW_TIFF_PREV,
    HIT_SW_TIFF_THUMB,
    HIT_SW_AI,
    HIT_SW_EPS,
    HIT_SW_SVG,
    HIT_SW_INDD,
    HIT_SW_CLEARCACHE,
    HIT_BTN_REFRESH,
    HIT_BTN_UNINSTALL,
    HIT_BTN_RELOAD_EX,
    HIT_BTN_INSTALL,
    HIT_LOGO,
    HIT_LINK_GITHUB,
    HIT_LINK_EMAIL
};

struct SwitchItem {
    HitId id;
    RECT rc;
    std::wstring title;
    std::wstring subtitle;
    bool checked;
};

struct TactileBtnItem {
    HitId id;
    RECT rc;
    std::wstring label;
    bool isAccent;
    bool enabled;
    float cornerRadius;
    float fontSize;
};

struct HardwareGuiState {
    HWND hwnd = nullptr;
    HINSTANCE hInst = nullptr;
    static constexpr int W = 860;
    static constexpr int H = 580;

    bool isAdmin = false;
    bool logViewActive = false;
    int hoveredId = HIT_NONE;
    int pressedId = HIT_NONE;
    int marqueeOffset = 0;
    bool marqueePaused = false;
    float mouseX = 420.0f;
    float mouseDir = 1.0f;
    float mousePhase = 0.0f;
    int statusStep = 1; // 1=Ready, 2=Active, 3=Done

    std::wstring installDir = BPEEK_DEFAULT_DIR_WSTR;
    std::wstring stepReadout = L"STEP 01/03 // READY";
    InstallationStatus status;
    std::vector<std::wstring> logLines;

    RECT rcMin{W - 74, 14, W - 46, 38};
    RECT rcClose{W - 40, 14, W - 12, 38};
    RECT rcOled{20, 64, 396, 534};
    RECT rcTabTel{190, 76, 286, 98};
    RECT rcTabLog{334, 76, 382, 98};
    RECT rcDirBox{34, 124, 314, 150};
    RECT rcBrowse{318, 124, 382, 150};
    RECT rcLogo{20, 546, 152, 564};
    RECT rcMarquee{158, 545, 396, 567};
    RECT rcMouseTrack{414, 34, W - 4, 72};
    RECT rcLinkGithub{622, 546, 668, 566};
    RECT rcLinkEmail{682, 546, 836, 566};
    Gdiplus::Bitmap* logoBmp = nullptr;
    Gdiplus::Bitmap* bpeekLogoBmp = nullptr;

    static Gdiplus::Bitmap* LoadPngResource(int resId) {
        HRSRC hRes = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), RT_RCDATA);
        if (!hRes) return nullptr;
        HGLOBAL hMem = LoadResource(nullptr, hRes);
        if (!hMem) return nullptr;
        DWORD sz = SizeofResource(nullptr, hRes);
        const void* data = LockResource(hMem);
        if (!data || sz == 0) return nullptr;

        HGLOBAL hBuf = GlobalAlloc(GMEM_MOVEABLE, sz);
        if (!hBuf) return nullptr;
        void* dst = GlobalLock(hBuf);
        Gdiplus::Bitmap* result = nullptr;
        if (dst) {
            std::memcpy(dst, data, sz);
            GlobalUnlock(hBuf);
            IStream* strm = nullptr;
            if (SUCCEEDED(CreateStreamOnHGlobal(hBuf, TRUE, &strm)) && strm) {
                Gdiplus::Bitmap* tmp = Gdiplus::Bitmap::FromStream(strm);
                if (tmp && tmp->GetLastStatus() == Gdiplus::Ok) {
                    result = tmp->Clone(0, 0, tmp->GetWidth(), tmp->GetHeight(), PixelFormat32bppARGB);
                }
                delete tmp;
                strm->Release();
                return result;
            }
        }
        GlobalFree(hBuf);
        return nullptr;
    }

    void LoadEmbeddedLogo() {
        logoBmp = LoadPngResource(IDR_LOGO_PNG);
        bpeekLogoBmp = LoadPngResource(IDR_BPEEK_LOGO);
    }

    void FreeLogo() {
        delete logoBmp;
        logoBmp = nullptr;
        delete bpeekLogoBmp;
        bpeekLogoBmp = nullptr;
    }

    void DrawAnimatedMouse(Graphics& g, float x, float groundY, float dir, float phase) {
        // Coordinates authored in 100x40 logical space (facing right), scaled to ~66x26 px
        const float scale = 0.66f;
        const float drawW = 100.0f * scale;
        const float drawH = 40.0f * scale;

        const float strideLift = 2.1f * (0.5f - 0.5f * std::cos(phase));
        const float bodyPitch  = 3.4f * std::sin(phase);

        Color mouseCol(255, 88, 89, 87);         // Exact BombooGalway / BPeek logo #585957
        Color mouseFarCol(255, 70, 71, 69);      // Slightly darker for far-side legs (depth!)
        Color cutoutCol = HwTheme::Chassis();    // Chassis-colored cutouts matching silhouette

        SolidBrush brMouse(mouseCol);
        SolidBrush brFar(mouseFarCol);
        SolidBrush brCut(cutoutCol);

        GraphicsState ms = g.Save();
        g.TranslateTransform(x + drawW * 0.5f, groundY - drawH + 1.0f - strideLift * scale);
        if (dir < 0.0f) g.ScaleTransform(-1.0f, 1.0f);
        g.ScaleTransform(scale, scale);
        g.TranslateTransform(-50.0f, 0.0f);

        // 1. Whipping sinusoidal tail (tapered filled Bezier ribbon)
        {
            float w1 = 4.6f * std::sin(phase - 1.1f);
            float w2 = 6.8f * std::sin(phase - 2.3f);
            float baseY = 30.5f - 0.8f * std::sin(phase);
            GraphicsPath tail;
            tail.AddBezier(30.0f, baseY - 1.8f,
                           21.0f, baseY + 1.0f + w1 * 0.55f,
                           11.0f, baseY + 2.8f + w1,
                           1.5f,  baseY + 2.0f + w2);
            tail.AddBezier(1.5f,  baseY + 2.0f + w2,
                           11.5f, baseY + 4.4f + w1,
                           21.5f, baseY + 3.2f + w1 * 0.55f,
                           31.0f, baseY + 1.4f);
            tail.CloseFigure();
            g.FillPath(&brMouse, &tail);
        }

        // Helper to draw an articulated running leg (hip -> knee -> foot)
        auto drawLeg = [&](float hipX, float hipY, float swingX, float liftY, float footLen, bool isHind, const SolidBrush& br) {
            float fx = hipX + swingX;
            float fy = 38.5f - liftY;
            float kneeX = isHind ? ((hipX + fx) * 0.5f + 3.8f) : ((hipX + fx) * 0.5f - 2.5f);
            float kneeY = (hipY + fy) * 0.5f - (isHind ? 1.5f : 0.8f);

            Pen legPen(Color(255, 88, 89, 87), isHind ? 4.4f : 3.4f);
            if (&br == &brFar) legPen.SetColor(mouseFarCol);
            legPen.SetStartCap(LineCapRound);
            legPen.SetEndCap(LineCapRound);
            legPen.SetLineJoin(LineJoinRound);

            PointF pts[3] = { PointF(hipX, hipY), PointF(kneeX, kneeY), PointF(fx, fy) };
            g.DrawLines(&legPen, pts, 3);

            // Sleek paw pad
            Pen pawPen(Color(255, 88, 89, 87), 2.8f);
            if (&br == &brFar) pawPen.SetColor(mouseFarCol);
            pawPen.SetStartCap(LineCapRound);
            pawPen.SetEndCap(LineCapRound);
            g.DrawLine(&pawPen, fx - 1.0f, fy, fx + footLen, fy);
        };

        // 2. Far-side legs (behind body for realistic depth)
        {
            float hpFar = phase + 0.85f;
            float hSwing = -8.0f * std::cos(hpFar);
            float hLift  = std::max(0.0f, 5.5f * std::sin(hpFar));
            drawLeg(42.0f, 30.0f, hSwing, hLift, 5.5f, true, brFar);

            float fpFar = phase + 3.45f;
            float fSwing = 7.5f * std::cos(fpFar);
            float fLift  = std::max(0.0f, 5.0f * std::sin(fpFar));
            drawLeg(74.0f, 30.0f, fSwing, fLift, 4.5f, false, brFar);
        }

        // 3. Sleek arched body + head + ear (with subtle gallop pitch around center)
        {
            GraphicsState bs = g.Save();
            g.TranslateTransform(58.0f, 22.0f);
            g.RotateTransform(bodyPitch);
            g.TranslateTransform(-58.0f, -22.0f);

            // Main body & head silhouette
            GraphicsPath body;
            body.AddBezier(29.0f, 31.0f, 27.0f, 11.0f, 44.0f, 4.5f, 56.0f, 6.5f);   // Arched back
            body.AddBezier(56.0f, 6.5f, 65.0f, 8.0f, 74.0f, 10.5f, 84.0f, 12.0f);   // Neck to brow
            body.AddBezier(84.0f, 12.0f, 92.0f, 14.0f, 97.5f, 19.0f, 98.5f, 22.5f); // Snout tip
            body.AddBezier(98.5f, 22.5f, 97.0f, 26.5f, 89.0f, 29.0f, 80.0f, 30.0f); // Jawline
            body.AddBezier(80.0f, 30.0f, 68.0f, 32.5f, 44.0f, 35.0f, 29.0f, 31.0f); // Belly
            body.CloseFigure();
            g.FillPath(&brMouse, &body);

            // Back ear outer rim (matching uploaded silhouette)
            g.FillEllipse(&brMouse, 71.0f, 1.0f, 13.5f, 14.5f);
            // Cutout gap between back ear and front ear
            g.FillEllipse(&brCut, 68.0f, 2.2f, 14.5f, 15.0f);
            // Front ear (slightly twitching with stride)
            float earBob = 0.6f * std::sin(phase);
            g.FillEllipse(&brMouse, 68.5f, 3.0f + earBob, 13.5f, 13.5f);

            // Signature curved back highlight cutout
            Pen backCut(cutoutCol, 2.2f);
            backCut.SetStartCap(LineCapRound);
            backCut.SetEndCap(LineCapRound);
            g.DrawBezier(&backCut, 34.5f, 23.0f, 37.5f, 13.0f, 47.0f, 9.5f, 58.0f, 11.5f);

            // Eye cutout
            g.FillEllipse(&brCut, 86.0f, 17.5f, 3.2f, 3.2f);

            g.Restore(bs);
        }

        // 4. Near-side legs (in foreground with crisp hip cutout)
        {
            float hSwing = -8.5f * std::cos(phase);
            float hLift  = std::max(0.0f, 6.0f * std::sin(phase));
            drawLeg(45.0f, 30.0f, hSwing, hLift, 6.0f, true, brMouse);

            // Subtle thigh separator cutout on near hind leg
            Pen hipCut(cutoutCol, 1.5f);
            g.DrawArc(&hipCut, 44.0f, 23.5f, 11.0f, 13.0f, -35.0f, 75.0f);

            float fpNear = phase + 2.65f;
            float fSwing = 8.0f * std::cos(fpNear);
            float fLift  = std::max(0.0f, 5.5f * std::sin(fpNear));
            drawLeg(76.0f, 30.0f, fSwing, fLift, 5.0f, false, brMouse);
        }

        g.Restore(ms);
    }

    std::vector<SwitchItem> switches;
    std::vector<TactileBtnItem> buttons;

    void InitControls() {
        isAdmin = IsProcessElevated();

        switches = {
            {HIT_SW_PSD,        {436, 108, 832, 144}, L"PSD + PSB HANDLER",      L"Photoshop .psd & 64-bit .psb thumb + pane", true},
            {HIT_SW_TIFF_PREV,  {436, 148, 832, 184}, L"TIFF / BIGTIFF PREVIEW", L"Multi-page .tif/.tiff interactive pane",    true},
            {HIT_SW_TIFF_THUMB, {436, 188, 832, 224}, L"TIFF THUMB OVERRIDE",    L"CMYK / 16-bit / BigTIFF Explorer tiles",    false},
            {HIT_SW_AI,         {436, 228, 832, 264}, L"ILLUSTRATOR (.AI)",      L"Adobe Illustrator .ai thumb + preview",     true},
            {HIT_SW_EPS,        {436, 268, 832, 304}, L"EPS VECTOR (.EPS)",      L"DOS TIFF, EPSI & XMP .eps thumb + pane",    true},
            {HIT_SW_SVG,        {436, 308, 832, 344}, L"SVG VECTOR (.SVG)",      L"Native anti-aliased .svg thumb + pane",     true},
            {HIT_SW_INDD,       {436, 348, 832, 384}, L"INDESIGN (.INDD)",       L"Multi-page .indd thumb + preview pane",     true},
            {HIT_SW_CLEARCACHE, {436, 388, 832, 424}, L"FLUSH THUMB CACHE",      L"Clear thumbcache_*.db & notify Shell",      true}
        };

        buttons = {
            {HIT_BTN_REFRESH,   {436, 444, 484, 492}, L"\u21BB",    false, true,  24.0f, 13.0f},
            {HIT_BTN_UNINSTALL, {496, 444, 596, 492}, L"REMOVE",    false, false, 14.0f,  9.0f},
            {HIT_BTN_RELOAD_EX, {602, 444, 706, 492}, L"RELOAD EX", false, true,  14.0f,  8.5f},
            {HIT_BTN_INSTALL,   {716, 444, 832, 492}, L"INSTALL",   true,  true,  24.0f,  9.5f}
        };
    }

    void AppendLog(const std::wstring& msg) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t buf[64];
        swprintf_s(buf, L"[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
        logLines.push_back(std::wstring(buf) + msg);
        if (logLines.size() > 60) logLines.erase(logLines.begin());
    }

    int ArmedCount() const {
        int c = 0;
        for (const auto& s : switches) if (s.checked) c++;
        return c;
    }

    void RefreshStatus() {
        status = QueryInstallationStatus();
        if (!status.installLocation.empty()) {
            installDir = status.installLocation;
        }
        for (auto& b : buttons) {
            if (b.id == HIT_BTN_UNINSTALL) b.enabled = status.isInstalled;
            if (b.id == HIT_BTN_INSTALL) b.label = status.isInstalled ? L"UPDATE" : L"INSTALL";
        }
        if (status.isInstalled) {
            stepReadout = L"UNIT LIVE // v" + (status.version.empty() ? std::wstring(BPEEK_VERSION_WSTR) : status.version);
            statusStep = 3;
        } else {
            stepReadout = L"STEP 01/03 // READY";
            statusStep = 1;
        }
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    int HitTest(int x, int y) const {
        POINT pt{x, y};
        if (PtInRect(&rcMin, pt)) return HIT_MINIMIZE;
        if (PtInRect(&rcClose, pt)) return HIT_CLOSE;
        if (PtInRect(&rcTabTel, pt)) return HIT_TAB_TELEMETRY;
        if (PtInRect(&rcTabLog, pt)) return HIT_TAB_LOG;
        if (PtInRect(&rcBrowse, pt)) return HIT_BROWSE_DIR;
        if (PtInRect(&rcLogo, pt)) return HIT_LOGO;
        if (PtInRect(&rcLinkGithub, pt)) return HIT_LINK_GITHUB;
        if (PtInRect(&rcLinkEmail, pt)) return HIT_LINK_EMAIL;
        for (const auto& s : switches) {
            if (PtInRect(&s.rc, pt)) return s.id;
        }
        for (const auto& b : buttons) {
            if (PtInRect(&b.rc, pt)) return b.id;
        }
        return HIT_NONE;
    }

    void DrawTactileButton(Graphics& g, const TactileBtnItem& b, const std::wstring& dispFont) {
        bool hov = (hoveredId == b.id && b.enabled);
        bool prs = (pressedId == b.id && b.enabled);

        RectF well(static_cast<REAL>(b.rc.left + 1), static_cast<REAL>(b.rc.top + 1),
                   static_cast<REAL>(b.rc.right - b.rc.left - 3), static_cast<REAL>(b.rc.bottom - b.rc.top - 3));
        float r = std::min(b.cornerRadius, (well.Height - 2.0f) * 0.5f);

        // 1. Recessed machined well
        GraphicsPath wellPath;
        HwTheme::AddRoundRect(wellPath, well, r);
        LinearGradientBrush wellGrad(PointF(well.X, well.Y), PointF(well.X + well.Width, well.Y + well.Height),
                                     Color(255, 18, 19, 17), Color(255, 30, 31, 28));
        g.FillPath(&wellGrad, &wellPath);
        Pen rimCatch(Color(55, 255, 255, 255), 1.0f);
        g.DrawPath(&rimCatch, &wellPath);
        Pen innerShadow(Color(200, 10, 11, 10), 1.5f);
        g.DrawPath(&innerShadow, &wellPath);

        // 2. Keycap geometry
        float inset = 4.0f;
        float off = prs ? 1.0f : 0.0f;
        RectF face(well.X + inset + off, well.Y + inset + off,
                   well.Width - inset * 2.0f - 1.0f, well.Height - inset * 2.0f - 1.0f);
        float fr = std::max(4.0f, r - inset);

        // 3. Cast shadow beneath keycap
        if (b.enabled && !prs) {
            RectF sh(face.X + 2.0f, face.Y + 3.0f, face.Width, face.Height);
            GraphicsPath shPath;
            HwTheme::AddRoundRect(shPath, sh, fr);
            SolidBrush shBr(Color(170, 8, 9, 8));
            g.FillPath(&shBr, &shPath);
        }

        // 4. Matte domed keycap gradient
        Color topCol, botCol, fg;
        if (!b.enabled) {
            topCol = Color(255, 44, 45, 42);
            botCol = Color(255, 34, 35, 32);
            fg = HwTheme::TextEngraved();
        } else if (b.isAccent) {
            topCol = hov ? Color(255, 245, 112, 48) : Color(255, 234, 96, 32);
            botCol = hov ? Color(255, 198, 72, 20)  : Color(255, 180, 62, 16);
            fg = Color(255, 248, 246, 240);
        } else {
            topCol = hov ? Color(255, 78, 80, 75) : Color(255, 68, 70, 65);
            botCol = hov ? Color(255, 52, 54, 50) : Color(255, 45, 46, 43);
            fg = HwTheme::TextPrimary();
        }

        GraphicsPath facePath;
        HwTheme::AddRoundRect(facePath, face, fr);
        LinearGradientBrush capBrush(PointF(face.X, face.Y), PointF(face.X + face.Width, face.Y + face.Height), topCol, botCol);
        g.FillPath(&capBrush, &facePath);

        // 5. Crisp top-left specular rim highlight
        if (b.enabled) {
            BYTE alpha = prs ? 45 : (b.isAccent ? 120 : 95);
            LinearGradientBrush rimBr(PointF(face.X, face.Y), PointF(face.X + face.Width, face.Y + face.Height),
                                      Color(alpha, 255, 255, 255), Color(0, 255, 255, 255));
            Pen hiPen(&rimBr, 1.3f);
            RectF innerRim(face.X + 1.0f, face.Y + 1.0f, face.Width - 2.0f, face.Height - 2.0f);
            GraphicsPath innerPath;
            HwTheme::AddRoundRect(innerPath, innerRim, std::max(3.0f, fr - 1.0f));
            g.DrawPath(&hiPen, &innerPath);
        }

        // 6. Outer dark bevel
        Pen bevelPen(Color(220, 14, 15, 13), 1.2f);
        g.DrawPath(&bevelPen, &facePath);

        // Label
        FontFamily fam(dispFont.c_str());
        Font font(&fam, b.fontSize, FontStyleBold, UnitPoint);
        StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);
        fmt.SetLineAlignment(StringAlignmentCenter);
        SolidBrush fgBr(fg);
        g.DrawString(b.label.c_str(), -1, &font, face, &fmt, &fgBr);
    }

    void DrawSwitchRow(Graphics& g, const SwitchItem& s, const std::wstring& dispFont) {
        bool hov = (hoveredId == s.id);
        RectF outer(static_cast<REAL>(s.rc.left), static_cast<REAL>(s.rc.top),
                    static_cast<REAL>(s.rc.right - s.rc.left - 1), static_cast<REAL>(s.rc.bottom - s.rc.top - 1));
        GraphicsPath p;
        HwTheme::AddRoundRect(p, outer, 10.0f);
        SolidBrush slotBr(hov ? Color(255, 39, 40, 37) : HwTheme::ChassisDark());
        Pen slotPen(HwTheme::Seam(), 1.0f);
        g.FillPath(&slotBr, &p);
        g.DrawPath(&slotPen, &p);

        // Left hardware LED dot
        SolidBrush ledBr(s.checked ? HwTheme::Orange() : Color(255, 58, 60, 56));
        g.FillEllipse(&ledBr, outer.X + 12.0f, outer.Y + (outer.Height - 8.0f) * 0.5f, 8.0f, 8.0f);

        // Right hardware rocker pill
        float swW = 38.0f, swH = 20.0f;
        float swX = outer.X + outer.Width - swW - 12.0f;
        float swY = outer.Y + (outer.Height - swH) * 0.5f;
        RectF swRect(swX, swY, swW, swH);
        GraphicsPath sp;
        HwTheme::AddRoundRect(sp, swRect, 10.0f);
        SolidBrush sb(Color(255, 18, 19, 17));
        Pen sRim(Color(40, 255, 255, 255), 1.0f);
        g.FillPath(&sb, &sp);
        g.DrawPath(&sRim, &sp);

        float knobW = 16.0f, knobH = 14.0f;
        float kx = s.checked ? (swX + swW - knobW - 3.0f) : (swX + 3.0f);
        float ky = swY + 3.0f;
        GraphicsPath kSh;
        HwTheme::AddRoundRect(kSh, RectF(kx + 1.0f, ky + 1.0f, knobW, knobH), 7.0f);
        SolidBrush kShB(Color(160, 8, 9, 8));
        g.FillPath(&kShB, &kSh);

        Color kTop = s.checked ? Color(255, 236, 98, 34) : Color(255, 72, 74, 69);
        Color kBot = s.checked ? Color(255, 182, 64, 16) : Color(255, 48, 50, 46);
        GraphicsPath kp;
        HwTheme::AddRoundRect(kp, RectF(kx, ky, knobW, knobH), 7.0f);
        LinearGradientBrush kb(PointF(kx, ky), PointF(kx + knobW, ky + knobH), kTop, kBot);
        Pen kHi(Color(95, 255, 255, 255), 1.0f);
        g.FillPath(&kb, &kp);
        g.DrawPath(&kHi, &kp);

        // Text
        FontFamily dfam(dispFont.c_str());
        Font titleFont(&dfam, 8.5f, FontStyleBold, UnitPoint);
        FontFamily mfam(L"Consolas");
        Font subFont(&mfam, 7.5f, FontStyleRegular, UnitPoint);
        StringFormat sf;
        sf.SetAlignment(StringAlignmentNear);
        sf.SetLineAlignment(StringAlignmentCenter);
        sf.SetTrimming(StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(StringFormatFlagsNoWrap);

        SolidBrush tBr(s.checked ? HwTheme::TextPrimary() : HwTheme::TextMuted());
        SolidBrush subBr(HwTheme::TextMuted());
        RectF tRc(outer.X + 28.0f, outer.Y + 2.0f, swX - outer.X - 36.0f, 16.0f);
        RectF subRc(outer.X + 28.0f, outer.Y + 18.0f, swX - outer.X - 36.0f, 15.0f);
        g.DrawString(s.title.c_str(), -1, &titleFont, tRc, &sf, &tBr);
        g.DrawString(s.subtitle.c_str(), -1, &subFont, subRc, &sf, &subBr);
    }

    void Paint(HDC hdc) {
        HDC memDC = CreateCompatibleDC(hdc);
        HBITMAP memBmp = CreateCompatibleBitmap(hdc, W, H);
        HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

        Graphics g(memDC);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        const std::wstring dispFont = HwTheme::ResolveDisplayFont();
        FontFamily dfam(dispFont.c_str());
        FontFamily mfam(L"Consolas");

        // 1. Matte olive-charcoal chassis fill
        g.Clear(HwTheme::Chassis());

        // Outer chamfered hardware border & subtle top highlight
        Pen borderPen(HwTheme::Seam(), 2.0f);
        g.DrawRectangle(&borderPen, 1.0f, 1.0f, static_cast<REAL>(W - 3), static_cast<REAL>(H - 3));
        Pen hiPen(HwTheme::ChassisHighlight(), 1.0f);
        g.DrawLine(&hiPen, 2.0f, 2.0f, static_cast<REAL>(W - 3), 2.0f);

        // Vertical engraved seam separating OLED bay (left) and Control Deck (right)
        const float seamX = 412.0f;
        Pen seamPen(HwTheme::Seam(), 2.0f);
        g.DrawLine(&seamPen, seamX, 0.0f, seamX, static_cast<REAL>(H));
        g.DrawLine(&hiPen, seamX + 2.0f, 0.0f, seamX + 2.0f, static_cast<REAL>(H));

        // Top-left power LED + BPeek Logo + engraved unit version label
        SolidBrush ledGlow(status.isInstalled ? HwTheme::Green() : HwTheme::TextPrimary());
        g.FillEllipse(&ledGlow, 20.0f, 29.0f, 8.0f, 8.0f);
        if (bpeekLogoBmp && bpeekLogoBmp->GetWidth() > 0 && bpeekLogoBmp->GetHeight() > 0) {
            // Match BombooGalway logo exact engraved color RGB(88, 89, 87) (#585957)
            float targetH = 34.0f;
            float targetW = targetH * (static_cast<float>(bpeekLogoBmp->GetWidth()) / static_cast<float>(bpeekLogoBmp->GetHeight()));
            ColorMatrix cm = {{
                {0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
                {0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
                {0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
                {0.0f, 0.0f, 0.0f, 1.0f, 0.0f},
                {88.0f / 255.0f, 89.0f / 255.0f, 87.0f / 255.0f, 0.0f, 1.0f}
            }};
            ImageAttributes ia;
            ia.SetColorMatrix(&cm, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.DrawImage(bpeekLogoBmp, RectF(36.0f, 16.0f, targetW, targetH),
                        0.0f, 0.0f,
                        static_cast<REAL>(bpeekLogoBmp->GetWidth()),
                        static_cast<REAL>(bpeekLogoBmp->GetHeight()),
                        UnitPixel, &ia);

            Font fVer(&dfam, 7.5f, FontStyleBold, UnitPoint);
            SolidBrush brEng(HwTheme::TextEngraved());
            g.DrawString(L"v" BPEEK_VERSION_WSTR L" // UNIT", -1, &fVer, PointF(36.0f + targetW + 10.0f, 29.0f), &brEng);
        } else {
            Font fModel(&dfam, 8.0f, FontStyleBold, UnitPoint);
            SolidBrush brEng(HwTheme::TextEngraved());
            g.DrawString(L"BPEEK-v2.0 // PREVIEW & THUMB UNIT", -1, &fModel, PointF(34.0f, 24.0f), &brEng);
        }

        // Top-right articulated running mouse (animated legs + whipping tail, exact #585957 logo color)
        DrawAnimatedMouse(g, mouseX, 71.0f, mouseDir, mousePhase);
        Pen hSeam(HwTheme::Seam(), 1.0f);
        g.DrawLine(&hSeam, seamX + 2.0f, 72.0f, static_cast<REAL>(W - 2), 72.0f);

        // Window controls (— and ✕)
        {
            Font fWin(&dfam, 10.0f, FontStyleBold, UnitPoint);
            StringFormat cf;
            cf.SetAlignment(StringAlignmentCenter);
            cf.SetLineAlignment(StringAlignmentCenter);
            SolidBrush bMin(hoveredId == HIT_MINIMIZE ? HwTheme::TextPrimary() : HwTheme::TextMuted());
            SolidBrush bCls(hoveredId == HIT_CLOSE ? HwTheme::OrangeHover() : HwTheme::TextMuted());
            g.DrawString(L"\u2014", -1, &fWin, RectF(static_cast<REAL>(rcMin.left), static_cast<REAL>(rcMin.top), 28.0f, 24.0f), &cf, &bMin);
            g.DrawString(L"\u2715", -1, &fWin, RectF(static_cast<REAL>(rcClose.left), static_cast<REAL>(rcClose.top), 28.0f, 24.0f), &cf, &bCls);
        }

        // Subtle orange rotary wheel accent peeking on right edge
        {
            GraphicsPath wp;
            HwTheme::AddRoundRect(wp, RectF(static_cast<REAL>(W - 7), 290.0f, 12.0f, 96.0f), 5.0f);
            SolidBrush wb(HwTheme::Orange());
            g.FillPath(&wb, &wp);
        }

        // === LEFT BAY: RECESSED OLED DISPLAY (pushed down for clean BPeek logo header) ===
        {
            RectF oledRect(20.0f, 64.0f, 376.0f, 470.0f);
            GraphicsPath oledPath;
            HwTheme::AddRoundRect(oledPath, oledRect, 8.0f);
            SolidBrush oledBg(HwTheme::OledBg());
            g.FillPath(&oledBg, &oledPath);

            g.SetClip(&oledPath);
            Pen gridPen(HwTheme::OledGrid(), 1.0f);
            for (float x = oledRect.X + 24.0f; x < oledRect.X + oledRect.Width; x += 24.0f)
                g.DrawLine(&gridPen, x, oledRect.Y, x, oledRect.Y + oledRect.Height);
            for (float y = oledRect.Y + 24.0f; y < oledRect.Y + oledRect.Height; y += 24.0f)
                g.DrawLine(&gridPen, oledRect.X, y, oledRect.X + oledRect.Width, y);

            // Top bar: ADMIN/USER badge + TELEMETRY / LOG tabs
            SolidBrush badgeBr(isAdmin ? HwTheme::Orange() : Color(255, 68, 70, 65));
            g.FillRectangle(&badgeBr, 34.0f, 76.0f, 66.0f, 22.0f);
            {
                Font fBadge(&dfam, 8.0f, FontStyleBold, UnitPoint);
                StringFormat cf;
                cf.SetAlignment(StringAlignmentCenter);
                cf.SetLineAlignment(StringAlignmentCenter);
                SolidBrush brTxt(HwTheme::TextPrimary());
                g.DrawString(isAdmin ? L"ADMIN" : L"USER", -1, &fBadge, RectF(34.0f, 76.0f, 66.0f, 22.0f), &cf, &brTxt);
            }

            {
                Font fTab(&dfam, 8.5f, FontStyleBold, UnitPoint);
                SolidBrush bTel(!logViewActive ? HwTheme::TextPrimary() : (hoveredId == HIT_TAB_TELEMETRY ? HwTheme::OrangeHover() : HwTheme::TextMuted()));
                SolidBrush bLog(logViewActive ? HwTheme::TextPrimary() : (hoveredId == HIT_TAB_LOG ? HwTheme::OrangeHover() : HwTheme::TextMuted()));
                g.DrawString(L"TELEMETRY", -1, &fTab, PointF(192.0f, 78.0f), &bTel);
                g.DrawString(L"LOG", -1, &fTab, PointF(340.0f, 78.0f), &bLog);
            }

            // Target install directory strip
            {
                Font fCap(&dfam, 7.2f, FontStyleRegular, UnitPoint);
                SolidBrush brMuted(HwTheme::TextMuted());
                g.DrawString(L"INSTALL TARGET DIRECTORY", -1, &fCap, PointF(34.0f, 108.0f), &brMuted);

                SolidBrush panelBr(HwTheme::OledPanel());
                g.FillRectangle(&panelBr, 34.0f, 124.0f, 280.0f, 26.0f);
                Pen pBox(HwTheme::ChassisHighlight(), 1.0f);
                g.DrawRectangle(&pBox, 34.0f, 124.0f, 280.0f, 26.0f);

                Font fPath(&mfam, 8.0f, FontStyleRegular, UnitPoint);
                StringFormat lf;
                lf.SetAlignment(StringAlignmentNear);
                lf.SetLineAlignment(StringAlignmentCenter);
                lf.SetTrimming(StringTrimmingEllipsisPath);
                lf.SetFormatFlags(StringFormatFlagsNoWrap);
                SolidBrush brPri(HwTheme::TextPrimary());
                g.DrawString(installDir.c_str(), -1, &fPath, RectF(40.0f, 124.0f, 268.0f, 26.0f), &lf, &brPri);

                // Inline DIR button
                SolidBrush dirBtnBr(hoveredId == HIT_BROWSE_DIR ? HwTheme::Orange() : Color(255, 36, 38, 35));
                g.FillRectangle(&dirBtnBr, 318.0f, 124.0f, 64.0f, 26.0f);
                g.DrawRectangle(&pBox, 318.0f, 124.0f, 64.0f, 26.0f);
                Font fDir(&dfam, 7.5f, FontStyleBold, UnitPoint);
                StringFormat cf;
                cf.SetAlignment(StringAlignmentCenter);
                cf.SetLineAlignment(StringAlignmentCenter);
                g.DrawString(L"DIR..", -1, &fDir, RectF(318.0f, 124.0f, 64.0f, 26.0f), &cf, &brPri);
            }

            // Main OLED telemetry or log viewport
            if (!logViewActive) {
                Font fMono(&mfam, 8.2f, FontStyleRegular, UnitPoint);
                Font fMonoB(&mfam, 8.2f, FontStyleBold, UnitPoint);
                SolidBrush brPri(HwTheme::TextPrimary());
                SolidBrush brMut(HwTheme::TextMuted());
                SolidBrush brGrn(HwTheme::Green());
                SolidBrush brAmb(HwTheme::Amber());

                float y = 160.0f;
                auto row = [&](const wchar_t* k, const std::wstring& v, Color vc) {
                    g.DrawString(k, -1, &fMono, PointF(34.0f, y), &brMut);
                    SolidBrush vb(vc);
                    g.DrawString(v.c_str(), -1, &fMonoB, PointF(176.0f, y), &vb);
                    y += 17.5f;
                };

                row(L"ENGINE STATUS:", status.isInstalled ? L"[ ACTIVE ]" : L"[ STANDBY ]",
                    status.isInstalled ? HwTheme::Green() : HwTheme::Amber());
                row(L"INSTALLED VER:", status.version.empty() ? L"NONE" : (L"v" + status.version), HwTheme::TextPrimary());
                row(L"PACKAGE VER:",   L"v" BPEEK_VERSION_WSTR L" (x64 NATIVE)", HwTheme::TextPrimary());
                row(L"HANDLER DLL:",   status.dllExists ? L"VERIFIED ON DISK" : L"NOT INSTALLED",
                    status.dllExists ? HwTheme::Green() : HwTheme::TextMuted());
                y += 4.0f;
                row(L".PSD / .PSB:",   (status.psdThumbRegistered && status.psbThumbRegistered) ? L"THUMB + PREVIEW" : L"OFF",
                    status.psdThumbRegistered ? HwTheme::Green() : HwTheme::TextMuted());
                row(L".TIF / .TIFF:",  status.tiffPreviewRegistered ? (status.tiffThumbRegistered ? L"THUMB + PREVIEW" : L"PREVIEW PANE") : L"OFF",
                    status.tiffPreviewRegistered ? HwTheme::Green() : HwTheme::TextMuted());
                row(L".AI (ILLUST):",  status.aiRegistered ? L"THUMB + PREVIEW" : L"OFF",
                    status.aiRegistered ? HwTheme::Green() : HwTheme::TextMuted());
                row(L".EPS VECTOR:",   status.epsRegistered ? L"THUMB + PREVIEW" : L"OFF",
                    status.epsRegistered ? HwTheme::Green() : HwTheme::TextMuted());
                row(L".SVG VECTOR:",   status.svgRegistered ? L"THUMB + PREVIEW" : L"OFF",
                    status.svgRegistered ? HwTheme::Green() : HwTheme::TextMuted());
                row(L".INDD PAGES:",   status.inddRegistered ? L"THUMB + PREVIEW" : L"OFF",
                    status.inddRegistered ? HwTheme::Green() : HwTheme::TextMuted());

                y += 6.0f;
                g.DrawString(L"NATIVE: PSD/PSB/TIFF/BIGTIFF/AI/EPS/SVG/INDD", -1, &fMono, PointF(34.0f, y), &brMut);
                y += 16.0f;
                g.DrawString(L"VIEWER: ZOOM / PAN / CHANNELS / PAGES / ROT", -1, &fMono, PointF(34.0f, y), &brAmb);
            } else {
                SolidBrush panelBr(HwTheme::OledPanel());
                g.FillRectangle(&panelBr, 34.0f, 160.0f, 348.0f, 248.0f);
                Font fLog(&mfam, 7.6f, FontStyleRegular, UnitPoint);
                SolidBrush brPri(HwTheme::TextPrimary());
                float y = 166.0f;
                size_t startIdx = (logLines.size() > 14) ? (logLines.size() - 14) : 0;
                for (size_t i = startIdx; i < logLines.size(); ++i) {
                    RectF lr(40.0f, y, 336.0f, 17.0f);
                    StringFormat sf;
                    sf.SetTrimming(StringTrimmingEllipsisCharacter);
                    sf.SetFormatFlags(StringFormatFlagsNoWrap);
                    g.DrawString(logLines[i].c_str(), -1, &fLog, lr, &sf, &brPri);
                    y += 17.0f;
                }
            }

            // OLED Bottom Readout Strip ("04 / MODULES ARMED / STEP / level bars")
            {
                RectF botRc(34.0f, 418.0f, 348.0f, 102.0f);
                SolidBrush botBr(HwTheme::OledPanel());
                g.FillRectangle(&botBr, botRc);

                wchar_t cntBuf[16];
                swprintf_s(cntBuf, L"%02d", ArmedCount());
                Font fBig(&dfam, 28.0f, FontStyleBold, UnitPoint);
                SolidBrush brPri(HwTheme::TextPrimary());
                g.DrawString(cntBuf, -1, &fBig, PointF(44.0f, 430.0f), &brPri);

                Font fSub(&dfam, 7.2f, FontStyleRegular, UnitPoint);
                SolidBrush brMut(HwTheme::TextMuted());
                g.DrawString(L"MODULES ARMED", -1, &fSub, PointF(46.0f, 486.0f), &brMut);

                Font fStep(&dfam, 8.2f, FontStyleBold, UnitPoint);
                SolidBrush brOrg(status.isInstalled ? HwTheme::Green() : HwTheme::Orange());
                g.DrawString(stepReadout.c_str(), -1, &fStep, PointF(146.0f, 434.0f), &brOrg);

                // Segmented OLED level bars
                int totalBars = 14;
                int litBars = std::min(totalBars, ArmedCount() * 2 + (status.isInstalled ? 4 : 0));
                for (int i = 0; i < totalBars; ++i) {
                    float bx = 146.0f + i * 16.0f;
                    float bh = 12.0f + static_cast<float>((i % 4) * 6 + (i / 3) * 3);
                    if (bh > 38.0f) bh = 38.0f;
                    float by = 502.0f - bh;
                    Color bc = (i < litBars)
                        ? (i >= totalBars - 3 ? HwTheme::Orange() : HwTheme::Green())
                        : Color(255, 36, 38, 35);
                    SolidBrush barBr(bc);
                    g.FillRectangle(&barBr, bx, by, 10.0f, bh);
                }
            }

            g.ResetClip();
            Pen oledBorder(HwTheme::Seam(), 2.0f);
            g.DrawPath(&oledBorder, &oledPath);
        }

        // === RIGHT BAY: TACTILE CONTROL DECK ===
        {
            Font fDeck(&dfam, 8.5f, FontStyleBold, UnitPoint);
            Font fTip(&mfam, 7.5f, FontStyleRegular, UnitPoint);
            SolidBrush brEng(HwTheme::TextEngraved());
            g.DrawString(L"HANDLER MODULES", -1, &fDeck, PointF(436.0f, 84.0f), &brEng);
            g.DrawString(L"DROP ANY FILE TO QUICK-VIEW", -1, &fTip, PointF(652.0f, 86.0f), &brEng);
        }

        for (const auto& s : switches) {
            DrawSwitchRow(g, s, dispFont);
        }

        // Shared recessed hardware pill well behind REMOVE + PREVIEW
        {
            RectF sw(493.0f, 441.0f, 216.0f, 54.0f);
            GraphicsPath swp;
            HwTheme::AddRoundRect(swp, sw, 16.0f);
            LinearGradientBrush swGrad(PointF(sw.X, sw.Y), PointF(sw.X + sw.Width, sw.Y + sw.Height),
                                       Color(255, 16, 17, 15), Color(255, 30, 31, 28));
            g.FillPath(&swGrad, &swp);
            Pen swRim(Color(52, 255, 255, 255), 1.0f);
            g.DrawPath(&swRim, &swp);
        }

        for (const auto& b : buttons) {
            DrawTactileButton(g, b, dispFont);
        }

        // === BOTTOM BEZEL: BOMBOO LOGO + MARQUEE TICKER + ENGRAVED FOOTER ===
        if (logoBmp && logoBmp->GetWidth() > 0 && logoBmp->GetHeight() > 0) {
            float boxW = static_cast<float>(rcLogo.right - rcLogo.left);
            float boxH = static_cast<float>(rcLogo.bottom - rcLogo.top);
            float iw = static_cast<float>(logoBmp->GetWidth());
            float ih = static_cast<float>(logoBmp->GetHeight());
            float sc = std::min(boxW / iw, boxH / ih);
            float dw = iw * sc;
            float dh = ih * sc;
            float dx = static_cast<float>(rcLogo.left);
            float dy = static_cast<float>(rcLogo.top) + (boxH - dh) * 0.5f;
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.DrawImage(logoBmp, RectF(dx, dy, dw, dh));
        }

        {
            g.SetClip(RectF(static_cast<REAL>(rcMarquee.left), static_cast<REAL>(rcMarquee.top),
                            static_cast<REAL>(rcMarquee.right - rcMarquee.left),
                            static_cast<REAL>(rcMarquee.bottom - rcMarquee.top)));
            Font fMarq(&mfam, 7.6f, FontStyleRegular, UnitPoint);
            SolidBrush brAmb(HwTheme::Amber());
            std::wstring msg = L"TIP: DRAG & DROP ANY .PSD, .PSB, .TIFF, .AI, .EPS, .SVG, OR .INDD FILE ONTO THIS UNIT TO QUICK-VIEW   \u2022   ";
            RectF bounds;
            g.MeasureString(msg.c_str(), -1, &fMarq, PointF(0, 0), &bounds);
            int textW = std::max<int>(1, static_cast<int>(bounds.Width));
            int x = rcMarquee.left - (marqueeOffset % textW);
            while (x < rcMarquee.right) {
                g.DrawString(msg.c_str(), -1, &fMarq, PointF(static_cast<REAL>(x), static_cast<REAL>(rcMarquee.top + 3)), &brAmb);
                x += textW;
            }
            g.ResetClip();
        }

        {
            Font fFoot(&mfam, 7.8f, FontStyleRegular, UnitPoint);
            SolidBrush brEng(HwTheme::TextEngraved());
            SolidBrush brGh(hoveredId == HIT_LINK_GITHUB ? HwTheme::OrangeHover() : HwTheme::TextMuted());
            SolidBrush brEm(hoveredId == HIT_LINK_EMAIL ? HwTheme::OrangeHover() : HwTheme::TextMuted());
            g.DrawString(L"\u00A9 2026 BombooGalway  |", -1, &fFoot, PointF(476.0f, 548.0f), &brEng);
            g.DrawString(L"Github", -1, &fFoot, PointF(624.0f, 548.0f), &brGh);
            g.DrawString(L"|", -1, &fFoot, PointF(670.0f, 548.0f), &brEng);
            g.DrawString(L"bomboogalway@gmail.com", -1, &fFoot, PointF(684.0f, 548.0f), &brEm);
        }

        BitBlt(hdc, 0, 0, W, H, memDC, 0, 0, SRCCOPY);
        SelectObject(memDC, oldBmp);
        DeleteObject(memBmp);
        DeleteDC(memDC);
    }

    void ExecuteClick(int id) {
        switch (id) {
            case HIT_MINIMIZE:
                ShowWindow(hwnd, SW_MINIMIZE);
                return;
            case HIT_CLOSE:
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return;
            case HIT_TAB_TELEMETRY:
                logViewActive = false;
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            case HIT_TAB_LOG:
                logViewActive = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            case HIT_BROWSE_DIR: {
                std::wstring chosen = BrowseForFolder(hwnd, installDir);
                if (!chosen.empty()) {
                    installDir = chosen;
                    AppendLog(L"TARGET DIR: " + installDir);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return;
            }
            case HIT_LOGO:
                ShellExecuteW(hwnd, L"open", L"https://bomboo.work", nullptr, nullptr, SW_SHOWNORMAL);
                return;
            case HIT_LINK_GITHUB:
                ShellExecuteW(hwnd, L"open", L"https://github.com/bomboogalway", nullptr, nullptr, SW_SHOWNORMAL);
                return;
            case HIT_LINK_EMAIL:
                ShellExecuteW(hwnd, L"open", L"mailto:bomboogalway@gmail.com", nullptr, nullptr, SW_SHOWNORMAL);
                return;
            case HIT_BTN_REFRESH:
                RefreshStatus();
                AppendLog(L"TELEMETRY REFRESHED.");
                return;
            case HIT_BTN_RELOAD_EX: {
                logViewActive = true;
                AppendLog(L"STOPPING EXPLORER & PREVHOST...");
                InvalidateRect(hwnd, nullptr, FALSE);
                UpdateWindow(hwnd);
                RestartExplorerAndClearCache();
                AppendLog(L"THUMBNAIL CACHE FLUSHED.");
                AppendLog(L"WINDOWS EXPLORER RESTARTED.");
                RefreshStatus();
                return;
            }
            case HIT_BTN_INSTALL: {
                RegistrationOptions opts;
                opts.registerPsd = switches[0].checked;
                opts.registerPsb = switches[0].checked;
                opts.registerTiffPreview = switches[1].checked;
                opts.registerTiffThumb = switches[2].checked;
                opts.registerAi = switches[3].checked;
                opts.registerEps = switches[4].checked;
                opts.registerSvg = switches[5].checked;
                opts.registerIndd = switches[6].checked;
                bool clearCache = switches[7].checked;

                logViewActive = true;
                AppendLog(L"STARTING INSTALL -> " + installDir);
                InvalidateRect(hwnd, nullptr, FALSE);

                if (!IsProcessElevated()) {
                    AppendLog(L"REQUESTING UAC ELEVATION...");
                    std::wstring params = L"/install /silent /dir=\"" + installDir + L"\"";
                    if (clearCache) params += L" /clearcache";
                    if (opts.registerTiffThumb) params += L" /tiffthumb";
                    DWORD code = 0;
                    if (!ElevateAndRun(params, code)) {
                        AppendLog(L"UAC CANCELED OR FAILED.");
                    } else if (code == 0) {
                        AppendLog(L"INSTALL COMPLETE. HANDLERS LIVE!");
                        RefreshStatus();
                    } else {
                        AppendLog(L"ELEVATED INSTALL FAILED (CODE " + std::to_wstring(code) + L").");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return;
                }

                std::wstring msg;
                if (PerformInstall(installDir, opts, clearCache, msg)) {
                    AppendLog(msg);
                    RefreshStatus();
                } else {
                    AppendLog(L"ERROR: " + msg);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            case HIT_BTN_UNINSTALL: {
                if (!status.isInstalled) return;
                bool clearCache = switches[7].checked;
                logViewActive = true;
                AppendLog(L"UNINSTALLING BPEEK HANDLERS...");
                if (!IsProcessElevated()) {
                    std::wstring params = L"/uninstall /silent";
                    if (clearCache) params += L" /clearcache";
                    DWORD code = 0;
                    if (ElevateAndRun(params, code) && code == 0) {
                        AppendLog(L"UNINSTALL COMPLETE.");
                        RefreshStatus();
                    } else {
                        AppendLog(L"UNINSTALL CANCELED OR FAILED.");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return;
                }
                std::wstring msg;
                PerformUninstall(clearCache, msg);
                AppendLog(msg);
                RefreshStatus();
                return;
            }
            default:
                break;
        }

        // Toggle switch rows
        for (auto& s : switches) {
            if (s.id == id) {
                s.checked = !s.checked;
                AppendLog(s.title + (s.checked ? L" -> ARMED" : L" -> BYPASSED"));
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
        }
    }
};

LRESULT CALLBACK SetupWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<HardwareGuiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = static_cast<HardwareGuiState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
        return TRUE;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE: {
            DragAcceptFiles(hwnd, TRUE);
            int corner = DWMWCP_ROUND;
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
            st->InitControls();
            st->LoadEmbeddedLogo();
            st->RefreshStatus();
            st->AppendLog(L"READY. SELECT MODULES AND PRESS [INSTALL].");
            SetTimer(hwnd, kTimerMarquee, 30, nullptr);
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerMarquee) {
                if (!st->marqueePaused) {
                    st->marqueeOffset++;
                    InvalidateRect(hwnd, &st->rcMarquee, FALSE);
                }
                // Animate articulated running mouse back and forth along the top-right wall
                const float mouseW = 66.0f;
                const float minX = 418.0f;
                const float maxX = static_cast<float>(HardwareGuiState::W - 10) - mouseW;
                st->mouseX += st->mouseDir * 2.8f;
                st->mousePhase += 0.44f; // Synchronized gallop stride speed
                if (st->mouseX >= maxX) {
                    st->mouseX = maxX;
                    st->mouseDir = -1.0f;
                } else if (st->mouseX <= minX) {
                    st->mouseX = minX;
                    st->mouseDir = 1.0f;
                }
                InvalidateRect(hwnd, &st->rcMouseTrack, FALSE);
            }
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            st->Paint(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            POINT pt{x, y};
            st->marqueePaused = (PtInRect(&st->rcMarquee, pt) != FALSE);
            int h = st->HitTest(x, y);
            if (h != st->hoveredId) {
                st->hoveredId = h;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            SetCursor(LoadCursorW(nullptr, h != HIT_NONE ? IDC_HAND : IDC_ARROW));
            return 0;
        }

        case WM_LBUTTONDOWN: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            int h = st->HitTest(x, y);
            if (h != HIT_NONE) {
                st->pressedId = h;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                // Drag frameless hardware chassis
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (st->pressedId != HIT_NONE) {
                int x = GET_X_LPARAM(lParam);
                int y = GET_Y_LPARAM(lParam);
                int target = st->pressedId;
                st->pressedId = HIT_NONE;
                ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                if (st->HitTest(x, y) == target) {
                    st->ExecuteClick(target);
                }
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            wchar_t path[MAX_PATH] = {};
            if (DragQueryFileW(hDrop, 0, path, MAX_PATH) > 0) {
                st->AppendLog(L"DROPPED FILE: " + std::wstring(path));
                std::wstring param = L"/preview \"" + std::wstring(path) + L"\"";
                ShellExecuteW(hwnd, L"open", GetSelfExePath().c_str(), param.c_str(), nullptr, SW_SHOWNORMAL);
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd, kTimerMarquee);
            st->FreeLogo();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int RunSetupGui(HINSTANCE hInst) {
    GdiplusStartupInput gdiplusStartupInput;
    ULONG_PTR gdiplusToken = 0;
    GdiplusStartup(&gdiplusToken, &gdiplusStartupInput, nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &SetupWndProc;
    wc.hInstance = hInst;
    wc.hIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED));
    wc.hIconSm = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 16, 16, LR_SHARED));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kSetupWindowClass;
    RegisterClassExW(&wc);

    HardwareGuiState state;
    state.hInst = hInst;

    int sx = (GetSystemMetrics(SM_CXSCREEN) - HardwareGuiState::W) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - HardwareGuiState::H) / 2;

    HWND hwnd = CreateWindowExW(
        0, kSetupWindowClass,
        L"BPeek v" BPEEK_VERSION_WSTR L" - PSD, PSB & TIFF Preview & Thumbnail Unit",
        WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
        sx, sy, HardwareGuiState::W, HardwareGuiState::H,
        nullptr, nullptr, hInst, &state);
    if (!hwnd) {
        GdiplusShutdown(gdiplusToken);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdiplusToken);
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    CliArgs args = ParseCommandLine();

    if (!args.previewFile.empty()) {
        return RunStandalonePreview(args.previewFile, hInst);
    }

    if (args.showHelp) {
        const wchar_t* help =
            L"BPeek v" BPEEK_VERSION_WSTR L" - PSD, PSB & TIFF Preview & Thumbnail Setup\n"
            L"Developer: Bomboo Galway (bomboogalway@gmail.com)\n\n"
            L"Usage:\n"
            L"  BPeek.exe                         Launch interactive hardware setup UI\n"
            L"  BPeek.exe /install                Install & register handlers\n"
            L"  BPeek.exe /dir=\"D:\\Apps\\BPeek\"    Choose custom installation directory\n"
            L"  BPeek.exe /uninstall              Cleanly uninstall handlers & files\n"
            L"  BPeek.exe /silent                 Suppress UI dialogs\n"
            L"  BPeek.exe /clearcache             Clear Explorer thumbnail cache\n"
            L"  BPeek.exe /tiffthumb              Also register BPeek for .tif/.tiff thumbnails\n"
            L"  BPeek.exe /status                 Show current installation status\n"
            L"  BPeek.exe /preview <file>         Open standalone BPeek Quick Viewer\n";
        MessageBoxW(nullptr, help, L"BPeek CLI Usage", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    if (args.showStatus) {
        InstallationStatus st = QueryInstallationStatus();
        wchar_t buf[1024];
        swprintf_s(buf,
                   L"Installed: %s\nVersion: %s\nInstall Dir: %s\nRegistered DLL: %s (%s)\n"
                   L".psd Thumb: %s | .psb Thumb: %s\n.psd Preview: %s | .tiff Preview: %s | .tiff Thumb: %s",
                   st.isInstalled ? L"Yes" : L"No",
                   st.version.empty() ? L"(none)" : st.version.c_str(),
                   st.installLocation.empty() ? L"(none)" : st.installLocation.c_str(),
                   st.registeredDllPath.empty() ? L"(none)" : st.registeredDllPath.c_str(),
                   st.dllExists ? L"present" : L"missing",
                   st.psdThumbRegistered ? L"Yes" : L"No",
                   st.psbThumbRegistered ? L"Yes" : L"No",
                   st.psdPreviewRegistered ? L"Yes" : L"No",
                   st.tiffPreviewRegistered ? L"Yes" : L"No",
                   st.tiffThumbRegistered ? L"Yes" : L"No");
        MessageBoxW(nullptr, buf, L"BPeek Status", MB_OK | MB_ICONINFORMATION);
        return st.isInstalled ? 0 : 1;
    }

    if (args.doInstall || args.doUninstall) {
        if (!IsProcessElevated()) {
            if (args.silent) return 5;
            MessageBoxW(nullptr, L"Administrator permission is required to install or uninstall BPeek.",
                        L"BPeek Setup", MB_OK | MB_ICONWARNING);
            return 5;
        }
        std::wstring msg;
        bool ok = false;
        if (args.doInstall) {
            RegistrationOptions opts;
            opts.registerTiffThumb = args.tiffThumb;
            ok = PerformInstall(args.customDir.empty() ? BPEEK_DEFAULT_DIR_WSTR : args.customDir, opts, args.clearCache, msg);
        } else {
            ok = PerformUninstall(args.clearCache, msg);
        }
        if (!args.silent) {
            MessageBoxW(nullptr, msg.c_str(), L"BPeek Setup", MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONERROR));
        }
        return ok ? 0 : 1;
    }

    return RunSetupGui(hInst);
}
