# BPeek v2.0 — Native Windows Explorer Preview & Thumbnail Provider

Developed by **Bomboo Galway** (`bomboogalway@gmail.com`).

BPeek v2.0 is a zero-dependency, native C++20 x64 Windows Explorer Thumbnail Provider, interactive Preview Pane (`Alt+P`), and hardware-styled Control Center for creative design files:

**`.psd` • `.psb` • `.tif` / `.tiff` / BigTIFF • `.ai` • `.eps` • `.svg` • `.indd`**

## Features

### 1. Native Zero-Dependency Decoding Engine
- **Photoshop `.psd` & Large Document `.psb` (`8BPS` v1 & v2)**:
  - Compression: Raw, PackBits RLE, **ZIP**, and **ZIP + Horizontal Prediction** (built-in RFC 1950/1951 Inflate).
  - Color modes: RGB, CMYK, CIE L\*a\*b\*, Grayscale, Duotone, Indexed, Bitmap across 1 / 8 / 16 / 32-bit float HDR + true alpha (`WTSAT_ARGB`).
  - Fast embedded JPEG thumbnail path (IRB `1036`) plus **Layer Compositor Fallback** for PSDs saved without *Maximize Compatibility*.
- **TIFF & 64-bit BigTIFF (`.tif`, `.tiff`)**:
  - Strip & tiled, chunky & planar, Uncompressed, PackBits, LZW, Deflate + Horizontal Predictor, WIC fallback, and **multi-page navigation**.
- **Adobe Illustrator (`.ai`) & InDesign (`.indd`)**:
  - Embedded XMP preview extraction with **multi-page InDesign navigation** (`<` / `>` or `Left`/`Right` keys) and legacy EPS fallback.
- **Encapsulated PostScript (`.eps`)**:
  - DOS Binary EPS embedded TIFF previews, XMP previews, and ASCII EPSI `%%BeginPreview` bitmaps.
- **Scalable Vector Graphics (`.svg`)**:
  - Native anti-aliased GDI+ SVG vector parser & rasterizer with full alpha transparency.

### 2. Interactive Explorer Preview Pane (`Alt+P`) & Quick Viewer
- Smooth **zoom-to-cursor** (mouse wheel), drag-to-pan, double-click Fit / 100%, right-click reset.
- Floating OLED HUD with metadata pill (Format, Dimensions, Color Mode, Bit Depth, DPI, Layers/Pages, File size, Zoom %) and quick toolbar: `Fit`, `100%`, `-`/`+`, Background (`Grid` / `Dark` / `Light`), **Channel Inspector** (`RGBA` / `RGB` / `R` / `G` / `B` / `Alpha`), `Rotate 90°`, `Copy` to clipboard, and multi-page switcher.
- Keyboard shortcuts: `F` / `0` (Fit), `1` (100%), `+`/`-` (Zoom), `C` (Cycle background), `A` (Cycle channels), `R` (Rotate 90°), `Ctrl+C` (Copy), `I` (Toggle HUD), `Left`/`Right` (Pages).

### 3. Hardware-Styled Setup & Control Center (`BPeek.exe`)
- Single self-contained x64 executable embedding `PSDThumbnailHandler.dll` (launches elevated as Administrator).
- Industrial matte olive-charcoal & OLED hardware UI with per-format rocker switches, live OLED telemetry/log tabs, animated running mouse header, drag-and-drop quick preview, and one-click **`RELOAD EX`** (flushes locked `thumbcache_*.db` and restarts Windows Explorer).
- Full CLI support:
  - `BPeek.exe` — Launch interactive Control Center
  - `BPeek.exe /install [/dir="..."] [/silent] [/clearcache] [/tiffthumb]`
  - `BPeek.exe /uninstall [/silent] [/clearcache]`
  - `BPeek.exe /status` — Show live registration diagnostics
  - `BPeek.exe /preview "<file>"` — Launch standalone Quick Viewer

## Download & Install

1. Download **`BPeek.exe`** from this repository.
2. Run **`BPeek.exe`** (launches as Administrator).
3. Toggle the formats you want on the right deck (`.psd`/`.psb`, `.tif`/`.tiff`, `.ai`, `.eps`, `.svg`, `.indd`) and click **`INSTALL`**.
4. Click **`RELOAD EX`** if you want Windows Explorer to refresh existing thumbnails immediately.
