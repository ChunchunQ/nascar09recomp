// [nascar] NASCAR 09's own button prompts as PlayStation glyphs or keyboard keys (F1 > SETTINGS > "Button icons",
// cvar nascar_button_icons; ported from mk9-pc/regpu/src/mk9_button_icons.cpp). ReGPU (third_party/ReGPU,
// src/gpu/renderer.cpp) calls these hooks for every texture it uploads; the names are MK9's.
//
// The game draws its prompts from small textures (found in qkl_interface.ast / qkl_boot.ast / qkl_misc.ast):
//   menu_*  ion\part\linelook07\buttonicon: the menus' A/B/X/Y/LB/... (k_8_8_8_8, 32x32, 64x32, 64x64)
//   hud_*   Xbox_*_TRAN.xpr: the race's prompts ("STEP ON THE ACCELERATOR", k_DXT2_3 64x64)
//   std_*   buttonicons\360\360_*: the standalone set (k_8_8_8_8, 32x32 to 52x32)
// They are recognised by an FNV-1a hash of their base level as it sits in guest memory (tiled, as in the XPR file:
// align32(width) x align32(height) texels for 8888, align32 of the 4x4 block counts for DXT). Only the hashes and
// sizes are here, no pixels.
//
// MK9_BUTTON_ICONS (set by nobk_setup.cpp UpdateButtonIcons, changes at run time):
//   "ps"           the drawings in <exe dir>\buttons\ps\<texture>.tga (tools/make_button_icons.py)
//   "kb:a=Space;"  keycaps: <exe dir>\buttons\kb\<texture>.tga when buttons\kb\labels.txt says it shows the
//                  player's key, else a keycap with the player's key drawn here with GDI
//   anything else  the game's own Xbox glyphs
// A switch re-uploads the textures (Mk9ButtonIconsKey is mixed into their content hash).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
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
struct Tex
{
    const char* name;   // file name in buttons\<style>\ (without .tga)
    const char* kind;   // a b x y lb rb lt rt start back dpad lclick rclick lstick rstick lstick_h lstick_v ...
    uint32_t format;    // Xenos texture format: 6 k_8_8_8_8, 19 k_DXT2_3
    uint32_t width, height;
    uint64_t fnv;       // FNV-1a 64 of the base level in guest memory (SpanBytes)
    uint16_t x0, y0, x1, y1;   // where the glyph sits (for keycaps drawn here)
};

const Tex kTextures[] = {
    // menus: ion\part\linelook07\buttonicon
    { "menu_a", "a", 6, 32, 32, 0x3528d21ad290e209ull, 1, 1, 31, 31 },
    { "menu_b", "b", 6, 32, 32, 0x29eec17396db9416ull, 1, 1, 31, 31 },
    { "menu_x", "x", 6, 32, 32, 0x5d4153ff4370afe1ull, 1, 1, 31, 31 },
    { "menu_y", "y", 6, 32, 32, 0x328095e23bca18d7ull, 1, 1, 31, 31 },
    { "menu_back", "back", 6, 32, 32, 0x99dff040d4aa2467ull, 0, 2, 32, 30 },
    { "menu_start", "start", 6, 32, 32, 0xddc49abe532a40ccull, 0, 2, 32, 30 },
    { "menu_lb", "lb", 6, 64, 32, 0x8ccd106ce11f704eull, 12, 1, 52, 31 },
    { "menu_rb", "rb", 6, 64, 32, 0x6dba0cccaa065c0full, 12, 1, 52, 31 },
    { "menu_lt", "lt", 6, 64, 32, 0x729c48549ca9db42ull, 12, 0, 52, 32 },
    { "menu_rt", "rt", 6, 64, 32, 0x37e6ee15d65ddcf6ull, 12, 0, 52, 32 },
    { "menu_dpad", "dpad", 6, 64, 64, 0x5d1018fff9f3e049ull, 11, 11, 53, 53 },
    { "menu_lclick", "lclick", 6, 64, 64, 0x9bc623a807abfee3ull, 6, 13, 58, 51 },
    { "menu_rclick", "rclick", 6, 64, 64, 0x423fe9096edca1c8ull, 6, 13, 58, 51 },
    { "menu_lstick", "lstick", 6, 64, 64, 0x9f38712a00f2bb27ull, 13, 13, 51, 51 },
    { "menu_rstick", "rstick", 6, 64, 64, 0xf9e796286603f64cull, 13, 13, 51, 51 },
    // race: Xbox_*_TRAN.xpr (qkl_misc.ast)
    { "hud_a", "a", 19, 64, 64, 0xd9a86a392051940bull, 1, 1, 63, 63 },
    { "hud_b", "b", 19, 64, 64, 0x6ef719f833fc2662ull, 1, 1, 63, 63 },
    { "hud_x", "x", 19, 64, 64, 0xbb7f1c5340acfc69ull, 1, 1, 63, 63 },
    { "hud_y", "y", 19, 64, 64, 0x1771d37a7ae30a67ull, 1, 1, 63, 63 },
    { "hud_lb", "lb", 19, 64, 64, 0x2a3295e4a247f767ull, 1, 10, 63, 53 },
    { "hud_rb", "rb", 19, 64, 64, 0x0fde031eab5c3172ull, 1, 10, 63, 53 },
    { "hud_lt", "lt", 19, 64, 64, 0x7cac95430d97b6ceull, 1, 7, 63, 58 },
    { "hud_rt", "rt", 19, 64, 64, 0xfed8741201e74b71ull, 1, 7, 63, 58 },
    // buttonicons\360\360_* (the glyph in the top-left corner)
    { "std_a", "a", 6, 32, 32, 0x436c866282188277ull, 1, 1, 22, 22 },
    { "std_b", "b", 6, 32, 32, 0xaea5e2651ad631a2ull, 1, 1, 22, 22 },
    { "std_x", "x", 6, 32, 32, 0xd8ac638ea8eef698ull, 1, 1, 22, 22 },
    { "std_y", "y", 6, 32, 32, 0x59008d8d65e23b47ull, 1, 1, 22, 22 },
    { "std_back", "back", 6, 32, 32, 0x01fa280f1f4ffcd9ull, 1, 1, 27, 22 },
    { "std_start", "start", 6, 32, 32, 0xb1a47500b4278efbull, 1, 1, 27, 22 },
    { "std_lb", "lb", 6, 36, 32, 0x06bd511dff577109ull, 1, 1, 34, 22 },
    { "std_rb", "rb", 6, 36, 32, 0x8d3eef16c478be6bull, 1, 1, 34, 22 },
    { "std_lt", "lt", 6, 32, 32, 0x5ca7bee612090623ull, 1, 1, 30, 27 },
    { "std_rt", "rt", 6, 32, 32, 0x7f311d2b2918697bull, 1, 1, 30, 27 },
    { "std_dpad", "dpad", 6, 40, 40, 0x9912fb48fdfbc321ull, 1, 1, 39, 39 },
    { "std_lclick", "lclick", 6, 44, 32, 0xb3c5f3da2a2307cfull, 1, 1, 41, 27 },
    { "std_rclick", "rclick", 6, 44, 32, 0xc4b49f4a8133160cull, 1, 1, 41, 27 },
    { "std_lstick", "lstick", 6, 44, 32, 0xfd1976c07601ee75ull, 1, 1, 41, 27 },
    { "std_rstick", "rstick", 6, 44, 32, 0x822601ff4960bcb2ull, 1, 1, 41, 27 },
    { "std_lstickmove", "lstick_h", 6, 52, 32, 0x26b53bfd53ea677aull, 2, 1, 48, 27 },
    { "std_rstickmove", "rstick_h", 6, 52, 32, 0xb1185a7aa6c95d31ull, 2, 1, 48, 27 },
    { "std_lstick_round", "lstick", 6, 32, 32, 0xd1d1a0d9c299de18ull, 1, 1, 27, 27 },
    { "std_rstick_round", "rstick", 6, 32, 32, 0x8787e4bf20ecc7d7ull, 1, 1, 27, 27 },
    { "std_lstick_up", "lstick_v", 6, 32, 52, 0xfd1c72396df42b13ull, 1, 2, 27, 48 },
    { "std_rstick_up", "rstick_v", 6, 32, 52, 0x16d7ba732d876cc5ull, 1, 2, 27, 48 },
};
constexpr int kTextureCount = int(sizeof(kTextures) / sizeof(kTextures[0]));

uint64_t Fnv1a(const uint8_t* p, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

// The base level's bytes in guest memory (tiled: 32x32-texel / 32x32-block tiles).
size_t SpanBytes(uint32_t format, uint32_t w, uint32_t h)
{
    auto a32 = [](uint32_t v) { return (v + 31) & ~31u; };
    if (format == 6)
        return size_t(a32(w)) * a32(h) * 4;
    return size_t(a32((w + 3) / 4)) * a32((h + 3) / 4) * 16;
}

std::string IconsEnv()
{
    char v[1024] = {};
    const DWORD n = GetEnvironmentVariableA("MK9_BUTTON_ICONS", v, sizeof(v));
    return n && n < sizeof(v) ? std::string(v, n) : std::string();
}
bool IsKeyboard(const std::string& e) { return e.size() >= 3 && e.compare(0, 3, "kb:") == 0; }

// "kb:a=Space;b=Quote,Backspace;..." -> {"a": "Space", "b": "Quote,Backspace", ...}
std::map<std::string, std::string> ParseKeys(const std::string& e)
{
    std::map<std::string, std::string> keys;
    size_t p = 3;
    while (p < e.size())
    {
        const size_t end = e.find(';', p), eq = e.find('=', p);
        if (end == std::string::npos || eq == std::string::npos || eq > end)
            break;
        keys[e.substr(p, eq - p)] = e.substr(eq + 1, end - eq - 1);
        p = end + 1;
    }
    return keys;
}

// ---- keycap labels: the same rules as tools/make_button_icons.py (pick / cap / label), so its labels.txt compares

std::vector<std::string> Split(const std::string& s, char c)
{
    std::vector<std::string> out;
    size_t p = 0;
    for (;;)
    {
        const size_t q = s.find(c, p);
        out.push_back(s.substr(p, q == std::string::npos ? std::string::npos : q - p));
        if (q == std::string::npos)
            return out;
        p = q + 1;
    }
}

size_t Utf8Length(const std::string& s)
{
    size_t n = 0;
    for (unsigned char c : s)
        n += (c & 0xC0) != 0x80;
    return n;
}

// The key to show of a button's keys ("Semicolon,Space" -> Space): the first named, non-punctuation one.
std::string Pick(const std::string& value)
{
    static const char* const punct[] = { "Quote", "Comma", "Minus", "Period", "Slash", "Semicolon", "Plus",
        "LBracket", "RBracket", "Backslash", "Backtick" };
    std::vector<std::string> keys;
    for (const std::string& k : Split(value, ','))
        if (!k.empty())
            keys.push_back(k);
    for (const std::string& k : keys)
        if (k.size() > 1 && std::none_of(std::begin(punct), std::end(punct), [&](const char* p) { return k == p; }))
            return k;
    return keys.empty() ? std::string() : keys[0];
}

// The SDK's key name as it reads on a keycap (UTF-8).
std::string Cap(const std::string& key)
{
    if (key.size() > 1 && key.find('+') != std::string::npos)
    {
        std::string out;
        for (const std::string& part : Split(key, '+'))
            out += (out.empty() ? "" : "+") + Cap(part);
        return out;
    }
    if (key.size() == 7 && key.compare(0, 6, "Numpad") == 0)
        return "Num" + key.substr(6);
    static const std::map<std::string, std::string> caps = {
        { "Return", "Enter" }, { "NumpadEnter", "Enter" }, { "Backspace", "Bksp" }, { "Escape", "Esc" },
        { "Delete", "Del" }, { "Insert", "Ins" }, { "PageUp", "PgUp" }, { "PageDown", "PgDn" }, { "Control", "Ctrl" },
        { "CapsLock", "Caps" }, { "Up", "\xE2\x86\x91" }, { "Down", "\xE2\x86\x93" }, { "Left", "\xE2\x86\x90" },
        { "Right", "\xE2\x86\x92" }, { "Quote", "'" }, { "Comma", "," }, { "Minus", "-" }, { "Period", "." },
        { "Slash", "/" }, { "Semicolon", ";" }, { "Plus", "=" }, { "LBracket", "[" }, { "RBracket", "]" },
        { "Backslash", "\\" }, { "Backtick", "`" }, { "NumpadPlus", "Num+" }, { "NumpadMinus", "Num-" },
        { "NumpadStar", "Num*" }, { "NumpadSlash", "Num/" },
    };
    if (const auto it = caps.find(key); it != caps.end())
        return it->second;
    return key.size() <= 5 ? key : key.substr(0, 5);
}

// What the keycap of `kind` reads ("" = none); a second line after '\n'.
std::string Label(const std::string& kind, const std::map<std::string, std::string>& keys)
{
    static const std::map<std::string, std::vector<const char*>> groups = {
        { "a", { "a" } }, { "b", { "b" } }, { "x", { "x" } }, { "y", { "y" } },
        { "lb", { "left_shoulder" } }, { "rb", { "right_shoulder" } }, { "lt", { "left_trigger" } },
        { "rt", { "right_trigger" } }, { "start", { "start" } }, { "back", { "back" } },
        { "lclick", { "lstick_press" } }, { "rclick", { "rstick_press" } },
        { "dpad", { "dpad_up", "dpad_left", "dpad_down", "dpad_right" } },
        { "lstick", { "lstick_up", "lstick_left", "lstick_down", "lstick_right" } },
        { "rstick", { "rstick_up", "rstick_left", "rstick_down", "rstick_right" } },
        { "lstick_h", { "lstick_left", "lstick_right" } }, { "rstick_h", { "rstick_left", "rstick_right" } },
        { "lstick_v", { "lstick_up", "lstick_down" } }, { "rstick_v", { "rstick_up", "rstick_down" } },
    };
    const auto g = groups.find(kind);
    if (g == groups.end())
        return {};
    std::vector<std::string> caps;
    for (const char* id : g->second)
    {
        const auto it = keys.find(id);
        caps.push_back(it == keys.end() ? std::string() : Cap(Pick(it->second)));
        if (caps.back().empty())
            return {};
    }
    if (caps.size() == 1)
        return caps[0];
    // Shift+Up, Shift+Left, ... -> "Shift" over the arrows
    if (std::all_of(caps.begin(), caps.end(), [](const std::string& c) { return c.find('+', 1) != std::string::npos; }))
    {
        const std::string mod = caps[0].substr(0, caps[0].rfind('+'));
        if (std::all_of(caps.begin(), caps.end(), [&](const std::string& c) { return c.substr(0, c.rfind('+')) == mod; }))
        {
            std::string rest;
            for (const std::string& c : caps)
                rest += c.substr(c.rfind('+') + 1);
            return mod + "\n" + rest;
        }
    }
    std::string out;
    const bool letters = caps.size() == 4 &&
        std::all_of(caps.begin(), caps.end(), [](const std::string& c) { return Utf8Length(c) == 1; });
    for (const std::string& c : caps)
        out += (out.empty() || letters ? "" : "/") + c;
    return out;   // "WASD", "A/D"
}

std::wstring Wide(const std::string& s)
{
    std::wstring w(s.size(), L'\0');
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
    w.resize(n > 0 ? size_t(n) : 0);
    return w;
}

// ---- the drawings beside the executable

// [nascar] <exe>\resources\buttons\ (the package layout since 29 Nov), else the old <exe>\buttons\. Decided once.
std::wstring ButtonsDir()
{
    static const std::wstring dir = [] {
        wchar_t path[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring exe(path, n);
        const size_t slash = exe.find_last_of(L"\\/");
        const std::wstring root = slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash + 1);
        const DWORD a = GetFileAttributesW((root + L"resources\\buttons").c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? root + L"resources\\buttons\\" : root + L"buttons\\";
    }();
    return dir;
}

std::vector<uint8_t> ReadWhole(const std::wstring& path)
{
    std::vector<uint8_t> data;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return data;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 22))
    {
        data.resize(size_t(size.QuadPart));
        DWORD got = 0;
        if (!::ReadFile(f, data.data(), DWORD(data.size()), &got, nullptr) || got != data.size())
            data.clear();
    }
    CloseHandle(f);
    return data;
}

// An uncompressed 32-bit TGA of exactly w x h (tools/make_button_icons.py) as RGBA8 rows, top row first.
std::vector<uint8_t> LoadTga(const std::wstring& path, uint32_t w, uint32_t h)
{
    const std::vector<uint8_t> f = ReadWhole(path);
    if (f.size() < 18 + size_t(w) * h * 4 || f[2] != 2 || f[16] != 32 || (f[12] | f[13] << 8) != int(w) ||
        (f[14] | f[15] << 8) != int(h))
        return {};
    const uint8_t* src = f.data() + 18 + f[0];
    if (size_t(src - f.data()) + size_t(w) * h * 4 > f.size())
        return {};
    const bool topDown = (f[17] & 0x20) != 0;
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++)
    {
        const uint8_t* s = src + size_t(topDown ? y : h - 1 - y) * w * 4;
        uint8_t* d = rgba.data() + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; x++, s += 4, d += 4)
        {
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
        }
    }
    return rgba;
}

std::mutex g_mutex;
std::map<std::string, std::vector<uint8_t>> g_images;   // "ps/menu_a" -> pixels (empty: no file); read once
std::map<std::string, std::string> g_fileLabels;        // buttons\kb\labels.txt
bool g_labelsRead = false;

const std::vector<uint8_t>& Image(const char* style, const Tex& t)
{
    const std::string key = std::string(style) + "/" + t.name;
    auto it = g_images.find(key);
    if (it == g_images.end())
        it = g_images.emplace(key, LoadTga(ButtonsDir() + Wide(style) + L"\\" + Wide(t.name) + L".tga", t.width, t.height)).first;
    return it->second;
}

const std::string& FileLabel(const char* name)
{
    if (!g_labelsRead)
    {
        g_labelsRead = true;
        const std::vector<uint8_t> f = ReadWhole(ButtonsDir() + L"kb\\labels.txt");
        for (std::string line : Split(std::string(f.begin(), f.end()), '\n'))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const size_t eq = line.find('=');
            if (line.empty() || line[0] == '#' || eq == std::string::npos)
                continue;
            std::string label = line.substr(eq + 1);
            for (size_t p; (p = label.find("\\n")) != std::string::npos;)
                label.replace(p, 2, "\n");
            g_fileLabels[line.substr(0, eq)] = label;
        }
    }
    static const std::string none;
    const auto it = g_fileLabels.find(name);
    return it == g_fileLabels.end() ? none : it->second;
}

// ---- a keycap drawn here (a key the player bound differently from the kb\ drawings)

void PaintKeycap(uint8_t* rgba, const Tex& t, const std::wstring& label)
{
    const int w = int(std::min<uint32_t>(t.x1, t.width)) - t.x0, h = int(std::min<uint32_t>(t.y1, t.height)) - t.y0;
    if (w < 8 || h < 8)
        return;
    std::vector<std::wstring> lines;
    for (size_t p = 0;;)
    {
        const size_t q = label.find(L'\n', p);
        lines.push_back(label.substr(p, q == std::wstring::npos ? std::wstring::npos : q - p));
        if (q == std::wstring::npos)
            break;
        p = q + 1;
    }
    size_t longest = 0;
    for (const std::wstring& l : lines)
        longest = std::max(longest, l.size());
    // the cap: a short key stays square-ish, a long name or two lines use the rectangle's width
    const float capW = longest > 2 || lines.size() > 1 ? float(w) : std::min(float(w), std::max(float(h), h * 0.55f * longest));
    const float capX = (w - capW) * 0.5f;
    // the text's coverage, from GDI (white on black, greyscale antialiasing)
    std::vector<uint8_t> text(size_t(w) * h, 0);
    if (HDC dc = CreateCompatibleDC(nullptr))
    {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        if (HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0))
        {
            HGDIOBJ oldBmp = SelectObject(dc, bmp);
            memset(bits, 0, size_t(w) * h * 4);
            const int innerW = int(capW) - 6, innerH = h - 6;
            int px = int(innerH / float(lines.size()) * (longest <= 1 ? 0.95f : 0.8f));
            HFONT font = nullptr;
            for (; px >= 7; px--)
            {
                if (font)
                    DeleteObject(font);
                font = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                    ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
                SelectObject(dc, font);
                int widest = 0;
                for (const std::wstring& l : lines)
                {
                    SIZE ts{};
                    GetTextExtentPoint32W(dc, l.c_str(), int(l.size()), &ts);
                    widest = std::max(widest, int(ts.cx));
                }
                if (widest <= innerW && int(lines.size()) * px * 1.05f <= innerH + 2)
                    break;
            }
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            const float lineH = px * 1.05f, top = (h - 2) * 0.5f - lineH * lines.size() * 0.5f;
            for (size_t i = 0; i < lines.size(); i++)
            {
                RECT rc{ int(capX), int(top + lineH * i) - 1, int(capX + capW), int(top + lineH * (i + 1)) - 1 };
                DrawTextW(dc, lines[i].c_str(), int(lines[i].size()), &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            GdiFlush();
            const uint8_t* b = static_cast<const uint8_t*>(bits);
            for (size_t i = 0; i < text.size(); i++)
                text[i] = b[i * 4 + 1];
            SelectObject(dc, oldBmp);
            if (font)
                DeleteObject(font);
            DeleteObject(bmp);
        }
        DeleteDC(dc);
    }
    // a rounded rectangle, light grey with a dark rim and a darker bottom edge (the key's side) [mk9]
    const float cx = capX + capW * 0.5f, cy = (h - 2) * 0.5f, hx = capW * 0.5f - 1.0f, hy = (h - 2) * 0.5f - 1.0f;
    const float r = std::min(hx, hy) * 0.38f;
    auto sdf = [&](float x, float y, float dy) {
        const float qx = std::fabs(x - cx) - (hx - r), qy = std::fabs(y - cy - dy) - (hy - r);
        const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
    };
    for (int y = 0; y < h; y++)
    {
        uint8_t* dst = rgba + (size_t(t.y0 + y) * t.width + t.x0) * 4;
        for (int x = 0; x < w; x++, dst += 4)
        {
            const float px = x + 0.5f, py = y + 0.5f;
            const float side = std::clamp(0.5f - sdf(px, py, 2.0f), 0.0f, 1.0f);
            const float d = sdf(px, py, 0.0f);
            const float top = std::clamp(0.5f - d, 0.0f, 1.0f), face = std::clamp(0.5f - (d + 1.6f), 0.0f, 1.0f);
            const float a = std::max(top, side);
            if (a <= 0.0f)
                continue;   // stays cleared
            const float grad = 1.0f - 0.22f * (py / h);
            float cr = 40, cg = 40, cb = 44;
            if (top > 0.0f)
            {
                const float fr = 244 * grad, fg = 244 * grad, fb = 246 * grad;
                cr += (fr - cr) * face; cg += (fg - cg) * face; cb += (fb - cb) * face;
            }
            const float tt = face * text[size_t(y) * w + x] / 255.0f;
            cr += (22 - cr) * tt; cg += (22 - cg) * tt; cb += (26 - cb) * tt;
            dst[0] = uint8_t(cr); dst[1] = uint8_t(cg); dst[2] = uint8_t(cb); dst[3] = uint8_t(a * 255.0f + 0.5f);
        }
    }
}
} // namespace

// True while the button textures need our pixels (PlayStation glyphs or keycaps).
bool Mk9ButtonIconsPS()
{
    const std::string e = IconsEnv();
    return e == "ps" || IsKeyboard(e);
}

// Changes whenever the painted pixels would: mixed into the textures' content hash, so they are uploaded again
// when the player switches icons or changes a key. 0 = the game's own glyphs.
uint64_t Mk9ButtonIconsKey()
{
    const std::string e = IconsEnv();
    if (e == "ps")
        return 0x5053000000000000ull;
    if (IsKeyboard(e))
        return Fnv1a(reinterpret_cast<const uint8_t*>(e.data()), e.size()) | 1;
    return 0;
}

// The button texture this is (index into kTextures), or -1. guest: its base level in guest memory (tiled).
int Mk9ButtonAtlas(const uint8_t* guest, uint32_t width, uint32_t height, uint32_t format)
{
    if (!guest || (format != 6 && format != 19))
        return -1;
    bool sized = false;
    for (const Tex& t : kTextures)
        sized |= t.format == format && t.width == width && t.height == height;
    if (!sized)
        return -1;
    const uint64_t h = Fnv1a(guest, SpanBytes(format, width, height));
    for (int i = 0; i < kTextureCount; i++)
        if (kTextures[i].format == format && kTextures[i].width == width && kTextures[i].height == height && kTextures[i].fnv == h)
            return i;
    return -1;
}

// Replaces the decoded texture (RGBA8, width texels a row) with the PlayStation drawing or a keycap.
void Mk9PaintButtons(int atlas, uint8_t* rgba, uint32_t width)
{
    if (atlas < 0 || atlas >= kTextureCount || !rgba)
        return;
    const Tex& t = kTextures[atlas];
    if (width != t.width)
        return;
    const std::string env = IconsEnv();
    const size_t bytes = size_t(t.width) * t.height * 4;
    std::lock_guard lock(g_mutex);
    if (env == "ps")
    {
        const std::vector<uint8_t>& img = Image("ps", t);
        if (img.size() == bytes)
            memcpy(rgba, img.data(), bytes);
        return;   // no drawing beside the exe: the game's own glyph
    }
    if (!IsKeyboard(env))
        return;
    const std::string label = Label(t.kind, ParseKeys(env));
    if (label.empty())
        return;   // a button with no key: the game's own glyph
    if (FileLabel(t.name) == label)
    {
        const std::vector<uint8_t>& img = Image("kb", t);
        if (img.size() == bytes)
        {
            memcpy(rgba, img.data(), bytes);
            return;
        }
    }
    for (size_t i = 0; i < bytes; i += 4)   // cleared (transparent, dark: no fringe when filtered)
    {
        rgba[i] = 24; rgba[i + 1] = 24; rgba[i + 2] = 26; rgba[i + 3] = 0;
    }
    PaintKeycap(rgba, t, Wide(label));
}
