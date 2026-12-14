#pragma once

#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace bpeek {

struct RegistrationOptions {
    bool registerPsd = true;
    bool registerPsb = true;
    bool registerTiffPreview = true;
    bool registerTiffThumb = false; // Optional: override Windows' built-in TIFF thumbnailer (helpful for CMYK/BigTIFF)
    bool registerAi = true;
    bool registerEps = true;
    bool registerSvg = true;
    bool registerIndd = true;
};

struct InstallationStatus {
    bool isInstalled = false;
    std::wstring version;
    std::wstring installLocation;
    std::wstring registeredDllPath;
    bool dllExists = false;
    bool psdThumbRegistered = false;
    bool psbThumbRegistered = false;
    bool psdPreviewRegistered = false;
    bool tiffPreviewRegistered = false;
    bool tiffThumbRegistered = false;
    bool aiRegistered = false;
    bool epsRegistered = false;
    bool svgRegistered = false;
    bool inddRegistered = false;
};

HRESULT RegisterComHandlers(const std::wstring& dllPath, const RegistrationOptions& opts = {});
HRESULT UnregisterComHandlers();
InstallationStatus QueryInstallationStatus();

// Helper to detect Windows Dark Mode (true = dark, false = light)
bool IsSystemDarkMode();

} // namespace bpeek
#endif
