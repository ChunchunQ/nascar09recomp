// [nascarart] The boot art and music from the player's own game files (nascar_assets.h).
//
// Formats:
//  - EA BGFA1.05 archives (qkl_*.ast): header 0x40 bytes (count at 0x0C, directory start at 0x10, field widths at
//    0x20, name length at 0x2C), fixed-size directory entries; an entry can itself be a BGFA archive (sfx_*.ast in
//    qkl_fe2ig.ast), with offsets relative to its own start.
//  - XPR2 textures, zlib-packed in the archive: TX2D headers with the Xenos fetch constant; DXT blocks 16-bit swapped
//    and tiled (32 x 32 macro tiles).
//  - EA SNS (EAAC codec 3, "EA-XMA"): blocks of [flag | size (BE 24 bit), samples, ?] + XMA data; the data re-cut into
//    2048-byte packets (the last one of a block padded) is a plain XMA2 stream (checked with FFmpeg's xma2 decoder:
//    the full 234 s, no gaps).
//  - EA VP6 movie: SCHl / MVhd / MV0K / MV0F chunks (tag, LE size incl. the 8-byte header); MVhd's "vp60" pictures
//    are stored bottom-up.

#include "nascar_assets.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include "nascar_vp6.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if !defined(NASCAR_ASSETS_STANDALONE)
#include <rex/logging.h>
#endif

namespace fs = std::filesystem;

namespace nascar::assets {

// The intro movie's burnout: which frame each picture is.
const FramePick kFramePicks[7] = {
    {"a", 605},      // A: the car side-on under the lights (behind the SET UP YOUR GAME list)
    {"b", 718},      // B: head-on in the smoke, the driver's hand out of the window (left half of SIGN IN)
    {"boot0", 645},  // boot screen slides, 7 s each: smoke starts behind the car
    {"boot1", 662},
    {"boot2", 700},
    {"boot3", 728},
    {"boot4", 750},
};

namespace {

constexpr int kFormatVersion = 1;

// ---------------------------------------------------------------- reading the game: a folder or a disc image
struct Blob {   // a file of the game: the place in a host file
  fs::path host;
  uint64_t offset = 0, size = 0;
};

FILE* OpenRead(const fs::path& p) {
#if defined(_WIN32)
  return _wfopen(p.c_str(), L"rb");
#else
  return std::fopen(p.c_str(), "rb");
#endif
}
bool SeekTo(FILE* f, uint64_t off) {
#if defined(_WIN32)
  return _fseeki64(f, int64_t(off), SEEK_SET) == 0;
#else
  return fseeko(f, off_t(off), SEEK_SET) == 0;
#endif
}

class Reader {
 public:
  explicit Reader(const Blob& b) : blob_(b), f_(OpenRead(b.host)) {}
  ~Reader() { if (f_) std::fclose(f_); }
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;
  bool ok() const { return f_ != nullptr; }
  uint64_t size() const { return blob_.size; }
  // Reads through a network share can come back short now and then: a few tries.
  bool ReadAt(uint64_t off, void* dst, size_t n) {
    if (!f_ || off > blob_.size || n > blob_.size - off) return false;
    for (int tries = 0; tries < 3; tries++)
      if (SeekTo(f_, blob_.offset + off) && std::fread(dst, 1, n, f_) == n) return true;
    return false;
  }
  bool Read(uint64_t off, size_t n, std::vector<uint8_t>& out) {
    out.resize(n);
    return ReadAt(off, out.data(), n);
  }

 private:
  Blob blob_;
  FILE* f_;
};

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// Every file of an Xbox 360 disc image (XDVDFS; Redump images have the game partition at one of these offsets):
// lower-case name -> place. (As regpu/src/nascar_static_shaders.cpp IsoFiles / mk9-pc's Mk9IsoFiles.)
bool IsoFiles(const fs::path& iso, std::map<std::string, Blob>& files) {
  std::error_code ec;
  const uint64_t iso_size = fs::file_size(iso, ec);
  if (ec) return false;
  Reader r(Blob{iso, 0, iso_size});
  if (!r.ok()) return false;
  uint64_t base = UINT64_MAX;
  for (uint64_t off : {0ull, 0x2080000ull, 0xFD90000ull, 0x18300000ull}) {
    char magic[20];
    if (r.ReadAt(off + 0x10000, magic, 20) && std::memcmp(magic, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
      base = off;
      break;
    }
  }
  uint8_t root[8];
  if (base == UINT64_MAX || !r.ReadAt(base + 0x10000 + 20, root, 8)) return false;
  std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> dirs{{"", {Le32(root), Le32(root + 4)}}};
  for (size_t di = 0; di < dirs.size() && di < 4096; di++) {
    const auto [prefix, ds] = dirs[di];
    if (ds.second == 0 || ds.second > (16u << 20)) continue;
    std::vector<uint8_t> d;
    if (!r.Read(base + uint64_t(ds.first) * 2048, ds.second, d)) continue;
    std::vector<size_t> stack{0}, seen;
    while (!stack.empty() && seen.size() < 100000) {
      const size_t o = stack.back();
      stack.pop_back();
      if (o + 14 > d.size() || std::find(seen.begin(), seen.end(), o) != seen.end()) continue;
      seen.push_back(o);
      const uint16_t l = uint16_t(d[o] | d[o + 1] << 8), rr = uint16_t(d[o + 2] | d[o + 3] << 8);
      const uint32_t sec = Le32(&d[o + 4]), sz = Le32(&d[o + 8]);
      const uint8_t attr = d[o + 12], nl = d[o + 13];
      if (l == 0xFFFF || o + 14 + nl > d.size()) continue;
      if (l) stack.push_back(size_t(l) * 4);
      if (rr) stack.push_back(size_t(rr) * 4);
      const std::string name = prefix + Lower(std::string(reinterpret_cast<const char*>(&d[o + 14]), nl));
      if (attr & 0x10) dirs.push_back({name + "/", {sec, sz}});
      else files[name] = Blob{iso, base + uint64_t(sec) * 2048, sz};
    }
  }
  return !files.empty();
}

// The game's top-level files by lower-case name: a folder's, or a disc image's.
bool GameFiles(const fs::path& game, std::map<std::string, Blob>& files) {
  std::error_code ec;
  if (fs::is_regular_file(game, ec)) return IsoFiles(game, files);
  for (auto it = fs::directory_iterator(game, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const uint64_t sz = it->file_size(ec);
    if (ec) continue;
#if defined(_WIN32)
    std::wstring w = it->path().filename().wstring();
    std::string n;
    for (wchar_t c : w) n += c < 128 ? char(c) : '?';
#else
    std::string n = it->path().filename().string();
#endif
    files[Lower(n)] = Blob{it->path(), 0, sz};
  }
  return !files.empty();
}

// ---------------------------------------------------------------- BGFA1.05 archives
struct Entry { std::string name; uint64_t offset, size; };

// The directory of the archive at `base` in `r` (an archive inside an archive: base = the entry's offset).
bool BgfaEntries(Reader& r, uint64_t base, std::vector<Entry>& out) {
  out.clear();
  uint8_t h[0x40];
  if (!r.ReadAt(base, h, sizeof(h)) || std::memcmp(h, "BGFA", 4) != 0) return false;
  const uint32_t n = Le32(h + 0x0c), hdr = Le32(h + 0x10);
  const uint8_t* lay = h + 0x20;
  const uint32_t nh = Le32(h + 0x28), nl = Le32(h + 0x2c);
  const int fb = 1 + lay[1], hb = lay[2], ob = lay[3], sb = lay[4], xb = lay[5], sh = lay[6];
  const size_t es = size_t(fb + hb + ob + sb + xb) + nl;
  if (n == 0 || n > 1000000 || nl > 4096 || ob > 8 || sb > 8 || sh > 32 || es > 8192) return false;
  const uint64_t start = uint64_t(hdr) + 4 + uint64_t(nh ? nh - 1 : 0) * 4;
  std::vector<uint8_t> d;
  if (!r.Read(base + start, size_t(n) * es, d)) return false;
  out.reserve(n);
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t* e = &d[size_t(i) * es];
    const int q = fb + hb;
    uint64_t off = 0, size = 0;
    for (int k = ob - 1; k >= 0; k--) off = (off << 8) | e[q + k];
    for (int k = sb - 1; k >= 0; k--) size = (size << 8) | e[q + ob + k];
    const char* nm = reinterpret_cast<const char*>(e + q + ob + sb + xb);
    out.push_back({std::string(nm, strnlen(nm, nl)), base + (off << sh), size});
  }
  return true;
}
const Entry* Find(const std::vector<Entry>& es, const char* name) {
  const std::string want = Lower(name);
  for (const Entry& e : es)
    if (Lower(e.name) == want) return &e;
  return nullptr;
}

// ---------------------------------------------------------------- inflate (RFC 1950 / 1951; after zlib's puff.c)
class Inflater {
 public:
  Inflater(const uint8_t* in, size_t n, size_t max_out) : in_(in), n_(n), max_(max_out) {}
  bool Run(std::vector<uint8_t>& out) {
    out_ = &out;
    out.clear();
    if (n_ < 2 || (in_[0] & 0x0F) != 8 || ((in_[0] << 8) | in_[1]) % 31 != 0) return false;
    pos_ = 2;
    int last;
    do {
      last = Bits(1);
      const int type = Bits(2);
      bool ok = false;
      if (type == 0) ok = Stored();
      else if (type == 1) ok = Fixed();
      else if (type == 2) ok = Dynamic();
      if (!ok || err_) return false;
      if (out.size() >= max_) return true;  // as far as asked (a peek at the start)
    } while (!last);
    return true;
  }

 private:
  struct Huff { uint16_t count[16]; uint16_t symbol[320]; };
  int Bits(int need) {
    uint32_t val = bitbuf_;
    while (bitcnt_ < need) {
      if (pos_ >= n_) { err_ = true; return 0; }
      val |= uint32_t(in_[pos_++]) << bitcnt_;
      bitcnt_ += 8;
    }
    bitbuf_ = val >> need;
    bitcnt_ -= need;
    return int(val & ((1u << need) - 1));
  }
  bool Put(uint8_t b) {
    if (out_->size() >= max_) return false;
    out_->push_back(b);
    return true;
  }
  bool Stored() {
    bitbuf_ = 0;
    bitcnt_ = 0;
    if (pos_ + 4 > n_) return false;
    const unsigned len = in_[pos_] | in_[pos_ + 1] << 8;
    const unsigned nlen = in_[pos_ + 2] | in_[pos_ + 3] << 8;
    pos_ += 4;
    if (len != (~nlen & 0xffff) || pos_ + len > n_) return false;
    for (unsigned i = 0; i < len; i++)
      if (!Put(in_[pos_++])) return true;
    return true;
  }
  int Decode(const Huff& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
      code |= Bits(1);
      const int count = h.count[len];
      if (code - count < first) return h.symbol[index + (code - first)];
      index += count;
      first += count;
      first <<= 1;
      code <<= 1;
      if (err_) return -1;
    }
    return -1;
  }
  static bool Construct(Huff& h, const uint8_t* length, int n) {
    std::memset(h.count, 0, sizeof(h.count));
    for (int s = 0; s < n; s++) h.count[length[s]]++;
    if (h.count[0] == n) return true;  // no codes (a distance tree may be empty)
    int left = 1;
    for (int len = 1; len <= 15; len++) {
      left <<= 1;
      left -= h.count[len];
      if (left < 0) return false;  // over-subscribed
    }
    uint16_t offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = uint16_t(offs[len] + h.count[len]);
    for (int s = 0; s < n; s++)
      if (length[s]) h.symbol[offs[length[s]]++] = uint16_t(s);
    return true;
  }
  bool Codes(const Huff& lencode, const Huff& distcode) {
    static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                       35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
      int sym = Decode(lencode);
      if (sym < 0 || err_) return false;
      if (sym < 256) {
        if (!Put(uint8_t(sym))) return true;
      } else if (sym == 256) {
        return true;
      } else {
        sym -= 257;
        if (sym >= 29) return false;
        const int len = lbase[sym] + Bits(lext[sym]);
        const int ds = Decode(distcode);
        if (ds < 0 || ds >= 30) return false;
        const size_t dist = size_t(dbase[ds] + Bits(dext[ds]));
        if (err_ || dist > out_->size()) return false;
        for (int i = 0; i < len; i++)
          if (!Put((*out_)[out_->size() - dist])) return true;
      }
    }
  }
  bool Fixed() {
    static Huff lencode, distcode;
    static std::once_flag once;
    std::call_once(once, [] {
      uint8_t lengths[320];
      int s = 0;
      for (; s < 144; s++) lengths[s] = 8;
      for (; s < 256; s++) lengths[s] = 9;
      for (; s < 280; s++) lengths[s] = 7;
      for (; s < 288; s++) lengths[s] = 8;
      Construct(lencode, lengths, 288);
      for (s = 0; s < 30; s++) lengths[s] = 5;
      Construct(distcode, lengths, 30);
    });
    return Codes(lencode, distcode);
  }
  bool Dynamic() {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[320] = {};
    const int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
    if (err_ || nlen > 286 || ndist > 30) return false;
    for (int i = 0; i < ncode; i++) lengths[order[i]] = uint8_t(Bits(3));
    Huff lencode, distcode;
    if (!Construct(lencode, lengths, 19)) return false;
    int index = 0;
    while (index < nlen + ndist) {
      int sym = Decode(lencode);
      if (sym < 0 || err_) return false;
      if (sym < 16) {
        lengths[index++] = uint8_t(sym);
      } else {
        int len = 0, rep;
        if (sym == 16) {
          if (index == 0) return false;
          len = lengths[index - 1];
          rep = 3 + Bits(2);
        } else if (sym == 17) {
          rep = 3 + Bits(3);
        } else {
          rep = 11 + Bits(7);
        }
        if (index + rep > nlen + ndist) return false;
        while (rep--) lengths[index++] = uint8_t(len);
      }
    }
    if (lengths[256] == 0) return false;
    if (!Construct(lencode, lengths, nlen) || !Construct(distcode, lengths + nlen, ndist)) return false;
    return Codes(lencode, distcode);
  }

  const uint8_t* in_;
  size_t n_, pos_ = 0, max_;
  uint32_t bitbuf_ = 0;
  int bitcnt_ = 0;
  bool err_ = false;
  std::vector<uint8_t>* out_ = nullptr;
};

// ---------------------------------------------------------------- XPR2 textures
// Xenos tiled address of block (x, y) in a surface `w` blocks wide, `bpp` bytes per block (find_button_textures.py).
uint32_t Tiled(uint32_t x, uint32_t y, uint32_t w, uint32_t bpp) {
  const uint32_t aw = (w + 31) & ~31u;
  const uint32_t lb = (bpp >> 2) + ((bpp >> 1) >> (bpp >> 2));
  const uint32_t mac = ((x >> 5) + (y >> 5) * (aw >> 5)) << (lb + 7);
  const uint32_t mic = ((x & 7) + ((y & 6) << 2)) << lb;
  const uint32_t o = mac + ((mic & ~15u) << 1) + (mic & 15) + ((y & 8) << (3 + lb)) + ((y & 1) << 4);
  return ((((o & ~511u) << 3) + ((o & 448) << 2) + (o & 63) + ((y & 16) << 7) + ((((((y & 8) >> 2) + (x >> 3)) & 3)) << 6)) >> lb);
}

struct Image { int w = 0, h = 0; std::vector<uint8_t> bgra; };

// The first texture of an XPR2 resource (the zlib stream near the start of `blob`): DXT1 / DXT3 / DXT5 -> BGRA.
bool XprTexture(const std::vector<uint8_t>& blob, Image& img) {
  std::vector<uint8_t> r;
  bool found = false;
  for (size_t k = 0; k + 2 < blob.size() && k < 256 && !found; k++) {
    if (blob[k] != 0x78) continue;
    std::vector<uint8_t> peek;
    Inflater(&blob[k], blob.size() - k, 64).Run(peek);
    if (peek.size() >= 4 && std::memcmp(peek.data(), "XPR2", 4) == 0)
      found = Inflater(&blob[k], blob.size() - k, 64u << 20).Run(r);
  }
  if (!found || r.size() < 32) return false;
  const uint32_t hs = Be32(&r[4]), n = Be32(&r[12]);
  for (uint32_t k = 0; k < std::min(n, 64u); k++) {
    if (16 + 16 * k + 8 > r.size() || std::memcmp(&r[16 + 16 * k], "TX2D", 4) != 0) continue;
    const uint32_t off = Be32(&r[16 + 16 * k + 4]);
    if (size_t(12) + off + 0x34 > r.size()) return false;
    uint32_t fc[6];
    for (int i = 0; i < 6; i++) fc[i] = Be32(&r[12 + off + 0x1c + 4 * i]);
    const uint32_t fmt = fc[1] & 0x3f, w = (fc[2] & 0x1fff) + 1, h = ((fc[2] >> 13) & 0x1fff) + 1;
    if (fmt != 18 && fmt != 19 && fmt != 20) return false;  // k_DXT1, k_DXT2_3, k_DXT4_5
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bpb = fmt == 18 ? 8 : 16;
    const size_t base = size_t(12) + hs + size_t((fc[1] >> 12) << 12);
    const size_t span = size_t((bw + 31) & ~31u) * ((bh + 31) & ~31u) * bpb;
    if (base + span > r.size()) return false;
    img.w = int(w);
    img.h = int(h);
    img.bgra.assign(size_t(w) * h * 4, 0);
    for (uint32_t by = 0; by < bh; by++)
      for (uint32_t bx = 0; bx < bw; bx++) {
        const uint8_t* src = &r[base + size_t(Tiled(bx, by, bw, bpb)) * bpb];
        uint8_t blk[16];
        for (uint32_t i = 0; i < bpb; i += 2) {  // 8-in-16 swap
          blk[i] = src[i + 1];
          blk[i + 1] = src[i];
        }
        uint8_t alpha[16];
        const uint8_t* cb = blk;
        if (fmt == 19) {
          for (int i = 0; i < 16; i++) alpha[i] = uint8_t(((blk[i / 2] >> ((i & 1) * 4)) & 15) * 17);
          cb = blk + 8;
        } else if (fmt == 20) {
          const int a0 = blk[0], a1 = blk[1];
          uint64_t bits = 0;
          for (int i = 0; i < 6; i++) bits |= uint64_t(blk[2 + i]) << (8 * i);
          int al[8] = {a0, a1};
          if (a0 > a1)
            for (int i = 0; i < 6; i++) al[2 + i] = ((6 - i) * a0 + (i + 1) * a1) / 7;
          else {
            for (int i = 0; i < 4; i++) al[2 + i] = ((4 - i) * a0 + (i + 1) * a1) / 5;
            al[6] = 0;
            al[7] = 255;
          }
          for (int i = 0; i < 16; i++) alpha[i] = uint8_t(al[(bits >> (3 * i)) & 7]);
          cb = blk + 8;
        } else {
          std::memset(alpha, 255, sizeof(alpha));
        }
        const int c0 = cb[0] | cb[1] << 8, c1 = cb[2] | cb[3] << 8;
        const uint32_t idx = Le32(cb + 4);
        int col[4][3];
        for (int j = 0; j < 2; j++) {
          const int c = j ? c1 : c0;
          col[j][0] = (c >> 11 & 31) * 255 / 31;
          col[j][1] = (c >> 5 & 63) * 255 / 63;
          col[j][2] = (c & 31) * 255 / 31;
        }
        const bool three = fmt == 18 && c0 <= c1;
        for (int ch = 0; ch < 3; ch++) {
          if (three) {
            col[2][ch] = (col[0][ch] + col[1][ch]) / 2;
            col[3][ch] = 0;
          } else {
            col[2][ch] = (2 * col[0][ch] + col[1][ch]) / 3;
            col[3][ch] = (col[0][ch] + 2 * col[1][ch]) / 3;
          }
        }
        for (int i = 0; i < 16; i++) {
          const uint32_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
          if (x >= w || y >= h) continue;
          const int ci = (idx >> (2 * i)) & 3;
          uint8_t* o = &img.bgra[(size_t(y) * w + x) * 4];
          o[0] = uint8_t(col[ci][2]);
          o[1] = uint8_t(col[ci][1]);
          o[2] = uint8_t(col[ci][0]);
          o[3] = three && ci == 3 ? 0 : alpha[i];
        }
      }
    return true;
  }
  return false;
}

// The NASCAR 09 wordmark of the EA billboard (black letters, red "09" on white): letters white, 09 red, the white
// paper transparent; cropped to the letters (concepts/common.py nascar09_logo).
bool KeyLogo(const Image& bb, Image& out) {
  if (bb.w != 512 || bb.h != 256) return false;
  const int x0 = 66, y0 = 182, x1 = 446, y1 = 238;
  Image t;
  t.w = x1 - x0;
  t.h = y1 - y0;
  t.bgra.assign(size_t(t.w) * t.h * 4, 0);
  int bx0 = t.w, by0 = t.h, bx1 = -1, by1 = -1;
  for (int y = 0; y < t.h; y++)
    for (int x = 0; x < t.w; x++) {
      const uint8_t* s = &bb.bgra[(size_t(y + y0) * bb.w + x + x0) * 4];
      const int b = s[0], g = s[1], r = s[2];
      const float a = std::clamp((215.0f - float(std::min({r, g, b}))) / 90.0f, 0.0f, 1.0f);
      const bool red = r - g > 70;
      uint8_t* o = &t.bgra[(size_t(y) * t.w + x) * 4];
      o[0] = red ? 46 : 244;
      o[1] = red ? 16 : 242;
      o[2] = red ? 200 : 242;
      o[3] = uint8_t(a * 255.0f + 0.5f);
      if (o[3] > 40) {
        bx0 = std::min(bx0, x);
        by0 = std::min(by0, y);
        bx1 = std::max(bx1, x);
        by1 = std::max(by1, y);
      }
    }
  if (bx1 < bx0 || by1 < by0) return false;
  out.w = bx1 - bx0 + 1;
  out.h = by1 - by0 + 1;
  out.bgra.resize(size_t(out.w) * out.h * 4);
  for (int y = 0; y < out.h; y++)
    std::memcpy(&out.bgra[size_t(y) * out.w * 4], &t.bgra[(size_t(y + by0) * t.w + bx0) * 4], size_t(out.w) * 4);
  return true;
}

// ---------------------------------------------------------------- writing the pieces
bool WriteFileAtomic(const fs::path& p, const std::vector<uint8_t>& head, const uint8_t* data, size_t n) {
  const fs::path tmp = fs::path(p).concat(".tmp");
  FILE* f = nullptr;
#if defined(_WIN32)
  f = _wfopen(tmp.c_str(), L"wb");
#else
  f = std::fopen(tmp.c_str(), "wb");
#endif
  if (!f) return false;
  bool ok = (head.empty() || std::fwrite(head.data(), 1, head.size(), f) == head.size()) &&
            (n == 0 || std::fwrite(data, 1, n, f) == n);
  ok = std::fclose(f) == 0 && ok;
  std::error_code ec;
  if (ok) {
    fs::remove(p, ec);
    fs::rename(tmp, p, ec);
    ok = !ec;
  }
  if (!ok) fs::remove(tmp, ec);
  return ok;
}
void Put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; i++) v.push_back(uint8_t(x >> (8 * i)));
}
bool WritePicture(const fs::path& p, int w, int h, const std::vector<uint8_t>& bgra) {
  std::vector<uint8_t> head = {'N', 'B', 'G', 'R'};
  Put32(head, uint32_t(w));
  Put32(head, uint32_t(h));
  Put32(head, 0);
  return bgra.size() == size_t(w) * h * 4 && WriteFileAtomic(p, head, bgra.data(), bgra.size());
}

// The game files' sizes and times: the stamp (unchanged game: the cache stays).
std::string Identity(const fs::path& game, const std::map<std::string, Blob>& files) {
  std::string id = "v" + std::to_string(kFormatVersion);
  std::error_code ec;
  auto add = [&](const fs::path& p) {
    const auto t = fs::last_write_time(p, ec);
    id += " " + std::to_string(fs::file_size(p, ec)) + "@" +
          std::to_string(std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count());
  };
  if (fs::is_regular_file(game, ec)) {
    add(game);
  } else {
    for (const char* n : {"qkl_misc.ast", "qkl_stream.ast", "qkl_fe2ig.ast"})
      if (auto it = files.find(n); it != files.end()) add(it->second.host);
  }
  return id;
}

std::string ReadText(const fs::path& p) {
  FILE* f = OpenRead(p);
  if (!f) return {};
  char buf[512];
  const size_t n = std::fread(buf, 1, sizeof(buf), f);
  std::fclose(f);
  return std::string(buf, n);
}

// ---------------------------------------------------------------- the three pieces
bool ExtractMusic(std::map<std::string, Blob>& files, const fs::path& dir, std::string& log) {
  auto it = files.find("qkl_fe2ig.ast");
  if (it == files.end()) { log += "music: no qkl_fe2ig.ast\n"; return false; }
  Reader r(it->second);
  std::vector<Entry> top, swap, stream;
  if (!r.ok() || !BgfaEntries(r, 0, top)) { log += "music: qkl_fe2ig.ast unreadable\n"; return false; }
  const Entry* es = Find(top, "sfx_stream.ast");
  if (!es || !BgfaEntries(r, es->offset, stream)) { log += "music: no sfx_stream.ast\n"; return false; }
  const Entry* sns = Find(stream, "DAVIDROBIDOUX_NASCARTHEME_SNS");
  if (!sns || sns->size < 16 || sns->size > (64u << 20)) { log += "music: no DAVIDROBIDOUX_NASCARTHEME_SNS\n"; return false; }
  // the sound's header (EAAC: codec, channels, rate) is in sfx_swap.ast; NASCAR's is 44.1 kHz stereo EA-XMA
  uint32_t rate = 44100, channels = 2;
  if (const Entry* ew = Find(top, "sfx_swap.ast"); ew && BgfaEntries(r, ew->offset, swap)) {
    std::vector<uint8_t> snr;
    if (const Entry* h = Find(swap, "DAVIDROBIDOUX_NASCARTHEME"); h && h->size >= 8 && h->size <= 4096 && r.Read(h->offset, size_t(h->size), snr)) {
      const uint32_t h1 = Be32(&snr[snr.size() - 8]);
      const uint32_t codec = (h1 >> 24) & 0xF, ch = ((h1 >> 18) & 0x3F) + 1, sr = h1 & 0x3FFFF;
      if (codec == 3 && ch >= 1 && ch <= 2 && sr >= 8000 && sr <= 48000) {
        rate = sr;
        channels = ch;
      }
    }
  }
  std::vector<uint8_t> d;
  if (!r.Read(sns->offset, size_t(sns->size), d)) { log += "music: read failed\n"; return false; }
  std::vector<uint8_t> packets;
  uint32_t count = 0, samples = 0;
  for (size_t p = 0; p + 12 <= d.size();) {
    const uint32_t h = Be32(&d[p]), sz = h & 0xFFFFFF;
    if (sz < 12 || p + sz > d.size()) break;
    samples += Be32(&d[p + 4]);
    for (size_t q = p + 12; q < p + sz; q += 2048) {
      const size_t n = std::min<size_t>(2048, p + sz - q);
      packets.insert(packets.end(), d.begin() + ptrdiff_t(q), d.begin() + ptrdiff_t(q + n));
      packets.resize(packets.size() + (2048 - n), 0);
      count++;
    }
    p += sz;
    if (h >> 31) break;
  }
  if (count < 16) { log += "music: no XMA packets\n"; return false; }
  std::vector<uint8_t> head = {'N', 'X', 'M', 'A'};
  Put32(head, 1);
  Put32(head, rate);
  Put32(head, channels);
  Put32(head, count);
  Put32(head, samples);
  Put32(head, 0);
  Put32(head, 0);
  if (!WriteFileAtomic(dir / "music.xma", head, packets.data(), packets.size())) { log += "music: write failed\n"; return false; }
  log += "music: " + std::to_string(count) + " packets, " + std::to_string(rate) + " Hz, " + std::to_string(channels) +
         " ch, " + std::to_string(samples / std::max(rate, 1u)) + " s\n";
  return true;
}

bool ExtractLogo(std::map<std::string, Blob>& files, const fs::path& dir, std::string& log) {
  auto it = files.find("qkl_misc.ast");
  if (it == files.end()) { log += "logo: no qkl_misc.ast\n"; return false; }
  Reader r(it->second);
  std::vector<Entry> top;
  if (!r.ok() || !BgfaEntries(r, 0, top)) { log += "logo: qkl_misc.ast unreadable\n"; return false; }
  const Entry* e = Find(top, "BILLBOARD_EA_NASCAR09_COL_SPEC.XPR");
  std::vector<uint8_t> blob;
  if (!e || e->size > (16u << 20) || !r.Read(e->offset, size_t(e->size), blob)) { log += "logo: no billboard\n"; return false; }
  Image bb, logo;
  if (!XprTexture(blob, bb) || !KeyLogo(bb, logo)) { log += "logo: texture not decoded\n"; return false; }
  if (!WritePicture(dir / "logo.bgra", logo.w, logo.h, logo.bgra)) { log += "logo: write failed\n"; return false; }
  log += "logo: " + std::to_string(logo.w) + "x" + std::to_string(logo.h) + "\n";
  return true;
}

bool ExtractFrames(std::map<std::string, Blob>& files, const fs::path& dir, std::string& log) {
  auto it = files.find("qkl_stream.ast");
  if (it == files.end()) { log += "frames: no qkl_stream.ast\n"; return false; }
  Reader r(it->second);
  std::vector<Entry> top;
  if (!r.ok() || !BgfaEntries(r, 0, top)) { log += "frames: qkl_stream.ast unreadable\n"; return false; }
  const Entry* e = Find(top, "nascar_ea_intro_video.vp6");
  if (!e) e = Find(top, "nascar_ea_intro_video_pal.vp6");
  std::vector<uint8_t> d;
  if (!e || e->size > (256u << 20) || !r.Read(e->offset, size_t(e->size), d)) { log += "frames: no intro movie\n"; return false; }
  int last = 0;
  for (const auto& p : kFramePicks) last = std::max(last, p.frame);
  vp6::Decoder dec;
  std::vector<uint8_t> bgra;
  bool flipped = true, seen_header = false;
  int fi = 0, written = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (size_t p = 0; p + 8 <= d.size() && fi <= last;) {
    const uint32_t sz = Le32(&d[p + 4]);
    if (sz < 8 || p + sz > d.size()) break;
    if (std::memcmp(&d[p], "MVhd", 4) == 0 && sz >= 16) {
      seen_header = true;
      flipped = std::memcmp(&d[p + 8], "vp60", 4) == 0;  // ("vp61"... would be upright: FFmpeg's VP6F)
    } else if (std::memcmp(&d[p], "MV0K", 4) == 0 || std::memcmp(&d[p], "MV0F", 4) == 0) {
      if (!dec.Decode(&d[p + 8], sz - 8)) {
        log += "frames: frame " + std::to_string(fi) + " not decoded\n";
        return false;
      }
      for (const auto& pick : kFramePicks)
        if (pick.frame == fi) {
          dec.ToBgra(bgra, flipped);
          if (!WritePicture(dir / (std::string(pick.name) + ".bgra"), dec.width(), dec.height(), bgra)) {
            log += "frames: write failed\n";
            return false;
          }
          written++;
        }
      fi++;
    }
    p += sz;
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  log += "frames: " + std::to_string(written) + " of " + std::to_string(std::size(kFramePicks)) + " (" + std::to_string(fi) +
         " decoded in " + std::to_string(int(secs * 1000)) + " ms" + (seen_header ? "" : ", no MVhd") + ")\n";
  return written == int(std::size(kFramePicks));
}

// ---------------------------------------------------------------- state
std::mutex g_mutex;
fs::path g_dir;
std::atomic<bool> g_started{false}, g_music{false}, g_art{false};

bool PicturesThere(const fs::path& dir) {
  std::error_code ec;
  if (!fs::exists(dir / "logo.bgra", ec)) return false;
  for (const auto& p : kFramePicks)
    if (!fs::exists(dir / (std::string(p.name) + ".bgra"), ec)) return false;
  return true;
}

void Log(const std::string& text) {
#if !defined(NASCAR_ASSETS_STANDALONE)
  size_t a = 0;
  while (a < text.size()) {
    const size_t b = text.find('\n', a);
    const std::string line = text.substr(a, b == std::string::npos ? std::string::npos : b - a);
    if (!line.empty()) REXLOG_INFO("[nascarart] {}", line);
    if (b == std::string::npos) break;
    a = b + 1;
  }
#else
  std::fputs(text.c_str(), stderr);
#endif
}

}  // namespace

bool Extract(const fs::path& game, const fs::path& dir, std::string* log_out) {
  std::string log;
  std::map<std::string, Blob> files;
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (!GameFiles(game, files)) {
    log += "no game files\n";
    if (log_out) *log_out += log;
    return false;
  }
  const std::string id = Identity(game, files);
  const bool force = [] { const char* e = std::getenv("NASCAR_BOOT_REEXTRACT"); return e && *e == '1'; }();
  if (!force && ReadText(dir / "stamp.txt") == id && fs::exists(dir / "music.xma", ec) && PicturesThere(dir)) {
    g_music = true;
    g_art = true;
    log += "cached (" + id + ")\n";
    if (log_out) *log_out += log;
    return true;
  }
  fs::remove(dir / "stamp.txt", ec);
  const auto t0 = std::chrono::steady_clock::now();
  const bool music = ExtractMusic(files, dir, log);   // first: the window plays it as soon as it is there
  if (music) g_music = true;
  const bool logo = ExtractLogo(files, dir, log);
  const bool frames = ExtractFrames(files, dir, log);
  if (logo && frames) g_art = true;
  const bool all = music && logo && frames;
  if (all) WriteFileAtomic(dir / "stamp.txt", {}, reinterpret_cast<const uint8_t*>(id.data()), id.size());
  log += std::string(all ? "done" : "incomplete") + " in " +
         std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()) +
         " ms\n";
  if (log_out) *log_out += log;
  return all;
}

void Start(const fs::path& game, const fs::path& cache_root) {
  if (game.empty() || cache_root.empty()) return;
  if (const char* e = std::getenv("NASCAR_BOOT_ART"); e && *e == '0') return;
  if (g_started.exchange(true)) return;
  const fs::path dir = cache_root / "nascar_boot";
  {
    std::lock_guard lock(g_mutex);
    g_dir = dir;
  }
#if defined(_WIN32)
  SetEnvironmentVariableW(L"NASCAR_BOOT_DIR", dir.wstring().c_str());   // the ReGPU boot screen's pictures
  _wputenv_s(L"NASCAR_BOOT_DIR", dir.wstring().c_str());
#endif
  std::thread([game, dir] {
    std::string log;
    try {
      Extract(game, dir, &log);
    } catch (...) {
      log += "failed (exception)\n";
    }
    Log(log);
  }).detach();
}

fs::path Dir() {
  std::lock_guard lock(g_mutex);
  return g_dir;
}
bool MusicReady() { return g_music.load(); }
bool ArtReady() { return g_art.load(); }

bool LoadPicture(const std::string& name, std::vector<uint8_t>& bgra, int* w, int* h) {
  const fs::path dir = Dir();
  if (dir.empty()) return false;
  if (name != "logo" && !g_art.load()) return false;   // (the frames come last; a half-written one is never read)
  FILE* f = OpenRead(dir / (name + ".bgra"));
  if (!f) return false;
  uint8_t head[16];
  bool ok = std::fread(head, 1, 16, f) == 16 && std::memcmp(head, "NBGR", 4) == 0;
  const uint32_t iw = ok ? Le32(head + 4) : 0, ih = ok ? Le32(head + 8) : 0;
  ok = ok && iw > 0 && ih > 0 && iw <= 8192 && ih <= 8192;
  if (ok) {
    bgra.resize(size_t(iw) * ih * 4);
    ok = std::fread(bgra.data(), 1, bgra.size(), f) == bgra.size();
  }
  std::fclose(f);
  if (!ok) return false;
  if (w) *w = int(iw);
  if (h) *h = int(ih);
  return true;
}

}  // namespace nascar::assets
