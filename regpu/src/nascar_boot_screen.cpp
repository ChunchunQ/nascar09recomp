// [nascar] (from mk9-pc's mk9_boot_screen.cpp) The screen ReGPU shows while it compiles cached shaders or
// builds pipelines at start (Host::bootScreen): 1280x720 RGBA8, drawn with GDI in the NOBK.Online look
// (Barlow Condensed ExtraBold and Cinzel ExtraBold from <nascar09.exe folder>\resources\fonts or \fonts, OFL; copied there by
// tools\windows\build_regpu.ps1; GDI falls back to a system font when they are missing).
//
// [nascarart] owner, 29 Nov: concept 1 (out\concepts\nascar_boot_1_burnout.png): the intro movie's burnout frames
// (5 slides, 7 s each, 1 s crossfade) behind, NOBK·ONLINE top left, the music top right, the game's NASCAR 09 logo and
// the work's title bottom left, a slanted yellow progress bar with a checkered tip, the count and percent under it.
// Pictures from nascar09.exe's first-start extraction (src/online/nascar_assets.cpp: NASCAR_BOOT_DIR =
// <cache>\nascar_boot, the player's own files, never shipped); the theme from nascar09.exe too (export
// NascarBootMusic, src/online/nascar_music.cpp): kept playing while this screen is up, ended by NascarBootScreenEnd.
// Drawn at the output's size (Host::bootScreenSized). No pictures: the plain screen below (NascarBootScreen).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace
{
constexpr int kW = 1280, kH = 720;

void LoadFonts()
{
    static std::once_flag once;
    std::call_once(once, [] {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        // [nascar] The package keeps them in <exe>\resources\fonts (29 Nov layout); <exe>\fonts is the old place
        // (and the build folder's, tools\windows\build_regpu.ps1).
        const std::filesystem::path root = std::filesystem::path(exe).parent_path();
        std::error_code ec;
        const std::filesystem::path dir =
            std::filesystem::is_directory(root / "resources" / "fonts", ec) ? root / "resources" / "fonts" : root / "fonts";
        for (const wchar_t* f : { L"BarlowCondensed-ExtraBold.ttf", L"Cinzel-ExtraBold.ttf",
                                  L"FiraSans-Bold.ttf", L"FiraSans-ExtraBoldItalic.ttf" }) // [nascarart] Fira: concept 1
            AddFontResourceExW((dir / f).c_str(), FR_PRIVATE, nullptr);
    });
}

HFONT Font(int px, const wchar_t* face, bool italic = false, int weight = FW_NORMAL)
{
    return CreateFontW(-px, 0, 0, 0, weight, italic ? TRUE : FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
}

int TextWidth(HDC dc, const std::wstring& s)
{
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), int(s.size()), &sz);
    return sz.cx;
}

void Text(HDC dc, int x, int y, const std::wstring& s, COLORREF c)
{
    SetTextColor(dc, c);
    TextOutW(dc, x, y, s.c_str(), int(s.size()));
}

void Centered(HDC dc, int y, const std::wstring& s, COLORREF c)
{
    Text(dc, (kW - TextWidth(dc, s)) / 2, y, s, c);
}

struct Px
{
    uint8_t* bits; // BGRA, top-down
    int w = kW, h = kH;
    void Blend(int x, int y, int r, int g, int b, float a)
    {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0)
            return;
        a = std::min(a, 1.0f);
        uint8_t* p = bits + (size_t(y) * w + x) * 4;
        p[0] = uint8_t(p[0] + (b - p[0]) * a);
        p[1] = uint8_t(p[1] + (g - p[1]) * a);
        p[2] = uint8_t(p[2] + (r - p[2]) * a);
    }
    void Circle(float cx, float cy, float rad, int r, int g, int b)
    {
        for (int y = int(cy - rad - 1); y <= int(cy + rad + 1); y++)
            for (int x = int(cx - rad - 1); x <= int(cx + rad + 1); x++)
                Blend(x, y, r, g, b, rad + 0.5f - std::hypot(x + 0.5f - cx, y + 0.5f - cy));
    }
    void Rect(int x0, int y0, int x1, int y1, int r, int g, int b, float a = 1.0f)
    {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                Blend(x, y, r, g, b, a);
    }
    // [nascarart] a parallelogram leaning right (top edge `slant` px right of the bottom one), clipped to
    // [clip0, clip1) in x, edges anti-aliased
    void Slant(float x0, float y0, float x1, float y1, float slant, int r, int g, int b, float a = 1.0f, float clip0 = -1e9f,
               float clip1 = 1e9f)
    {
        for (int y = int(std::floor(y0)); y < int(std::ceil(y1)); y++)
        {
            const float cy = std::clamp(y + 0.5f, y0, y1);
            const float shift = slant * (1.0f - (cy - y0) / std::max(1.0f, y1 - y0));
            const float l = std::max(x0 + shift, clip0), rr = std::min(x1 + shift, clip1);
            for (int x = int(std::floor(l)); x < int(std::ceil(rr)); x++)
            {
                const float cov = std::clamp(std::min(float(x + 1), rr) - std::max(float(x), l), 0.0f, 1.0f);
                Blend(x, y, r, g, b, a * cov);
            }
        }
    }
};

// The dark red glow of the pre-game window, behind everything.
const std::vector<uint8_t>& Background()
{
    static std::vector<uint8_t> bg;
    if (bg.empty())
    {
        bg.resize(size_t(kW) * kH * 4);
        for (int y = 0; y < kH; y++)
            for (int x = 0; x < kW; x++)
            {
                const float dx = (x - kW * 0.5f) / (kW * 0.62f), dy = (y - kH * 0.44f) / (kH * 0.72f);
                const float g = std::clamp(1.0f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
                const float glow = g * g;
                uint8_t* p = &bg[(size_t(y) * kW + x) * 4];
                p[2] = uint8_t(10 + 78 * glow); // red
                p[1] = uint8_t(6 + 10 * glow);
                p[0] = uint8_t(6 + 8 * glow);
                p[3] = 255;
            }
    }
    return bg;
}

// ---- [nascarart] the music and the pictures from nascar09.exe ------------------------------------------------
using MusicFn = int (*)(int);
MusicFn Music()
{
    static MusicFn fn = reinterpret_cast<MusicFn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(nullptr), "NascarBootMusic")));
    return fn;
}
bool MusicPlaying()
{
    return Music() && Music()(1) != 0;
}

struct Picture
{
    std::vector<uint8_t> px; // BGRA top-down (straight alpha)
    int w = 0, h = 0;
};
bool LoadPicture(const std::filesystem::path& file, Picture& p)
{
    FILE* f = _wfopen(file.c_str(), L"rb");
    if (!f)
        return false;
    uint8_t head[16];
    bool ok = fread(head, 1, 16, f) == 16 && std::memcmp(head, "NBGR", 4) == 0;
    uint32_t w = 0, h = 0;
    if (ok)
    {
        std::memcpy(&w, head + 4, 4);
        std::memcpy(&h, head + 8, 4);
        ok = w > 0 && h > 0 && w <= 8192 && h <= 8192;
    }
    if (ok)
    {
        p.px.resize(size_t(w) * h * 4);
        ok = fread(p.px.data(), 1, p.px.size(), f) == p.px.size();
    }
    fclose(f);
    p.w = ok ? int(w) : 0;
    p.h = ok ? int(h) : 0;
    return ok;
}

constexpr int kSlides = 5;
struct Art
{
    bool ok = false;
    Picture logo;
    Picture slides[kSlides];
};
// The pictures once nascar09.exe has written them all (boot4.bgra is the last frame it writes); asked again every
// second until then (the first start extracts them while the shaders compile).
const Art& Pictures()
{
    static Art art;
    static std::chrono::steady_clock::time_point next{};
    if (art.ok || std::chrono::steady_clock::now() < next)
        return art;
    next = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (const char* off = std::getenv("NASCAR_BOOT_ART"); off && *off == '0')
        return art;
    wchar_t buf[2048] = {};
    const DWORD n = GetEnvironmentVariableW(L"NASCAR_BOOT_DIR", buf, DWORD(std::size(buf)));
    if (!n || n >= std::size(buf))
        return art;
    const std::filesystem::path dir(buf);
    std::error_code ec;
    if (!std::filesystem::exists(dir / "boot4.bgra", ec) || !std::filesystem::exists(dir / "logo.bgra", ec))
        return art;
    Art a;
    bool ok = LoadPicture(dir / "logo.bgra", a.logo);
    for (int i = 0; i < kSlides && ok; i++)
        ok = LoadPicture(dir / (L"boot" + std::to_wstring(i) + L".bgra"), a.slides[i]) && a.slides[i].w >= 16 && a.slides[i].h >= 16;
    if (ok)
    {
        a.ok = true;
        art = std::move(a);
    }
    return art;
}

// A slide scaled to cover w x h (bilinear), darkened 18 % and shaded like concept 1 (dark top strip, darker towards
// the bottom where the text is). Cached per slide for the current size.
const std::vector<uint8_t>& Slide(int index, int w, int h)
{
    struct Cached
    {
        int index = -1, w = 0, h = 0;
        uint64_t used = 0;
        std::vector<uint8_t> px;
    };
    static Cached cache[2];
    static uint64_t tick = 0;
    tick++;
    for (Cached& c : cache)
        if (c.index == index && c.w == w && c.h == h)
        {
            c.used = tick;
            return c.px;
        }
    Cached& c = cache[0].used <= cache[1].used ? cache[0] : cache[1];
    c.index = index;
    c.w = w;
    c.h = h;
    c.used = tick;
    c.px.assign(size_t(w) * h * 4, 0);
    const Picture& p = Pictures().slides[index];
    // cover: crop around (0.5, 0.45)
    const float s = std::max(float(w) / p.w, float(h) / p.h);
    const float ox = (p.w * s - w) * 0.5f, oy = (p.h * s - h) * 0.45f;
    // the shade: alpha of black per row (stops 0: .59, .18: 0, .5: .12, .75: .78, 1: .96)
    auto shade = [](float t) {
        const float st[5][2] = { { 0.0f, 0.59f }, { 0.18f, 0.0f }, { 0.5f, 0.12f }, { 0.75f, 0.78f }, { 1.0f, 0.96f } };
        for (int i = 0; i < 4; i++)
            if (t <= st[i + 1][0])
                return st[i][1] + (st[i + 1][1] - st[i][1]) * (t - st[i][0]) / (st[i + 1][0] - st[i][0]);
        return st[4][1];
    };
    for (int y = 0; y < h; y++)
    {
        const float k = (1.0f - 0.18f) * (1.0f - shade(float(y) / float(h - 1)));
        const float sy = std::clamp((y + 0.5f + oy) / s - 0.5f, 0.0f, float(p.h - 1));
        const int y0 = int(sy), y1 = std::min(y0 + 1, p.h - 1);
        const float fy = sy - y0;
        uint8_t* o = &c.px[size_t(y) * w * 4];
        for (int x = 0; x < w; x++, o += 4)
        {
            const float sx = std::clamp((x + 0.5f + ox) / s - 0.5f, 0.0f, float(p.w - 1));
            const int x0 = int(sx), x1 = std::min(x0 + 1, p.w - 1);
            const float fx = sx - x0;
            const uint8_t* a = &p.px[(size_t(y0) * p.w + x0) * 4];
            const uint8_t* b = &p.px[(size_t(y0) * p.w + x1) * 4];
            const uint8_t* cc = &p.px[(size_t(y1) * p.w + x0) * 4];
            const uint8_t* d = &p.px[(size_t(y1) * p.w + x1) * 4];
            for (int ch = 0; ch < 3; ch++)
            {
                const float v = (a[ch] * (1 - fx) + b[ch] * fx) * (1 - fy) + (cc[ch] * (1 - fx) + d[ch] * fx) * fy;
                o[ch] = uint8_t(std::clamp(v * k + 0.5f, 0.0f, 255.0f));
            }
            o[3] = 255;
        }
    }
    return c.px;
}

// The logo (straight alpha) scaled to `lh` px high at (x, y), bilinear. Returns its width.
int DrawLogo(Px& px, const Picture& logo, int x, int y, int lh)
{
    if (logo.h <= 0)
        return 0;
    const float s = float(lh) / float(logo.h);
    const int lw = int(logo.w * s + 0.5f);
    for (int yy = 0; yy < lh; yy++)
    {
        const float sy = std::clamp((yy + 0.5f) / s - 0.5f, 0.0f, float(logo.h - 1));
        const int y0 = int(sy), y1 = std::min(y0 + 1, logo.h - 1);
        const float fy = sy - y0;
        for (int xx = 0; xx < lw; xx++)
        {
            const float sx = std::clamp((xx + 0.5f) / s - 0.5f, 0.0f, float(logo.w - 1));
            const int x0 = int(sx), x1 = std::min(x0 + 1, logo.w - 1);
            const float fx = sx - x0;
            float v[4];
            for (int ch = 0; ch < 4; ch++)
            {
                auto at = [&](int ax, int ay) { return float(logo.px[(size_t(ay) * logo.w + ax) * 4 + ch]); };
                v[ch] = (at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy;
            }
            px.Blend(x + xx, y + yy, int(v[2]), int(v[1]), int(v[0]), v[3] / 255.0f);
        }
    }
    return lw;
}

std::wstring Thousands(uint32_t v)
{
    std::wstring s = std::to_wstring(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3)
        s.insert(size_t(i), L",");
    return s;
}

// GDI text helpers for the sized screen: y is the text's vertical centre
void TextMid(HDC dc, int x, int cy, const std::wstring& s, COLORREF c)
{
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    Text(dc, x, cy - (tm.tmAscent + tm.tmDescent) / 2, s, c);
}

std::chrono::steady_clock::time_point g_first{};
// concept 1's fonts (the F1 panel's Fira Sans, fonts\FiraSans-*.ttf, SIL OFL 1.1; GDI's fallback when missing)
constexpr const wchar_t* kTitleFace = L"Fira Sans ExtraBold";   // (FiraSans-ExtraBoldItalic.ttf, italic)
constexpr const wchar_t* kBodyFace = L"Fira Sans";              // (FiraSans-Bold.ttf, bold)

bool DrawConcept1(const wchar_t* title, uint32_t done, uint32_t total, int w, int h, std::vector<uint8_t>& rgba)
{
    const Art& art = Pictures();
    if (!art.ok)
        return false;
    LoadFonts();
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!bmp || !bits)
    {
        if (dc)
            DeleteDC(dc);
        return false;
    }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    const auto now = std::chrono::steady_clock::now();
    if (g_first == std::chrono::steady_clock::time_point{})
        g_first = now;
    const float t = std::chrono::duration<float>(now - g_first).count();
    // the slides: 7 s each, the last second crossfades into the next
    const int idx = int(t / 7.0f) % kSlides, nxt = (idx + 1) % kSlides;
    const float f = std::fmod(t, 7.0f);
    uint8_t* dst = static_cast<uint8_t*>(bits);
    const std::vector<uint8_t>& a = Slide(idx, w, h);
    if (f > 6.0f)
    {
        // (two cache slots, least recently used goes: `a` was used just now and stays)
        const std::vector<uint8_t>& b = Slide(nxt, w, h);
        const int k = int((f - 6.0f) * 256.0f);
        for (size_t i = 0; i < a.size(); i++)
            dst[i] = uint8_t((a[i] * (256 - k) + b[i] * k) >> 8);
    }
    else
        std::memcpy(dst, a.data(), a.size());

    Px px{ dst, w, h };
    const float S = float(h) / 900.0f; // concept units (1600 x 900)
    auto U = [&](float v) { return int(std::lround(v * S)); };
    SetBkMode(dc, TRANSPARENT);
    const COLORREF white = RGB(255, 255, 255), yellow = RGB(255, 199, 44), muted = RGB(160, 160, 168), text = RGB(225, 225, 230);

    // NOBK·ONLINE top left (NOBK white, a red dot, ONLINE yellow)
    HFONT brand = Font(U(30), kTitleFace, true);
    HGDIOBJ oldFont = SelectObject(dc, brand);
    const int wn = TextWidth(dc, L"NOBK"), dotgap = U(20);
    TextMid(dc, U(48), U(46), L"NOBK", white);
    TextMid(dc, U(48) + wn + dotgap, U(46), L"ONLINE", yellow);
    // the music top right, while it plays
    HFONT tagT = Font(U(18), kTitleFace, true);
    HFONT tagB = Font(U(17), kBodyFace, false, FW_BOLD);
    const bool playing = MusicPlaying();
    int tagX = 0, tagW = 0;
    if (playing)
    {
        const std::wstring label = L"MUSIC", song = L"NASCAR 09 THEME  ·  DAVID ROBIDOUX";
        SelectObject(dc, tagT);
        const int wl = TextWidth(dc, label);
        SelectObject(dc, tagB);
        const int ws = TextWidth(dc, song);
        tagW = U(24) + U(10) + wl + U(10) + ws;
        tagX = w - U(48) - tagW;
        SelectObject(dc, tagT);
        TextMid(dc, tagX + U(34), U(46), label, yellow);
        SelectObject(dc, tagB);
        TextMid(dc, tagX + U(34) + wl + U(10), U(46), song, text);
    }
    // the logo and the work's title
    const int logoW = DrawLogo(px, art.logo, U(96), U(600), U(70));
    std::wstring head = title ? title : L"";
    std::wstring sub = L"First start only, and once after an update. The next start is quick.";
    std::wstring what = L"Shaders for your graphics card";
    if (head == L"PREPARING SHADERS")
    {
        head = L"PREPARING THE GAME";
        sub = L"Looking for the shaders in your game files. A few seconds.";
        what = L"Reading your game files";
    }
    else if (head == L"BUILDING PIPELINES")
        what = L"Pipelines for your graphics card";
    HFONT big = Font(U(42), kTitleFace, true);
    SelectObject(dc, big);
    const int tx = U(96) + logoW + U(34);
    TextMid(dc, tx, U(618), head, white);
    HFONT small = Font(U(21), kBodyFace, false, FW_BOLD);
    SelectObject(dc, small);
    TextMid(dc, tx + U(2), U(656), sub, muted);
    TextMid(dc, U(96), U(778), what, muted);
    HFONT count = Font(U(23), kTitleFace, true);
    std::wstring right;
    if (total)
    {
        const float fr = std::clamp(float(done) / float(total), 0.0f, 1.0f);
        right = Thousands(done) + L" / " + Thousands(total) + L"   ·   " + std::to_wstring(unsigned(fr * 100.0f + 0.5f)) + L"%";
        SelectObject(dc, count);
        TextMid(dc, U(1504) - TextWidth(dc, right), U(778), right, yellow);
    }
    GdiFlush();

    // shapes after the text (GDI drew into the same bits)
    px.Circle(float(U(48) + wn + dotgap * 0.5f), float(U(46)) + U(2), 5.0f * S, 200, 16, 46);
    if (playing) // four little bars that move
        for (int i = 0; i < 4; i++)
        {
            const float hh = (8.0f + 8.0f * (0.5f + 0.5f * std::sin(t * (5.0f + 1.7f * i) + i * 1.3f))) * S;
            const int bx = tagX + U(6) * i, by = U(46) + U(8);
            px.Rect(bx, int(by - hh), bx + std::max(1, U(3)), by, 255, 199, 44);
        }
    // the bar: a slanted track, yellow up to the progress, a checkered tip (sliding while the total isn't known)
    const float x0 = 96 * S, x1 = 1504 * S, y0 = 712 * S, y1 = 742 * S, sl = 10 * S;
    px.Slant(x0, y0, x1, y1, sl, 255, 255, 255, 34.0f / 255.0f);
    float fx;
    if (total)
        fx = x0 + (x1 - x0) * std::clamp(float(done) / float(total), 0.0f, 1.0f);
    else
    {
        const float seg = (x1 - x0) * 0.18f, pos = std::fmod(t * 0.45f, 1.0f) * (x1 - x0 + seg);
        px.Slant(std::max(x0, x0 + pos - seg), y0, std::min(x1, x0 + pos), y1, sl, 255, 199, 44, 0.85f);
        fx = std::min(x1, x0 + pos);
    }
    if (total)
        px.Slant(x0, y0, fx, y1, sl, 255, 199, 44);
    if (fx > x0 + 1)
    {
        // checkered flag tip: 2 rows of squares, inside a parallelogram 36 units wide ending at the bar's edge
        const float cell = (y1 - y0) / 2.0f, cx0 = fx - 8 * S;
        for (int yy = int(y0); yy < int(std::ceil(y1)); yy++)
        {
            const float rel = (yy + 0.5f - y0) / (y1 - y0);
            const float left = cx0 + (1.0f - rel) * 10 * S, right_edge = cx0 + 26 * S + (1.0f - rel) * 10 * S;
            for (int xx = int(left); xx < int(std::ceil(right_edge)); xx++)
            {
                const float cov = std::clamp(std::min(float(xx + 1), right_edge) - std::max(float(xx), left), 0.0f, 1.0f);
                const bool black = ((int((xx - cx0) / cell) + int((yy - y0) / cell)) & 1) != 0;
                px.Blend(xx, yy, black ? 0 : 255, black ? 0 : 255, black ? 0 : 255, cov);
            }
        }
    }
    // the slide dots
    for (int i = 0; i < kSlides; i++)
    {
        const int dx = int(w * 0.5f + (-60 + i * 26) * S);
        if (i == idx)
            px.Rect(dx, U(846), dx + U(16), U(850), 255, 199, 44);
        else
            px.Rect(dx, U(846), dx + U(16), U(850), 90, 90, 96);
    }
    GdiFlush();

    rgba.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; i++)
    {
        rgba[i * 4 + 0] = dst[i * 4 + 2];
        rgba[i * 4 + 1] = dst[i * 4 + 1];
        rgba[i * 4 + 2] = dst[i * 4 + 0];
        rgba[i * 4 + 3] = 255;
    }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    for (HFONT fnt : { brand, tagT, tagB, big, small, count })
        DeleteObject(fnt);
    DeleteObject(bmp);
    DeleteDC(dc);
    return true;
}
} // namespace

// [nascarart] concept 1 at the output's size (Host::bootScreenSized); false without the pictures (ReGPU then calls
// NascarBootScreen, the plain one).
bool NascarBootScreenSized(const wchar_t* title, uint32_t done, uint32_t total, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& rgba)
{
    if (Music())
        Music()(1); // the theme plays while this screen is up (started here when the pre-game window didn't)
    if (width < 640 || height < 360 || width > 7680 || height > 4320)
        return false;
    return DrawConcept1(title, done, total, int(width), int(height), rgba);
}

// [nascarart] the work behind the boot screen is over (also on starts that never showed it): the music ends.
void NascarBootScreenEnd()
{
    if (Music())
        Music()(-1);
}

bool NascarBootScreen(const wchar_t* title, uint32_t done, uint32_t total, std::vector<uint8_t>& rgba)
{
    if (Music())
        Music()(1); // [nascarart]
    LoadFonts();
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = kW;
    bi.bmiHeader.biHeight = -kH; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!bmp || !bits)
    {
        if (dc)
            DeleteDC(dc);
        return false;
    }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    std::memcpy(bits, Background().data(), Background().size());
    Px px{ static_cast<uint8_t*>(bits) };
    SetBkMode(dc, TRANSPARENT);

    // NOBK·ONLINE, the site's wordmark: white words, a red dot between them
    HFONT brand = Font(76, L"Barlow Condensed ExtraBold");
    HGDIOBJ oldFont = SelectObject(dc, brand);
    const int w1 = TextWidth(dc, L"NOBK"), w2 = TextWidth(dc, L"ONLINE"), gap = 34;
    const int bx = (kW - (w1 + gap + w2)) / 2, by = 150;
    Text(dc, bx, by, L"NOBK", RGB(245, 240, 232));
    Text(dc, bx + w1 + gap, by, L"ONLINE", RGB(245, 240, 232));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    GdiFlush();
    px.Circle(bx + w1 + gap * 0.5f, by + tm.tmAscent * 0.55f + 2, 7.5f, 226, 36, 48);

    // what is being done, in the game's gold
    std::wstring head = title ? title : L"";
    std::wstring sub = L"Only on the first start, and once after an update. The next starts skip this.";
    if (head == L"PREPARING SHADERS")
    {
        head = L"PREPARING THE GAME";
        sub = L"Looking for the shaders in your game files. This takes a few seconds.";
    }
    else if (head == L"COMPILING SHADERS" || head == L"BUILDING PIPELINES")
        head = L"NASCAR 09 · " + head; // [nascar]
    HFONT cinzel = Font(46, L"Cinzel ExtraBold");
    SelectObject(dc, cinzel);
    Centered(dc, 318, head, RGB(232, 178, 96));
    HFONT small = Font(26, L"Barlow Condensed ExtraBold");
    SelectObject(dc, small);
    Centered(dc, 384, sub, RGB(190, 172, 160));

    // the progress bar: gold on a dark track; sliding while the total is not known yet
    const int x0 = 340, x1 = 940, y0 = 444, y1 = 460;
    GdiFlush();
    px.Rect(x0 - 2, y0 - 2, x1 + 2, y1 + 2, 120, 70, 40);
    px.Rect(x0, y0, x1, y1, 28, 8, 8);
    if (total)
    {
        const float f = std::clamp(float(done) / float(total), 0.0f, 1.0f);
        const int xe = x0 + int((x1 - x0) * f);
        for (int x = x0; x < xe; x++)
        {
            const float t = float(x - x0) / float(x1 - x0);
            px.Rect(x, y0, x + 1, y1, int(214 + 33 * t), int(146 + 54 * t), int(82 + 58 * t));
        }
        px.Rect(x0, y0, xe, y0 + 4, 255, 236, 200, 0.35f);
        wchar_t line[96];
        swprintf(line, std::size(line), L"%u / %u   ·   %u%%", done, total, unsigned(f * 100.0f + 0.5f));
        SelectObject(dc, small);
        Centered(dc, 478, line, RGB(222, 210, 198));
    }
    else // searching: no count yet (one frame stays up meanwhile, so no animation)
        px.Rect(x0, y0, x1, y1, 232, 178, 96, 0.28f);
    HFONT foot = Font(22, L"Barlow Condensed ExtraBold");
    SelectObject(dc, foot);
    Centered(dc, 660, L"nobkonline.com", RGB(120, 96, 90));
    GdiFlush();

    rgba.resize(size_t(kW) * kH * 4);
    const uint8_t* s = static_cast<const uint8_t*>(bits);
    for (size_t i = 0; i < size_t(kW) * kH; i++)
    {
        rgba[i * 4 + 0] = s[i * 4 + 2];
        rgba[i * 4 + 1] = s[i * 4 + 1];
        rgba[i * 4 + 2] = s[i * 4 + 0];
        rgba[i * 4 + 3] = 255;
    }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    for (HFONT f : { brand, cinzel, small, foot })
        DeleteObject(f);
    DeleteObject(bmp);
    DeleteDC(dc);
    return true;
}
