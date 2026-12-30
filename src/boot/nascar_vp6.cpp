// [nascarart] VP6 decoder, see nascar_vp6.h. A port of FFmpeg 4.4 libavcodec/vp56.c + vp6.c (LGPL 2.1 or later,
// Copyright (C) 2006 Aurelien Jacobs <aurel@gnuage.org> and the FFmpeg developers). Bit-exact with FFmpeg's C code
// (checked against `ffmpeg -cpuflags 0` on the game's intro movie). Frames are kept in stream order (for "vp60" the
// picture is stored bottom-up; ToBgra turns it).

#include "nascar_vp6.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace nascar::vp6 {
namespace {

// ---------------------------------------------------------------- tables (vp56data.c, vp6data.h, vp56rac.c)
struct Tree { int8_t val; int8_t prob_idx; };

enum Frame { kNone = -1, kCurrent = 0, kPrevious = 1, kGolden = 2 };
enum Mb {
  kInterNoVecPF = 0, kIntra = 1, kInterDeltaPF = 2, kInterV1PF = 3, kInterV2PF = 4,
  kInterNoVecGF = 5, kInterDeltaGF = 6, kInter4V = 7, kInterV1GF = 8, kInterV2GF = 9,
};

const uint8_t kNormShift[256] = {
    8, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};  // (the rest, 128..255, is 0)

const uint8_t kB2p[] = {0, 0, 0, 0, 1, 2, 3, 3, 3, 3};
const uint8_t kB6to4[] = {0, 0, 1, 1, 2, 3};
const uint8_t kCoeffParseTable[6][11] = {
    {159, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},           {145, 165, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {140, 148, 173, 0, 0, 0, 0, 0, 0, 0, 0},       {135, 140, 155, 176, 0, 0, 0, 0, 0, 0, 0},
    {130, 134, 141, 157, 180, 0, 0, 0, 0, 0, 0},   {129, 130, 133, 140, 153, 177, 196, 230, 243, 254, 254},
};
const uint8_t kDefMbTypesStats[3][10][2] = {
    {{69, 42}, {1, 2}, {1, 7}, {44, 42}, {6, 22}, {1, 3}, {0, 2}, {1, 5}, {0, 1}, {0, 0}},
    {{229, 8}, {1, 1}, {0, 8}, {0, 0}, {0, 0}, {1, 2}, {0, 1}, {0, 0}, {1, 1}, {0, 0}},
    {{122, 35}, {1, 1}, {1, 6}, {46, 34}, {0, 0}, {1, 2}, {0, 1}, {0, 1}, {1, 1}, {0, 0}},
};
const Tree kPvaTree[] = {{8, 0}, {4, 1}, {2, 2}, {-0, 0}, {-1, 0}, {2, 3}, {-2, 0}, {-3, 0},
                         {4, 4}, {2, 5}, {-4, 0}, {-5, 0}, {2, 6}, {-6, 0}, {-7, 0}};
const Tree kPcTree[] = {{4, 6}, {2, 7}, {-0, 0}, {-1, 0}, {4, 8}, {2, 9}, {-2, 0}, {-3, 0}, {2, 10}, {-4, 0}, {-5, 0}};
const uint8_t kCoeffBias[] = {0, 1, 2, 3, 4, 5, 7, 11, 19, 35, 67};
const uint8_t kCoeffBitLength[] = {0, 1, 2, 3, 4, 10};
const int8_t kReferenceFrame[] = {kPrevious, kCurrent, kPrevious, kPrevious, kPrevious,
                                  kGolden,   kGolden,  kPrevious, kGolden,   kGolden};
const uint8_t kAcDequant[64] = {94, 92, 90, 88, 86, 82, 78, 74, 70, 66, 62, 58, 54, 53, 52, 51, 50, 49, 48, 47, 46, 45,
                                44, 43, 42, 40, 39, 37, 36, 35, 34, 33, 32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21,
                                20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9,  8,  7,  6,  5,  4,  3,  2,  1};
const uint8_t kDcDequant[64] = {47, 47, 47, 47, 45, 43, 43, 43, 43, 43, 42, 41, 41, 40, 40, 40, 40, 35, 35, 35, 35, 33,
                                33, 33, 33, 32, 32, 32, 27, 27, 26, 26, 25, 25, 24, 24, 23, 23, 19, 19, 19, 19, 18, 18,
                                17, 16, 16, 16, 16, 16, 15, 11, 11, 11, 10, 10, 9,  8,  7,  5,  3,  3,  2,  2};
const uint8_t kPreDefMbTypeStats[16][3][10][2] = {
    {{{9, 15}, {32, 25}, {7, 19}, {9, 21}, {1, 12}, {14, 12}, {3, 18}, {14, 23}, {3, 10}, {0, 4}},
     {{41, 22}, {1, 0}, {1, 31}, {0, 0}, {0, 0}, {0, 1}, {1, 7}, {0, 1}, {98, 25}, {4, 10}},
     {{2, 3}, {2, 3}, {0, 2}, {0, 2}, {0, 0}, {11, 4}, {1, 4}, {0, 2}, {3, 2}, {0, 4}}},
    {{{48, 39}, {1, 2}, {11, 27}, {29, 44}, {7, 27}, {1, 4}, {0, 3}, {1, 6}, {1, 2}, {0, 0}},
     {{123, 37}, {6, 4}, {1, 27}, {0, 0}, {0, 0}, {5, 8}, {1, 7}, {0, 1}, {12, 10}, {0, 2}},
     {{49, 46}, {3, 4}, {7, 31}, {42, 41}, {0, 0}, {2, 6}, {1, 7}, {1, 4}, {2, 4}, {0, 1}}},
    {{{21, 32}, {1, 2}, {4, 10}, {32, 43}, {6, 23}, {2, 3}, {1, 19}, {1, 6}, {12, 21}, {0, 7}},
     {{26, 14}, {14, 12}, {0, 24}, {0, 0}, {0, 0}, {55, 17}, {1, 9}, {0, 36}, {5, 7}, {1, 3}},
     {{26, 25}, {1, 1}, {2, 10}, {67, 39}, {0, 0}, {1, 1}, {0, 14}, {0, 2}, {31, 26}, {1, 6}}},
    {{{69, 83}, {0, 0}, {0, 2}, {10, 29}, {3, 12}, {0, 1}, {0, 3}, {0, 3}, {2, 2}, {0, 0}},
     {{209, 5}, {0, 0}, {0, 27}, {0, 0}, {0, 0}, {0, 1}, {0, 1}, {0, 1}, {0, 0}, {0, 0}},
     {{103, 46}, {1, 2}, {2, 10}, {33, 42}, {0, 0}, {1, 4}, {0, 3}, {0, 1}, {1, 3}, {0, 0}}},
    {{{11, 20}, {1, 4}, {18, 36}, {43, 48}, {13, 35}, {0, 2}, {0, 5}, {3, 12}, {1, 2}, {0, 0}},
     {{2, 5}, {4, 5}, {0, 121}, {0, 0}, {0, 0}, {0, 3}, {2, 4}, {1, 4}, {2, 2}, {0, 1}},
     {{14, 31}, {9, 13}, {14, 54}, {22, 29}, {0, 0}, {2, 6}, {4, 18}, {6, 13}, {1, 5}, {0, 1}}},
    {{{70, 44}, {0, 1}, {2, 10}, {37, 46}, {8, 26}, {0, 2}, {0, 2}, {0, 2}, {0, 1}, {0, 0}},
     {{175, 5}, {0, 1}, {0, 48}, {0, 0}, {0, 0}, {0, 2}, {0, 1}, {0, 2}, {0, 1}, {0, 0}},
     {{85, 39}, {0, 0}, {1, 9}, {69, 40}, {0, 0}, {0, 1}, {0, 3}, {0, 1}, {2, 3}, {0, 0}}},
    {{{8, 15}, {0, 1}, {8, 21}, {74, 53}, {22, 42}, {0, 1}, {0, 2}, {0, 3}, {1, 2}, {0, 0}},
     {{83, 5}, {2, 3}, {0, 102}, {0, 0}, {0, 0}, {1, 3}, {0, 2}, {0, 1}, {0, 0}, {0, 0}},
     {{31, 28}, {0, 0}, {3, 14}, {130, 34}, {0, 0}, {0, 1}, {0, 3}, {0, 1}, {3, 3}, {0, 1}}},
    {{{141, 42}, {0, 0}, {1, 4}, {11, 24}, {1, 11}, {0, 1}, {0, 1}, {0, 2}, {0, 0}, {0, 0}},
     {{233, 6}, {0, 0}, {0, 8}, {0, 0}, {0, 0}, {0, 1}, {0, 1}, {0, 0}, {0, 1}, {0, 0}},
     {{171, 25}, {0, 0}, {1, 5}, {25, 21}, {0, 0}, {0, 1}, {0, 1}, {0, 0}, {0, 0}, {0, 0}}},
    {{{8, 19}, {4, 10}, {24, 45}, {21, 37}, {9, 29}, {0, 3}, {1, 7}, {11, 25}, {0, 2}, {0, 1}},
     {{34, 16}, {112, 21}, {1, 28}, {0, 0}, {0, 0}, {6, 8}, {1, 7}, {0, 3}, {2, 5}, {0, 2}},
     {{17, 21}, {68, 29}, {6, 15}, {13, 22}, {0, 0}, {6, 12}, {3, 14}, {4, 10}, {1, 7}, {0, 3}}},
    {{{46, 42}, {0, 1}, {2, 10}, {54, 51}, {10, 30}, {0, 2}, {0, 2}, {0, 1}, {0, 1}, {0, 0}},
     {{159, 35}, {2, 2}, {0, 25}, {0, 0}, {0, 0}, {3, 6}, {0, 5}, {0, 1}, {4, 4}, {0, 1}},
     {{51, 39}, {0, 1}, {2, 12}, {91, 44}, {0, 0}, {0, 2}, {0, 3}, {0, 1}, {2, 3}, {0, 1}}},
    {{{28, 32}, {0, 0}, {3, 10}, {75, 51}, {14, 33}, {0, 1}, {0, 2}, {0, 1}, {1, 2}, {0, 0}},
     {{75, 39}, {5, 7}, {2, 48}, {0, 0}, {0, 0}, {3, 11}, {2, 16}, {1, 4}, {7, 10}, {0, 2}},
     {{81, 25}, {0, 0}, {2, 9}, {106, 26}, {0, 0}, {0, 1}, {0, 1}, {0, 1}, {1, 1}, {0, 0}}},
    {{{100, 46}, {0, 1}, {3, 9}, {21, 37}, {5, 20}, {0, 1}, {0, 2}, {1, 2}, {0, 1}, {0, 0}},
     {{212, 21}, {0, 1}, {0, 9}, {0, 0}, {0, 0}, {1, 2}, {0, 2}, {0, 0}, {2, 2}, {0, 0}},
     {{140, 37}, {0, 1}, {1, 8}, {24, 33}, {0, 0}, {1, 2}, {0, 2}, {0, 1}, {1, 2}, {0, 0}}},
    {{{27, 29}, {0, 1}, {9, 25}, {53, 51}, {12, 34}, {0, 1}, {0, 3}, {1, 5}, {0, 2}, {0, 0}},
     {{4, 2}, {0, 0}, {0, 172}, {0, 0}, {0, 0}, {0, 1}, {0, 2}, {0, 0}, {2, 0}, {0, 0}},
     {{14, 23}, {1, 3}, {11, 53}, {90, 31}, {0, 0}, {0, 3}, {1, 5}, {2, 6}, {1, 2}, {0, 0}}},
    {{{80, 38}, {0, 0}, {1, 4}, {69, 33}, {5, 16}, {0, 1}, {0, 1}, {0, 0}, {0, 1}, {0, 0}},
     {{187, 22}, {1, 1}, {0, 17}, {0, 0}, {0, 0}, {3, 6}, {0, 4}, {0, 1}, {4, 4}, {0, 1}},
     {{123, 29}, {0, 0}, {1, 7}, {57, 30}, {0, 0}, {0, 1}, {0, 1}, {0, 1}, {0, 1}, {0, 0}}},
    {{{16, 20}, {0, 0}, {2, 8}, {104, 49}, {15, 33}, {0, 1}, {0, 1}, {0, 1}, {1, 1}, {0, 0}},
     {{133, 6}, {1, 2}, {1, 70}, {0, 0}, {0, 0}, {0, 2}, {0, 4}, {0, 3}, {1, 1}, {0, 0}},
     {{13, 14}, {0, 0}, {4, 20}, {175, 20}, {0, 0}, {0, 1}, {0, 1}, {0, 1}, {1, 1}, {0, 0}}},
    {{{194, 16}, {0, 0}, {1, 1}, {1, 9}, {1, 3}, {0, 0}, {0, 1}, {0, 1}, {0, 0}, {0, 0}},
     {{251, 1}, {0, 0}, {0, 2}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}},
     {{202, 23}, {0, 0}, {1, 3}, {2, 9}, {0, 0}, {0, 1}, {0, 1}, {0, 1}, {0, 0}, {0, 0}}},
};
const uint8_t kFilterThreshold[64] = {14, 14, 13, 13, 12, 12, 10, 10, 10, 10, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
                                      8,  8,  8,  8,  8,  8,  8,  8,  8,  8,  8, 8, 8, 8, 7, 7, 7, 7, 7, 7, 6, 6,
                                      6,  6,  6,  6,  5,  5,  5,  5,  4,  4,  4, 4, 4, 4, 4, 3, 3, 3, 3, 2};
const uint8_t kMbTypeModelModel[] = {171, 83, 199, 140, 125, 104};
const Tree kPmbtmTree[] = {{4, 0}, {2, 1}, {-8, 0}, {-4, 0}, {8, 2}, {6, 3}, {4, 4}, {2, 5}, {-24, 0}, {-20, 0}, {-16, 0}, {-12, 0}, {-0, 0}};
const Tree kPmbtTree[] = {{8, 1},  {4, 2},           {2, 4},  {-kInterNoVecPF, 0}, {-kInterDeltaPF, 0}, {2, 5},
                          {-kInterV1PF, 0}, {-kInterV2PF, 0}, {4, 3}, {2, 6}, {-kIntra, 0}, {-kInter4V, 0},
                          {4, 7},  {2, 8},           {-kInterNoVecGF, 0}, {-kInterDeltaGF, 0}, {2, 9},
                          {-kInterV1GF, 0}, {-kInterV2GF, 0}};
const int8_t kCandidatePredictorPos[12][2] = {{0, -1}, {-1, 0}, {-1, -1}, {1, -1}, {0, -2}, {-2, 0},
                                             {-2, -1}, {-1, -2}, {1, -2}, {2, -1}, {-2, -2}, {2, -2}};

const uint8_t kDefFdvVectorModel[2][8] = {{247, 210, 135, 68, 138, 220, 239, 246}, {244, 184, 201, 44, 173, 221, 239, 253}};
const uint8_t kDefPdvVectorModel[2][7] = {{225, 146, 172, 147, 214, 39, 156}, {204, 170, 119, 235, 140, 230, 228}};
const uint8_t kDefCoeffReorder[64] = {0, 0,  1,  1,  1,  2,  2,  2,  2,  2,  2,  3,  3,  4,  4,  4,  5,  5,  5,  5,  6,  6,
                                      7, 7,  7,  7,  7,  8,  8,  9,  9,  9,  9,  9,  9,  10, 10, 11, 11, 11, 11, 11, 11, 12,
                                      12, 12, 12, 12, 12, 13, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15};
const uint8_t kDefRunvCoeffModel[2][14] = {{198, 197, 196, 146, 198, 204, 169, 142, 130, 136, 149, 149, 191, 249},
                                           {135, 201, 181, 154, 98, 117, 132, 126, 146, 169, 184, 240, 246, 254}};
const uint8_t kSigDctPct[2][2] = {{237, 246}, {231, 243}};
const uint8_t kPdvPct[2][7] = {{253, 253, 254, 254, 254, 254, 254}, {245, 253, 254, 254, 254, 254, 254}};
const uint8_t kFdvPct[2][8] = {{254, 254, 254, 254, 254, 250, 250, 252}, {254, 254, 254, 254, 254, 251, 251, 254}};
const uint8_t kDccvPct[2][11] = {{146, 255, 181, 207, 232, 243, 238, 251, 244, 250, 249},
                                 {179, 255, 214, 240, 250, 255, 244, 255, 255, 255, 255}};
const uint8_t kCoeffReorderPct[64] = {255, 132, 132, 159, 153, 151, 161, 170, 164, 162, 136, 110, 103, 114, 129, 118,
                                      124, 125, 132, 136, 114, 110, 142, 135, 134, 123, 143, 126, 153, 183, 166, 161,
                                      171, 180, 179, 164, 203, 218, 225, 217, 215, 206, 203, 217, 229, 241, 248, 243,
                                      253, 255, 253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
const uint8_t kRunvPct[2][14] = {{219, 246, 238, 249, 232, 239, 249, 255, 248, 253, 239, 244, 241, 248},
                                 {198, 232, 251, 253, 219, 241, 253, 255, 248, 249, 244, 238, 251, 255}};
const uint8_t kRactPct[3][2][6][11] = {
    {{{227, 246, 230, 247, 244, 255, 255, 255, 255, 255, 255},
      {255, 255, 209, 231, 231, 249, 249, 253, 255, 255, 255},
      {255, 255, 225, 242, 241, 251, 253, 255, 255, 255, 255},
      {255, 255, 241, 253, 252, 255, 255, 255, 255, 255, 255},
      {255, 255, 248, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}},
     {{240, 255, 248, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 240, 253, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}}},
    {{{206, 203, 227, 239, 247, 255, 253, 255, 255, 255, 255},
      {207, 199, 220, 236, 243, 252, 252, 255, 255, 255, 255},
      {212, 219, 230, 243, 244, 253, 252, 255, 255, 255, 255},
      {236, 237, 247, 252, 253, 255, 255, 255, 255, 255, 255},
      {240, 240, 248, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}},
     {{230, 233, 249, 255, 255, 255, 255, 255, 255, 255, 255},
      {238, 238, 250, 255, 255, 255, 255, 255, 255, 255, 255},
      {248, 251, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}}},
    {{{225, 239, 227, 231, 244, 253, 243, 255, 255, 253, 255},
      {232, 234, 224, 228, 242, 249, 242, 252, 251, 251, 255},
      {235, 249, 238, 240, 251, 255, 249, 255, 253, 253, 255},
      {249, 253, 251, 250, 255, 255, 255, 255, 255, 255, 255},
      {251, 250, 249, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}},
     {{243, 244, 250, 250, 255, 255, 255, 255, 255, 255, 255},
      {249, 248, 250, 253, 255, 255, 255, 255, 255, 255, 255},
      {253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
      {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255}}}};
const int kDccvLc[3][5][2] = {{{122, 133}, {0, 1}, {78, 171}, {139, 117}, {168, 79}},
                              {{133, 51}, {0, 1}, {169, 71}, {214, 44}, {210, 38}},
                              {{142, -16}, {0, 1}, {221, -30}, {246, -3}, {203, 17}}};
const uint8_t kCoeffGroups[64] = {0, 0, 1, 1, 1, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
                                  4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5,
                                  5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5};
const int16_t kBlockCopyFilter[17][8][4] = {
    {{0, 128, 0, 0}, {-3, 122, 9, 0}, {-4, 109, 24, -1}, {-5, 91, 45, -3}, {-4, 68, 68, -4}, {-3, 45, 91, -5}, {-1, 24, 109, -4}, {0, 9, 122, -3}},
    {{0, 128, 0, 0}, {-4, 124, 9, -1}, {-5, 110, 25, -2}, {-6, 91, 46, -3}, {-5, 69, 69, -5}, {-3, 46, 91, -6}, {-2, 25, 110, -5}, {-1, 9, 124, -4}},
    {{0, 128, 0, 0}, {-4, 123, 10, -1}, {-6, 110, 26, -2}, {-7, 92, 47, -4}, {-6, 70, 70, -6}, {-4, 47, 92, -7}, {-2, 26, 110, -6}, {-1, 10, 123, -4}},
    {{0, 128, 0, 0}, {-5, 124, 10, -1}, {-7, 110, 27, -2}, {-7, 91, 48, -4}, {-6, 70, 70, -6}, {-4, 48, 92, -8}, {-2, 27, 110, -7}, {-1, 10, 124, -5}},
    {{0, 128, 0, 0}, {-6, 124, 11, -1}, {-8, 111, 28, -3}, {-8, 92, 49, -5}, {-7, 71, 71, -7}, {-5, 49, 92, -8}, {-3, 28, 111, -8}, {-1, 11, 124, -6}},
    {{0, 128, 0, 0}, {-6, 123, 12, -1}, {-9, 111, 29, -3}, {-9, 93, 50, -6}, {-8, 72, 72, -8}, {-6, 50, 93, -9}, {-3, 29, 111, -9}, {-1, 12, 123, -6}},
    {{0, 128, 0, 0}, {-7, 124, 12, -1}, {-10, 111, 30, -3}, {-10, 93, 51, -6}, {-9, 73, 73, -9}, {-6, 51, 93, -10}, {-3, 30, 111, -10}, {-1, 12, 124, -7}},
    {{0, 128, 0, 0}, {-7, 123, 13, -1}, {-11, 112, 31, -4}, {-11, 94, 52, -7}, {-10, 74, 74, -10}, {-7, 52, 94, -11}, {-4, 31, 112, -11}, {-1, 13, 123, -7}},
    {{0, 128, 0, 0}, {-8, 124, 13, -1}, {-12, 112, 32, -4}, {-12, 94, 53, -7}, {-10, 74, 74, -10}, {-7, 53, 94, -12}, {-4, 32, 112, -12}, {-1, 13, 124, -8}},
    {{0, 128, 0, 0}, {-9, 124, 14, -1}, {-13, 112, 33, -4}, {-13, 95, 54, -8}, {-11, 75, 75, -11}, {-8, 54, 95, -13}, {-4, 33, 112, -13}, {-1, 14, 124, -9}},
    {{0, 128, 0, 0}, {-9, 123, 15, -1}, {-14, 113, 34, -5}, {-14, 95, 55, -8}, {-12, 76, 76, -12}, {-8, 55, 95, -14}, {-5, 34, 112, -13}, {-1, 15, 123, -9}},
    {{0, 128, 0, 0}, {-10, 124, 15, -1}, {-14, 113, 34, -5}, {-15, 96, 56, -9}, {-13, 77, 77, -13}, {-9, 56, 96, -15}, {-5, 34, 113, -14}, {-1, 15, 124, -10}},
    {{0, 128, 0, 0}, {-10, 123, 16, -1}, {-15, 113, 35, -5}, {-16, 98, 56, -10}, {-14, 78, 78, -14}, {-10, 56, 98, -16}, {-5, 35, 113, -15}, {-1, 16, 123, -10}},
    {{0, 128, 0, 0}, {-11, 124, 17, -2}, {-16, 113, 36, -5}, {-17, 98, 57, -10}, {-14, 78, 78, -14}, {-10, 57, 98, -17}, {-5, 36, 113, -16}, {-2, 17, 124, -11}},
    {{0, 128, 0, 0}, {-12, 125, 17, -2}, {-17, 114, 37, -6}, {-18, 99, 58, -11}, {-15, 79, 79, -15}, {-11, 58, 99, -18}, {-6, 37, 114, -17}, {-2, 17, 125, -12}},
    {{0, 128, 0, 0}, {-12, 124, 18, -2}, {-18, 114, 38, -6}, {-19, 99, 59, -11}, {-16, 80, 80, -16}, {-11, 59, 99, -19}, {-6, 38, 114, -18}, {-2, 18, 124, -12}},
    {{0, 128, 0, 0}, {-4, 118, 16, -2}, {-7, 106, 34, -5}, {-8, 90, 53, -7}, {-8, 72, 72, -8}, {-7, 53, 90, -8}, {-5, 34, 106, -7}, {-2, 16, 118, -4}},
};
const Tree kPcrTree[] = {{8, 0}, {4, 1}, {2, 2}, {-1, 0}, {-2, 0}, {2, 3}, {-3, 0}, {-4, 0}, {8, 4},
                         {4, 5}, {2, 6}, {-5, 0}, {-6, 0}, {2, 7}, {-7, 0}, {-8, 0}, {-0, 0}};
const uint8_t kCoordDiv[6] = {4, 4, 4, 4, 8, 8};
const uint8_t kHuffCoeffMap[] = {13, 14, 11, 0, 1, 15, 16, 18, 2, 17, 3, 4, 19, 20, 5, 6, 21, 22, 7, 8, 9, 10};
const uint8_t kHuffRunMap[] = {10, 13, 11, 12, 0, 1, 2, 3, 14, 8, 15, 16, 4, 5, 6, 7};
const uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                             41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                             30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

inline uint8_t Clip8(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }
inline int Rshift(int a, int b) { return a > 0 ? (a + ((1 << b) >> 1)) >> b : (a + ((1 << b) >> 1) - 1) >> b; }

// ---------------------------------------------------------------- range coder (vp56.h, vp56rac.c)
struct RangeCoder {
  int high = 0, bits = 0;
  const uint8_t* buffer = nullptr;
  const uint8_t* end = nullptr;
  unsigned code_word = 0;
  int end_reached = 0;

  // `buf` must have at least 8 readable bytes past `size` (Decode pads its copy with zeros, as FFmpeg's packets).
  bool Init(const uint8_t* buf, int size) {
    high = 255;
    bits = -16;
    buffer = buf;
    end = buf + size;
    end_reached = 0;
    if (size < 1) return false;
    code_word = (unsigned(buffer[0]) << 16) | (unsigned(buffer[1]) << 8) | buffer[2];
    buffer += 3;
    return true;
  }
  bool IsEnd() {
    if (end <= buffer && bits >= 0) end_reached++;
    return end_reached > 10;
  }
  unsigned Renorm() {
    const int shift = kNormShift[high];
    int b = bits;
    unsigned cw = code_word;
    high <<= shift;
    cw <<= shift;
    b += shift;
    if (b >= 0 && buffer < end) {
      cw |= ((unsigned(buffer[0]) << 8) | buffer[1]) << b;
      buffer += 2;
      b -= 16;
    }
    bits = b;
    return cw;
  }
  int GetProb(int prob) {
    const unsigned cw = Renorm();
    const unsigned low = 1 + (((high - 1) * prob) >> 8);
    const unsigned low_shift = low << 16;
    const int bit = cw >= low_shift;
    high = bit ? high - int(low) : int(low);
    code_word = bit ? cw - low_shift : cw;
    return bit;
  }
  int Get() {
    unsigned cw = Renorm();
    const int low = (high + 1) >> 1;
    const unsigned low_shift = unsigned(low) << 16;
    const int bit = cw >= low_shift;
    if (bit) {
      high -= low;
      cw -= low_shift;
    } else {
      high = low;
    }
    code_word = cw;
    return bit;
  }
  int Gets(int n) {
    int v = 0;
    while (n--) v = (v << 1) | Get();
    return v;
  }
  int GetsNn() {  // vp56_rac_gets_nn(c, 7)
    const int v = Gets(7) << 1;
    return v + !v;
  }
  int GetTree(const Tree* tree, const uint8_t* probs) {
    while (tree->val > 0) {
      if (GetProb(probs[tree->prob_idx])) tree += tree->val;
      else tree++;
    }
    return -tree->val;
  }
};

// ---------------------------------------------------------------- Huffman variant (get_bits.h, huffman.c)
struct BitReader {
  const uint8_t* buf = nullptr;
  int size_bits = 0, index = 0;
  void Init(const uint8_t* b, int bytes) { buf = b; size_bits = bytes * 8; index = 0; }
  int Left() const { return size_bits - index; }
  unsigned Bit() {  // past the end: zeros (the packet's padding), as FFmpeg's reader
    const unsigned v = index < size_bits ? (buf[index >> 3] >> (7 - (index & 7))) & 1u : 0u;
    index++;
    return v;
  }
  unsigned Bits(int n) {
    unsigned v = 0;
    while (n--) v = (v << 1) | Bit();
    return v;
  }
};

// The code tree of ff_huff_build_tree (FF_HUFFMAN_FLAG_HNODE_FIRST, VP6's node order), decoded bit by bit (the same
// codes FFmpeg's VLC tables hold).
struct HuffTree {
  struct Node { int16_t sym; int16_t n0; uint32_t count; };
  int child[64][2];   // decode tree: >= 0 inner node, < 0: -(symbol + 1)
  int nodes = 0;
  bool Build(Node* n, int nb_codes) {
    for (int i = 0; i < nb_codes; i++) {
      n[i].sym = int16_t(i);
      n[i].n0 = -2;
    }
    std::sort(n, n + nb_codes, [](const Node& a, const Node& b) {
      return (int(a.count) - int(b.count)) * 16 + (b.sym - a.sym) < 0;
    });
    int cur_node = nb_codes;
    n[nb_codes * 2 - 1].count = 0;
    for (int i = 0; i < nb_codes * 2 - 1; i += 2) {
      const uint32_t cur_count = n[i].count + n[i + 1].count;
      int j;
      for (j = cur_node; j > i + 2; j--) {
        if (cur_count > n[j - 1].count) break;
        n[j] = n[j - 1];
      }
      n[j].sym = -1;
      n[j].count = cur_count;
      n[j].n0 = int16_t(i);
      cur_node++;
    }
    nodes = 1;
    child[0][0] = child[0][1] = 0;
    return Walk(n, nb_codes * 2 - 2, 0, 0, 0);
  }
  bool Walk(const Node* n, int node, uint32_t pfx, int pl, int depth) {
    if (depth > 40) return false;
    if (n[node].sym != -1 || !n[node].count) {  // a leaf (no_zero_count: a zero-count inner node ends too)
      if (pl == 0 || pl > 30) return false;
      int t = 0;
      for (int k = pl - 1; k >= 0; k--) {
        const int bit = (pfx >> k) & 1;
        if (k == 0) {
          child[t][bit] = -(int(uint8_t(n[node].sym)) + 1);
        } else {
          if (child[t][bit] <= 0) {
            if (nodes >= 64) return false;
            child[t][bit] = nodes;
            child[nodes][0] = child[nodes][1] = 0;
            nodes++;
          }
          t = child[t][bit];
        }
      }
      return true;
    }
    return Walk(n, n[node].n0, pfx << 1, pl + 1, depth + 1) && Walk(n, n[node].n0 + 1, (pfx << 1) | 1, pl + 1, depth + 1);
  }
  int Decode(BitReader& br) const {
    int t = 0;
    for (int k = 0; k < 32; k++) {
      const int c = child[t][br.Bit()];
      if (c < 0) return -c - 1;
      if (c == 0) return -1;
      t = c;
    }
    return -1;
  }
};

struct Mv { int16_t x = 0, y = 0; };
struct RefDc { uint8_t not_null_dc = 0; int8_t ref_frame = kNone; int16_t dc_coeff = 0; };
struct Macroblock { uint8_t type = kIntra; Mv mv; };

struct Model {
  uint8_t coeff_reorder[64];
  uint8_t coeff_index_to_pos[64];
  uint8_t coeff_index_to_idct_selector[64];
  uint8_t vector_sig[2];
  uint8_t vector_dct[2];
  uint8_t vector_pdv[2][7];
  uint8_t vector_fdv[2][8];
  uint8_t coeff_dccv[2][11];
  uint8_t coeff_ract[2][3][6][11];
  uint8_t coeff_dcct[2][36][5];
  uint8_t coeff_runv[2][14];
  uint8_t mb_type[3][10][10];
  uint8_t mb_types_stats[3][10][2];
};

// A picture: three planes in stream order, each with a stride of its width + 32 and one spare row (reads a few
// bytes past a row end stay inside).
struct Picture {
  std::vector<uint8_t> data[3];
  bool valid = false;
};

// ---------------------------------------------------------------- DSP (vp3dsp.c, vp6dsp.c, h264chroma, hpeldsp)
constexpr int xC1S7 = 64277, xC2S6 = 60547, xC3S5 = 54491, xC4S4 = 46341, xC5S3 = 36410, xC6S2 = 25080, xC7S1 = 12785;
inline int M(int a, int b) { return int(unsigned(a) * unsigned(b)) >> 16; }

void Idct(uint8_t* dst, ptrdiff_t stride, int16_t* input, int type) {
  int16_t* ip = input;
  int A, B, C, D, Ad, Bd, Cd, Dd, E, F, G, H, Ed, Gd, Add, Bdd, Fd, Hd;
  for (int i = 0; i < 8; i++) {
    if (ip[0 * 8] | ip[1 * 8] | ip[2 * 8] | ip[3 * 8] | ip[4 * 8] | ip[5 * 8] | ip[6 * 8] | ip[7 * 8]) {
      A = M(xC1S7, ip[1 * 8]) + M(xC7S1, ip[7 * 8]);
      B = M(xC7S1, ip[1 * 8]) - M(xC1S7, ip[7 * 8]);
      C = M(xC3S5, ip[3 * 8]) + M(xC5S3, ip[5 * 8]);
      D = M(xC3S5, ip[5 * 8]) - M(xC5S3, ip[3 * 8]);
      Ad = M(xC4S4, (A - C));
      Bd = M(xC4S4, (B - D));
      Cd = A + C;
      Dd = B + D;
      E = M(xC4S4, (ip[0 * 8] + ip[4 * 8]));
      F = M(xC4S4, (ip[0 * 8] - ip[4 * 8]));
      G = M(xC2S6, ip[2 * 8]) + M(xC6S2, ip[6 * 8]);
      H = M(xC6S2, ip[2 * 8]) - M(xC2S6, ip[6 * 8]);
      Ed = E - G;
      Gd = E + G;
      Add = F + Ad;
      Bdd = Bd - H;
      Fd = F - Ad;
      Hd = Bd + H;
      ip[0 * 8] = int16_t(Gd + Cd);
      ip[7 * 8] = int16_t(Gd - Cd);
      ip[1 * 8] = int16_t(Add + Hd);
      ip[2 * 8] = int16_t(Add - Hd);
      ip[3 * 8] = int16_t(Ed + Dd);
      ip[4 * 8] = int16_t(Ed - Dd);
      ip[5 * 8] = int16_t(Fd + Bdd);
      ip[6 * 8] = int16_t(Fd - Bdd);
    }
    ip += 1;
  }
  ip = input;
  for (int i = 0; i < 8; i++) {
    if (ip[1] | ip[2] | ip[3] | ip[4] | ip[5] | ip[6] | ip[7]) {
      A = M(xC1S7, ip[1]) + M(xC7S1, ip[7]);
      B = M(xC7S1, ip[1]) - M(xC1S7, ip[7]);
      C = M(xC3S5, ip[3]) + M(xC5S3, ip[5]);
      D = M(xC3S5, ip[5]) - M(xC5S3, ip[3]);
      Ad = M(xC4S4, (A - C));
      Bd = M(xC4S4, (B - D));
      Cd = A + C;
      Dd = B + D;
      E = M(xC4S4, (ip[0] + ip[4])) + 8;
      F = M(xC4S4, (ip[0] - ip[4])) + 8;
      if (type == 1) {
        E += 16 * 128;
        F += 16 * 128;
      }
      G = M(xC2S6, ip[2]) + M(xC6S2, ip[6]);
      H = M(xC6S2, ip[2]) - M(xC2S6, ip[6]);
      Ed = E - G;
      Gd = E + G;
      Add = F + Ad;
      Bdd = Bd - H;
      Fd = F - Ad;
      Hd = Bd + H;
      if (type == 1) {
        dst[0 * stride] = Clip8((Gd + Cd) >> 4);
        dst[7 * stride] = Clip8((Gd - Cd) >> 4);
        dst[1 * stride] = Clip8((Add + Hd) >> 4);
        dst[2 * stride] = Clip8((Add - Hd) >> 4);
        dst[3 * stride] = Clip8((Ed + Dd) >> 4);
        dst[4 * stride] = Clip8((Ed - Dd) >> 4);
        dst[5 * stride] = Clip8((Fd + Bdd) >> 4);
        dst[6 * stride] = Clip8((Fd - Bdd) >> 4);
      } else {
        dst[0 * stride] = Clip8(dst[0 * stride] + ((Gd + Cd) >> 4));
        dst[7 * stride] = Clip8(dst[7 * stride] + ((Gd - Cd) >> 4));
        dst[1 * stride] = Clip8(dst[1 * stride] + ((Add + Hd) >> 4));
        dst[2 * stride] = Clip8(dst[2 * stride] + ((Add - Hd) >> 4));
        dst[3 * stride] = Clip8(dst[3 * stride] + ((Ed + Dd) >> 4));
        dst[4 * stride] = Clip8(dst[4 * stride] + ((Ed - Dd) >> 4));
        dst[5 * stride] = Clip8(dst[5 * stride] + ((Fd + Bdd) >> 4));
        dst[6 * stride] = Clip8(dst[6 * stride] + ((Fd - Bdd) >> 4));
      }
    } else {
      if (type == 1) {
        const uint8_t v = Clip8(128 + ((xC4S4 * ip[0] + (8 << 16)) >> 20));
        for (int k = 0; k < 8; k++) dst[k * stride] = v;
      } else if (ip[0]) {
        const int v = (xC4S4 * ip[0] + (8 << 16)) >> 20;
        for (int k = 0; k < 8; k++) dst[k * stride] = Clip8(dst[k * stride] + v);
      }
    }
    ip += 8;
    dst++;
  }
}

void Idct10(uint8_t* dst, ptrdiff_t stride, int16_t* input, int type) {
  int16_t* ip = input;
  int A, B, C, D, Ad, Bd, Cd, Dd, E, F, G, H, Ed, Gd, Add, Bdd, Fd, Hd;
  for (int i = 0; i < 4; i++) {
    if (ip[0 * 8] | ip[1 * 8] | ip[2 * 8] | ip[3 * 8]) {
      A = M(xC1S7, ip[1 * 8]);
      B = M(xC7S1, ip[1 * 8]);
      C = M(xC3S5, ip[3 * 8]);
      D = -M(xC5S3, ip[3 * 8]);
      Ad = M(xC4S4, (A - C));
      Bd = M(xC4S4, (B - D));
      Cd = A + C;
      Dd = B + D;
      E = M(xC4S4, ip[0 * 8]);
      F = E;
      G = M(xC2S6, ip[2 * 8]);
      H = M(xC6S2, ip[2 * 8]);
      Ed = E - G;
      Gd = E + G;
      Add = F + Ad;
      Bdd = Bd - H;
      Fd = F - Ad;
      Hd = Bd + H;
      ip[0 * 8] = int16_t(Gd + Cd);
      ip[7 * 8] = int16_t(Gd - Cd);
      ip[1 * 8] = int16_t(Add + Hd);
      ip[2 * 8] = int16_t(Add - Hd);
      ip[3 * 8] = int16_t(Ed + Dd);
      ip[4 * 8] = int16_t(Ed - Dd);
      ip[5 * 8] = int16_t(Fd + Bdd);
      ip[6 * 8] = int16_t(Fd - Bdd);
    }
    ip += 1;
  }
  ip = input;
  for (int i = 0; i < 8; i++) {
    if (ip[0] | ip[1] | ip[2] | ip[3]) {
      A = M(xC1S7, ip[1]);
      B = M(xC7S1, ip[1]);
      C = M(xC3S5, ip[3]);
      D = -M(xC5S3, ip[3]);
      Ad = M(xC4S4, (A - C));
      Bd = M(xC4S4, (B - D));
      Cd = A + C;
      Dd = B + D;
      E = M(xC4S4, ip[0]);
      if (type == 1) E += 16 * 128;
      F = E;
      G = M(xC2S6, ip[2]);
      H = M(xC6S2, ip[2]);
      Ed = E - G;
      Gd = E + G;
      Add = F + Ad;
      Bdd = Bd - H;
      Fd = F - Ad;
      Hd = Bd + H;
      Gd += 8;
      Add += 8;
      Ed += 8;
      Fd += 8;
      if (type == 1) {
        dst[0 * stride] = Clip8((Gd + Cd) >> 4);
        dst[7 * stride] = Clip8((Gd - Cd) >> 4);
        dst[1 * stride] = Clip8((Add + Hd) >> 4);
        dst[2 * stride] = Clip8((Add - Hd) >> 4);
        dst[3 * stride] = Clip8((Ed + Dd) >> 4);
        dst[4 * stride] = Clip8((Ed - Dd) >> 4);
        dst[5 * stride] = Clip8((Fd + Bdd) >> 4);
        dst[6 * stride] = Clip8((Fd - Bdd) >> 4);
      } else {
        dst[0 * stride] = Clip8(dst[0 * stride] + ((Gd + Cd) >> 4));
        dst[7 * stride] = Clip8(dst[7 * stride] + ((Gd - Cd) >> 4));
        dst[1 * stride] = Clip8(dst[1 * stride] + ((Add + Hd) >> 4));
        dst[2 * stride] = Clip8(dst[2 * stride] + ((Add - Hd) >> 4));
        dst[3 * stride] = Clip8(dst[3 * stride] + ((Ed + Dd) >> 4));
        dst[4 * stride] = Clip8(dst[4 * stride] + ((Ed - Dd) >> 4));
        dst[5 * stride] = Clip8(dst[5 * stride] + ((Fd + Bdd) >> 4));
        dst[6 * stride] = Clip8(dst[6 * stride] + ((Fd - Bdd) >> 4));
      }
    } else if (type == 1) {
      for (int k = 0; k < 8; k++) dst[k * stride] = 128;
    }
    ip += 8;
    dst++;
  }
}

void IdctPut(uint8_t* d, ptrdiff_t s, int16_t* b) { Idct(d, s, b, 1); std::memset(b, 0, 64 * sizeof(*b)); }
void IdctAdd(uint8_t* d, ptrdiff_t s, int16_t* b) { Idct(d, s, b, 2); std::memset(b, 0, 64 * sizeof(*b)); }
void Idct10Put(uint8_t* d, ptrdiff_t s, int16_t* b) { Idct10(d, s, b, 1); std::memset(b, 0, 64 * sizeof(*b)); }
void Idct10Add(uint8_t* d, ptrdiff_t s, int16_t* b) { Idct10(d, s, b, 2); std::memset(b, 0, 64 * sizeof(*b)); }
void IdctDcAdd(uint8_t* dest, ptrdiff_t stride, int16_t* block) {
  const int dc = (block[0] + 15) >> 5;
  for (int i = 0; i < 8; i++) {
    for (int k = 0; k < 8; k++) dest[k] = Clip8(dest[k] + dc);
    dest += stride;
  }
  block[0] = 0;
}

void VLoopFilter12(uint8_t* p, ptrdiff_t stride, const int* bv) {
  for (uint8_t* end = p + 12; p < end; p++) {
    int f = (p[-2 * stride] - p[stride]) + (p[0] - p[-stride]) * 3;
    f = bv[(f + 4) >> 3];
    p[-stride] = Clip8(p[-stride] + f);
    p[0] = Clip8(p[0] - f);
  }
}
void HLoopFilter12(uint8_t* p, ptrdiff_t stride, const int* bv) {
  for (uint8_t* end = p + 12 * stride; p != end; p += stride) {
    int f = (p[-2] - p[1]) + (p[0] - p[-1]) * 3;
    f = bv[(f + 4) >> 3];
    p[-1] = Clip8(p[-1] + f);
    p[0] = Clip8(p[0] - f);
  }
}
void SetBoundingValues(int* array, int limit) {
  int* bv = array + 127;
  std::memset(array, 0, 256 * sizeof(int));
  for (int x = 0; x < limit; x++) {
    bv[-x] = -x;
    bv[x] = x;
  }
  int value = limit, x = limit;
  for (; x < 128 && value; x++, value--) {
    bv[x] = value;
    bv[-x] = -value;
  }
  if (value) bv[128] = value;
}

void ChromaMc8(uint8_t* dst, const uint8_t* src, ptrdiff_t stride, int h, int x, int y) {
  const int A = (8 - x) * (8 - y), B = x * (8 - y), C = (8 - x) * y, D = x * y;
  if (D) {
    for (int i = 0; i < h; i++, dst += stride, src += stride)
      for (int j = 0; j < 8; j++)
        dst[j] = uint8_t((A * src[j] + B * src[j + 1] + C * src[stride + j] + D * src[stride + j + 1] + 32) >> 6);
  } else if (B + C) {
    const int E = B + C;
    const ptrdiff_t step = C ? stride : 1;
    for (int i = 0; i < h; i++, dst += stride, src += stride)
      for (int j = 0; j < 8; j++) dst[j] = uint8_t((A * src[j] + E * src[step + j] + 32) >> 6);
  } else {
    for (int i = 0; i < h; i++, dst += stride, src += stride)
      for (int j = 0; j < 8; j++) dst[j] = uint8_t((A * src[j] + 32) >> 6);
  }
}
void Copy(uint8_t* dst, const uint8_t* src, ptrdiff_t stride, int w, int h) {
  for (int i = 0; i < h; i++) std::memcpy(dst + i * stride, src + i * stride, size_t(w));
}
void FilterHv4(uint8_t* dst, const uint8_t* src, ptrdiff_t stride, ptrdiff_t delta, const int16_t* w) {
  for (int y = 0; y < 8; y++) {
    for (int x = 0; x < 8; x++)
      dst[x] = Clip8((src[x - delta] * w[0] + src[x] * w[1] + src[x + delta] * w[2] + src[x + 2 * delta] * w[3] + 64) >> 7);
    src += stride;
    dst += stride;
  }
}
void FilterDiag4(uint8_t* dst, const uint8_t* src, ptrdiff_t stride, const int16_t* hw, const int16_t* vw) {
  int tmp[8 * 11];
  int* t = tmp;
  src -= stride;
  for (int y = 0; y < 11; y++) {
    for (int x = 0; x < 8; x++)
      t[x] = Clip8((src[x - 1] * hw[0] + src[x] * hw[1] + src[x + 1] * hw[2] + src[x + 2] * hw[3] + 64) >> 7);
    src += stride;
    t += 8;
  }
  t = tmp + 8;
  for (int y = 0; y < 8; y++) {
    for (int x = 0; x < 8; x++)
      dst[x] = Clip8((t[x - 8] * vw[0] + t[x] * vw[1] + t[x + 8] * vw[2] + t[x + 16] * vw[3] + 64) >> 7);
    dst += stride;
    t += 8;
  }
}
int BlockVariance(const uint8_t* src, ptrdiff_t stride) {
  int sum = 0, square_sum = 0;
  for (int y = 0; y < 8; y += 2) {
    for (int x = 0; x < 8; x += 2) {
      sum += src[x];
      square_sum += src[x] * src[x];
    }
    src += 2 * stride;
  }
  return (16 * square_sum - sum * sum) >> 8;
}

}  // namespace

// ---------------------------------------------------------------- the decoder state (VP56Context)
struct Decoder::State {
  int width = 0, height = 0;           // coded size (16 * macroblocks)
  int plane_w[3] = {}, plane_h[3] = {};
  ptrdiff_t stride[3] = {};
  int mb_w = 0, mb_h = 0;
  Picture pics[3];                     // kCurrent, kPrevious, kGolden
  std::vector<uint8_t> emu, tmp;       // edge emulation / two-pass filter scratch (16 rows of the luma stride)
  std::vector<uint8_t> packet;         // the frame + zero padding
  RangeCoder c, cc;
  RangeCoder* ccp = &c;
  int sub_version = 0;
  bool key_frame = false;
  int golden_frame = 0;
  int block_offset[6] = {};
  int quantizer = -1;
  uint16_t dequant_dc = 0, dequant_ac = 0;
  std::vector<RefDc> above_blocks;
  RefDc left_block[4];
  int above_block_idx[6] = {};
  int16_t prev_dc[3][3] = {};
  int mb_type = kInterNoVecPF;
  std::vector<Macroblock> macroblocks;
  int16_t block_coeff[6][64] = {};
  int idct_selector[6] = {};
  Mv mv[6];
  Mv vector_candidate[2];
  int vector_candidate_pos = 0;
  int filter_header = 0, deblock_filtering = 0, filter_selection = 0, filter_mode = 0, max_vector_length = 0,
      sample_variance_threshold = 0;
  int bounding_values_array[256] = {};
  uint8_t idct_scantable[64] = {};
  Model model{};
  bool use_huffman = false;
  bool huff_coeff = false;             // the coefficients use the Huffman trees (FFmpeg's vp6_parse_coeff_huffman)
  BitReader gb;
  HuffTree dccv_vlc[2], runv_vlc[2], ract_vlc[2][3][6];
  unsigned nb_null[2][2] = {};
  bool ok = false;                     // a key frame was decoded and nothing broke since

  State() {
    for (int i = 0; i < 64; i++) idct_scantable[i] = uint8_t((kZigzag[i] >> 3) | ((kZigzag[i] & 7) << 3));
  }

  void InitDequant(int q) {
    if (quantizer != q) SetBoundingValues(bounding_values_array, kFilterThreshold[q]);
    quantizer = q;
    dequant_dc = uint16_t(kDcDequant[q] << 2);
    dequant_ac = uint16_t(kAcDequant[q] << 2);
  }

  void SizeChanged(int cols, int rows) {
    width = 16 * cols;
    height = 16 * rows;
    mb_w = cols;
    mb_h = rows;
    plane_w[0] = width;
    plane_h[0] = height;
    plane_w[1] = plane_w[2] = width / 2;
    plane_h[1] = plane_h[2] = height / 2;
    for (int p = 0; p < 3; p++) stride[p] = plane_w[p] + 32;
    for (auto& pic : pics) {
      for (int p = 0; p < 3; p++) pic.data[p].assign(size_t(stride[p]) * size_t(plane_h[p] + 1), 0);
      pic.valid = false;
    }
    above_blocks.assign(size_t(4 * mb_w + 6), RefDc{});
    macroblocks.assign(size_t(mb_w * mb_h), Macroblock{});
    emu.assign(size_t(16 * stride[0]), 0);
    tmp.assign(size_t(16 * stride[0]), 0);
  }

  // vp6_parse_header: 0 ok, 1 size change, -1 error
  int ParseHeader(const uint8_t* buf, int buf_size) {
    int parse_filter_info = 0, coeff_offset = 0, vrt_shift = 0, res = 0;
    if (buf_size < 1) return -1;
    const int separated_coeff = buf[0] & 1;
    key_frame = !(buf[0] & 0x80);
    InitDequant((buf[0] >> 1) & 0x3F);
    if (key_frame) {
      if (buf_size < 8) return -1;
      const int sv = buf[1] >> 3;
      if (sv > 8) return -1;
      filter_header = buf[1] & 0x06;
      if (buf[1] & 1) return -1;  // interlaced
      if (separated_coeff || !filter_header) {
        coeff_offset = ((buf[2] << 8) | buf[3]) - 2;
        buf += 2;
        buf_size -= 2;
      }
      const int rows = buf[2], cols = buf[3];
      if (!rows || !cols) return -1;
      if (macroblocks.empty() || 16 * cols != width || 16 * rows != height) {
        SizeChanged(cols, rows);
        res = 1;
      }
      if (!c.Init(buf + 6, buf_size - 6)) return -1;
      c.Gets(2);
      parse_filter_info = filter_header;
      if (sv < 8) vrt_shift = 5;
      sub_version = sv;
      golden_frame = 0;
    } else {
      if (!sub_version || !width || !height) return -1;
      if (separated_coeff || !filter_header) {
        if (buf_size < 3) return -1;
        coeff_offset = ((buf[1] << 8) | buf[2]) - 2;
        buf += 2;
        buf_size -= 2;
      }
      if (!c.Init(buf + 1, buf_size - 1)) return -1;
      golden_frame = c.Get();
      if (filter_header) {
        deblock_filtering = c.Get();
        if (deblock_filtering) c.Get();
        if (sub_version > 7) parse_filter_info = c.Get();
      }
    }
    if (parse_filter_info) {
      if (c.Get()) {
        filter_mode = 2;
        sample_variance_threshold = c.Gets(5) << vrt_shift;
        max_vector_length = 2 << c.Gets(3);
      } else if (c.Get()) {
        filter_mode = 1;
      } else {
        filter_mode = 0;
      }
      filter_selection = sub_version > 7 ? c.Gets(4) : 16;
    }
    use_huffman = c.Get() != 0;
    huff_coeff = false;
    if (coeff_offset) {
      buf += coeff_offset;
      buf_size -= coeff_offset;
      if (buf_size < 0) return -1;
      if (use_huffman) {
        huff_coeff = true;
        gb.Init(buf, buf_size);
      } else {
        if (!cc.Init(buf, buf_size)) return -1;
        ccp = &cc;
      }
    } else {
      ccp = &c;
    }
    return res;
  }

  void CoeffOrderTableInit() {
    int idx = 1;
    model.coeff_index_to_pos[0] = 0;
    for (int i = 0; i < 16; i++)
      for (int pos = 1; pos < 64; pos++)
        if (model.coeff_reorder[pos] == i) model.coeff_index_to_pos[idx++] = uint8_t(pos);
    for (idx = 0; idx < 64; idx++) {
      int max = 0;
      for (int i = 0; i <= idx; i++) max = std::max<int>(max, model.coeff_index_to_pos[i]);
      if (sub_version > 6) max++;
      model.coeff_index_to_idct_selector[idx] = uint8_t(max);
    }
  }

  void DefaultModelsInit() {
    model.vector_dct[0] = 0xA2;
    model.vector_dct[1] = 0xA4;
    model.vector_sig[0] = 0x80;
    model.vector_sig[1] = 0x80;
    std::memcpy(model.mb_types_stats, kDefMbTypesStats, sizeof(model.mb_types_stats));
    std::memcpy(model.vector_fdv, kDefFdvVectorModel, sizeof(model.vector_fdv));
    std::memcpy(model.vector_pdv, kDefPdvVectorModel, sizeof(model.vector_pdv));
    std::memcpy(model.coeff_runv, kDefRunvCoeffModel, sizeof(model.coeff_runv));
    std::memcpy(model.coeff_reorder, kDefCoeffReorder, sizeof(model.coeff_reorder));
    CoeffOrderTableInit();
  }

  void ParseVectorModels() {
    for (int comp = 0; comp < 2; comp++) {
      if (c.GetProb(kSigDctPct[comp][0])) model.vector_dct[comp] = uint8_t(c.GetsNn());
      if (c.GetProb(kSigDctPct[comp][1])) model.vector_sig[comp] = uint8_t(c.GetsNn());
    }
    for (int comp = 0; comp < 2; comp++)
      for (int node = 0; node < 7; node++)
        if (c.GetProb(kPdvPct[comp][node])) model.vector_pdv[comp][node] = uint8_t(c.GetsNn());
    for (int comp = 0; comp < 2; comp++)
      for (int node = 0; node < 8; node++)
        if (c.GetProb(kFdvPct[comp][node])) model.vector_fdv[comp][node] = uint8_t(c.GetsNn());
  }

  bool ParseCoeffModels() {
    int def_prob[11];
    for (int& d : def_prob) d = 0x80;
    for (int pt = 0; pt < 2; pt++)
      for (int node = 0; node < 11; node++)
        if (c.GetProb(kDccvPct[pt][node])) {
          def_prob[node] = c.GetsNn();
          model.coeff_dccv[pt][node] = uint8_t(def_prob[node]);
        } else if (key_frame) {
          model.coeff_dccv[pt][node] = uint8_t(def_prob[node]);
        }
    if (c.Get()) {
      for (int pos = 1; pos < 64; pos++)
        if (c.GetProb(kCoeffReorderPct[pos])) model.coeff_reorder[pos] = uint8_t(c.Gets(4));
      CoeffOrderTableInit();
    }
    for (int cg = 0; cg < 2; cg++)
      for (int node = 0; node < 14; node++)
        if (c.GetProb(kRunvPct[cg][node])) model.coeff_runv[cg][node] = uint8_t(c.GetsNn());
    for (int ct = 0; ct < 3; ct++)
      for (int pt = 0; pt < 2; pt++)
        for (int cg = 0; cg < 6; cg++)
          for (int node = 0; node < 11; node++)
            if (c.GetProb(kRactPct[ct][pt][cg][node])) {
              def_prob[node] = c.GetsNn();
              model.coeff_ract[pt][ct][cg][node] = uint8_t(def_prob[node]);
            } else if (key_frame) {
              model.coeff_ract[pt][ct][cg][node] = uint8_t(def_prob[node]);
            }
    if (use_huffman) {
      for (int pt = 0; pt < 2; pt++) {
        if (!BuildHuffTree(model.coeff_dccv[pt], kHuffCoeffMap, 12, &dccv_vlc[pt])) return false;
        if (!BuildHuffTree(model.coeff_runv[pt], kHuffRunMap, 9, &runv_vlc[pt])) return false;
        for (int ct = 0; ct < 3; ct++)
          for (int cg = 0; cg < 6; cg++)
            if (!BuildHuffTree(model.coeff_ract[pt][ct][cg], kHuffCoeffMap, 12, &ract_vlc[pt][ct][cg])) return false;
      }
      std::memset(nb_null, 0, sizeof(nb_null));
    } else {
      for (int pt = 0; pt < 2; pt++)
        for (int ctx = 0; ctx < 3; ctx++)
          for (int node = 0; node < 5; node++)
            model.coeff_dcct[pt][ctx][node] = uint8_t(std::clamp(
                ((model.coeff_dccv[pt][node] * kDccvLc[ctx][node][0] + 128) >> 8) + kDccvLc[ctx][node][1], 1, 255));
    }
    return true;
  }

  static bool BuildHuffTree(const uint8_t* coeff_model, const uint8_t* map, int size, HuffTree* vlc) {
    HuffTree::Node n[2 * 12] = {};
    HuffTree::Node* t = &n[size];
    t[0].count = 256;
    for (int i = 0; i < size - 1; i++) {
      const uint32_t a = t[i].count * coeff_model[i] >> 8;
      const uint32_t b = t[i].count * (255 - coeff_model[i]) >> 8;
      n[map[2 * i]].count = a + !a;
      n[map[2 * i + 1]].count = b + !b;
    }
    return vlc->Build(n, size);
  }

  unsigned GetNbNull() {
    unsigned val = gb.Bits(2);
    if (val == 2) {
      val += gb.Bits(2);
    } else if (val == 3) {
      val = gb.Bit() << 2;
      val = 6 + val + gb.Bits(int(2 + val));
    }
    return val;
  }

  bool ParseCoeffHuffman() {
    const uint8_t* permute = idct_scantable;
    int pt = 0;
    for (int b = 0; b < 6; b++) {
      int ct = 0;
      if (b > 3) pt = 1;
      const HuffTree* vlc_coeff = &dccv_vlc[pt];
      int coeff_idx = 0;
      for (;;) {
        int run = 1;
        if (coeff_idx < 2 && nb_null[coeff_idx][pt]) {
          nb_null[coeff_idx][pt]--;
          if (coeff_idx) break;
        } else {
          if (gb.Left() <= 0) return false;
          const int coeff = vlc_coeff->Decode(gb);
          if (coeff < 0) return false;
          if (coeff == 0) {
            if (coeff_idx) {
              const int rpt = coeff_idx >= 6;
              const int r = runv_vlc[rpt].Decode(gb);
              if (r < 0) return false;
              run += r;
              if (run >= 9) run += int(gb.Bits(6));
            } else {
              nb_null[0][pt] = GetNbNull();
            }
            ct = 0;
          } else if (coeff == 11) {
            if (coeff_idx == 1) nb_null[1][pt] = GetNbNull();
            break;
          } else {
            if (coeff > 10) return false;
            int coeff2 = kCoeffBias[coeff];
            if (coeff > 4) coeff2 += int(gb.Bits(coeff <= 9 ? coeff - 4 : 11));
            ct = 1 + (coeff2 > 1);
            const int sign = int(gb.Bit());
            coeff2 = (coeff2 ^ -sign) + sign;
            if (coeff_idx) coeff2 *= dequant_ac;
            block_coeff[b][permute[model.coeff_index_to_pos[coeff_idx]]] = int16_t(coeff2);
          }
        }
        coeff_idx += run;
        if (coeff_idx >= 64) break;
        const int cg = std::min<int>(kCoeffGroups[coeff_idx], 3);
        vlc_coeff = &ract_vlc[pt][ct][cg];
      }
      idct_selector[b] = model.coeff_index_to_idct_selector[std::min(coeff_idx, 63)];
    }
    return true;
  }

  void ParseMbTypeModels() {
    for (int ctx = 0; ctx < 3; ctx++) {
      if (c.GetProb(174)) {
        const int idx = c.Gets(4);
        std::memcpy(model.mb_types_stats[ctx], kPreDefMbTypeStats[idx][ctx], sizeof(model.mb_types_stats[ctx]));
      }
      if (c.GetProb(254)) {
        for (int type = 0; type < 10; type++)
          for (int i = 0; i < 2; i++)
            if (c.GetProb(205)) {
              const int sign = c.Get();
              int delta = c.GetTree(kPmbtmTree, kMbTypeModelModel);
              if (!delta) delta = 4 * c.Gets(7);
              model.mb_types_stats[ctx][type][i] = uint8_t(model.mb_types_stats[ctx][type][i] + ((delta ^ -sign) + sign));
            }
      }
    }
    for (int ctx = 0; ctx < 3; ctx++) {
      int p[10];
      for (int type = 0; type < 10; type++) p[type] = 100 * model.mb_types_stats[ctx][type][1];
      for (int type = 0; type < 10; type++) {
        const int s0 = model.mb_types_stats[ctx][type][0], s1 = model.mb_types_stats[ctx][type][1];
        model.mb_type[ctx][type][0] = uint8_t(255 - (255 * s0) / (1 + s0 + s1));
        p[type] = 0;
        const int p02 = p[0] + p[2], p34 = p[3] + p[4], p0234 = p02 + p34, p17 = p[1] + p[7], p56 = p[5] + p[6],
                  p89 = p[8] + p[9], p5689 = p56 + p89, p156789 = p17 + p5689;
        uint8_t* m = model.mb_type[ctx][type];
        m[1] = uint8_t(1 + 255 * p0234 / (1 + p0234 + p156789));
        m[2] = uint8_t(1 + 255 * p02 / (1 + p0234));
        m[3] = uint8_t(1 + 255 * p17 / (1 + p156789));
        m[4] = uint8_t(1 + 255 * p[0] / (1 + p02));
        m[5] = uint8_t(1 + 255 * p[3] / (1 + p34));
        m[6] = uint8_t(1 + 255 * p[1] / (1 + p17));
        m[7] = uint8_t(1 + 255 * p56 / (1 + p5689));
        m[8] = uint8_t(1 + 255 * p[5] / (1 + p56));
        m[9] = uint8_t(1 + 255 * p[8] / (1 + p89));
        p[type] = 100 * model.mb_types_stats[ctx][type][1];
      }
    }
  }

  int GetVectorsPredictors(int row, int col, int ref_frame) {
    int nb_pred = 0;
    Mv vect[2];
    for (int pos = 0; pos < 12; pos++) {
      const int x = col + kCandidatePredictorPos[pos][0], y = row + kCandidatePredictorPos[pos][1];
      if (x < 0 || x >= mb_w || y < 0 || y >= mb_h) continue;
      const Macroblock& m = macroblocks[size_t(x + mb_w * y)];
      if (kReferenceFrame[m.type] != ref_frame) continue;
      if ((m.mv.x == vect[0].x && m.mv.y == vect[0].y) || (m.mv.x == 0 && m.mv.y == 0)) continue;
      vect[nb_pred++] = m.mv;
      if (nb_pred > 1) {
        nb_pred = -1;
        break;
      }
      vector_candidate_pos = pos;
    }
    vector_candidate[0] = vect[0];
    vector_candidate[1] = vect[1];
    return nb_pred + 1;
  }

  int ParseMbType(int prev_type, int ctx) {
    const uint8_t* m = model.mb_type[ctx][prev_type];
    if (c.GetProb(m[0])) return prev_type;
    return c.GetTree(kPmbtTree, m);
  }

  void ParseVectorAdjustment(Mv* vect) {
    *vect = Mv{};
    if (vector_candidate_pos < 2) *vect = vector_candidate[0];
    for (int comp = 0; comp < 2; comp++) {
      int delta = 0;
      if (c.GetProb(model.vector_dct[comp])) {
        static const uint8_t prob_order[] = {0, 1, 2, 7, 6, 5, 4};
        for (uint8_t j : prob_order) delta |= c.GetProb(model.vector_fdv[comp][j]) << j;
        if (delta & 0xF0) delta |= c.GetProb(model.vector_fdv[comp][3]) << 3;
        else delta |= 8;
      } else {
        delta = c.GetTree(kPvaTree, model.vector_pdv[comp]);
      }
      if (delta && c.GetProb(model.vector_sig[comp])) delta = -delta;
      if (!comp) vect->x = int16_t(vect->x + delta);
      else vect->y = int16_t(vect->y + delta);
    }
  }

  void Decode4Mv(int row, int col) {
    int type[4];
    int sx = 0, sy = 0;
    for (int b = 0; b < 4; b++) {
      type[b] = c.Gets(2);
      if (type[b]) type[b]++;
    }
    for (int b = 0; b < 4; b++) {
      switch (type[b]) {
        case kInterNoVecPF: mv[b] = Mv{}; break;
        case kInterDeltaPF: ParseVectorAdjustment(&mv[b]); break;
        case kInterV1PF: mv[b] = vector_candidate[0]; break;
        case kInterV2PF: mv[b] = vector_candidate[1]; break;
      }
      sx += mv[b].x;
      sy += mv[b].y;
    }
    macroblocks[size_t(row * mb_w + col)].mv = mv[3];
    mv[4].x = mv[5].x = int16_t(Rshift(sx, 2));
    mv[4].y = mv[5].y = int16_t(Rshift(sy, 2));
  }

  int DecodeMv(int row, int col) {
    Mv vect{};
    const Mv* m = &vect;
    const int ctx = GetVectorsPredictors(row, col, kPrevious);
    mb_type = ParseMbType(mb_type, ctx);
    macroblocks[size_t(row * mb_w + col)].type = uint8_t(mb_type);
    switch (mb_type) {
      case kInterV1PF: m = &vector_candidate[0]; break;
      case kInterV2PF: m = &vector_candidate[1]; break;
      case kInterV1GF:
        GetVectorsPredictors(row, col, kGolden);
        m = &vector_candidate[0];
        break;
      case kInterV2GF:
        GetVectorsPredictors(row, col, kGolden);
        m = &vector_candidate[1];
        break;
      case kInterDeltaPF:
        ParseVectorAdjustment(&vect);
        break;
      case kInterDeltaGF:
        GetVectorsPredictors(row, col, kGolden);
        ParseVectorAdjustment(&vect);
        break;
      case kInter4V:
        Decode4Mv(row, col);
        return mb_type;
      default: break;
    }
    const Mv chosen = *m;
    macroblocks[size_t(row * mb_w + col)].mv = chosen;
    for (auto& b : mv) b = chosen;
    return mb_type;
  }

  void AddPredictorsDc(int ref_frame) {
    const int idx = idct_scantable[0];
    for (int b = 0; b < 6; b++) {
      RefDc* ab = &above_blocks[size_t(above_block_idx[b])];
      RefDc* lb = &left_block[kB6to4[b]];
      int count = 0, dc = 0;
      if (ref_frame == lb->ref_frame) {
        dc += lb->dc_coeff;
        count++;
      }
      if (ref_frame == ab->ref_frame) {
        dc += ab->dc_coeff;
        count++;
      }
      if (count == 0) dc = prev_dc[kB2p[b]][ref_frame];
      else if (count == 2) dc /= 2;
      block_coeff[b][idx] = int16_t(block_coeff[b][idx] + dc);
      prev_dc[kB2p[b]][ref_frame] = block_coeff[b][idx];
      ab->dc_coeff = block_coeff[b][idx];
      ab->ref_frame = int8_t(ref_frame);
      lb->dc_coeff = block_coeff[b][idx];
      lb->ref_frame = int8_t(ref_frame);
      block_coeff[b][idx] = int16_t(block_coeff[b][idx] * dequant_dc);
    }
  }

  bool ParseCoeff() {
    RangeCoder& r = *ccp;
    const uint8_t* permute = idct_scantable;
    if (r.IsEnd()) return false;
    int pt = 0;
    for (int b = 0; b < 6; b++) {
      int ct = 1, run = 1;
      if (b > 3) pt = 1;
      const int ctx = left_block[kB6to4[b]].not_null_dc + above_blocks[size_t(above_block_idx[b])].not_null_dc;
      const uint8_t* model1 = model.coeff_dccv[pt];
      const uint8_t* model2 = model.coeff_dcct[pt][ctx];
      int coeff_idx = 0;
      for (;;) {
        if ((coeff_idx > 1 && ct == 0) || r.GetProb(model2[0])) {
          int coeff;
          if (r.GetProb(model2[2])) {
            if (r.GetProb(model2[3])) {
              const int idx = r.GetTree(kPcTree, model1);
              coeff = kCoeffBias[idx + 5];
              for (int i = kCoeffBitLength[idx]; i >= 0; i--) coeff += r.GetProb(kCoeffParseTable[idx][i]) << i;
            } else {
              coeff = r.GetProb(model2[4]) ? 3 + r.GetProb(model1[5]) : 2;
            }
            ct = 2;
          } else {
            ct = 1;
            coeff = 1;
          }
          const int sign = r.Get();
          coeff = (coeff ^ -sign) + sign;
          if (coeff_idx) coeff *= dequant_ac;
          block_coeff[b][permute[model.coeff_index_to_pos[coeff_idx]]] = int16_t(coeff);
          run = 1;
        } else {
          ct = 0;
          if (coeff_idx > 0) {
            if (!r.GetProb(model2[1])) break;
            const uint8_t* model3 = model.coeff_runv[coeff_idx >= 6];
            run = r.GetTree(kPcrTree, model3);
            if (!run) {
              run = 9;
              for (int i = 0; i < 6; i++) run += r.GetProb(model3[i + 8]) << i;
            }
          }
        }
        coeff_idx += run;
        if (coeff_idx >= 64) break;
        const int cg = kCoeffGroups[coeff_idx];
        model1 = model2 = model.coeff_ract[pt][ct][cg];
      }
      left_block[kB6to4[b]].not_null_dc = above_blocks[size_t(above_block_idx[b])].not_null_dc = block_coeff[b][0] != 0;
      idct_selector[b] = model.coeff_index_to_idct_selector[std::min(coeff_idx, 63)];
    }
    return true;
  }

  void IdctPutSel(uint8_t* d, ptrdiff_t s, int16_t* blk, int sel) {
    if (sel > 10 || sel == 1) IdctPut(d, s, blk);
    else Idct10Put(d, s, blk);
  }
  void IdctAddSel(uint8_t* d, ptrdiff_t s, int16_t* blk, int sel) {
    if (sel > 10) IdctAdd(d, s, blk);
    else if (sel > 1) Idct10Add(d, s, blk);
    else IdctDcAdd(d, s, blk);
  }

  void Filter(uint8_t* dst, const uint8_t* src, int offset1, int offset2, ptrdiff_t st, Mv m, int mask, int select, bool luma) {
    int filter4 = 0;
    int x8 = m.x & mask, y8 = m.y & mask;
    if (luma) {
      x8 *= 2;
      y8 *= 2;
      filter4 = filter_mode;
      if (filter4 == 2) {
        if (max_vector_length && (std::abs(m.x) > max_vector_length || std::abs(m.y) > max_vector_length))
          filter4 = 0;
        else if (sample_variance_threshold && BlockVariance(src + offset1, st) < sample_variance_threshold)
          filter4 = 0;
      }
    }
    if ((y8 && (offset2 - offset1) < 0) || (!y8 && offset1 > offset2)) offset1 = offset2;
    if (filter4) {
      if (!y8) FilterHv4(dst, src + offset1, st, 1, kBlockCopyFilter[select][x8]);
      else if (!x8) FilterHv4(dst, src + offset1, st, st, kBlockCopyFilter[select][y8]);
      else
        FilterDiag4(dst, src + offset1 + ((m.x ^ m.y) >> 31), st, kBlockCopyFilter[select][x8], kBlockCopyFilter[select][y8]);
    } else {
      if (!x8 || !y8) {
        ChromaMc8(dst, src + offset1, st, 8, x8, y8);
      } else {
        const uint8_t* s2 = src + offset1 + ((m.x ^ m.y) >> 31);
        ChromaMc8(tmp.data(), s2, st, 9, x8, 0);
        ChromaMc8(dst, tmp.data(), st, 8, 0, y8);
      }
    }
  }

  void Mc(int b, int plane, const uint8_t* src, ptrdiff_t st, int x, int y) {
    uint8_t* dst = pics[kCurrent].data[plane].data() + block_offset[b];
    const uint8_t* src_block;
    int src_offset;
    int overlap_offset = 0;
    const int mask = kCoordDiv[b] - 1;
    const int dx = mv[b].x / kCoordDiv[b], dy = mv[b].y / kCoordDiv[b];
    if (b >= 4) {
      x /= 2;
      y /= 2;
    }
    x += dx - 2;
    y += dy - 2;
    if (x < 0 || x + 12 >= plane_w[plane] || y < 0 || y + 12 >= plane_h[plane]) {
      // emulated_edge_mc: the 12 x 12 block, rows / columns outside the plane repeat its edge
      for (int r = 0; r < 12; r++) {
        const int yy = std::clamp(y + r, 0, plane_h[plane] - 1);
        for (int k = 0; k < 12; k++) emu[size_t(r * st + k)] = src[yy * st + std::clamp(x + k, 0, plane_w[plane] - 1)];
      }
      src_block = emu.data();
      src_offset = int(2 + 2 * st);
    } else if (deblock_filtering) {
      Copy(emu.data(), src + block_offset[b] + (dy - 2) * st + (dx - 2), st, 16, 12);
      src_block = emu.data();
      src_offset = int(2 + 2 * st);
    } else {
      src_block = src;
      src_offset = int(block_offset[b] + dy * st + dx);
    }
    if (deblock_filtering && src_block == emu.data()) {
      const int fdx = dx & 7, fdy = dy & 7;
      const int* bv = bounding_values_array + 127;
      if (fdx) HLoopFilter12(emu.data() + 10 - fdx, st, bv);
      if (fdy) VLoopFilter12(emu.data() + st * (10 - fdy), st, bv);
    }
    if (mv[b].x & mask) overlap_offset += mv[b].x > 0 ? 1 : -1;
    if (mv[b].y & mask) overlap_offset += mv[b].y > 0 ? int(st) : -int(st);
    if (overlap_offset)
      Filter(dst, src_block, src_offset, src_offset + overlap_offset, st, mv[b], mask, filter_selection, b < 4);
    else
      Copy(dst, src_block + src_offset, st, 8, 8);
  }

  void RenderMb(int row, int col, int type) {
    const int ref_frame = kReferenceFrame[type];
    AddPredictorsDc(ref_frame);
    Picture& cur = pics[kCurrent];
    const Picture& ref = pics[ref_frame];
    switch (type) {
      case kIntra:
        for (int b = 0; b < 6; b++) {
          const int plane = kB2p[b];
          IdctPutSel(cur.data[plane].data() + block_offset[b], stride[plane], block_coeff[b], idct_selector[b]);
        }
        break;
      case kInterNoVecPF:
      case kInterNoVecGF:
        for (int b = 0; b < 6; b++) {
          const int plane = kB2p[b];
          const int off = block_offset[b];
          Copy(cur.data[plane].data() + off, ref.data[plane].data() + off, stride[plane], 8, 8);
          IdctAddSel(cur.data[plane].data() + off, stride[plane], block_coeff[b], idct_selector[b]);
        }
        break;
      default:
        for (int b = 0; b < 6; b++) {
          const int x_off = b == 1 || b == 3 ? 8 : 0, y_off = b == 2 || b == 3 ? 8 : 0;
          const int plane = kB2p[b];
          Mc(b, plane, ref.data[plane].data(), stride[plane], 16 * col + x_off, 16 * row + y_off);
          IdctAddSel(cur.data[plane].data() + block_offset[b], stride[plane], block_coeff[b], idct_selector[b]);
        }
        break;
    }
  }

  bool DecodeMbs() {
    if (key_frame) {
      DefaultModelsInit();
      for (auto& m : macroblocks) m.type = kIntra;
    } else {
      ParseMbTypeModels();
      ParseVectorModels();
      mb_type = kInterNoVecPF;
    }
    if (!ParseCoeffModels()) return true;  // (FFmpeg: "goto next", the frame keeps what the buffer held)
    std::memset(prev_dc, 0, sizeof(prev_dc));
    prev_dc[1][kCurrent] = 128;
    prev_dc[2][kCurrent] = 128;
    for (auto& a : above_blocks) a = RefDc{};
    above_blocks[size_t(2 * mb_w + 2)].ref_frame = kCurrent;
    above_blocks[size_t(3 * mb_w + 4)].ref_frame = kCurrent;
    for (int row = 0; row < mb_h; row++) {
      for (auto& l : left_block) l = RefDc{};
      above_block_idx[0] = 1;
      above_block_idx[1] = 2;
      above_block_idx[2] = 1;
      above_block_idx[3] = 2;
      above_block_idx[4] = 2 * mb_w + 2 + 1;
      above_block_idx[5] = 3 * mb_w + 4 + 1;
      block_offset[0] = int(row * 16 * stride[0]);
      block_offset[2] = block_offset[0] + int(8 * stride[0]);
      block_offset[1] = block_offset[0] + 8;
      block_offset[3] = block_offset[2] + 8;
      block_offset[4] = int(row * 8 * stride[1]);
      block_offset[5] = block_offset[4];
      for (int col = 0; col < mb_w; col++) {
        const int type = key_frame ? int(kIntra) : DecodeMv(row, col);
        if (!(huff_coeff ? ParseCoeffHuffman() : ParseCoeff())) return false;
        RenderMb(row, col, type);
        for (int y = 0; y < 4; y++) {
          above_block_idx[y] += 2;
          block_offset[y] += 16;
        }
        for (int uv = 4; uv < 6; uv++) {
          above_block_idx[uv] += 1;
          block_offset[uv] += 8;
        }
      }
    }
    return true;
  }
};

Decoder::Decoder() : s_(std::make_unique<State>()) {}
Decoder::~Decoder() = default;
int Decoder::width() const { return s_->width; }
int Decoder::height() const { return s_->height; }

bool Decoder::Decode(const uint8_t* data, size_t size) {
  State& s = *s_;
  if (!data || size < 2 || size > (64u << 20)) return false;
  s.packet.assign(data, data + size);
  s.packet.resize(size + 64, 0);  // FFmpeg's packet padding: the range coder reads a little ahead
  const int res = s.ParseHeader(s.packet.data(), int(size));
  if (res < 0 || (!s.key_frame && !s.ok)) {
    s.ok = false;
    return false;
  }
  if (!s.key_frame && (!s.pics[kPrevious].valid || !s.pics[kGolden].valid)) {
    s.ok = false;
    return false;
  }
  if (!s.DecodeMbs()) {
    s.ok = false;
    return false;
  }
  s.pics[kCurrent].valid = true;
  if (s.key_frame || s.golden_frame) {
    for (int p = 0; p < 3; p++) s.pics[kGolden].data[p] = s.pics[kCurrent].data[p];
    s.pics[kGolden].valid = true;
  }
  std::swap(s.pics[kCurrent], s.pics[kPrevious]);  // the new frame is "previous" now; the old buffer is reused
  s.ok = true;
  return true;
}

const uint8_t* Decoder::plane(int p, int* stride, int* w, int* h) const {
  const State& s = *s_;
  if (p < 0 || p > 2 || !s.pics[kPrevious].valid) return nullptr;
  if (stride) *stride = int(s.stride[p]);
  if (w) *w = s.plane_w[p];
  if (h) *h = s.plane_h[p];
  return s.pics[kPrevious].data[p].data();
}

void Decoder::ToBgra(std::vector<uint8_t>& out, bool flipped) const {
  const State& s = *s_;
  const Picture& pic = s.pics[kPrevious];
  out.clear();
  if (!pic.valid) return;
  const int w = s.width, h = s.height;
  out.resize(size_t(w) * size_t(h) * 4);
  const uint8_t* Y = pic.data[0].data();
  const uint8_t* U = pic.data[1].data();
  const uint8_t* V = pic.data[2].data();
  for (int y = 0; y < h; y++) {
    const int sy = flipped ? h - 1 - y : y;
    uint8_t* o = &out[size_t(y) * size_t(w) * 4];
    const uint8_t* yr = Y + sy * s.stride[0];
    const uint8_t* ur = U + (sy / 2) * s.stride[1];
    const uint8_t* vr = V + (sy / 2) * s.stride[2];
    for (int x = 0; x < w; x++, o += 4) {
      const int c = 298 * (yr[x] - 16), d = ur[x / 2] - 128, e = vr[x / 2] - 128;
      o[0] = Clip8((c + 516 * d + 128) >> 8);
      o[1] = Clip8((c - 100 * d - 208 * e + 128) >> 8);
      o[2] = Clip8((c + 409 * e + 128) >> 8);
      o[3] = 255;
    }
  }
}

}  // namespace nascar::vp6
