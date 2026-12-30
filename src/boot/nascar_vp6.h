// [nascarart] A small On2 VP6 video decoder for the boot art (the burnout frames from the
// game's own intro movie, nascar_ea_intro_video.vp6 in qkl_stream.ast). Neither Media Foundation nor the SDK's
// static libavcodec decodes VP6, so the first start decodes the few frames it needs with this (nascar_assets.cpp);
// the frames are cached as BGRA under <cache>\nascar_boot\ and never shipped.
//
// A C++ port of FFmpeg 4.4's VP6 decoder (libavcodec/vp56.c, vp6.c, vp56data.c, vp56rac.c, vp6dsp.c, the C parts of
// vp3dsp.c / h264chroma / videodsp), range-coded streams only (EA's movies; the Huffman variant reports false).
// FFmpeg is LGPL 2.1 or later (Copyright (C) 2006 Aurelien Jacobs and the FFmpeg developers); this file and
// nascar_vp6.cpp are under the same licence (the game already links the SDK's static FFmpeg).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace nascar::vp6 {

class Decoder {
 public:
  Decoder();
  ~Decoder();
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  // One VP6 frame (an EA MV0K / MV0F chunk without its 8-byte header). `flipped`: the stream is stored bottom-up
  // (FourCC "vp60" in EA's MVhd: FFmpeg's AV_CODEC_ID_VP6). False: a broken or unsupported frame (the decoder
  // then needs a key frame again).
  bool Decode(const uint8_t* data, size_t size);
  int width() const;
  int height() const;
  // The last decoded frame, top-down BGRA (alpha 255), width() x height(); BT.601 limited range like FFmpeg's
  // default yuv420p -> rgb conversion.
  void ToBgra(std::vector<uint8_t>& out, bool flipped = true) const;
  // Raw planes in stream order (tests: compared with FFmpeg's output).
  const uint8_t* plane(int p, int* stride, int* w, int* h) const;

 private:
  struct State;
  std::unique_ptr<State> s_;
};

}  // namespace nascar::vp6
