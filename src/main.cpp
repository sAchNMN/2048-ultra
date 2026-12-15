// 2048 Ultra — native Windows GUI.
//
// Rendering is done with GDI+ into a double-buffered back buffer. All game
// rules and AI work happen on a worker thread so the interface stays fluid at
// every speed, including uncapped/∞ mode.

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "game_worker.h"
#include "resource.h"

using namespace Gdiplus;
using namespace game2048;

namespace {

constexpr wchar_t kClassName[] = L"Native2048UltraWindow";
constexpr wchar_t kWindowTitle[] = L"2048 · 原生极速版";
constexpr float kW = 620.0f;
constexpr float kH = 862.0f;
constexpr UINT_PTR kUiTimer = 1;
constexpr long long kMaxSpeed = 999999999LL;
// Above this autoplay speed a frame lasts less than one refresh interval, so
// move animations can no longer be perceived and are skipped entirely.
constexpr long long kAnimationMaxSpeed = 10;
constexpr double kAnimationSlideFraction = 0.70;
using SteadyClock = std::chrono::steady_clock;

// Board geometry (all values are in design pixels).
constexpr float kBoardX = 38.0f;
constexpr float kBoardY = 186.0f;
constexpr float kBoardSize = 544.0f;
constexpr float kBoardRadius = 22.0f;
constexpr float kPad = 16.0f;
constexpr float kGap = 12.0f;
constexpr float kTileSize = 119.0f;

// Speed stops. 0 is the special uncapped/∞ mode.
constexpr long long kSpeedPresets[] = {
    1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128,
    192, 256, 384, 512, 768, 1024, 2048, 4096, 8192, 0,
};
constexpr int kSpeedPresetCount = static_cast<int>(sizeof(kSpeedPresets) / sizeof(kSpeedPresets[0]));

enum ControlId {
    CtrlNone = -1,
    CtrlPause = 1,
    CtrlRestart = 2,
    CtrlMode = 3,
    CtrlMinus = 4,
    CtrlPlus = 5,
    CtrlSlider = 6,
    CtrlSpeedDisplay = 7,
    CtrlEditor = 8,
};

inline Color rgb(uint32_t value, BYTE alpha = 255) {
    return Color(alpha, static_cast<BYTE>((value >> 16) & 0xFF),
                 static_cast<BYTE>((value >> 8) & 0xFF),
                 static_cast<BYTE>(value & 0xFF));
}

inline Color mixColor(const Color& a, const Color& b, float t) {
    t = std::max(0.0f, std::min(1.0f, t));
    auto mixChannel = [t](BYTE x, BYTE y) -> BYTE {
        return static_cast<BYTE>(std::lround(x + (y - x) * t));
    };
    return Color(a.GetA(), mixChannel(a.GetR(), b.GetR()), mixChannel(a.GetG(), b.GetG()),
                 mixChannel(a.GetB(), b.GetB()));
}

inline Color lighten(const Color& c, float t) {
    return mixColor(c, Color(255, 255, 255, 255), t);
}

inline Color darken(const Color& c, float t) {
    return mixColor(c, Color(0, 0, 0, 255), t);
}

std::wstring formatNumber(uint64_t value) {
    std::wstring digits = std::to_wstring(value);
    std::wstring result;
    const int n = static_cast<int>(digits.size());
    for (int i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) result.push_back(L',');
        result.push_back(digits[static_cast<size_t>(i)]);
    }
    return result;
}

std::wstring formatRate(double rate) {
    if (rate >= 1000.0) return formatNumber(static_cast<uint64_t>(std::llround(rate)));
    wchar_t buffer[32] = {};
    std::swprintf(buffer, 32, L"%.1f", rate < 0.05 ? 0.0 : rate);
    return buffer;
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

struct Settings {
    uint64_t best = 0;
    long long speed = 8;
    bool autoMode = true;
};

std::filesystem::path settingsFilePath() {
    wchar_t buffer[1024] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, 1024);
    if (length == 0 || length >= 1024) return std::filesystem::path(L"2048-settings.ini");
    return std::filesystem::path(buffer) / L"Native2048" / L"settings.ini";
}

Settings loadSettings(const std::filesystem::path& path) {
    Settings settings;
    try {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t equals = line.find('=');
            if (equals == std::string::npos) continue;
            const std::string key = line.substr(0, equals);
            const std::string value = line.substr(equals + 1);
            try {
                if (key == "best") {
                    settings.best = std::stoull(value);
                } else if (key == "speed") {
                    const long long parsed = std::stoll(value);
                    if (parsed >= 0 && parsed <= kMaxSpeed) settings.speed = parsed;
                } else if (key == "auto") {
                    settings.autoMode = std::stoi(value) != 0;
                }
            } catch (...) {
                // Ignore a malformed individual line.
            }
        }
    } catch (...) {
        // Missing or unreadable settings simply means defaults.
    }
    return settings;
}

void saveSettings(const std::filesystem::path& path, const Settings& settings) {
    try {
        if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::trunc);
        if (!out) return;
        out << "best=" << settings.best << "\n";
        out << "speed=" << settings.speed << "\n";
        out << "auto=" << (settings.autoMode ? 1 : 0) << "\n";
    } catch (...) {
        // Persistence is best-effort; gameplay must never be interrupted.
    }
}

// ---------------------------------------------------------------------------
// Fonts
// ---------------------------------------------------------------------------

const wchar_t* pickFamily(const wchar_t* const* names, int count, const wchar_t* fallback) {
    for (int i = 0; i < count; ++i) {
        FontFamily family(names[i]);
        if (family.GetLastStatus() == Ok) return names[i];
    }
    return fallback;
}

const wchar_t* pickUiFamily() {
    static const wchar_t* names[] = {L"Microsoft YaHei UI", L"Microsoft YaHei", L"SimHei", L"Segoe UI"};
    return pickFamily(names, 4, L"Segoe UI");
}

const wchar_t* pickNumericFamily() {
    static const wchar_t* names[] = {L"Segoe UI", L"Arial", L"Tahoma"};
    return pickFamily(names, 3, L"Segoe UI");
}

struct Fonts {
    FontFamily ui;
    FontFamily numeric;
    std::vector<std::unique_ptr<Font>> storage;

    Font* title = nullptr;
    Font* subtitle = nullptr;
    Font* scoreLabel = nullptr;
    Font* scoreValue = nullptr;
    Font* scoreValueSmall = nullptr;
    Font* scoreValueTiny = nullptr;
    Font* status = nullptr;
    Font* statusSmall = nullptr;
    Font* speedLabel = nullptr;
    Font* speedValue = nullptr;
    Font* speedValueSmall = nullptr;
    Font* speedValueTiny = nullptr;
    Font* button = nullptr;
    Font* hint = nullptr;
    Font* tiny = nullptr;
    Font* tile46 = nullptr;
    Font* tile42 = nullptr;
    Font* tile36 = nullptr;
    Font* tile32 = nullptr;
    Font* tile26 = nullptr;
    Font* tile21 = nullptr;
    Font* tile16 = nullptr;
    Font* overlayTitle = nullptr;
    Font* overlayScore = nullptr;
    Font* overlayHint = nullptr;
    Font* editorTitle = nullptr;
    Font* editorInput = nullptr;
    Font* editorHint = nullptr;
    Font* editorHintAccent = nullptr;

    Fonts() : ui(pickUiFamily()), numeric(pickNumericFamily()) {
        auto add = [this](const FontFamily& family, float size, int style) -> Font* {
            storage.push_back(std::make_unique<Font>(&family, size, style, UnitPixel));
            return storage.back().get();
        };
        title = add(numeric, 65.0f, FontStyleBold);
        subtitle = add(ui, 12.5f, FontStyleRegular);
        scoreLabel = add(ui, 11.0f, FontStyleRegular);
        scoreValue = add(numeric, 26.0f, FontStyleBold);
        scoreValueSmall = add(numeric, 21.0f, FontStyleBold);
        scoreValueTiny = add(numeric, 17.0f, FontStyleBold);
        status = add(ui, 12.5f, FontStyleBold);
        statusSmall = add(ui, 12.0f, FontStyleRegular);
        speedLabel = add(ui, 13.0f, FontStyleRegular);
        speedValue = add(ui, 14.0f, FontStyleBold);
        speedValueSmall = add(ui, 12.5f, FontStyleBold);
        speedValueTiny = add(ui, 11.0f, FontStyleBold);
        button = add(ui, 14.0f, FontStyleBold);
        hint = add(ui, 10.0f, FontStyleRegular);
        tiny = add(ui, 10.5f, FontStyleRegular);
        tile46 = add(numeric, 46.0f, FontStyleBold);
        tile42 = add(numeric, 42.0f, FontStyleBold);
        tile36 = add(numeric, 36.0f, FontStyleBold);
        tile32 = add(numeric, 32.0f, FontStyleBold);
        tile26 = add(numeric, 26.0f, FontStyleBold);
        tile21 = add(numeric, 21.0f, FontStyleBold);
        tile16 = add(numeric, 16.0f, FontStyleBold);
        overlayTitle = add(ui, 30.0f, FontStyleBold);
        overlayScore = add(ui, 17.0f, FontStyleBold);
        overlayHint = add(ui, 12.0f, FontStyleRegular);
        editorTitle = add(ui, 21.0f, FontStyleBold);
        editorInput = add(numeric, 25.0f, FontStyleBold);
        editorHint = add(ui, 12.0f, FontStyleRegular);
        editorHintAccent = add(ui, 12.0f, FontStyleBold);
    }
};

// ---------------------------------------------------------------------------
// Geometry and drawing helpers
// ---------------------------------------------------------------------------

inline RectF pauseRect() { return RectF(38.0f, 802.0f, 132.0f, 38.0f); }
inline RectF restartRect() { return RectF(180.0f, 802.0f, 112.0f, 38.0f); }
inline RectF modeRect() { return RectF(302.0f, 802.0f, 116.0f, 38.0f); }
inline RectF minusRect() { return RectF(88.0f, 748.0f, 36.0f, 36.0f); }
inline RectF speedValueRect() { return RectF(132.0f, 748.0f, 112.0f, 36.0f); }
inline RectF plusRect() { return RectF(252.0f, 748.0f, 36.0f, 36.0f); }
inline RectF sliderHitRect() { return RectF(300.0f, 744.0f, 286.0f, 50.0f); }
inline RectF boardRect() { return RectF(kBoardX, kBoardY, kBoardSize, kBoardSize); }
inline RectF editorRect() { return RectF(126.0f, 336.0f, 368.0f, 204.0f); }
inline float sliderX0() { return 306.0f; }
inline float sliderX1() { return 582.0f; }
inline float sliderY() { return 764.0f; }
constexpr float kSliderLeft = 306.0f;
constexpr float kSliderRight = 582.0f;
constexpr float kSliderCenterY = 764.0f;

bool inside(const RectF& rect, float x, float y) {
    return x >= rect.X && x <= rect.X + rect.Width && y >= rect.Y && y <= rect.Y + rect.Height;
}

void makeRoundedPath(GraphicsPath& path, const RectF& rect, float radius) {
    path.Reset();
    const float r = std::min(radius, std::min(rect.Width, rect.Height) * 0.5f);
    if (r <= 0.01f) {
        path.AddRectangle(rect);
        return;
    }
    path.AddArc(rect.X, rect.Y, r * 2.0f, r * 2.0f, 180.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - r * 2.0f, rect.Y, r * 2.0f, r * 2.0f, 270.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - r * 2.0f, rect.Y + rect.Height - r * 2.0f,
                r * 2.0f, r * 2.0f, 0.0f, 90.0f);
    path.AddArc(rect.X, rect.Y + rect.Height - r * 2.0f, r * 2.0f, r * 2.0f, 90.0f, 90.0f);
    path.CloseFigure();
}

void fillRound(Graphics& g, const RectF& rect, float radius, const Color& color) {
    SolidBrush brush(color);
    GraphicsPath path;
    makeRoundedPath(path, rect, radius);
    g.FillPath(&brush, &path);
}

void strokeRound(Graphics& g, const RectF& rect, float radius, float width, const Color& color) {
    Pen pen(color, width);
    GraphicsPath path;
    makeRoundedPath(path, rect, radius);
    g.DrawPath(&pen, &path);
}

void drawText(Graphics& g, const std::wstring& text, Font* font, const RectF& rect,
              const Color& color, StringAlignment hAlign = StringAlignmentNear) {
    SolidBrush brush(color);
    StringFormat format;
    format.SetAlignment(hAlign);
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    format.SetHotkeyPrefix(HotkeyPrefixNone);
    g.DrawString(text.c_str(), static_cast<INT>(text.size()), font, rect, &format, &brush);
}

RectF measureText(Graphics& g, const std::wstring& text, Font* font) {
    RectF layout(0.0f, 0.0f, 1600.0f, 240.0f);
    RectF bounds;
    StringFormat format;
    format.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
    format.SetAlignment(StringAlignmentNear);
    format.SetLineAlignment(StringAlignmentCenter);
    g.MeasureString(text.c_str(), static_cast<INT>(text.size()), font, layout, &format, &bounds);
    return bounds;
}

struct TileStyle {
    uint32_t base;
    uint32_t text;
};

TileStyle tileStyleFor(int exponent) {
    switch (exponent) {
        case 1:  return {0xEEE4DA, 0x65594F};
        case 2:  return {0xEDE0C8, 0x65594F};
        case 3:  return {0xF2B179, 0xFFFAF2};
        case 4:  return {0xF59563, 0xFFFAF2};
        case 5:  return {0xF67C5F, 0xFFFAF2};
        case 6:  return {0xF65E3B, 0xFFFAF2};
        case 7:  return {0xEDCF72, 0xFFFAF2};
        case 8:  return {0xEDCC61, 0xFFFAF2};
        case 9:  return {0xEDC850, 0xFFFAF2};
        case 10: return {0xEDC53F, 0xFFFAF2};
        case 11: return {0xEDC22E, 0xFFFAF2};
        case 12: return {0x8A78E8, 0xFFFAF2};
        case 13: return {0x5C9FE8, 0xFFFAF2};
        case 14: return {0x39B9A3, 0xFFFAF2};
        case 15: return {0x97C95B, 0xFFFAF2};
        case 16: return {0xE27BB5, 0xFFFAF2};
        default: break;
    }
    static const uint32_t extra[] = {0x9A86F0, 0x58A4EB, 0x35B8A0, 0xA4D05C, 0xE37FB9};
    return {extra[static_cast<size_t>(exponent - 17) % 5], 0xFFFAF2};
}

Font* tileFontFor(Fonts& fonts, int exponent) {
    if (exponent >= 17) return fonts.tile16;
    if (exponent >= 13) return fonts.tile21;
    if (exponent >= 12) return fonts.tile26;
    if (exponent >= 10) return fonts.tile32;
    if (exponent >= 7) return fonts.tile36;
    if (exponent == 6) return fonts.tile42;
    return fonts.tile46;
}

void drawTile(Graphics& g, Fonts& fonts, int exponent, float x, float y) {
    const RectF rect(x, y, kTileSize, kTileSize);
    if (exponent == 0) {
        fillRound(g, rect, 12.0f, rgb(0x28303D));
        strokeRound(g, rect, 12.0f, 1.0f, rgb(0x303A49));
        return;
    }
    const TileStyle style = tileStyleFor(exponent);
    const Color base = rgb(style.base);
    const Color top = lighten(base, 0.10f);
    const Color bottom = darken(base, 0.07f);
    LinearGradientBrush gradient(rect, top, bottom, LinearGradientModeVertical);
    GraphicsPath path;
    makeRoundedPath(path, rect, 12.0f);
    g.FillPath(&gradient, &path);

    if (exponent >= 11) {
        Pen glow(rgb(0xFFE3A0, 62), 2.4f);
        g.DrawPath(&glow, &path);
    }
    // A tiny top highlight gives the tile a tactile, raised feel.
    Pen highlight(Color(35, 255, 255, 255), 1.0f);
    g.DrawLine(&highlight, x + 14.0f, y + 1.5f, x + kTileSize - 14.0f, y + 1.5f);

    const std::wstring text = std::to_wstring(tileValue(exponent));
    drawText(g, text, tileFontFor(fonts, exponent), rect, rgb(style.text), StringAlignmentCenter);
}

void drawTileScaled(Graphics& g, Fonts& fonts, int exponent, float x, float y, float scale) {
    if (std::fabs(scale - 1.0f) < 0.001f) {
        drawTile(g, fonts, exponent, x, y);
        return;
    }
    const GraphicsState state = g.Save();
    const float centerX = x + kTileSize * 0.5f;
    const float centerY = y + kTileSize * 0.5f;
    g.TranslateTransform(centerX, centerY);
    g.ScaleTransform(scale, scale);
    g.TranslateTransform(-centerX, -centerY);
    drawTile(g, fonts, exponent, x, y);
    g.Restore(state);
}

struct AnimTile {
    uint8_t source = 0;
    uint8_t destination = 0;
    uint8_t exponent = 0;
};

struct MoveAnimation {
    int count = 0;
    AnimTile tiles[16];
    uint16_t mergedMask = 0;
    int spawnIndex = -1;
    double durationMs = 100.0;
    SteadyClock::time_point started;
};

int animationSourceCell(int direction, int line, int offset) {
    switch (direction) {
        case kLeft: return line * 4 + offset;
        case kRight: return line * 4 + (3 - offset);
        case kUp: return offset * 4 + line;
        default: return (3 - offset) * 4 + line;  // kDown
    }
}

int animationDestinationCell(int direction, int line, int slot) {
    switch (direction) {
        case kLeft: return line * 4 + slot;
        case kRight: return line * 4 + (3 - slot);
        case kUp: return slot * 4 + line;
        default: return (3 - slot) * 4 + line;  // kDown
    }
}

inline float tileXForCell(int cell) {
    return kBoardX + kPad + static_cast<float>(cell & 3) * (kTileSize + kGap);
}

inline float tileYForCell(int cell) {
    return kBoardY + kPad + static_cast<float>(cell >> 2) * (kTileSize + kGap);
}

// ---------------------------------------------------------------------------
// Application
// ---------------------------------------------------------------------------

struct App {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    std::unique_ptr<GameWorker> worker;
    Fonts* fonts = nullptr;
    Settings settings;
    std::filesystem::path settingsPath;

    Snapshot snapshot;
    long long uiSpeed = 8;
    bool speedPending = false;

    int hoverId = CtrlNone;
    bool trackingMouse = false;
    bool draggingSlider = false;
    float mouseX = -1.0f;
    float mouseY = -1.0f;

    bool editingSpeed = false;
    bool speedEditNeedsFresh = false;
    std::wstring speedInput;

    float viewScale = 1.0f;
    float viewOffsetX = 0.0f;
    float viewOffsetY = 0.0f;

    HDC memoryDC = nullptr;
    HBITMAP memoryBitmap = nullptr;
    HBITMAP oldBitmap = nullptr;
    int memoryWidth = 0;
    int memoryHeight = 0;

    ULONGLONG settingsDirtyAt = 0;
    bool shutDown = false;
    int exitCode = 0;

    MoveAnimation animation;
    bool animationActive = false;
    double animationOverrideMs = 0.0;

    ~App() {
        shutdown();
    }

    // ----- geometry / state helpers --------------------------------------

    int hitTest(float logicalX, float logicalY) const {
        if (editingSpeed) {
            return inside(editorRect(), logicalX, logicalY) ? CtrlEditor : CtrlNone;
        }
        if (inside(pauseRect(), logicalX, logicalY)) return CtrlPause;
        if (inside(restartRect(), logicalX, logicalY)) return CtrlRestart;
        if (inside(modeRect(), logicalX, logicalY)) return CtrlMode;
        if (inside(minusRect(), logicalX, logicalY)) return CtrlMinus;
        if (inside(plusRect(), logicalX, logicalY)) return CtrlPlus;
        if (inside(speedValueRect(), logicalX, logicalY)) return CtrlSpeedDisplay;
        if (inside(sliderHitRect(), logicalX, logicalY)) return CtrlSlider;
        return CtrlNone;
    }

    void updateView() {
        RECT client;
        GetClientRect(hwnd, &client);
        const float width = static_cast<float>(std::max<LONG>(1, client.right));
        const float height = static_cast<float>(std::max<LONG>(1, client.bottom));
        viewScale = std::min(width / kW, height / kH);
        viewOffsetX = (width - kW * viewScale) * 0.5f;
        viewOffsetY = (height - kH * viewScale) * 0.5f;
    }

    void pixelToLogical(int px, int py, float& lx, float& ly) const {
        lx = (static_cast<float>(px) - viewOffsetX) / viewScale;
        ly = (static_cast<float>(py) - viewOffsetY) / viewScale;
    }

    void recreateBackbuffer() {
        RECT client;
        GetClientRect(hwnd, &client);
        const int width = std::max<int>(1, client.right - client.left);
        const int height = std::max<int>(1, client.bottom - client.top);
        if (memoryDC && width == memoryWidth && height == memoryHeight) return;
        if (memoryDC) {
            SelectObject(memoryDC, oldBitmap);
            DeleteDC(memoryDC);
            DeleteObject(memoryBitmap);
            memoryDC = nullptr;
            memoryBitmap = nullptr;
            oldBitmap = nullptr;
        }
        HDC screen = GetDC(hwnd);
        memoryDC = CreateCompatibleDC(screen);
        memoryBitmap = CreateCompatibleBitmap(screen, width, height);
        oldBitmap = static_cast<HBITMAP>(SelectObject(memoryDC, memoryBitmap));
        ReleaseDC(hwnd, screen);
        memoryWidth = width;
        memoryHeight = height;
    }

    void invalidate() const {
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    bool animationsEnabledFor(const Snapshot& state) const {
        if (!state.autoMode) {
            // Manual moves are paced by the player, so they always animate.
            return true;
        }
        return uiSpeed > 0 && uiSpeed <= kAnimationMaxSpeed;
    }

    bool tryStartAnimation(const Snapshot& previous, const Snapshot& next) {
        if (next.round != previous.round || next.moves != previous.moves + 1) return false;
        if (next.version != previous.version + 1) return false;
        if (next.lastMove < kLeft || next.lastMove > kDown) return false;
        if (next.previousBoard != previous.board) return false;
        if (next.lastSpawn < 0 || next.lastSpawn >= 16) return false;
        if (!animationsEnabledFor(next)) return false;

        // Validate that the new board is exactly the old board moved in the
        // recorded direction plus one spawned tile. This guards the animation
        // against skipped frames (for example while the UI thread was busy).
        const Direction direction = static_cast<Direction>(next.lastMove);
        const Board expected = applyMove(previous.board, direction).board;
        if (exponentAt(expected, next.lastSpawn) != 0) return false;
        if (exponentAt(next.board, next.lastSpawn) == 0) return false;
        for (int cell = 0; cell < 16; ++cell) {
            if (cell == next.lastSpawn) continue;
            if (exponentAt(next.board, cell) != exponentAt(expected, cell)) return false;
        }

        MoveAnimation built;
        built.spawnIndex = next.lastSpawn;
        for (int line = 0; line < 4; ++line) {
            int sourceCells[4] = {0, 0, 0, 0};
            int values[4] = {0, 0, 0, 0};
            int count = 0;
            for (int offset = 0; offset < 4; ++offset) {
                const int cell = animationSourceCell(next.lastMove, line, offset);
                const int exponent = exponentAt(previous.board, cell);
                if (exponent != 0) {
                    sourceCells[count] = cell;
                    values[count] = exponent;
                    ++count;
                }
            }
            int input = 0;
            int slot = 0;
            while (input < count) {
                const int destination = animationDestinationCell(next.lastMove, line, slot++);
                built.tiles[built.count++] = {
                    static_cast<uint8_t>(sourceCells[input]),
                    static_cast<uint8_t>(destination),
                    static_cast<uint8_t>(values[input]),
                };
                if (input + 1 < count && values[input] == values[input + 1]) {
                    built.tiles[built.count++] = {
                        static_cast<uint8_t>(sourceCells[input + 1]),
                        static_cast<uint8_t>(destination),
                        static_cast<uint8_t>(values[input + 1]),
                    };
                    built.mergedMask |= static_cast<uint16_t>(1u << destination);
                    input += 2;
                } else {
                    ++input;
                }
            }
        }
        if (built.count == 0) return false;

        double duration = 102.0;
        if (next.autoMode) {
            const double intervalMs = uiSpeed > 0 ? 1000.0 / static_cast<double>(uiSpeed) : 125.0;
            duration = std::min(140.0, std::max(92.0, intervalMs * 0.68));
        }
        if (animationOverrideMs > 0.0) duration = animationOverrideMs;
        built.durationMs = duration;
        built.started = SteadyClock::now();
        animation = built;
        animationActive = true;
        return true;
    }

    void tickAnimation() {
        if (!animationActive) return;
        if (!animationsEnabledFor(snapshot)) {
            animationActive = false;
            invalidate();
            return;
        }
        const double elapsed = std::chrono::duration<double, std::milli>(
                                   SteadyClock::now() - animation.started)
                                   .count();
        if (elapsed >= animation.durationMs) animationActive = false;
        invalidate();
    }

    void refreshFromWorker() {
        const Snapshot next = worker->snapshot();
        const bool changed = next.version != snapshot.version;
        if (speedPending) {
            if (next.speed == uiSpeed) speedPending = false;
        } else if (next.speed != uiSpeed) {
            uiSpeed = next.speed;
        }
        if (changed) {
            if (next.round == snapshot.round && next.moves == snapshot.moves + 1) {
                if (!tryStartAnimation(snapshot, next)) animationActive = false;
            } else if (next.round != snapshot.round || next.moves != snapshot.moves ||
                       !animationsEnabledFor(next)) {
                animationActive = false;
            }
            snapshot = next;
        }

        bool dirty = false;
        if (snapshot.best > settings.best) {
            settings.best = snapshot.best;
            dirty = true;
        }
        if (!speedPending && snapshot.speed != settings.speed) {
            settings.speed = snapshot.speed;
            dirty = true;
        }
        if (snapshot.autoMode != settings.autoMode) {
            settings.autoMode = snapshot.autoMode;
            dirty = true;
        }
        if (dirty) settingsDirtyAt = GetTickCount64();
        const ULONGLONG now = GetTickCount64();
        if (settingsDirtyAt != 0 && now - settingsDirtyAt >= 400) {
            saveSettings(settingsPath, settings);
            settingsDirtyAt = 0;
        }
        if (changed) invalidate();
    }

    // ----- commands ------------------------------------------------------

    void changeSpeedTo(long long speed) {
        if (speed == uiSpeed) return;
        uiSpeed = speed;
        speedPending = true;
        if (animationActive && !animationsEnabledFor(snapshot)) animationActive = false;
        worker->setSpeed(speed);
        invalidate();
    }

    long long higherSpeed(long long current) const {
        if (current == 0) return 0;
        for (int i = 0; i < kSpeedPresetCount; ++i) {
            if (kSpeedPresets[i] != 0 && kSpeedPresets[i] > current) return kSpeedPresets[i];
        }
        return 0;
    }

    long long lowerSpeed(long long current) const {
        if (current == 0) return kSpeedPresets[kSpeedPresetCount - 2];
        long long best = 0;
        for (int i = 0; i < kSpeedPresetCount; ++i) {
            if (kSpeedPresets[i] != 0 && kSpeedPresets[i] < current) best = kSpeedPresets[i];
        }
        return best == 0 ? current : best;
    }

    bool canLower() const { return uiSpeed > 1; }
    bool canRaise() const { return uiSpeed != 0; }

    void stepSpeed(int direction) {
        const long long next = direction < 0 ? lowerSpeed(uiSpeed) : higherSpeed(uiSpeed);
        if (next != uiSpeed) changeSpeedTo(next);
    }

    void applySliderAt(float logicalX) {
        const float t = std::max(0.0f, std::min(1.0f, (logicalX - kSliderLeft) / (kSliderRight - kSliderLeft)));
        const int index = static_cast<int>(std::lround(t * static_cast<float>(kSpeedPresetCount - 1)));
        const long long target = kSpeedPresets[std::max(0, std::min(kSpeedPresetCount - 1, index))];
        if (target != uiSpeed) changeSpeedTo(target);
    }

    float sliderXForSpeed(long long speed) const {
        if (speed == 0) return kSliderRight;
        // Use the closest preset stop for custom values.
        int best = 0;
        double bestDistance = 1e300;
        for (int i = 0; i < kSpeedPresetCount - 1; ++i) {
            const double distance = std::fabs(std::log(static_cast<double>(speed)) -
                                              std::log(static_cast<double>(kSpeedPresets[i])));
            if (distance < bestDistance) {
                bestDistance = distance;
                best = i;
            }
        }
        return kSliderLeft + (kSliderRight - kSliderLeft) *
                                 (static_cast<float>(best) / static_cast<float>(kSpeedPresetCount - 1));
    }

    void beginSpeedEdit() {
        editingSpeed = true;
        speedEditNeedsFresh = true;
        speedInput.clear();
        hoverId = CtrlNone;
        invalidate();
    }

    void cancelSpeedEdit() {
        editingSpeed = false;
        speedInput.clear();
        invalidate();
    }

    void commitSpeedEdit() {
        if (!editingSpeed) return;
        long long parsed = 0;
        if (!speedInput.empty()) {
            for (wchar_t ch : speedInput) {
                if (ch < L'0' || ch > L'9') continue;
                parsed = parsed * 10 + static_cast<long long>(ch - L'0');
                if (parsed > kMaxSpeed) {
                    parsed = kMaxSpeed;
                    break;
                }
            }
        }
        editingSpeed = false;
        speedInput.clear();
        if (parsed != uiSpeed) changeSpeedTo(parsed);
        invalidate();
    }

    void activateControl(int id) {
        switch (id) {
            case CtrlPause:
                if (snapshot.gameOver) {
                    worker->restart();
                } else if (snapshot.autoMode) {
                    worker->togglePause();
                } else {
                    worker->setAutoMode(true);
                }
                break;
            case CtrlRestart:
                worker->restart();
                break;
            case CtrlMode:
                worker->toggleAutoMode();
                break;
            case CtrlMinus:
                stepSpeed(-1);
                break;
            case CtrlPlus:
                stepSpeed(1);
                break;
            case CtrlSpeedDisplay:
                beginSpeedEdit();
                break;
            default:
                break;
        }
        invalidate();
    }

    // ----- input ---------------------------------------------------------

    void onMouseMove(int px, int py) {
        float lx = 0.0f, ly = 0.0f;
        pixelToLogical(px, py, lx, ly);
        mouseX = lx;
        mouseY = ly;
        if (!trackingMouse) {
            TRACKMOUSEEVENT track{};
            track.cbSize = sizeof(track);
            track.dwFlags = TME_LEAVE;
            track.hwndTrack = hwnd;
            TrackMouseEvent(&track);
            trackingMouse = true;
        }
        if (draggingSlider) {
            applySliderAt(lx);
            return;
        }
        const int id = hitTest(lx, ly);
        if (id != hoverId) {
            hoverId = id;
            invalidate();
        }
    }

    void onMouseLeave() {
        trackingMouse = false;
        if (!draggingSlider && hoverId != CtrlNone) {
            hoverId = CtrlNone;
            invalidate();
        }
    }

    void onLButtonDown(int px, int py) {
        float lx = 0.0f, ly = 0.0f;
        pixelToLogical(px, py, lx, ly);
        SetFocus(hwnd);
        if (editingSpeed) {
            if (!inside(editorRect(), lx, ly)) commitSpeedEdit();
            return;
        }
        int id = hitTest(lx, ly);
        if (id == CtrlSlider) {
            draggingSlider = true;
            SetCapture(hwnd);
            hoverId = CtrlSlider;
            applySliderAt(lx);
            invalidate();
        } else if (id != CtrlNone) {
            activateControl(id);
        }
    }

    void onLButtonUp(int px, int py) {
        if (!draggingSlider) return;
        float lx = 0.0f, ly = 0.0f;
        pixelToLogical(px, py, lx, ly);
        applySliderAt(lx);
        draggingSlider = false;
        if (GetCapture() == hwnd) ReleaseCapture();
        invalidate();
    }

    void onKeyDown(WPARAM key) {
        if (editingSpeed) {
            if (key == VK_RETURN) commitSpeedEdit();
            else if (key == VK_ESCAPE) cancelSpeedEdit();
            return;
        }
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (ctrl || alt) return;  // leave Alt+F4, system shortcuts, etc. alone

        switch (key) {
            case VK_SPACE:
                if (snapshot.gameOver) worker->restart();
                else if (snapshot.autoMode) worker->togglePause();
                else worker->setAutoMode(true);
                break;
            case 'R':
                worker->restart();
                break;
            case 'M':
                worker->toggleAutoMode();
                break;
            case VK_LEFT:
            case 'A':
                if (!snapshot.autoMode) worker->manualMove(kLeft);
                break;
            case VK_RIGHT:
            case 'D':
                if (!snapshot.autoMode) worker->manualMove(kRight);
                break;
            case VK_UP:
            case 'W':
                if (!snapshot.autoMode) worker->manualMove(kUp);
                break;
            case VK_DOWN:
            case 'S':
                if (!snapshot.autoMode) worker->manualMove(kDown);
                break;
            case VK_OEM_MINUS:
            case VK_SUBTRACT:
                stepSpeed(-1);
                break;
            case VK_OEM_PLUS:
            case VK_ADD:
                stepSpeed(1);
                break;
            default:
                break;
        }
        invalidate();
    }

    void onChar(WPARAM character) {
        if (!editingSpeed) return;
        const wchar_t ch = static_cast<wchar_t>(character);
        if (ch >= L'0' && ch <= L'9') {
            if (speedEditNeedsFresh) {
                speedInput.clear();
                speedEditNeedsFresh = false;
            }
            if (speedInput.size() < 9) speedInput.push_back(ch);
        } else if (ch == 8) {  // backspace
            speedEditNeedsFresh = false;
            if (!speedInput.empty()) speedInput.pop_back();
        }
        invalidate();
    }

    // ----- window lifecycle ---------------------------------------------

    void initializeWindowSettings() {
        SetTimer(hwnd, kUiTimer, 16, nullptr);
        updateView();
        recreateBackbuffer();
        refreshFromWorker();
    }

    void onSize() {
        updateView();
        recreateBackbuffer();
        invalidate();
    }

    void onTimer() {
        refreshFromWorker();
        tickAnimation();
    }

    void shutdown() {
        if (shutDown) return;
        shutDown = true;
        if (hwnd) KillTimer(hwnd, kUiTimer);
        if (worker) {
            worker->stop();
            const Snapshot final = worker->snapshot();
            if (final.best > settings.best) settings.best = final.best;
            if (final.autoMode != settings.autoMode) settings.autoMode = final.autoMode;
            if (speedPending) {
                // The user's latest explicit choice wins on shutdown.
                settings.speed = uiSpeed;
            } else if (final.speed != settings.speed) {
                settings.speed = final.speed;
            }
            saveSettings(settingsPath, settings);
        }
        if (memoryDC) {
            SelectObject(memoryDC, oldBitmap);
            DeleteDC(memoryDC);
            DeleteObject(memoryBitmap);
            memoryDC = nullptr;
            memoryBitmap = nullptr;
            oldBitmap = nullptr;
        }
    }

    void applyWindowChrome();

    // ----- painting ------------------------------------------------------

    void paintControls(Graphics& g, Fonts& f);
    void paintBoard(Graphics& g, Fonts& f);
    void paintHeader(Graphics& g, Fonts& f);
    void paintEditor(Graphics& g, Fonts& f);
    void render(Graphics& g);
    void onPaint();
};

void App::applyWindowChrome() {
    const BOOL dark = TRUE;
    const UINT useDark = 20;
    DwmSetWindowAttribute(hwnd, useDark, &dark, sizeof(dark));
    const COLORREF caption = RGB(16, 19, 26);
    const COLORREF textColor = RGB(242, 237, 228);
    const COLORREF borderColor = RGB(39, 46, 60);
    const UINT captionAttr = 35;
    const UINT textAttr = 36;
    const UINT borderAttr = 34;
    DwmSetWindowAttribute(hwnd, captionAttr, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, textAttr, &textColor, sizeof(textColor));
    DwmSetWindowAttribute(hwnd, borderAttr, &borderColor, sizeof(borderColor));
}

void App::paintHeader(Graphics& g, Fonts& f) {
    // Brand title in a warm gradient.
    {
        LinearGradientBrush titleBrush(RectF(34.0f, 9.0f, 300.0f, 84.0f), rgb(0xFFDDA2), rgb(0xEF955C),
                                      LinearGradientModeVertical);
        StringFormat format;
        format.SetAlignment(StringAlignmentNear);
        format.SetLineAlignment(StringAlignmentCenter);
        format.SetFormatFlags(StringFormatFlagsNoWrap);
        g.DrawString(L"2048", 4, f.title, RectF(34.0f, 8.0f, 300.0f, 84.0f), &format, &titleBrush);
    }
    drawText(g, L"原生 C++ · 高性能 2048 可视化版", f.subtitle, RectF(39.0f, 91.0f, 300.0f, 22.0f),
             rgb(0x929EB1));

    const float cardWidth = 114.0f;
    const float cardGap = 12.0f;
    const float right = 582.0f;
    const float cardTop = 28.0f;
    const float cardHeight = 82.0f;
    const RectF scoreCard(right - 2 * cardWidth - cardGap, cardTop, cardWidth, cardHeight);
    const RectF bestCard(right - cardWidth, cardTop, cardWidth, cardHeight);

    auto drawCard = [&](const RectF& rect, const std::wstring& label, const std::wstring& value,
                        bool accent) {
        fillRound(g, rect, 15.0f, rgb(0x1A202B));
        strokeRound(g, rect, 15.0f, 1.0f, rgb(0x2D3646));
        drawText(g, label, f.scoreLabel, RectF(rect.X, rect.Y + 8.0f, rect.Width, 17.0f),
                 accent ? rgb(0xC6A67D) : rgb(0x8995A8), StringAlignmentCenter);
        Font* valueFont = f.scoreValue;
        if (value.size() > 7) valueFont = f.scoreValueSmall;
        if (value.size() > 10) valueFont = f.scoreValueTiny;
        drawText(g, value, valueFont, RectF(rect.X + 4.0f, rect.Y + 26.0f, rect.Width - 8.0f, 46.0f),
                 accent ? rgb(0xF4BC7B) : rgb(0xF5F1E9), StringAlignmentCenter);
    };
    drawCard(scoreCard, L"得分", formatNumber(snapshot.score), false);
    drawCard(bestCard, L"最高分", formatNumber(std::max(snapshot.best, settings.best)), true);
}

void App::paintBoard(Graphics& g, Fonts& f) {
    // Soft drop shadow under the board.
    fillRound(g, RectF(kBoardX, kBoardY + 8.0f, kBoardSize, kBoardSize), kBoardRadius, rgb(0x05070B, 150));
    fillRound(g, boardRect(), kBoardRadius, rgb(0x1C222E));
    strokeRound(g, boardRect(), kBoardRadius, 1.0f, rgb(0x333D4D));

    const bool animationAllowed = animationActive && animationsEnabledFor(snapshot);
    double animationT = 1.0;
    if (animationAllowed) {
        const double elapsed = std::chrono::duration<double, std::milli>(
                                   SteadyClock::now() - animation.started)
                                   .count();
        animationT = std::max(0.0, std::min(1.0, elapsed / animation.durationMs));
    }
    const bool animatingFrame = animationAllowed && animationT < 1.0;

    if (animatingFrame && animationT < kAnimationSlideFraction) {
        // Slide phase: every tile of the previous board glides from its old
        // cell to its destination. A merging pair overlaps at the end of this
        // phase and is then replaced by the merged tile in the pop phase.
        // The empty grid is drawn first so cells do not vanish while sliding.
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                drawTile(g, f, 0, tileXForCell(row * 4 + column), tileYForCell(row * 4 + column));
            }
        }
        const double u = animationT / kAnimationSlideFraction;
        const double eased = 1.0 - (1.0 - u) * (1.0 - u);  // ease-out quad
        for (int i = 0; i < animation.count; ++i) {
            const AnimTile& tile = animation.tiles[i];
            const float fromX = tileXForCell(tile.source);
            const float fromY = tileYForCell(tile.source);
            const float toX = tileXForCell(tile.destination);
            const float toY = tileYForCell(tile.destination);
            const float x = static_cast<float>(fromX + (toX - fromX) * eased);
            const float y = static_cast<float>(fromY + (toY - fromY) * eased);
            drawTile(g, f, tile.exponent, x, y);
        }
    } else if (animatingFrame) {
        // Pop phase: merged tiles and the newly spawned tile spring into
        // place while all other tiles are already at rest.
        const double u = (animationT - kAnimationSlideFraction) / (1.0 - kAnimationSlideFraction);
        const double back = 1.0 + 2.2 * std::pow(u - 1.0, 3.0) + 1.2 * std::pow(u - 1.0, 2.0);
        for (int cell = 0; cell < 16; ++cell) {
            const int exponent = exponentAt(snapshot.board, cell);
            if (exponent == 0) {
                drawTile(g, f, 0, tileXForCell(cell), tileYForCell(cell));
                continue;
            }
            float scale = 1.0f;
            if ((animation.mergedMask & static_cast<uint16_t>(1u << cell)) != 0) {
                scale = static_cast<float>(0.82 + 0.18 * back);
            } else if (cell == animation.spawnIndex) {
                scale = static_cast<float>(0.58 + 0.42 * back);
            }
            drawTileScaled(g, f, exponent, tileXForCell(cell), tileYForCell(cell), scale);
        }
    } else {
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                const float x = kBoardX + kPad + static_cast<float>(column) * (kTileSize + kGap);
                const float y = kBoardY + kPad + static_cast<float>(row) * (kTileSize + kGap);
                drawTile(g, f, exponentAt(snapshot.board, row * 4 + column), x, y);
            }
        }
    }

    if (snapshot.gameOver && !animatingFrame) {
        GraphicsPath clip;
        makeRoundedPath(clip, boardRect(), kBoardRadius);
        g.SetClip(&clip, CombineModeReplace);
        SolidBrush dim(rgb(0x080B11, 172));
        g.FillRectangle(&dim, boardRect());
        g.ResetClip();

        const RectF panel(132.0f, 370.0f, 356.0f, 178.0f);
        fillRound(g, RectF(panel.X, panel.Y + 6.0f, panel.Width, panel.Height), 20.0f, rgb(0x05070B, 150));
        fillRound(g, panel, 20.0f, rgb(0x1A212D));
        strokeRound(g, panel, 20.0f, 1.2f, rgb(0x3F4A5E));
        drawText(g, L"本局结束", f.overlayTitle, RectF(panel.X, panel.Y + 17.0f, panel.Width, 41.0f),
                 rgb(0xF8F2E9), StringAlignmentCenter);
        drawText(g, L"得分  " + formatNumber(snapshot.score), f.overlayScore,
                 RectF(panel.X, panel.Y + 65.0f, panel.Width, 28.0f), rgb(0xF3B56F),
                 StringAlignmentCenter);
        const std::wstring hint = L"按 R / 空格 或点击「开始新局」";
        drawText(g, hint, f.overlayHint, RectF(panel.X, panel.Y + 120.0f, panel.Width, 24.0f),
                 rgb(0xA1ADBF), StringAlignmentCenter);
    }
}

void App::paintControls(Graphics& g, Fonts& f) {
    // ---- status line ---------------------------------------------------
    Color pillColor = rgb(0x6BD4A5);
    std::wstring pillText = L"自动运行中";
    if (snapshot.gameOver) {
        pillColor = rgb(0xF1957E);
        pillText = L"本局结束";
    } else if (!snapshot.autoMode) {
        pillColor = rgb(0x77A9FF);
        pillText = L"手动模式";
    } else if (snapshot.paused) {
        pillColor = rgb(0xF0C36A);
        pillText = L"已暂停";
    } else if (uiSpeed == 0) {
        pillColor = rgb(0xF3B56F);
        pillText = L"∞ 极速运行中";
    }
    const RectF pill(38.0f, 145.0f, 152.0f, 28.0f);
    fillRound(g, pill, 14.0f, Color(30, pillColor.GetR(), pillColor.GetG(), pillColor.GetB()));
    strokeRound(g, pill, 14.0f, 1.0f, Color(70, pillColor.GetR(), pillColor.GetG(), pillColor.GetB()));
    SolidBrush dotBrush(pillColor);
    g.FillEllipse(&dotBrush, pill.X + 13.0f, pill.Y + 10.0f, 8.0f, 8.0f);
    drawText(g, pillText, f.status, RectF(pill.X + 27.0f, pill.Y, pill.Width - 34.0f, pill.Height),
             pillColor);

    std::wstring statusRight;
    if (snapshot.gameOver) {
        statusRight = L"按 R / 空格 或点击「开始新局」";
    } else if (!snapshot.autoMode) {
        statusRight = L"方向键 / WASD 移动 · 第 " + formatNumber(snapshot.moves) + L" 步";
    } else if (snapshot.paused) {
        statusRight = L"第 " + formatNumber(snapshot.moves) + L" 步 · 按空格继续";
    } else {
        statusRight = L"第 " + formatNumber(snapshot.moves) + L" 步 · 实测 " +
                      formatRate(snapshot.actualRate) + L" 步/秒";
    }
    drawText(g, statusRight, f.statusSmall, RectF(200.0f, 145.0f, 382.0f, 28.0f), rgb(0x98A4B7),
             StringAlignmentFar);

    // ---- speed row -----------------------------------------------------
    drawText(g, L"速度", f.speedLabel, RectF(38.0f, 748.0f, 44.0f, 36.0f), rgb(0x9AA6B9));

    auto drawSmallIconButton = [&](const RectF& rect, bool plus, bool enabled, bool hovered) {
        fillRound(g, rect, 10.0f, hovered && enabled ? rgb(0x2B3545) : rgb(0x1F2632));
        strokeRound(g, rect, 10.0f, 1.0f, hovered && enabled ? rgb(0x4C5B72) : rgb(0x303B4C));
        const Color foreground = enabled ? rgb(0xE8EDF5) : rgb(0x556174);
        SolidBrush brush(foreground);
        const float cx = rect.X + rect.Width * 0.5f;
        const float cy = rect.Y + rect.Height * 0.5f;
        g.FillRectangle(&brush, cx - 6.0f, cy - 1.25f, 12.0f, 2.5f);
        if (plus) g.FillRectangle(&brush, cx - 1.25f, cy - 6.0f, 2.5f, 12.0f);
    };
    drawSmallIconButton(minusRect(), false, canLower(), hoverId == CtrlMinus);
    drawSmallIconButton(plusRect(), true, canRaise(), hoverId == CtrlPlus);

    // Speed value / direct-entry button
    {
        const RectF rect = speedValueRect();
        const bool hovered = hoverId == CtrlSpeedDisplay;
        fillRound(g, rect, 10.0f, rgb(0x171D27));
        strokeRound(g, rect, 10.0f, 1.1f, hovered ? rgb(0xB68B5D) : rgb(0x303B4C));

        std::wstring label;
        bool longForm = uiSpeed > 0 && uiSpeed <= 65536;
        if (uiSpeed == 0) {
            label = L"∞ 极速";
        } else if (longForm) {
            label = formatNumber(static_cast<uint64_t>(uiSpeed)) + L" 步/秒";
        } else {
            label = formatNumber(static_cast<uint64_t>(uiSpeed)) + L"/秒";
        }
        Font* font = f.speedValue;
        const float available = rect.Width - 12.0f;
        if (measureText(g, label, font).Width > available) font = f.speedValueSmall;
        if (measureText(g, label, font).Width > available) font = f.speedValueTiny;
        drawText(g, label, font, rect, hovered ? rgb(0xFFDCA7) : rgb(0xF3BE80), StringAlignmentCenter);
        // Small underline hint when hovered.
        if (hovered) {
            SolidBrush underline(rgb(0xF3B56F, 170));
            g.FillRectangle(&underline, rect.X + rect.Width * 0.5f - 17.0f, rect.Y + rect.Height - 6.5f,
                            34.0f, 1.4f);
        }
    }

    // Slider
    {
        const float knobX = sliderXForSpeed(uiSpeed);
        const Color inactive = rgb(0x343E4E);
        const Color accent = rgb(0xF3B56F);
        auto drawTrack = [&](float x1, float x2, const Color& color, float width) {
            if (x2 <= x1) return;
            Pen pen(color, width);
            pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawLine(&pen, x1, kSliderCenterY, x2, kSliderCenterY);
        };
        drawTrack(kSliderLeft, kSliderRight, inactive, 4.0f);
        if (knobX > kSliderLeft) drawTrack(kSliderLeft, knobX, accent, 4.0f);
        const bool active = hoverId == CtrlSlider || draggingSlider;
        if (active) {
            SolidBrush halo(rgb(0xF3B56F, 38));
            g.FillEllipse(&halo, knobX - 11.0f, kSliderCenterY - 11.0f, 22.0f, 22.0f);
        }
        SolidBrush knob(rgb(active ? 0xFFE2B8 : 0xFFF4E3));
        g.FillEllipse(&knob, knobX - 7.5f, kSliderCenterY - 7.5f, 15.0f, 15.0f);
        Pen knobRing(accent, 2.0f);
        g.DrawEllipse(&knobRing, knobX - 7.5f, kSliderCenterY - 7.5f, 15.0f, 15.0f);
        drawText(g, L"1", f.tiny, RectF(kSliderLeft, 776.0f, 24.0f, 15.0f), rgb(0x778396));
        drawText(g, L"∞", f.tiny, RectF(kSliderRight - 24.0f, 774.0f, 24.0f, 17.0f), rgb(0x9DA9BA),
                 StringAlignmentFar);
    }

    // ---- action buttons ------------------------------------------------
    {
        const bool actionStarts = snapshot.gameOver || !snapshot.autoMode || snapshot.paused;
        const RectF rect = pauseRect();
        const bool hovered = hoverId == CtrlPause;
        const Color base = actionStarts ? rgb(0x76D3A8) : rgb(0xF3B56F);
        const Color buttonColor = hovered ? lighten(base, 0.14f) : base;
        fillRound(g, rect, 11.0f, buttonColor);
        SolidBrush icon(darken(base, 0.68f));
        const float ix = rect.X + 20.0f;
        const float iy = rect.Y + rect.Height * 0.5f;
        if (actionStarts) {
            PointF points[3] = {PointF(ix, iy - 7.5f), PointF(ix, iy + 7.5f), PointF(ix + 11.0f, iy)};
            g.FillPolygon(&icon, points, 3);
        } else {
            g.FillRectangle(&icon, ix, iy - 7.0f, 4.0f, 14.0f);
            g.FillRectangle(&icon, ix + 8.0f, iy - 7.0f, 4.0f, 14.0f);
        }
        const std::wstring label = snapshot.gameOver
                                       ? L"开始新局"
                                       : (!snapshot.autoMode ? L"开启自动"
                                                             : (snapshot.paused ? L"继续" : L"暂停"));
        drawText(g, label, f.button, RectF(rect.X + 39.0f, rect.Y, rect.Width - 48.0f, rect.Height),
                 rgb(0x1B2028));
    }
    {
        const RectF rect = restartRect();
        const bool hovered = hoverId == CtrlRestart;
        fillRound(g, rect, 11.0f, hovered ? rgb(0x273142) : rgb(0x1F2632));
        strokeRound(g, rect, 11.0f, 1.0f, hovered ? rgb(0x48576D) : rgb(0x323D4E));
        drawText(g, L"重新开始", f.button, rect, rgb(0xDDE3EC), StringAlignmentCenter);
    }
    {
        const RectF rect = modeRect();
        const bool hovered = hoverId == CtrlMode;
        fillRound(g, rect, 11.0f, hovered ? rgb(0x273142) : rgb(0x1F2632));
        strokeRound(g, rect, 11.0f, 1.0f, hovered ? rgb(0x48576D) : rgb(0x323D4E));
        drawText(g, snapshot.autoMode ? L"手动模式" : L"自动模式", f.button, rect, rgb(0xDDE3EC),
                 StringAlignmentCenter);
    }

    drawText(g, L"空格 暂停 · R 重开 · M 模式", f.hint, RectF(432.0f, 805.0f, 150.0f, 16.0f),
             rgb(0x7D899B));
    drawText(g, L"点击速度数值可输入任意值", f.hint, RectF(432.0f, 822.0f, 150.0f, 16.0f),
             rgb(0x7D899B));
}

void App::paintEditor(Graphics& g, Fonts& f) {
    if (!editingSpeed) return;
    SolidBrush dim(rgb(0x070A10, 168));
    g.FillRectangle(&dim, RectF(0.0f, 0.0f, kW, kH));

    const RectF panel = editorRect();
    fillRound(g, RectF(panel.X, panel.Y + 7.0f, panel.Width, panel.Height), 20.0f, rgb(0x020407, 150));
    fillRound(g, panel, 20.0f, rgb(0x1A212D));
    strokeRound(g, panel, 20.0f, 1.2f, rgb(0x47546A));

    drawText(g, L"自定义速度", f.editorTitle, RectF(panel.X, panel.Y + 16.0f, panel.Width, 32.0f),
             rgb(0xF8F2E9), StringAlignmentCenter);

    const RectF input(panel.X + 32.0f, panel.Y + 63.0f, panel.Width - 64.0f, 50.0f);
    fillRound(g, input, 12.0f, rgb(0x111620));
    strokeRound(g, input, 12.0f, 1.4f, rgb(0xC69562));

    if (speedInput.empty()) {
        drawText(g, L"输入步数/秒（0 = ∞）", f.editorHint, RectF(input.X + 14.0f, input.Y, input.Width - 28.0f, 50.0f),
                 rgb(0x69778B), StringAlignmentCenter);
    } else {
        drawText(g, speedInput, f.editorInput, RectF(input.X + 16.0f, input.Y, input.Width - 32.0f, 50.0f),
                 rgb(0xFFE5C0));
        const RectF bounds = measureText(g, speedInput, f.editorInput);
        const float cursorX = input.X + 16.0f + bounds.Width + 2.0f;
        SolidBrush cursor(rgb(0xF3B56F));
        g.FillRectangle(&cursor, std::min(cursorX, input.X + input.Width - 12.0f), input.Y + 12.0f,
                        2.3f, 26.0f);
    }

    drawText(g, L"留空或输入 0 = ∞ 不限速 · 范围 1–999999999", f.editorHint,
             RectF(panel.X, panel.Y + 127.0f, panel.Width, 22.0f), rgb(0x9CA9BC), StringAlignmentCenter);
    drawText(g, L"Enter 确认 · Esc 取消", f.editorHintAccent,
             RectF(panel.X, panel.Y + 153.0f, panel.Width, 22.0f), rgb(0xF3B56F), StringAlignmentCenter);
}

void App::render(Graphics& g) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);

    SolidBrush outside(rgb(0x090C12));
    g.FillRectangle(&outside, 0, 0, memoryWidth, memoryHeight);

    Matrix matrix(viewScale, 0.0f, 0.0f, viewScale, viewOffsetX, viewOffsetY);
    g.SetTransform(&matrix);
    g.SetClip(RectF(0.0f, 0.0f, kW, kH), CombineModeReplace);

    // Deep midnight backdrop with two barely-there coloured glows.
    LinearGradientBrush backdrop(RectF(0.0f, 0.0f, kW, kH), rgb(0x151A24), rgb(0x0E1118),
                                 LinearGradientModeVertical);
    g.FillRectangle(&backdrop, 0.0f, 0.0f, kW, kH);
    SolidBrush warmGlow(rgb(0xF3B56F, 11));
    g.FillEllipse(&warmGlow, 390.0f, -190.0f, 440.0f, 400.0f);
    SolidBrush coolGlow(rgb(0x6D9CFF, 9));
    g.FillEllipse(&coolGlow, -210.0f, 620.0f, 470.0f, 400.0f);

    Fonts& f = *fonts;
    paintHeader(g, f);
    paintBoard(g, f);
    paintControls(g, f);
    paintEditor(g, f);

    g.ResetClip();
}

void App::onPaint() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    if (memoryDC) {
        {
            Graphics g(memoryDC);
            render(g);
        }
        BitBlt(dc, 0, 0, memoryWidth, memoryHeight, memoryDC, 0, 0, SRCCOPY);
    }
    EndPaint(hwnd, &paint);
}

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const CREATESTRUCTW* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        app = static_cast<App*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        if (app) app->hwnd = hwnd;
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    if (!app) return DefWindowProcW(hwnd, message, wParam, lParam);

    switch (message) {
        case WM_ERASEBKGND:
            return 1;
        case WM_CREATE:
            app->initializeWindowSettings();
            return 0;
        case WM_SIZE:
            app->onSize();
            return 0;
        case WM_TIMER:
            if (wParam == kUiTimer) app->onTimer();
            return 0;
        case WM_PAINT:
            app->onPaint();
            return 0;
        case WM_MOUSEMOVE:
            app->onMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSELEAVE:
            app->onMouseLeave();
            return 0;
        case WM_LBUTTONDOWN:
            app->onLButtonDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_LBUTTONUP:
            app->onLButtonUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_CAPTURECHANGED:
            app->draggingSlider = false;
            return 0;
        case WM_KEYDOWN:
            app->onKeyDown(wParam);
            return 0;
        case WM_CHAR:
            app->onChar(wParam);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                POINT point;
                GetCursorPos(&point);
                ScreenToClient(hwnd, &point);
                float lx = 0.0f, ly = 0.0f;
                app->pixelToLogical(point.x, point.y, lx, ly);
                const int id = app->hitTest(lx, ly);
                if (id != CtrlNone && id != CtrlEditor) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        case WM_DESTROY:
            app->shutdown();
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Startup
// ---------------------------------------------------------------------------

struct CommandLineOptions {
    bool autoOverride = false;
    bool autoValue = true;
    bool speedOverride = false;
    long long speedValue = 8;
    bool help = false;
    bool error = false;
    std::wstring errorText;
};

CommandLineOptions parseCommandLine() {
    CommandLineOptions options;
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) return options;
    for (int i = 1; i < count; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--auto") {
            options.autoOverride = true;
            options.autoValue = true;
        } else if (arg == L"--manual") {
            options.autoOverride = true;
            options.autoValue = false;
        } else if (arg == L"--speed") {
            if (i + 1 >= count) {
                options.error = true;
                options.errorText = L"--speed 后面需要一个整数（0 表示 ∞ 不限速）。";
                break;
            }
            const wchar_t* text = argv[++i];
            wchar_t* end = nullptr;
            errno = 0;
            const long long value = std::wcstoll(text, &end, 10);
            if (errno != 0 || end == text || *end != L'\0' || value < 0 || value > kMaxSpeed) {
                options.error = true;
                options.errorText = L"速度必须是 0–999999999 之间的整数。0 表示 ∞ 不限速。";
                break;
            }
            options.speedOverride = true;
            options.speedValue = value;
        } else if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
            options.help = true;
        } else {
            options.error = true;
            options.errorText = L"未知参数：" + arg;
            break;
        }
    }
    LocalFree(argv);
    return options;
}

std::wstring helpText() {
    return L"2048 · 原生极速版\n\n"
           L"用法：2048.exe [--auto | --manual] [--speed N]\n\n"
           L"  --auto          启动后自动游玩（覆盖已保存的模式）\n"
           L"  --manual        手动模式，方向键 / WASD 移动\n"
           L"  --speed N       每秒 N 步（1–999999999）；0 表示 ∞ 不限速\n\n"
           L"窗口内：空格 暂停/继续（结束后开始新局），R 重开，M 切换自动/手动。\n"
           L"每局结束后会停止并显示得分，等待你开始下一局。\n"
           L"拖动滑杆或点击速度数值可设置速度；自定义输入 0 即 ∞ 极速。";
}

bool createAppWindow(App& app) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = windowProc;
    wc.hInstance = app.instance;
    wc.hIcon = static_cast<HICON>(LoadImageW(app.instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    wc.hIconSm = static_cast<HICON>(LoadImageW(app.instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    const UINT dpi = GetDpiForSystem();
    const float dpiScale = static_cast<float>(dpi) / 96.0f;
    int desiredClientW = static_cast<int>(std::lround(kW * dpiScale));
    int desiredClientH = static_cast<int>(std::lround(kH * dpiScale));
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

    RECT frame = {0, 0, desiredClientW, desiredClientH};
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
    int outerW = frame.right - frame.left;
    int outerH = frame.bottom - frame.top;

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int workW = work.right - work.left;
    const int workH = work.bottom - work.top;
    const int maxOuterW = std::max(400, workW - 28);
    const int maxOuterH = std::max(500, workH - 28);
    if (outerW > maxOuterW || outerH > maxOuterH) {
        const float factor = std::min(static_cast<float>(maxOuterW) / static_cast<float>(outerW),
                                      static_cast<float>(maxOuterH) / static_cast<float>(outerH));
        desiredClientW = std::max(200, static_cast<int>(std::lround(desiredClientW * factor)));
        desiredClientH = std::max(200, static_cast<int>(std::lround(desiredClientH * factor)));
        frame = {0, 0, desiredClientW, desiredClientH};
        AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
        outerW = frame.right - frame.left;
        outerH = frame.bottom - frame.top;
    }
    const int x = work.left + (workW - outerW) / 2;
    const int y = work.top + (workH - outerH) / 2;

    HWND hwnd = CreateWindowExW(0, kClassName, kWindowTitle, style, x, y, outerW, outerH,
                                nullptr, nullptr, app.instance, &app);
    if (!hwnd) return false;
    app.applyWindowChrome();
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    CommandLineOptions options = parseCommandLine();
    if (options.help) {
        MessageBoxW(nullptr, helpText().c_str(), L"2048 · 使用说明", MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    if (options.error) {
        MessageBoxW(nullptr, options.errorText.c_str(), L"2048 · 参数错误", MB_OK | MB_ICONERROR);
        return 2;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);

    ULONG_PTR gdiplusToken = 0;
    GdiplusStartupInput gdiplusInput;
    if (GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr) != Ok) {
        timeEndPeriod(1);
        MessageBoxW(nullptr, L"无法初始化图形子系统。", L"2048", MB_OK | MB_ICONERROR);
        return 1;
    }

    int returnCode = 0;
    {
        Fonts fonts;
        App app;
        app.instance = instance;
        app.fonts = &fonts;
        app.settingsPath = settingsFilePath();
        app.settings = loadSettings(app.settingsPath);
        if (options.autoOverride) app.settings.autoMode = options.autoValue;
        if (options.speedOverride) app.settings.speed = options.speedValue;
        app.uiSpeed = app.settings.speed;
        // Persist command-line overrides immediately so the launcher script
        // can offer the same speed next time (even after a forced exit).
        saveSettings(app.settingsPath, app.settings);
        {
            // Undocumented testing hook: stretch animations to inspect frames.
            wchar_t overrideText[64] = {};
            if (GetEnvironmentVariableW(L"NATIVE2048_ANIM_MS", overrideText, 64) > 0) {
                const double value = _wtof(overrideText);
                if (value >= 10.0 && value <= 10000.0) app.animationOverrideMs = value;
            }
        }

        app.worker = std::make_unique<GameWorker>(app.settings.best, app.settings.speed,
                                                  app.settings.autoMode);
        app.worker->start();
        app.snapshot = app.worker->snapshot();

        HWND window = nullptr;
        if (createAppWindow(app)) {
            window = app.hwnd;
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            returnCode = app.exitCode;
            (void)window;
        } else {
            MessageBoxW(nullptr, L"无法创建游戏窗口。", L"2048", MB_OK | MB_ICONERROR);
            returnCode = 1;
        }
        app.fonts = nullptr;
        app.shutdown();
        app.worker.reset();
    }

    GdiplusShutdown(gdiplusToken);
    timeEndPeriod(1);
    return returnCode;
}
