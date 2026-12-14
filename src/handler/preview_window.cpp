#include "preview_window.h"
#include "../common/registry_helper.h"
#include "../common/version.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <windowsx.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace bpeek {
namespace {

constexpr wchar_t kPreviewWindowClass[] = L"BPeekPreviewPaneWindowClass";

enum ButtonId {
    BTN_FIT = 1,
    BTN_100,
    BTN_ZOOM_OUT,
    BTN_ZOOM_IN,
    BTN_BG,
    BTN_CHANNEL,
    BTN_ROTATE,
    BTN_COPY,
    BTN_PREV_PAGE,
    BTN_NEXT_PAGE
};

const wchar_t* ChannelModeLabel(ChannelViewMode m) {
    switch (m) {
        case ChannelViewMode::RGBA:    return L"RGBA";
        case ChannelViewMode::RGBOnly: return L"RGB";
        case ChannelViewMode::Red:     return L"R";
        case ChannelViewMode::Green:   return L"G";
        case ChannelViewMode::Blue:    return L"B";
        case ChannelViewMode::Alpha:   return L"Alpha";
        default:                       return L"RGBA";
    }
}

const wchar_t* BgModeLabel(PreviewBgMode m) {
    switch (m) {
        case PreviewBgMode::Checkerboard: return L"Grid";
        case PreviewBgMode::Dark:         return L"Dark";
        case PreviewBgMode::Light:        return L"Light";
        default:                          return L"Grid";
    }
}

std::wstring FormatFileSize(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes >= 1024ULL * 1024 * 1024) {
        swprintf_s(buf, L"%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024) {
        swprintf_s(buf, L"%.1f MB", bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.0f KB", bytes / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

void FillRoundedRect(HDC hdc, const RECT& rc, int radius, COLORREF fill, COLORREF border, BYTE alpha) {
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    // Draw into a small 32-bit DIB for crisp alpha-blended translucent HUD
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(memDC);
        return;
    }

    HGDIOBJ oldBmp = SelectObject(memDC, bmp);
    uint8_t* px = static_cast<uint8_t*>(bits);
    const uint8_t fr = GetRValue(fill), fg = GetGValue(fill), fb = GetBValue(fill);
    const uint8_t br = GetRValue(border), bg = GetGValue(border), bb = GetBValue(border);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // Simple rounded-corner distance check
            int dx = 0, dy = 0;
            if (x < radius) dx = radius - x;
            else if (x >= w - radius) dx = x - (w - 1 - radius);
            if (y < radius) dy = radius - y;
            else if (y >= h - radius) dy = y - (h - 1 - radius);

            int distSq = dx * dx + dy * dy;
            uint8_t* dst = px + (static_cast<size_t>(y) * w + x) * 4;
            if (distSq > radius * radius) {
                dst[0] = dst[1] = dst[2] = dst[3] = 0;
            } else {
                bool isBorder = (x == 0 || y == 0 || x == w - 1 || y == h - 1 ||
                                 (dx > 0 && dy > 0 && distSq >= (radius - 1) * (radius - 1)));
                uint8_t r = isBorder ? br : fr;
                uint8_t g = isBorder ? bg : fg;
                uint8_t b = isBorder ? bb : fb;
                uint8_t a = isBorder ? static_cast<uint8_t>(std::min<int>(255, alpha + 30)) : alpha;
                // Premultiply for AlphaBlend
                dst[0] = static_cast<uint8_t>((b * a) / 255);
                dst[1] = static_cast<uint8_t>((g * a) / 255);
                dst[2] = static_cast<uint8_t>((r * a) / 255);
                dst[3] = a;
            }
        }
    }

    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(hdc, rc.left, rc.top, w, h, memDC, 0, 0, w, h, bf);

    SelectObject(memDC, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDC);
}

bool EnsureWindowClass(HINSTANCE hInst) {
    WNDCLASSEXW wc{};
    if (GetClassInfoExW(hInst, kPreviewWindowClass, &wc)) return true;
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &PreviewWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kPreviewWindowClass;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

} // namespace

PreviewWindow::PreviewWindow() {
    darkMode_ = IsSystemDarkMode();
}

PreviewWindow::~PreviewWindow() {
    Destroy();
}

bool PreviewWindow::CreateChild(HWND parent, const RECT& rc, HINSTANCE hInst) {
    Destroy();
    hInst_ = hInst;
    standalone_ = false;
    darkMode_ = IsSystemDarkMode();
    if (!EnsureWindowClass(hInst)) return false;

    int w = std::max<int>(1, rc.right - rc.left);
    int h = std::max<int>(1, rc.bottom - rc.top);
    hwnd_ = CreateWindowExW(
        0, kPreviewWindowClass, L"BPeek Preview",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        rc.left, rc.top, w, h,
        parent, nullptr, hInst, this);
    return hwnd_ != nullptr;
}

bool PreviewWindow::CreateStandalone(const std::wstring& title, HINSTANCE hInst, int width, int height) {
    Destroy();
    hInst_ = hInst;
    standalone_ = true;
    darkMode_ = IsSystemDarkMode();
    if (!EnsureWindowClass(hInst)) return false;

    hwnd_ = CreateWindowExW(
        0, kPreviewWindowClass, title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, width, height,
        nullptr, nullptr, hInst, this);
    if (!hwnd_) return false;

    BOOL dark = darkMode_ ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    return true;
}

void PreviewWindow::Destroy() {
    FreeDisplayBitmap();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void PreviewWindow::SetBounds(const RECT& rc) {
    if (!hwnd_) return;
    int w = std::max<int>(1, rc.right - rc.left);
    int h = std::max<int>(1, rc.bottom - rc.top);
    SetWindowPos(hwnd_, nullptr, rc.left, rc.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (fitMode_) ComputeFitZoom();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::SetVisible(bool visible) {
    if (!hwnd_) return;
    ShowWindow(hwnd_, visible ? SW_SHOW : SW_HIDE);
}

void PreviewWindow::SetHostBackgroundColor(COLORREF color) {
    hasHostBg_ = true;
    hostBg_ = color;
    int lum = (GetRValue(color) * 299 + GetGValue(color) * 587 + GetBValue(color) * 114) / 1000;
    darkMode_ = (lum < 128);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::SetHostTextColor(COLORREF color) {
    hostText_ = color;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::SetLoading(const std::wstring& message) {
    loading_ = true;
    statusText_ = message;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::SetError(const std::wstring& message) {
    loading_ = false;
    image_ = DecodedImage{};
    FreeDisplayBitmap();
    statusText_ = message;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::SetImage(DecodedImage img) {
    loading_ = false;
    statusText_.clear();
    image_ = std::move(img);
    rotationSteps_ = 0;
    channelMode_ = ChannelViewMode::RGBA;
    bgMode_ = image_.meta.hasAlpha ? PreviewBgMode::Checkerboard
                                   : (darkMode_ ? PreviewBgMode::Dark : PreviewBgMode::Light);
    RebuildDisplayBitmap();
    ResetView();
}

void PreviewWindow::FreeDisplayBitmap() {
    if (hDisplayBmp_) {
        DeleteObject(hDisplayBmp_);
        hDisplayBmp_ = nullptr;
    }
    dispW_ = 0;
    dispH_ = 0;
}

void PreviewWindow::RebuildDisplayBitmap() {
    FreeDisplayBitmap();
    if (!image_.valid()) return;

    const int sw = static_cast<int>(image_.width);
    const int sh = static_cast<int>(image_.height);
    const bool swapped = (rotationSteps_ & 1) != 0;
    dispW_ = swapped ? sh : sw;
    dispH_ = swapped ? sw : sh;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dispW_;
    bmi.bmiHeader.biHeight = -dispH_; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    hDisplayBmp_ = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!hDisplayBmp_ || !bits) {
        FreeDisplayBitmap();
        return;
    }

    uint8_t* dst = static_cast<uint8_t*>(bits);
    const uint8_t* src = image_.bgra.data();

    for (int sy = 0; sy < sh; ++sy) {
        for (int sx = 0; sx < sw; ++sx) {
            int dx = sx, dy = sy;
            if (rotationSteps_ == 1) { dx = sh - 1 - sy; dy = sx; }
            else if (rotationSteps_ == 2) { dx = sw - 1 - sx; dy = sh - 1 - sy; }
            else if (rotationSteps_ == 3) { dx = sy; dy = sw - 1 - sx; }

            const uint8_t* sp = src + (static_cast<size_t>(sy) * sw + sx) * 4;
            uint8_t b = sp[0], g = sp[1], r = sp[2], a = sp[3];

            switch (channelMode_) {
                case ChannelViewMode::RGBA:
                    break;
                case ChannelViewMode::RGBOnly:
                    a = 255;
                    break;
                case ChannelViewMode::Red:
                    b = g = r; a = 255;
                    break;
                case ChannelViewMode::Green:
                    r = b = g; a = 255;
                    break;
                case ChannelViewMode::Blue:
                    r = g = b; a = 255;
                    break;
                case ChannelViewMode::Alpha:
                    r = g = b = a; a = 255;
                    break;
            }

            // Premultiply for GDI AlphaBlend
            uint8_t* dp = dst + (static_cast<size_t>(dy) * dispW_ + dx) * 4;
            dp[0] = static_cast<uint8_t>((b * a) / 255);
            dp[1] = static_cast<uint8_t>((g * a) / 255);
            dp[2] = static_cast<uint8_t>((r * a) / 255);
            dp[3] = a;
        }
    }
}

void PreviewWindow::ComputeFitZoom() {
    if (!hwnd_ || dispW_ <= 0 || dispH_ <= 0) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int cw = std::max<int>(1, rc.right - rc.left);
    int ch = std::max<int>(1, rc.bottom - rc.top);

    double pad = 24.0;
    double availW = std::max<double>(16.0, cw - pad);
    double availH = std::max<double>(16.0, ch - pad);
    double zx = availW / dispW_;
    double zy = availH / dispH_;
    zoom_ = std::min(zx, zy);
    if (zoom_ > 1.0 && !standalone_) {
        // Don't upscale tiny icons past 2x in fit mode
        zoom_ = std::min(zoom_, 2.0);
    }
    panX_ = 0.0;
    panY_ = 0.0;
}

void PreviewWindow::ClampPan() {
    if (!hwnd_ || dispW_ <= 0 || dispH_ <= 0) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    double cw = rc.right - rc.left;
    double ch = rc.bottom - rc.top;
    double iw = dispW_ * zoom_;
    double ih = dispH_ * zoom_;
    double maxPanX = std::max<double>(0.0, (iw - cw) * 0.5 + 80.0);
    double maxPanY = std::max<double>(0.0, (ih - ch) * 0.5 + 80.0);
    panX_ = std::clamp(panX_, -maxPanX, maxPanX);
    panY_ = std::clamp(panY_, -maxPanY, maxPanY);
}

void PreviewWindow::ResetView() {
    fitMode_ = true;
    ComputeFitZoom();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::ZoomTo100() {
    fitMode_ = false;
    zoom_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::ZoomAtPoint(double factor, int clientX, int clientY) {
    if (!hwnd_ || dispW_ <= 0 || dispH_ <= 0) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    double cx = (rc.right - rc.left) * 0.5;
    double cy = (rc.bottom - rc.top) * 0.5;

    double oldZoom = zoom_;
    double newZoom = std::clamp(oldZoom * factor, 0.02, 32.0);
    double ratio = newZoom / oldZoom;

    // Keep the image point under (clientX, clientY) stationary
    double dx = clientX - (cx + panX_);
    double dy = clientY - (cy + panY_);
    panX_ -= dx * (ratio - 1.0);
    panY_ -= dy * (ratio - 1.0);

    zoom_ = newZoom;
    fitMode_ = false;
    ClampPan();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::CycleBackground() {
    bgMode_ = static_cast<PreviewBgMode>((static_cast<int>(bgMode_) + 1) % 3);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::CycleChannel() {
    channelMode_ = static_cast<ChannelViewMode>((static_cast<int>(channelMode_) + 1) % 6);
    RebuildDisplayBitmap();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::RotateCW() {
    rotationSteps_ = (rotationSteps_ + 1) & 3;
    RebuildDisplayBitmap();
    if (fitMode_) ComputeFitZoom();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::ToggleHud() {
    showHud_ = !showHud_;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::CopyToClipboard() {
    if (!image_.valid() || !hwnd_) return;
    const uint32_t w = image_.width;
    const uint32_t h = image_.height;
    const size_t imgBytes = static_cast<size_t>(w) * h * 4;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + imgBytes);
    if (!hMem) return;

    uint8_t* ptr = static_cast<uint8_t*>(GlobalLock(hMem));
    if (ptr) {
        BITMAPINFOHEADER bih{};
        bih.biSize = sizeof(BITMAPINFOHEADER);
        bih.biWidth = static_cast<LONG>(w);
        bih.biHeight = -static_cast<LONG>(h); // top-down
        bih.biPlanes = 1;
        bih.biBitCount = 32;
        bih.biCompression = BI_RGB;
        std::memcpy(ptr, &bih, sizeof(bih));
        std::memcpy(ptr + sizeof(bih), image_.bgra.data(), imgBytes);
        GlobalUnlock(hMem);

        if (OpenClipboard(hwnd_)) {
            EmptyClipboard();
            SetClipboardData(CF_DIB, hMem);
            CloseClipboard();
            return;
        }
    }
    GlobalFree(hMem);
}

void PreviewWindow::UpdateToolbarButtons(int cw, int ch) {
    buttons_.clear();
    if (!showHud_ || !image_.valid() || cw < 240 || ch < 120) return;

    struct Spec { int id; std::wstring label; int w; };
    std::vector<Spec> specs;
    if (image_.meta.pageCount > 1) {
        specs.push_back({BTN_PREV_PAGE, L"<", 26});
        specs.push_back({BTN_NEXT_PAGE, L">", 26});
    }
    specs.push_back({BTN_FIT, L"Fit", 36});
    specs.push_back({BTN_100, L"100%", 46});
    specs.push_back({BTN_ZOOM_OUT, L"-", 26});
    specs.push_back({BTN_ZOOM_IN, L"+", 26});
    specs.push_back({BTN_BG, BgModeLabel(bgMode_), 48});
    specs.push_back({BTN_CHANNEL, ChannelModeLabel(channelMode_), 50});
    specs.push_back({BTN_ROTATE, L"Rot", 38});
    specs.push_back({BTN_COPY, L"Copy", 46});

    int gap = 4;
    int totalW = 0;
    for (const auto& s : specs) totalW += s.w + gap;
    totalW -= gap;

    int barH = 28;
    int x = (cw - totalW) / 2;
    int y = ch - barH - 14;
    for (const auto& s : specs) {
        HudButton b;
        b.id = s.id;
        b.label = s.label;
        b.rc = {x, y, x + s.w, y + barH};
        buttons_.push_back(std::move(b));
        x += s.w + gap;
    }
}

int PreviewWindow::HitTestButton(int x, int y) const {
    POINT pt{x, y};
    for (const auto& b : buttons_) {
        if (PtInRect(&b.rc, pt)) return b.id;
    }
    return -1;
}

void PreviewWindow::ExecuteButton(int id) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int cx = (rc.right - rc.left) / 2;
    int cy = (rc.bottom - rc.top) / 2;

    switch (id) {
        case BTN_FIT: ResetView(); break;
        case BTN_100: ZoomTo100(); break;
        case BTN_ZOOM_OUT: ZoomAtPoint(1.0 / 1.25, cx, cy); break;
        case BTN_ZOOM_IN: ZoomAtPoint(1.25, cx, cy); break;
        case BTN_BG: CycleBackground(); break;
        case BTN_CHANNEL: CycleChannel(); break;
        case BTN_ROTATE: RotateCW(); break;
        case BTN_COPY: CopyToClipboard(); break;
        case BTN_PREV_PAGE:
            if (onPageChange_ && image_.meta.pageCount > 1 && image_.meta.currentPage > 0)
                onPageChange_(image_.meta.currentPage - 1);
            break;
        case BTN_NEXT_PAGE:
            if (onPageChange_ && image_.meta.pageCount > 1 && image_.meta.currentPage + 1 < image_.meta.pageCount)
                onPageChange_(image_.meta.currentPage + 1);
            break;
        default: break;
    }
}

void PreviewWindow::PaintCheckerboard(HDC hdc, const RECT& rc, int tileSize) {
    COLORREF c1 = RGB(24, 25, 22);
    COLORREF c2 = RGB(36, 37, 34);
    HBRUSH b1 = CreateSolidBrush(c1);
    HBRUSH b2 = CreateSolidBrush(c2);
    FillRect(hdc, &rc, b1);

    for (int y = rc.top; y < rc.bottom; y += tileSize) {
        int row = (y - rc.top) / tileSize;
        for (int x = rc.left + ((row & 1) ? tileSize : 0); x < rc.right; x += tileSize * 2) {
            RECT cell{x, y, std::min<int>(rc.right, x + tileSize), std::min<int>(rc.bottom, y + tileSize)};
            FillRect(hdc, &cell, b2);
        }
    }
    DeleteObject(b1);
    DeleteObject(b2);
}

void PreviewWindow::PaintHud(HDC hdc, int cw, int ch) {
    if (!showHud_ || !image_.valid()) return;

    HFONT hFont = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    HGDIOBJ oldFont = SelectObject(hdc, hFont);
    SetBkMode(hdc, TRANSPARENT);

    // Industrial Matte Olive-Charcoal + OLED + Safety Orange palette
    COLORREF hudBg = RGB(16, 17, 15);
    COLORREF hudBorder = RGB(68, 70, 65);
    COLORREF hudText = RGB(240, 240, 234);
    COLORREF btnHover = RGB(218, 84, 26); // Safety Orange

    // 1. Top-left OLED metadata pill
    wchar_t metaBuf[256];
    int zoomPct = static_cast<int>(std::lround(zoom_ * 100.0));
    std::wstring extra;
    if (image_.meta.layerCount > 0) {
        wchar_t lb[48];
        swprintf_s(lb, L"  |  %u layers", image_.meta.layerCount);
        extra += lb;
    }
    if (image_.meta.pageCount > 1) {
        wchar_t pb[48];
        swprintf_s(pb, L"  |  Page %u/%u", image_.meta.currentPage + 1, image_.meta.pageCount);
        extra += pb;
    }
    if (image_.meta.dpiX > 0.5) {
        wchar_t db[32];
        swprintf_s(db, L"  |  %.0f DPI", image_.meta.dpiX);
        extra += db;
    }
    swprintf_s(metaBuf, L"%s  |  %u x %u  |  %s %u-bit%s  |  %s  |  %d%%",
               FormatName(image_.meta.format),
               image_.meta.originalWidth, image_.meta.originalHeight,
               image_.meta.colorMode.empty() ? L"RGB" : image_.meta.colorMode.c_str(),
               image_.meta.bitsPerChannel,
               extra.c_str(),
               FormatFileSize(image_.meta.fileSizeBytes).c_str(),
               zoomPct);

    SIZE sz{};
    GetTextExtentPoint32W(hdc, metaBuf, static_cast<int>(wcslen(metaBuf)), &sz);
    RECT pillRc{12, 12, std::min<int>(cw - 12, 12 + sz.cx + 22), 12 + 28};
    FillRoundedRect(hdc, pillRc, 7, hudBg, hudBorder, 212);
    SetTextColor(hdc, hudText);
    RECT textRc{pillRc.left + 10, pillRc.top, pillRc.right - 10, pillRc.bottom};
    DrawTextW(hdc, metaBuf, -1, &textRc, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    // 2. Bottom-center floating toolbar
    UpdateToolbarButtons(cw, ch);
    if (!buttons_.empty()) {
        RECT barRc{
            buttons_.front().rc.left - 6,
            buttons_.front().rc.top - 5,
            buttons_.back().rc.right + 6,
            buttons_.back().rc.bottom + 5
        };
        FillRoundedRect(hdc, barRc, 9, hudBg, hudBorder, 218);

        for (const auto& b : buttons_) {
            bool isHov = (b.id == hoveredBtn_);
            bool isActive = (b.id == BTN_FIT && fitMode_) ||
                            (b.id == BTN_100 && !fitMode_ && std::abs(zoom_ - 1.0) < 0.01);
            if (isHov || isActive) {
                FillRoundedRect(hdc, b.rc, 5, isHov ? btnHover : RGB(47, 48, 44),
                                isHov ? RGB(236, 102, 42) : hudBorder, 240);
            }
            SetTextColor(hdc, isHov ? RGB(248, 246, 240) : (isActive ? RGB(230, 168, 58) : hudText));
            RECT br = b.rc;
            DrawTextW(hdc, b.label.c_str(), -1, &br, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        }
    }

    SelectObject(hdc, oldFont);
    DeleteObject(hFont);
}

void PreviewWindow::Paint(HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int cw = std::max<int>(1, rc.right - rc.left);
    int ch = std::max<int>(1, rc.bottom - rc.top);

    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    // 1. Canvas background (matte olive-charcoal default)
    COLORREF bgColor = hasHostBg_ ? hostBg_ : RGB(24, 25, 22);
    if (image_.valid() && bgMode_ == PreviewBgMode::Dark) bgColor = RGB(12, 13, 12);
    else if (image_.valid() && bgMode_ == PreviewBgMode::Light) bgColor = RGB(240, 240, 234);

    HBRUSH bgBrush = CreateSolidBrush(bgColor);
    FillRect(memDC, &rc, bgBrush);
    DeleteObject(bgBrush);

    if (loading_ || !hDisplayBmp_) {
        HFONT f = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ of = SelectObject(memDC, f);
        SetBkMode(memDC, TRANSPARENT);
        SetTextColor(memDC, darkMode_ ? RGB(190, 196, 210) : RGB(75, 80, 92));
        const wchar_t* msg = statusText_.empty() ? L"No preview available" : statusText_.c_str();
        DrawTextW(memDC, msg, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(memDC, of);
        DeleteObject(f);
    } else {
        int drawW = std::max<int>(1, static_cast<int>(std::lround(dispW_ * zoom_)));
        int drawH = std::max<int>(1, static_cast<int>(std::lround(dispH_ * zoom_)));
        int drawX = static_cast<int>(std::lround(cw * 0.5 + panX_ - drawW * 0.5));
        int drawY = static_cast<int>(std::lround(ch * 0.5 + panY_ - drawH * 0.5));

        RECT imgRc{drawX, drawY, drawX + drawW, drawY + drawH};
        if (bgMode_ == PreviewBgMode::Checkerboard) {
            RECT clipRc{};
            if (IntersectRect(&clipRc, &imgRc, &rc)) {
                PaintCheckerboard(memDC, clipRc, 10);
            }
        }

        HDC srcDC = CreateCompatibleDC(memDC);
        HGDIOBJ oldSrc = SelectObject(srcDC, hDisplayBmp_);
        SetStretchBltMode(memDC, zoom_ >= 4.0 ? COLORONCOLOR : HALFTONE);
        SetBrushOrgEx(memDC, 0, 0, nullptr);

        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        AlphaBlend(memDC, drawX, drawY, drawW, drawH, srcDC, 0, 0, dispW_, dispH_, bf);

        SelectObject(srcDC, oldSrc);
        DeleteDC(srcDC);

        // Subtle 1px frame around image
        HPEN pen = CreatePen(PS_SOLID, 1, darkMode_ ? RGB(60, 64, 74) : RGB(198, 202, 210));
        HGDIOBJ oldPen = SelectObject(memDC, pen);
        HGDIOBJ oldBr = SelectObject(memDC, GetStockObject(NULL_BRUSH));
        Rectangle(memDC, drawX, drawY, drawX + drawW, drawY + drawH);
        SelectObject(memDC, oldBr);
        SelectObject(memDC, oldPen);
        DeleteObject(pen);

        PaintHud(memDC, cw, ch);
    }

    BitBlt(hdc, 0, 0, cw, ch, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

LRESULT CALLBACK PreviewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PreviewWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<PreviewWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<PreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PreviewWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd_, &ps);
            Paint(hdc);
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_SIZE:
            if (fitMode_) ComputeFitZoom();
            else ClampPan();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;

        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd_, &pt);
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            double factor = (delta > 0) ? 1.18 : (1.0 / 1.18);
            ZoomAtPoint(factor, pt.x, pt.y);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            int btn = HitTestButton(x, y);
            if (btn > 0) {
                ExecuteButton(btn);
                return 0;
            }
            dragging_ = true;
            dragStart_ = {x, y};
            panStartX_ = panX_;
            panStartY_ = panY_;
            SetCapture(hwnd_);
            return 0;
        }

        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            if (dragging_) {
                panX_ = panStartX_ + (x - dragStart_.x);
                panY_ = panStartY_ + (y - dragStart_.y);
                fitMode_ = false;
                ClampPan();
                InvalidateRect(hwnd_, nullptr, FALSE);
            } else {
                int hov = HitTestButton(x, y);
                if (hov != hoveredBtn_) {
                    hoveredBtn_ = hov;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            return 0;
        }

        case WM_LBUTTONUP:
            if (dragging_) {
                dragging_ = false;
                ReleaseCapture();
            }
            return 0;

        case WM_LBUTTONDBLCLK: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            if (HitTestButton(x, y) > 0) return 0;
            if (fitMode_) ZoomTo100();
            else ResetView();
            return 0;
        }

        case WM_RBUTTONUP:
            ResetView();
            return 0;

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            int cx = (rc.right - rc.left) / 2;
            int cy = (rc.bottom - rc.top) / 2;
            switch (wParam) {
                case '0': case 'F': ResetView(); return 0;
                case '1': ZoomTo100(); return 0;
                case VK_OEM_PLUS: case VK_ADD: ZoomAtPoint(1.25, cx, cy); return 0;
                case VK_OEM_MINUS: case VK_SUBTRACT: ZoomAtPoint(1.0 / 1.25, cx, cy); return 0;
                case 'C':
                    if (ctrl) CopyToClipboard();
                    else CycleBackground();
                    return 0;
                case 'A': CycleChannel(); return 0;
                case 'R': RotateCW(); return 0;
                case 'I': ToggleHud(); return 0;
                case VK_LEFT: case VK_PRIOR:
                    ExecuteButton(BTN_PREV_PAGE);
                    return 0;
                case VK_RIGHT: case VK_NEXT:
                    ExecuteButton(BTN_NEXT_PAGE);
                    return 0;
                case VK_ESCAPE:
                    if (standalone_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    return 0;
            }
            break;
        }

        case WM_DESTROY:
            if (standalone_) PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace bpeek
