#pragma once

#include "../common/image_types.h"
#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace bpeek {

enum class PreviewBgMode {
    Checkerboard = 0,
    Dark = 1,
    Light = 2
};

enum class ChannelViewMode {
    RGBA = 0,
    RGBOnly = 1,
    Red = 2,
    Green = 3,
    Blue = 4,
    Alpha = 5
};

class PreviewWindow {
public:
    PreviewWindow();
    ~PreviewWindow();

    // Creates as a child window (Explorer Preview Pane) or overlapped standalone window
    bool CreateChild(HWND parent, const RECT& rc, HINSTANCE hInst);
    bool CreateStandalone(const std::wstring& title, HINSTANCE hInst, int width = 1120, int height = 740);
    void Destroy();

    HWND hwnd() const { return hwnd_; }
    void SetBounds(const RECT& rc);
    void SetVisible(bool visible);
    void SetHostBackgroundColor(COLORREF color);
    void SetHostTextColor(COLORREF color);

    void SetLoading(const std::wstring& message = L"Decoding image...");
    void SetError(const std::wstring& message);
    void SetImage(DecodedImage img);

    void SetPageChangeCallback(std::function<void(uint32_t newPage)> cb) { onPageChange_ = std::move(cb); }

    void ResetView();
    void ZoomTo100();
    void CycleBackground();
    void CycleChannel();
    void RotateCW();
    void CopyToClipboard();
    void ToggleHud();

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

private:
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void RebuildDisplayBitmap();
    void FreeDisplayBitmap();
    void ComputeFitZoom();
    void ClampPan();
    void ZoomAtPoint(double factor, int clientX, int clientY);
    void Paint(HDC hdc);
    void PaintCheckerboard(HDC hdc, const RECT& rc, int tileSize);
    void PaintHud(HDC hdc, int cw, int ch);
    void UpdateToolbarButtons(int cw, int ch);
    int HitTestButton(int x, int y) const;
    void ExecuteButton(int id);

    HWND hwnd_ = nullptr;
    HINSTANCE hInst_ = nullptr;
    bool standalone_ = false;
    bool darkMode_ = true;
    bool hasHostBg_ = false;
    COLORREF hostBg_ = RGB(24, 24, 28);
    COLORREF hostText_ = RGB(235, 235, 240);

    bool loading_ = false;
    std::wstring statusText_;
    DecodedImage image_;
    HBITMAP hDisplayBmp_ = nullptr;
    int dispW_ = 0;
    int dispH_ = 0;

    // View state
    double zoom_ = 1.0;
    bool fitMode_ = true;
    double panX_ = 0.0;
    double panY_ = 0.0;
    int rotationSteps_ = 0; // 0, 1, 2, 3 (90 deg CW steps)
    PreviewBgMode bgMode_ = PreviewBgMode::Checkerboard;
    ChannelViewMode channelMode_ = ChannelViewMode::RGBA;
    bool showHud_ = true;

    // Interaction state
    bool dragging_ = false;
    POINT dragStart_{};
    double panStartX_ = 0.0;
    double panStartY_ = 0.0;
    int hoveredBtn_ = -1;

    struct HudButton {
        int id = 0;
        RECT rc{};
        std::wstring label;
    };
    std::vector<HudButton> buttons_;
    std::function<void(uint32_t)> onPageChange_;
};

} // namespace bpeek
