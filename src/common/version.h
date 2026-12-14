#pragma once

#define BPEEK_VERSION_MAJOR 2
#define BPEEK_VERSION_MINOR 0
#define BPEEK_VERSION_PATCH 0
#define BPEEK_VERSION_BUILD 0

#define BPEEK_VERSION_STR   "2.0.0"
#define BPEEK_VERSION_WSTR  L"2.0.0"

#define BPEEK_COMPANY_STR   "Bomboo Galway"
#define BPEEK_COMPANY_WSTR  L"Bomboo Galway"
#define BPEEK_EMAIL_STR     "bomboogalway@gmail.com"
#define BPEEK_EMAIL_WSTR    L"bomboogalway@gmail.com"
#define BPEEK_COPYRIGHT_STR "Copyright (C) 2026 Bomboo Galway (bomboogalway@gmail.com)"

#define BPEEK_PRODUCT_WSTR       L"BPeek"
#define BPEEK_DISPLAY_NAME_WSTR  L"BPeek - PSD/PSB/TIFF/AI/EPS/SVG/INDD Preview & Thumbnail Provider"
#define BPEEK_PREVIEW_NAME_WSTR  L"BPeek Preview Handler (PSD/PSB/TIFF/AI/EPS/SVG/INDD)"
#define BPEEK_UNINSTALL_KEY_WSTR L"BPeekPSDThumbnailProvider"
#define BPEEK_DEFAULT_DIR_WSTR   L"C:\\Program Files\\PSDThumbnailProvider"
#define BPEEK_DLL_NAME_WSTR      L"PSDThumbnailHandler.dll"
#define BPEEK_EXE_NAME_WSTR      L"BPeek.exe"

// Keep CLSIDs identical to v1.1.0 so upgrading seamlessly replaces existing registrations.
// Thumbnail Provider CLSID: {7B4E2F9A-6D31-4C85-9A1E-8F2B4D6C1E3A}
#define BPEEK_CLSID_THUMBNAIL_WSTR L"{7B4E2F9A-6D31-4C85-9A1E-8F2B4D6C1E3A}"
// Preview Handler CLSID:    {9C5F3A1B-8E42-4D96-B12F-3A7C9E5D2B4F}
#define BPEEK_CLSID_PREVIEW_WSTR   L"{9C5F3A1B-8E42-4D96-B12F-3A7C9E5D2B4F}"

// Standard Windows ShellEx GUIDs
#define BPEEK_SHELLEX_THUMBNAIL_WSTR L"{e357fccd-a995-4576-b01f-234630154e96}"
#define BPEEK_SHELLEX_PREVIEW_WSTR   L"{8895b1c6-b41f-4c1c-a562-0d564250836f}"
// Standard prevhost.exe AppID for 64-bit Preview Handlers
#define BPEEK_PREVHOST_APPID_WSTR    L"{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}"

#ifdef __cplusplus
#include <guiddef.h>
namespace bpeek {
// {7B4E2F9A-6D31-4C85-9A1E-8F2B4D6C1E3A}
static constexpr GUID CLSID_PSDThumbnailProvider = {
    0x7b4e2f9a, 0x6d31, 0x4c85, {0x9a, 0x1e, 0x8f, 0x2b, 0x4d, 0x6c, 0x1e, 0x3a}
};
// {9C5F3A1B-8E42-4D96-B12F-3A7C9E5D2B4F}
static constexpr GUID CLSID_PSDPreviewHandler = {
    0x9c5f3a1b, 0x8e42, 0x4d96, {0xb1, 0x2f, 0x3a, 0x7c, 0x9e, 0x5d, 0x2b, 0x4f}
};
} // namespace bpeek
#endif
