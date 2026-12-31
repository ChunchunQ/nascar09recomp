#pragma once
// [midframes] Shader constants part of the way between two pictures (gpu.cpp, mid::). Pure functions on the register
// file's own bytes (big endian), so they can be tried on dumped pictures (REGPU_DUMP_STEPS) without a game.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <tmmintrin.h>

namespace blend
{
constexpr uint32_t kRows = 512; // vertex, then pixel shader constants
using Row = float[4];

inline void Load(const uint8_t* p, float* v)
{
    const __m128i swap = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    _mm_storeu_ps(v, _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), swap)));
}
inline void Store(uint8_t* p, const float* v)
{
    const __m128i swap = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p), _mm_shuffle_epi8(_mm_castps_si128(_mm_loadu_ps(v)), swap));
}
inline float Dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// Three rows that turn and scale: at right angles, not flat. `size`: their lengths; `unit`: the rows without them.
inline bool Turns(const Row* m, float* size, float unit[3][3])
{
    for (int i = 0; i < 3; i++)
    {
        const float d = Dot3(m[i], m[i]);
        if (!(d > 1e-12f && d < 1e12f))
            return false;
        size[i] = std::sqrt(d);
        for (int k = 0; k < 3; k++)
            unit[i][k] = m[i][k] / size[i];
    }
    return std::fabs(Dot3(unit[0], unit[1])) < 2e-3f && std::fabs(Dot3(unit[0], unit[2])) < 2e-3f && std::fabs(Dot3(unit[1], unit[2])) < 2e-3f;
}
inline float Hand(const float m[3][3])
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}
inline void ToQuaternion(const float m[3][3], float* q)
{
    const float t = m[0][0] + m[1][1] + m[2][2];
    if (t > 0)
    {
        const float s = std::sqrt(t + 1.0f) * 2.0f;
        q[3] = 0.25f * s, q[0] = (m[1][2] - m[2][1]) / s, q[1] = (m[2][0] - m[0][2]) / s, q[2] = (m[0][1] - m[1][0]) / s;
        return;
    }
    const int i = m[0][0] > m[1][1] && m[0][0] > m[2][2] ? 0 : m[1][1] > m[2][2] ? 1 : 2, j = (i + 1) % 3, k = (i + 2) % 3;
    const float s = std::sqrt(std::max(1e-12f, 1.0f + m[i][i] - m[j][j] - m[k][k])) * 2.0f;
    q[i] = 0.25f * s, q[j] = (m[i][j] + m[j][i]) / s, q[k] = (m[i][k] + m[k][i]) / s, q[3] = (m[j][k] - m[k][j]) / s;
}
inline void FromQuaternion(const float* q, float m[3][3])
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    m[0][0] = 1 - 2 * (y * y + z * z), m[0][1] = 2 * (x * y + z * w), m[0][2] = 2 * (x * z - y * w);
    m[1][0] = 2 * (x * y - z * w), m[1][1] = 1 - 2 * (x * x + z * z), m[1][2] = 2 * (y * z + x * w);
    m[2][0] = 2 * (x * z + y * w), m[2][1] = 2 * (y * z - x * w), m[2][2] = 1 - 2 * (x * x + y * y);
}

// A place: three rows (turn and scale), and where: in the rows' fourth column, or in a fourth row (columns 0 0 0 1).
struct Place
{
    bool ok = false, fourth = false;
    float size[3], unit[3][3], at[3], hand;
};
inline Place AsPlace(const Row* m, bool canFourth)
{
    Place p;
    if (!Turns(m, p.size, p.unit))
        return p;
    p.fourth = canFourth && m[0][3] == 0 && m[1][3] == 0 && m[2][3] == 0 && m[3][3] == 1;
    for (int k = 0; k < 3; k++)
        p.at[k] = p.fourth ? m[3][k] : m[k][3];
    p.hand = Hand(p.unit);
    p.ok = true;
    return p;
}
inline float Distance(const float* a, const float* b)
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}
// The cosine of half the angle between two turns.
inline float HalfAngle(const Place& a, const Place& b, float* qa, float* qb)
{
    float ua[3][3], ub[3][3];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++)
            ua[i][k] = i == 2 ? a.unit[i][k] * (a.hand < 0 ? -1.0f : 1.0f) : a.unit[i][k], ub[i][k] = i == 2 ? b.unit[i][k] * (b.hand < 0 ? -1.0f : 1.0f) : b.unit[i][k];
    ToQuaternion(ua, qa);
    ToQuaternion(ub, qb);
    float d = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (d < 0)
    {
        d = -d;
        for (int i = 0; i < 4; i++)
            qb[i] = -qb[i];
    }
    return std::min(d, 1.0f);
}

// Between two places. False: it jumps (a cut, a thing put elsewhere) and is to be taken as it is. `older`: the
// picture before `a`, or null: a step much larger than the one before it is a jump, unless it is small in itself.
inline bool Between(const Place& a, const Place& b, const Place* older, float t, Row* out)
{
    if (a.fourth != b.fourth || a.hand * b.hand < 0)
        return false;
    float qa[4], qb[4];
    const float cosine = HalfAngle(a, b, qa, qb), step = Distance(a.at, b.at);
    float before = 0, turnBefore = 1;
    if (older && older->ok && older->fourth == a.fourth && older->hand * a.hand > 0)
    {
        float q0[4], q1[4];
        before = Distance(older->at, a.at);
        turnBefore = HalfAngle(*older, a, q0, q1);
    }
    const float reach = std::sqrt(a.at[0] * a.at[0] + a.at[1] * a.at[1] + a.at[2] * a.at[2]);
    if (step > 4.0f * before + 0.12f * reach + 1e-4f)
        return false;
    if (cosine < 0.966f && std::acos(cosine) > 3.0f * std::acos(turnBefore) + 0.26f) // more than 30 degrees at once
        return false;
    float wa = 1 - t, wb = t;
    if (cosine < 0.9995f)
    {
        const float angle = std::acos(cosine), s = std::sin(angle);
        wa = std::sin((1 - t) * angle) / s, wb = std::sin(t * angle) / s;
    }
    float q[4], n = 0;
    for (int i = 0; i < 4; i++)
        q[i] = qa[i] * wa + qb[i] * wb, n += q[i] * q[i];
    n = 1.0f / std::sqrt(n);
    for (float& v : q)
        v *= n;
    float u[3][3];
    FromQuaternion(q, u);
    for (int i = 0; i < 3; i++)
    {
        const float size = (a.size[i] + (b.size[i] - a.size[i]) * t) * (i == 2 && a.hand < 0 ? -1.0f : 1.0f);
        for (int k = 0; k < 3; k++)
            out[i][k] = u[i][k] * size;
        const float at = a.at[i] + (b.at[i] - a.at[i]) * t;
        if (a.fourth)
            out[i][3] = 0, out[3][i] = at;
        else
            out[i][3] = at;
    }
    if (a.fourth)
        out[3][3] = 1;
    return true;
}

// One constant that is no part of a place. A jump (a texture's next cell, a wrapped offset) is taken as it is; what
// moves on is put between: less than a third of its own size, or not much more than it moved the picture before.
inline bool MovesOn(const float* a, const float* b, const float* older)
{
    float d = 0, sa = 0, sb = 0, before = 0;
    for (int k = 0; k < 4; k++)
    {
        d += (b[k] - a[k]) * (b[k] - a[k]), sa += a[k] * a[k], sb += b[k] * b[k];
        if (older)
            before += (a[k] - older[k]) * (a[k] - older[k]);
    }
    return d < 1e30f && (d <= std::max(sa, sb) * 0.1f || d <= before * 6.0f);
}

// What the title computes itself from the constants above (a view times a projection), put right after the blending:
// regpu::Host::blendConstants. True: the view jumped (a cut). Register file bytes (big endian), kRows x 16 each.
using Finish = bool (*)(uint64_t vs, uint64_t ps, const uint8_t* from, const uint8_t* to, float t, uint8_t* out);

struct Result
{
    uint32_t moved = 0, jumped = 0;
    bool cut = false;
};

// All constants of a draw at `t` of the way from `from` to `to` (raw, kRows x 16 bytes; `older` may be null) into `raw`.
// `last`: the draw before, whose results are used again where nothing differs (most constants stay between draws).
struct Memory
{
    uint8_t from[kRows * 16], to[kRows * 16], out[kRows * 16];
    float t = -1;
};
inline Result All(const uint8_t* from, const uint8_t* to, const uint8_t* older, float t, uint8_t* raw, Memory& last, Finish finish, uint64_t vs, uint64_t ps)
{
    Result r;
    const bool remember = last.t == t;
    auto same = [&](uint32_t i, uint32_t n) { return !memcmp(from + i * 16, to + i * 16, n * 16); };
    auto known = [&](uint32_t i, uint32_t n) { return remember && !memcmp(from + i * 16, last.from + i * 16, n * 16) && !memcmp(to + i * 16, last.to + i * 16, n * 16); };
    auto load = [&](const uint8_t* p, uint32_t i, uint32_t n, Row* v) {
        for (uint32_t k = 0; k < n; k++)
            Load(p + (i + k) * 16, v[k]);
    };
    for (uint32_t i = 0; i < kRows;)
    {
        if (same(i, 1) && (i + 3 > kRows || same(i, 3)))
        {
            memcpy(raw + i * 16, to + i * 16, 16);
            i++;
            continue;
        }
        const uint32_t end = i < 256 ? 256 : kRows, room = end - i;
        if (room >= 4 && known(i, 4))
        {
            memcpy(raw + i * 16, last.out + i * 16, 16);
            r.moved++;
            i++;
            continue;
        }
        if (room >= 3)
        {
            Row a[4], b[4], c[4], o[4];
            const uint32_t n = std::min(room, 4u);
            load(from, i, n, a), load(to, i, n, b);
            const Place pa = AsPlace(a, n == 4), pb = pa.ok ? AsPlace(b, n == 4) : Place{};
            if (pa.ok && pb.ok && pa.fourth == pb.fourth)
            {
                Place pc;
                if (older)
                    load(older, i, n, c), pc = AsPlace(c, n == 4);
                const uint32_t rows = pa.fourth ? 4 : 3;
                if (Between(pa, pb, older ? &pc : nullptr, t, o))
                    for (uint32_t k = 0; k < rows; k++)
                        Store(raw + (i + k) * 16, o[k]);
                else
                    memcpy(raw + i * 16, to + i * 16, rows * 16), r.jumped++;
                r.moved++;
                i += rows;
                continue;
            }
        }
        if (same(i, 1))
        {
            memcpy(raw + i * 16, to + i * 16, 16);
            i++;
            continue;
        }
        Row a, b, c;
        Load(from + i * 16, a), Load(to + i * 16, b);
        if (older)
            Load(older + i * 16, c);
        if (MovesOn(a, b, older ? c : nullptr))
        {
            for (int k = 0; k < 4; k++)
                a[k] += (b[k] - a[k]) * t;
            Store(raw + i * 16, a);
            r.moved++;
        }
        else
            memcpy(raw + i * 16, to + i * 16, 16), r.jumped++;
        i++;
    }
    memcpy(last.from, from, sizeof(last.from));
    memcpy(last.to, to, sizeof(last.to));
    memcpy(last.out, raw, sizeof(last.out));
    last.t = t;
    if (finish)
        r.cut = finish(vs, ps, from, to, t, raw);
    return r;
}
}
