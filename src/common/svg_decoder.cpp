#include "svg_decoder.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <gdiplus.h>
#endif

namespace bpeek {

#ifdef _WIN32
namespace {

using namespace Gdiplus;

struct SvgStyle {
    bool hasFill = true;
    Color fill = Color(255, 0, 0, 0);
    float fillOpacity = 1.0f;

    bool hasStroke = false;
    Color stroke = Color(255, 0, 0, 0);
    float strokeOpacity = 1.0f;
    float strokeWidth = 1.0f;

    float opacity = 1.0f;
    bool fillEvenOdd = false;
};

struct SvgNode {
    std::string tag;
    std::map<std::string, std::string> attrs;
    std::string text;
    std::vector<SvgNode> children;
};

std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

float ParseFloat(const std::string& s, float def = 0.0f) {
    if (s.empty()) return def;
    char* end = nullptr;
    float v = std::strtof(s.c_str(), &end);
    return (end != s.c_str()) ? v : def;
}

// Parse numbers list separated by whitespace or commas
std::vector<float> ParseNumberList(const std::string& s) {
    std::vector<float> nums;
    const char* p = s.c_str();
    while (*p) {
        while (*p && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',')) ++p;
        if (!*p) break;
        char* end = nullptr;
        float v = std::strtof(p, &end);
        if (end == p) { ++p; continue; }
        nums.push_back(v);
        p = end;
    }
    return nums;
}

bool ParseColor(const std::string& raw, Color& out, bool& isNone) {
    std::string s = Lower(Trim(raw));
    isNone = false;
    if (s.empty()) return false;
    if (s == "none" || s == "transparent") {
        isNone = true;
        return true;
    }
    if (s[0] == '#') {
        auto hx = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return 0;
        };
        if (s.size() == 4) {
            int r = hx(s[1]) * 17, g = hx(s[2]) * 17, b = hx(s[3]) * 17;
            out = Color(255, static_cast<BYTE>(r), static_cast<BYTE>(g), static_cast<BYTE>(b));
            return true;
        }
        if (s.size() == 7 || s.size() == 9) {
            int r = hx(s[1]) * 16 + hx(s[2]);
            int g = hx(s[3]) * 16 + hx(s[4]);
            int b = hx(s[5]) * 16 + hx(s[6]);
            int a = (s.size() == 9) ? (hx(s[7]) * 16 + hx(s[8])) : 255;
            out = Color(static_cast<BYTE>(a), static_cast<BYTE>(r), static_cast<BYTE>(g), static_cast<BYTE>(b));
            return true;
        }
        return false;
    }
    if (s.rfind("rgb", 0) == 0) {
        size_t lp = s.find('(');
        size_t rp = s.find(')');
        if (lp != std::string::npos && rp != std::string::npos && rp > lp) {
            auto nums = ParseNumberList(s.substr(lp + 1, rp - lp - 1));
            if (nums.size() >= 3) {
                BYTE r = static_cast<BYTE>(std::clamp(nums[0], 0.0f, 255.0f));
                BYTE g = static_cast<BYTE>(std::clamp(nums[1], 0.0f, 255.0f));
                BYTE b = static_cast<BYTE>(std::clamp(nums[2], 0.0f, 255.0f));
                BYTE a = (nums.size() >= 4) ? static_cast<BYTE>(std::clamp(nums[3] <= 1.0f ? nums[3] * 255.0f : nums[3], 0.0f, 255.0f)) : 255;
                out = Color(a, r, g, b);
                return true;
            }
        }
        return false;
    }
    static const std::pair<const char*, DWORD> kNamed[] = {
        {"black", 0xFF000000}, {"white", 0xFFFFFFFF}, {"red", 0xFFFF0000},
        {"green", 0xFF008000}, {"lime", 0xFF00FF00}, {"blue", 0xFF0000FF},
        {"yellow", 0xFFFFFF00}, {"cyan", 0xFF00FFFF}, {"aqua", 0xFF00FFFF},
        {"magenta", 0xFFFF00FF}, {"orange", 0xFFFFA500}, {"purple", 0xFF800080},
        {"pink", 0xFFFFC0CB}, {"gray", 0xFF808080}, {"grey", 0xFF808080},
        {"silver", 0xFFC0C0C0}, {"navy", 0xFF000080}, {"teal", 0xFF008080},
        {"gold", 0xFFFFD700}, {"coral", 0xFFFF7F50}, {"crimson", 0xFFDC143C},
        {"indigo", 0xFF4B0082}, {"violet", 0xFFEE82EE}, {"brown", 0xFFA52A2A}
    };
    for (const auto& kv : kNamed) {
        if (s == kv.first) {
            out = Color(kv.second);
            return true;
        }
    }
    return false;
}

// Lightweight recursive-descent XML parser for SVG
class XmlParser {
public:
    explicit XmlParser(const std::string& src) : s_(src), pos_(0) {}

    bool parseRoot(SvgNode& root) {
        while (pos_ < s_.size()) {
            skipWsAndComments();
            if (pos_ >= s_.size()) break;
            if (s_[pos_] == '<') {
                if (pos_ + 1 < s_.size() && (s_[pos_ + 1] == '?' || s_[pos_ + 1] == '!')) {
                    skipDecl();
                    continue;
                }
                if (parseElement(root, 0)) return true;
                break;
            }
            ++pos_;
        }
        return false;
    }

private:
    const std::string& s_;
    size_t pos_;

    void skipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }

    void skipDecl() {
        if (s_.compare(pos_, 4, "<!--") == 0) {
            size_t e = s_.find("-->", pos_ + 4);
            pos_ = (e == std::string::npos) ? s_.size() : (e + 3);
        } else if (s_.compare(pos_, 9, "<![CDATA[") == 0) {
            size_t e = s_.find("]]>", pos_ + 9);
            pos_ = (e == std::string::npos) ? s_.size() : (e + 3);
        } else {
            size_t e = s_.find('>', pos_ + 1);
            pos_ = (e == std::string::npos) ? s_.size() : (e + 1);
        }
    }

    void skipWsAndComments() {
        for (;;) {
            skipWs();
            if (pos_ + 3 < s_.size() && s_.compare(pos_, 4, "<!--") == 0) {
                skipDecl();
            } else {
                break;
            }
        }
    }

    std::string readName() {
        size_t start = pos_;
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ':' || c == '.') ++pos_;
            else break;
        }
        return s_.substr(start, pos_ - start);
    }

    bool parseElement(SvgNode& node, int depth) {
        if (depth > 64 || pos_ >= s_.size() || s_[pos_] != '<') return false;
        ++pos_;
        node.tag = Lower(readName());
        if (node.tag.empty()) return false;

        // Parse attributes
        for (;;) {
            skipWs();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '>') {
                pos_ += 2;
                return true;
            }
            if (s_[pos_] == '>') {
                ++pos_;
                break;
            }
            std::string attrName = Lower(readName());
            if (attrName.empty()) { ++pos_; continue; }
            skipWs();
            std::string attrVal;
            if (pos_ < s_.size() && s_[pos_] == '=') {
                ++pos_;
                skipWs();
                if (pos_ < s_.size() && (s_[pos_] == '"' || s_[pos_] == '\'')) {
                    char q = s_[pos_++];
                    size_t vs = pos_;
                    while (pos_ < s_.size() && s_[pos_] != q) ++pos_;
                    attrVal = s_.substr(vs, pos_ - vs);
                    if (pos_ < s_.size()) ++pos_;
                }
            }
            node.attrs[attrName] = attrVal;
        }

        // Parse children until </tag>
        while (pos_ < s_.size()) {
            if (s_[pos_] == '<') {
                if (pos_ + 1 < s_.size() && s_[pos_ + 1] == '/') {
                    size_t e = s_.find('>', pos_ + 2);
                    pos_ = (e == std::string::npos) ? s_.size() : (e + 1);
                    return true;
                }
                if (pos_ + 1 < s_.size() && (s_[pos_ + 1] == '?' || s_[pos_ + 1] == '!')) {
                    skipDecl();
                    continue;
                }
                SvgNode child;
                if (parseElement(child, depth + 1)) {
                    node.children.push_back(std::move(child));
                } else {
                    break;
                }
            } else {
                size_t ts = pos_;
                while (pos_ < s_.size() && s_[pos_] != '<') ++pos_;
                node.text += s_.substr(ts, pos_ - ts);
            }
        }
        return true;
    }
};

void ApplyStyleFromAttrs(const std::map<std::string, std::string>& attrs, SvgStyle& st) {
    auto applyKV = [&](const std::string& k, const std::string& v) {
        if (k == "fill") {
            Color c; bool none = false;
            if (ParseColor(v, c, none)) {
                st.hasFill = !none;
                if (!none) st.fill = c;
            }
        } else if (k == "stroke") {
            Color c; bool none = false;
            if (ParseColor(v, c, none)) {
                st.hasStroke = !none;
                if (!none) st.stroke = c;
            }
        } else if (k == "stroke-width") {
            st.strokeWidth = std::max(0.0f, ParseFloat(v, 1.0f));
        } else if (k == "opacity") {
            st.opacity *= std::clamp(ParseFloat(v, 1.0f), 0.0f, 1.0f);
        } else if (k == "fill-opacity") {
            st.fillOpacity = std::clamp(ParseFloat(v, 1.0f), 0.0f, 1.0f);
        } else if (k == "stroke-opacity") {
            st.strokeOpacity = std::clamp(ParseFloat(v, 1.0f), 0.0f, 1.0f);
        } else if (k == "fill-rule") {
            st.fillEvenOdd = (Lower(Trim(v)) == "evenodd");
        }
    };

    for (const auto& kv : attrs) {
        if (kv.first != "style") applyKV(kv.first, kv.second);
    }

    auto it = attrs.find("style");
    if (it != attrs.end()) {
        const std::string& css = it->second;
        size_t pos = 0;
        while (pos < css.size()) {
            size_t semi = css.find(';', pos);
            std::string decl = (semi == std::string::npos) ? css.substr(pos) : css.substr(pos, semi - pos);
            size_t colon = decl.find(':');
            if (colon != std::string::npos) {
                applyKV(Lower(Trim(decl.substr(0, colon))), Trim(decl.substr(colon + 1)));
            }
            if (semi == std::string::npos) break;
            pos = semi + 1;
        }
    }
}

void ApplyTransform(Graphics& g, const std::string& tf) {
    size_t pos = 0;
    while (pos < tf.size()) {
        while (pos < tf.size() && (std::isspace(static_cast<unsigned char>(tf[pos])) || tf[pos] == ',')) ++pos;
        size_t lp = tf.find('(', pos);
        if (lp == std::string::npos) break;
        size_t rp = tf.find(')', lp);
        if (rp == std::string::npos) break;

        std::string fn = Lower(Trim(tf.substr(pos, lp - pos)));
        auto args = ParseNumberList(tf.substr(lp + 1, rp - lp - 1));

        if (fn == "translate" && !args.empty()) {
            g.TranslateTransform(args[0], args.size() >= 2 ? args[1] : 0.0f);
        } else if (fn == "scale" && !args.empty()) {
            g.ScaleTransform(args[0], args.size() >= 2 ? args[1] : args[0]);
        } else if (fn == "rotate" && !args.empty()) {
            if (args.size() >= 3) {
                g.TranslateTransform(args[1], args[2]);
                g.RotateTransform(args[0]);
                g.TranslateTransform(-args[1], -args[2]);
            } else {
                g.RotateTransform(args[0]);
            }
        } else if (fn == "matrix" && args.size() >= 6) {
            Matrix m(args[0], args[1], args[2], args[3], args[4], args[5]);
            g.MultiplyTransform(&m);
        }
        pos = rp + 1;
    }
}

void BuildSvgPath(const std::string& d, GraphicsPath& path) {
    const char* p = d.c_str();
    auto skipSep = [&]() {
        while (*p && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',')) ++p;
    };
    auto hasNum = [&]() -> bool {
        skipSep();
        return *p && (std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.');
    };
    auto nextNum = [&]() -> float {
        skipSep();
        char* end = nullptr;
        float v = std::strtof(p, &end);
        if (end != p) p = end;
        return v;
    };

    float cx = 0, cy = 0, sx = 0, sy = 0;
    float lastCtrlX = 0, lastCtrlY = 0;
    char prevCmd = 0;
    char cmd = 0;

    while (*p) {
        skipSep();
        if (!*p) break;
        if (std::isalpha(static_cast<unsigned char>(*p))) {
            cmd = *p++;
        } else if (!cmd) {
            ++p;
            continue;
        }

        bool rel = std::islower(static_cast<unsigned char>(cmd)) != 0;
        char ucmd = static_cast<char>(std::toupper(static_cast<unsigned char>(cmd)));

        if (ucmd == 'Z') {
            path.CloseFigure();
            cx = sx; cy = sy;
            prevCmd = ucmd;
            cmd = 0;
            continue;
        }

        if (!hasNum()) { cmd = 0; continue; }

        if (ucmd == 'M') {
            float x = nextNum(), y = nextNum();
            if (rel) { x += cx; y += cy; }
            path.StartFigure();
            cx = sx = x; cy = sy = y;
            // Subsequent coordinate pairs are treated as implicit L/l
            cmd = rel ? 'l' : 'L';
            prevCmd = 'M';
        } else if (ucmd == 'L') {
            float x = nextNum(), y = nextNum();
            if (rel) { x += cx; y += cy; }
            path.AddLine(cx, cy, x, y);
            cx = x; cy = y;
            prevCmd = 'L';
        } else if (ucmd == 'H') {
            float x = nextNum();
            if (rel) x += cx;
            path.AddLine(cx, cy, x, cy);
            cx = x;
            prevCmd = 'H';
        } else if (ucmd == 'V') {
            float y = nextNum();
            if (rel) y += cy;
            path.AddLine(cx, cy, cx, y);
            cy = y;
            prevCmd = 'V';
        } else if (ucmd == 'C') {
            float x1 = nextNum(), y1 = nextNum(), x2 = nextNum(), y2 = nextNum(), x = nextNum(), y = nextNum();
            if (rel) { x1 += cx; y1 += cy; x2 += cx; y2 += cy; x += cx; y += cy; }
            path.AddBezier(cx, cy, x1, y1, x2, y2, x, y);
            lastCtrlX = x2; lastCtrlY = y2;
            cx = x; cy = y;
            prevCmd = 'C';
        } else if (ucmd == 'S') {
            float x1 = (prevCmd == 'C' || prevCmd == 'S') ? (2 * cx - lastCtrlX) : cx;
            float y1 = (prevCmd == 'C' || prevCmd == 'S') ? (2 * cy - lastCtrlY) : cy;
            float x2 = nextNum(), y2 = nextNum(), x = nextNum(), y = nextNum();
            if (rel) { x2 += cx; y2 += cy; x += cx; y += cy; }
            path.AddBezier(cx, cy, x1, y1, x2, y2, x, y);
            lastCtrlX = x2; lastCtrlY = y2;
            cx = x; cy = y;
            prevCmd = 'S';
        } else if (ucmd == 'Q') {
            float qx = nextNum(), qy = nextNum(), x = nextNum(), y = nextNum();
            if (rel) { qx += cx; qy += cy; x += cx; y += cy; }
            float c1x = cx + (2.0f / 3.0f) * (qx - cx);
            float c1y = cy + (2.0f / 3.0f) * (qy - cy);
            float c2x = x + (2.0f / 3.0f) * (qx - x);
            float c2y = y + (2.0f / 3.0f) * (qy - y);
            path.AddBezier(cx, cy, c1x, c1y, c2x, c2y, x, y);
            lastCtrlX = qx; lastCtrlY = qy;
            cx = x; cy = y;
            prevCmd = 'Q';
        } else if (ucmd == 'T') {
            float qx = (prevCmd == 'Q' || prevCmd == 'T') ? (2 * cx - lastCtrlX) : cx;
            float qy = (prevCmd == 'Q' || prevCmd == 'T') ? (2 * cy - lastCtrlY) : cy;
            float x = nextNum(), y = nextNum();
            if (rel) { x += cx; y += cy; }
            float c1x = cx + (2.0f / 3.0f) * (qx - cx);
            float c1y = cy + (2.0f / 3.0f) * (qy - cy);
            float c2x = x + (2.0f / 3.0f) * (qx - x);
            float c2y = y + (2.0f / 3.0f) * (qy - y);
            path.AddBezier(cx, cy, c1x, c1y, c2x, c2y, x, y);
            lastCtrlX = qx; lastCtrlY = qy;
            cx = x; cy = y;
            prevCmd = 'T';
        } else if (ucmd == 'A') {
            float rx = std::fabs(nextNum()), ry = std::fabs(nextNum());
            float rot = nextNum(); (void)rot;
            float largeArc = nextNum(); (void)largeArc;
            float sweep = nextNum(); (void)sweep;
            float x = nextNum(), y = nextNum();
            if (rel) { x += cx; y += cy; }
            if (rx > 0.01f && ry > 0.01f) {
                // Smooth fallback arc approximation via cubic bezier
                float mx = (cx + x) * 0.5f, my = (cy + y) * 0.5f;
                path.AddBezier(cx, cy, cx + (mx - cx) * 0.5f, cy, x, y + (my - y) * 0.5f, x, y);
            } else {
                path.AddLine(cx, cy, x, y);
            }
            cx = x; cy = y;
            prevCmd = 'A';
        } else {
            cmd = 0;
        }
    }
}

void PaintPath(Graphics& g, GraphicsPath& path, const SvgStyle& st) {
    path.SetFillMode(st.fillEvenOdd ? FillModeAlternate : FillModeWinding);
    if (st.hasFill) {
        BYTE a = static_cast<BYTE>(std::clamp(st.fill.GetA() * st.fillOpacity * st.opacity, 0.0f, 255.0f));
        SolidBrush br(Color(a, st.fill.GetR(), st.fill.GetG(), st.fill.GetB()));
        g.FillPath(&br, &path);
    }
    if (st.hasStroke && st.strokeWidth > 0.0f) {
        BYTE a = static_cast<BYTE>(std::clamp(st.stroke.GetA() * st.strokeOpacity * st.opacity, 0.0f, 255.0f));
        Pen pen(Color(a, st.stroke.GetR(), st.stroke.GetG(), st.stroke.GetB()), st.strokeWidth);
        g.DrawPath(&pen, &path);
    }
}

void RenderNode(Graphics& g, const SvgNode& node, const SvgStyle& parentStyle) {
    if (node.tag == "defs" || node.tag == "metadata" || node.tag == "title" ||
        node.tag == "desc" || node.tag == "style" || node.tag == "script") {
        return;
    }

    auto dispIt = node.attrs.find("display");
    if (dispIt != node.attrs.end() && Lower(Trim(dispIt->second)) == "none") return;

    SvgStyle st = parentStyle;
    ApplyStyleFromAttrs(node.attrs, st);

    GraphicsState saved = g.Save();
    auto tfIt = node.attrs.find("transform");
    if (tfIt != node.attrs.end()) {
        ApplyTransform(g, tfIt->second);
    }

    auto getF = [&](const char* k, float def = 0.0f) {
        auto it = node.attrs.find(k);
        return (it != node.attrs.end()) ? ParseFloat(it->second, def) : def;
    };

    if (node.tag == "rect") {
        float x = getF("x"), y = getF("y"), w = getF("width"), h = getF("height");
        float rx = getF("rx", -1.0f), ry = getF("ry", -1.0f);
        if (rx < 0 && ry >= 0) rx = ry;
        if (ry < 0 && rx >= 0) ry = rx;
        if (w > 0 && h > 0) {
            GraphicsPath path;
            if (rx > 0.0f && ry > 0.0f) {
                rx = std::min(rx, w * 0.5f);
                ry = std::min(ry, h * 0.5f);
                float dx = rx * 2.0f, dy = ry * 2.0f;
                path.AddArc(x, y, dx, dy, 180, 90);
                path.AddArc(x + w - dx, y, dx, dy, 270, 90);
                path.AddArc(x + w - dx, y + h - dy, dx, dy, 0, 90);
                path.AddArc(x, y + h - dy, dx, dy, 90, 90);
                path.CloseFigure();
            } else {
                path.AddRectangle(RectF(x, y, w, h));
            }
            PaintPath(g, path, st);
        }
    } else if (node.tag == "circle") {
        float cx = getF("cx"), cy = getF("cy"), r = getF("r");
        if (r > 0) {
            GraphicsPath path;
            path.AddEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
            PaintPath(g, path, st);
        }
    } else if (node.tag == "ellipse") {
        float cx = getF("cx"), cy = getF("cy"), rx = getF("rx"), ry = getF("ry");
        if (rx > 0 && ry > 0) {
            GraphicsPath path;
            path.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
            PaintPath(g, path, st);
        }
    } else if (node.tag == "line") {
        GraphicsPath path;
        path.AddLine(getF("x1"), getF("y1"), getF("x2"), getF("y2"));
        SvgStyle lineSt = st;
        lineSt.hasFill = false;
        PaintPath(g, path, lineSt);
    } else if (node.tag == "polygon" || node.tag == "polyline") {
        auto it = node.attrs.find("points");
        if (it != node.attrs.end()) {
            auto nums = ParseNumberList(it->second);
            if (nums.size() >= 4) {
                std::vector<PointF> pts;
                for (size_t i = 0; i + 1 < nums.size(); i += 2) pts.emplace_back(nums[i], nums[i + 1]);
                GraphicsPath path;
                if (node.tag == "polygon") path.AddPolygon(pts.data(), static_cast<INT>(pts.size()));
                else path.AddLines(pts.data(), static_cast<INT>(pts.size()));
                PaintPath(g, path, st);
            }
        }
    } else if (node.tag == "path") {
        auto it = node.attrs.find("d");
        if (it != node.attrs.end()) {
            GraphicsPath path;
            BuildSvgPath(it->second, path);
            PaintPath(g, path, st);
        }
    } else if (node.tag == "text") {
        std::string txt = Trim(node.text);
        if (!txt.empty() && st.hasFill) {
            float x = getF("x"), y = getF("y");
            float fs = getF("font-size", 16.0f);
            std::wstring wtxt(txt.begin(), txt.end());
            FontFamily fam(L"Segoe UI");
            Font f(&fam, fs, FontStyleRegular, UnitPixel);
            BYTE a = static_cast<BYTE>(std::clamp(st.fill.GetA() * st.fillOpacity * st.opacity, 0.0f, 255.0f));
            SolidBrush br(Color(a, st.fill.GetR(), st.fill.GetG(), st.fill.GetB()));
            g.DrawString(wtxt.c_str(), -1, &f, PointF(x, y - fs), &br);
        }
    }

    for (const auto& ch : node.children) {
        RenderNode(g, ch, st);
    }
    g.Restore(saved);
}

} // namespace

bool DecodeSVG(DataSource& src, DecodedImage& out, const DecodeOptions& opts) {
    if (src.size() == 0 || src.size() > 32ULL * 1024 * 1024) return false;
    if (!src.seek(0)) return false;

    std::string xml(static_cast<size_t>(src.size()), '\0');
    if (!src.readExact(&xml[0], xml.size())) return false;

    XmlParser parser(xml);
    SvgNode root;
    if (!parser.parseRoot(root) || root.tag != "svg") return false;

    float vbX = 0, vbY = 0, vbW = 0, vbH = 0;
    auto vbIt = root.attrs.find("viewbox");
    if (vbIt != root.attrs.end()) {
        auto nums = ParseNumberList(vbIt->second);
        if (nums.size() >= 4 && nums[2] > 0 && nums[3] > 0) {
            vbX = nums[0]; vbY = nums[1]; vbW = nums[2]; vbH = nums[3];
        }
    }
    float attrW = (root.attrs.count("width") ? ParseFloat(root.attrs["width"], 0.0f) : 0.0f);
    float attrH = (root.attrs.count("height") ? ParseFloat(root.attrs["height"], 0.0f) : 0.0f);
    if (vbW <= 0) vbW = (attrW > 0) ? attrW : 512.0f;
    if (vbH <= 0) vbH = (attrH > 0) ? attrH : 512.0f;

    uint32_t targetMax = (opts.maxDimension > 0) ? std::min<uint32_t>(opts.maxDimension, 2048) : 1024;
    float scale = static_cast<float>(targetMax) / std::max(vbW, vbH);
    uint32_t outW = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(vbW * scale)));
    uint32_t outH = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(vbH * scale)));

    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    if (GdiplusStartup(&token, &gsi, nullptr) != Ok) return false;

    bool ok = false;
    {
        Bitmap bmp(static_cast<INT>(outW), static_cast<INT>(outH), PixelFormat32bppARGB);
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.Clear(Color(0, 0, 0, 0));

        g.ScaleTransform(static_cast<REAL>(outW) / vbW, static_cast<REAL>(outH) / vbH);
        g.TranslateTransform(-vbX, -vbY);

        SvgStyle rootStyle;
        RenderNode(g, root, rootStyle);

        BitmapData bd{};
        Rect lockRc(0, 0, static_cast<INT>(outW), static_cast<INT>(outH));
        if (bmp.LockBits(&lockRc, ImageLockModeRead, PixelFormat32bppARGB, &bd) == Ok) {
            out.width = outW;
            out.height = outH;
            out.bgra.resize(static_cast<size_t>(outW) * outH * 4);
            for (uint32_t y = 0; y < outH; ++y) {
                const uint8_t* srcRow = static_cast<const uint8_t*>(bd.Scan0) + static_cast<size_t>(y) * bd.Stride;
                std::memcpy(out.bgra.data() + static_cast<size_t>(y) * outW * 4, srcRow, static_cast<size_t>(outW) * 4);
            }
            bmp.UnlockBits(&bd);

            out.meta = ImageMetadata{};
            out.meta.format = ImageFormat::SVG;
            out.meta.originalWidth = static_cast<uint32_t>(std::lround(vbW));
            out.meta.originalHeight = static_cast<uint32_t>(std::lround(vbH));
            out.meta.bitsPerChannel = 8;
            out.meta.channels = 4;
            out.meta.colorMode = L"Vector RGBA";
            out.meta.compression = L"XML/SVG";
            out.meta.fileSizeBytes = src.size();
            out.meta.hasAlpha = true;
            ok = true;
        }
    }

    GdiplusShutdown(token);
    return ok;
}
#else
bool DecodeSVG(DataSource&, DecodedImage&, const DecodeOptions&) { return false; }
#endif

} // namespace bpeek
