// [nascar] NASCAR 09: every shader in the player's game files, for ReGPU to compile on the first start
// (Host::staticShaders). After MK9's regpu/src/mk9_static_shaders.cpp.
//
// NASCAR keeps its shaders in qkl_boot.ast (an EA "BGFA" big file) as plain, uncompressed XGMicrocode
// containers (0x102A11xx: virtual part, then the physical part with the microcode), the same container
// MK9's UE3 packages hold. The other .ast files hold none (checked 25 Nov 2026 on the EU disc: 388 shaders,
// 205 pixel / 183 vertex, all in qkl_boot.ast; every pixel shader of a played session matched 1:1, every
// runtime vertex shader was a patched copy of a shipped one). The search hands ReGPU the microcode exactly
// as the game later loads it (big endian, trimmed with ucode::UsedDwords: ReGPU's runtime hash). Vertex
// shaders are the shipped ones ReGPU rebuilds the game's patched variants from (VertexPatch, the seed's "V"
// lines). The list is saved in <cache>\regpu\nascar_static_shaders.bin (the player's own game data, on the
// player's PC, never shipped), so only the first start reads the game files.
// [nascar] 29 Nov: the game may be a disc image (.iso, nascar_game_path / NASCAR_GAME_DIR): qkl_boot.ast is then read
// in place inside the image (IsoFiles, after mk9-pc's Mk9IsoFiles in mk9_boot_screen.cpp).
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "regpu/regpu.h"
#include "gpu/ucode.h"

namespace fs = std::filesystem;

extern const char kNascarPipelineSeed[]; // regpu\seed\pipelines.manifest (players' pipelines), compiled in
std::wstring NascarGamePathSetting(); // regpu_graphics_system.cpp: the cvar nascar_game_path ("" when unset)

namespace
{
uint32_t BE(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

uint64_t Fnv(const void* data, size_t bytes)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < bytes; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

struct Found
{
    std::unordered_set<uint64_t> seen;
    std::vector<regpu::ScannedShader> shaders;
};

constexpr size_t kMaxContainer = 0x80000 + 28; // virtual + physical part (each at most 0x40000), header

// The containers starting in [0, limit) of one buffer (as mk9_static_shaders.cpp's ScanContainers).
void ScanContainers(const uint8_t* b, size_t n, size_t limit, Found& found)
{
    for (size_t i = 0; i < limit && i + 28 <= n; ++i)
    {
        if (b[i] != 0x10 || b[i + 1] != 0x2A || b[i + 2] != 0x11)
            continue;
        const uint32_t sig = BE(&b[i]), vs = BE(&b[i + 4]), ps = BE(&b[i + 8]);
        if (vs < 24 || vs > 0x40000 || ps == 0 || ps > 0x40000 || i + vs + ps > n)
            continue;
        const uint32_t header = BE(&b[i + 24]);
        if (size_t(header) + 8 > vs)
            continue;
        const size_t start = i + vs + BE(&b[i + header]);
        const uint32_t size = BE(&b[i + header + 4]);
        if (!size || (size & 3) || size > 0x20000 || start + size > i + vs + ps)
            continue;
        const bool pixel = !(sig & 1);
        std::vector<uint32_t> code(size / 4);
        std::memcpy(code.data(), &b[start], size);
        code.resize(ucode::UsedDwords(code.data(), uint32_t(code.size())));
        if (code.empty())
            continue;
        const uint64_t hash = Fnv(code.data(), code.size() * 4) ^ (pixel ? 1 : 0);
        if (found.seen.insert(hash).second)
            found.shaders.push_back({ pixel, std::move(code) });
    }
}

// One big file, read in 32 MB blocks (a container may straddle two: each block keeps the tail of the last).
// [nascar] offset / size: a file inside a disc image (the whole file when size is ~0).
void ScanFile(const fs::path& path, Found& found, uint64_t offset = 0, uint64_t size = ~0ull)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return;
    if (offset && !f.seekg(std::streamoff(offset)))
        return;
    constexpr size_t kBlock = 32u << 20;
    std::vector<uint8_t> buf;
    uint64_t left = size;
    for (;;)
    {
        const size_t keep = buf.size();
        const size_t want = size_t(std::min<uint64_t>(kBlock, left));
        buf.resize(keep + want);
        f.read(reinterpret_cast<char*>(buf.data() + keep), std::streamsize(want));
        const size_t got = size_t(f.gcount());
        buf.resize(keep + got);
        left -= got;
        const bool last = got < kBlock || left == 0;
        // Containers starting here are scanned now; the last kMaxContainer bytes wait for the next block.
        const size_t limit = last ? buf.size() : (buf.size() > kMaxContainer ? buf.size() - kMaxContainer : 0);
        ScanContainers(buf.data(), buf.size(), limit, found);
        if (last)
            break;
        buf.erase(buf.begin(), buf.begin() + std::ptrdiff_t(limit));
    }
}

// ---------------------------------------------------------------- the saved list
constexpr uint32_t kSavedMagic = 0x4E534353; // "NSCS"
constexpr uint32_t kSavedVersion = 1;

fs::path SavedPath()
{
    return regpu::GetConfig().userDir / "nascar_static_shaders.bin";
}

bool Load(std::vector<regpu::ScannedShader>& out)
{
    std::ifstream f(SavedPath(), std::ios::binary);
    uint32_t head[3] = {};
    if (!f.read(reinterpret_cast<char*>(head), sizeof(head)) || head[0] != kSavedMagic || head[1] != kSavedVersion)
        return false;
    out.reserve(head[2]);
    for (uint32_t i = 0; i < head[2]; i++)
    {
        uint32_t meta[2] = {};
        if (!f.read(reinterpret_cast<char*>(meta), sizeof(meta)) || meta[1] == 0 || meta[1] > 0x8000)
            return false;
        regpu::ScannedShader s{ meta[0] != 0, std::vector<uint32_t>(meta[1]) };
        if (!f.read(reinterpret_cast<char*>(s.code.data()), std::streamsize(meta[1] * 4)))
            return false;
        out.push_back(std::move(s));
    }
    return true;
}

void Save(const std::vector<regpu::ScannedShader>& shaders)
{
    std::error_code ec;
    fs::create_directories(SavedPath().parent_path(), ec);
    const fs::path tmp = SavedPath().wstring() + L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        const uint32_t head[3] = { kSavedMagic, kSavedVersion, uint32_t(shaders.size()) };
        f.write(reinterpret_cast<const char*>(head), sizeof(head));
        for (const auto& s : shaders)
        {
            const uint32_t meta[2] = { s.pixel ? 1u : 0u, uint32_t(s.code.size()) };
            f.write(reinterpret_cast<const char*>(meta), sizeof(meta));
            f.write(reinterpret_cast<const char*>(s.code.data()), std::streamsize(s.code.size() * 4));
        }
        if (!f)
            return;
    }
    fs::rename(tmp, SavedPath(), ec);
}

// The game: NASCAR_GAME_DIR (src/offline/offline_setup.cpp FinalizePaths sets it to game_data_root: a folder or, since
// 29 Nov, a disc image). Empty when it is neither.
// Without the variable: nascar09.exe's cvar nascar_game_path (NascarGamePathSetting, regpu_graphics_system.cpp).
fs::path GamePath()
{
    wchar_t buf[4096] = {};
    const DWORD n = GetEnvironmentVariableW(L"NASCAR_GAME_DIR", buf, DWORD(std::size(buf)));
    std::error_code ec;
    for (const fs::path& game : { n && n < std::size(buf) ? fs::path(buf) : fs::path(), fs::path(NascarGamePathSetting()) })
        if (!game.empty() && (fs::is_directory(game, ec) || fs::is_regular_file(game, ec)))
            return game;
    return {};
}

// [nascar] Every file of an Xbox 360 disc image (XDVDFS; Redump images have the game partition at one of the offsets
// below): lower-case path with "/" between folders, byte offset in the image, size. False: not a game image.
// (As mk9-pc's Mk9IsoFiles, mk9_boot_screen.cpp.)
struct IsoFile
{
    std::string name;
    uint64_t offset;
    uint32_t size;
};
bool IsoFiles(const fs::path& iso, std::vector<IsoFile>& files)
{
    files.clear();
    FILE* f = _wfopen(iso.c_str(), L"rb");
    if (!f)
        return false;
    // Reads through a network share can come back short now and then: a few tries.
    auto readAt = [&](uint64_t off, void* dst, size_t n) {
        for (int tries = 0; tries < 3; tries++)
            if (_fseeki64(f, int64_t(off), SEEK_SET) == 0 && fread(dst, 1, n, f) == n)
                return true;
        return false;
    };
    uint64_t base = UINT64_MAX;
    for (uint64_t off : { 0ull, 0x2080000ull, 0xFD90000ull, 0x18300000ull })
    {
        char magic[20];
        if (readAt(off + 0x10000, magic, 20) && std::memcmp(magic, "MICROSOFT*XBOX*MEDIA", 20) == 0)
        {
            base = off;
            break;
        }
    }
    uint32_t rootSector = 0, rootSize = 0;
    if (base == UINT64_MAX || !readAt(base + 0x10000 + 20, &rootSector, 4) || !readAt(base + 0x10000 + 24, &rootSize, 4))
    {
        fclose(f);
        return false;
    }
    auto lower = [](std::string x) {
        for (char& c : x)
            c = char(std::tolower(static_cast<unsigned char>(c)));
        return x;
    };
    // Each directory is a binary tree of entries (left, right, sector, size, attributes, name).
    std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> dirs{ { "", { rootSector, rootSize } } };
    for (size_t di = 0; di < dirs.size() && di < 4096; di++)
    {
        const auto [prefix, ds] = dirs[di];
        if (ds.second == 0 || ds.second > (16u << 20))
            continue;
        std::vector<uint8_t> d(ds.second);
        if (!readAt(base + uint64_t(ds.first) * 2048, d.data(), d.size()))
            continue;
        std::vector<size_t> stack{ 0 }, seen;
        while (!stack.empty())
        {
            const size_t o = stack.back();
            stack.pop_back();
            if (o + 14 > d.size() || std::find(seen.begin(), seen.end(), o) != seen.end())
                continue;
            seen.push_back(o);
            uint16_t l, r;
            uint32_t sec, sz;
            std::memcpy(&l, &d[o], 2);
            std::memcpy(&r, &d[o + 2], 2);
            std::memcpy(&sec, &d[o + 4], 4);
            std::memcpy(&sz, &d[o + 8], 4);
            const uint8_t attr = d[o + 12], nl = d[o + 13];
            if (l == 0xFFFF || o + 14 + nl > d.size())
                continue;
            if (l)
                stack.push_back(size_t(l) * 4);
            if (r)
                stack.push_back(size_t(r) * 4);
            const std::string name = prefix + lower(std::string(reinterpret_cast<const char*>(&d[o + 14]), nl));
            if (attr & 0x10)
                dirs.push_back({ name + "/", { sec, sz } });
            else
                files.push_back({ name, base + uint64_t(sec) * 2048, sz });
        }
    }
    fclose(f);
    return !files.empty();
}

// The big files with shaders: qkl_boot.ast (any letter case). Should a dump hold it under another name,
// every .ast up to 1 GB is read instead (the 2.4 GB streaming files hold no shaders).
std::vector<fs::path> ShaderFiles(const fs::path& game)
{
    std::vector<fs::path> boot, all;
    std::error_code ec;
    for (auto it = fs::directory_iterator(game, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        std::wstring name = it->path().filename().wstring();
        std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return wchar_t(towlower(c)); });
        if (name == L"qkl_boot.ast")
            boot.push_back(it->path());
        else if (name.size() > 4 && name.ends_with(L".ast") && fs::file_size(it->path(), ec) < (1ull << 30))
            all.push_back(it->path());
    }
    return boot.empty() ? all : boot;
}

// What the first start compiles: the pixel shaders players' pipelines use (the seed's "P vs ps ..." lines)
// and every vertex shader, which ReGPU only registers (the game draws patched copies of them, rebuilt from
// the seed's "V" lines).
std::vector<regpu::ScannedShader> ForFirstStart(std::vector<regpu::ScannedShader> all)
{
    std::unordered_set<uint64_t> used;
    for (const char* p = kNascarPipelineSeed; p && *p;)
    {
        const char* end = std::strchr(p, '\n');
        if (p[0] == 'P' && p[1] == ' ')
        {
            char* next = nullptr;
            std::strtoull(p + 2, &next, 16);               // vertex shader
            used.insert(std::strtoull(next, nullptr, 16)); // pixel shader
        }
        p = end ? end + 1 : p + std::strlen(p);
    }
    // NASCAR_STATIC_PS_ALL=1: every pixel shader (only ~200; for testing a full first start).
    const bool allPs = std::getenv("NASCAR_STATIC_PS_ALL") != nullptr;
    std::vector<regpu::ScannedShader> out;
    for (auto& s : all)
        if (!s.pixel || allPs || used.count(Fnv(s.code.data(), s.code.size() * 4) ^ 1))
            out.push_back(std::move(s));
    return out;
}
} // namespace

bool NascarStaticShadersSaved()
{
    std::error_code ec;
    return fs::exists(SavedPath(), ec);
}

std::vector<regpu::ScannedShader> NascarStaticShaders()
{
    std::vector<regpu::ScannedShader> out;
    if (Load(out))
        return ForFirstStart(std::move(out));
    out.clear();
    const fs::path game = GamePath();
    if (game.empty())
        return out; // no game files: the shaders are compiled as the game makes them
    Found found;
    std::error_code ec;
    if (fs::is_directory(game, ec))
    {
        for (const fs::path& file : ShaderFiles(game))
            ScanFile(file, found);
    }
    else
    {
        // [nascar] A disc image: qkl_boot.ast in any folder of it, else every .ast up to 1 GB (as ShaderFiles).
        std::vector<IsoFile> files, boot, all;
        IsoFiles(game, files);
        for (const IsoFile& file : files)
        {
            const size_t slash = file.name.find_last_of('/');
            const std::string leaf = slash == std::string::npos ? file.name : file.name.substr(slash + 1);
            if (leaf == "qkl_boot.ast")
                boot.push_back(file);
            else if (leaf.size() > 4 && leaf.ends_with(".ast") && file.size < (1u << 30))
                all.push_back(file);
        }
        for (const IsoFile& file : boot.empty() ? all : boot)
            ScanFile(game, found, file.offset, file.size);
    }
    out = std::move(found.shaders);
    if (!out.empty())
        Save(out); // all of them: a newer seed picks from the same list
    return ForFirstStart(std::move(out));
}
