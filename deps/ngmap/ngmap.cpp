/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 ngspades contributors */

// ngmap codec: AoS VXL <-> ngmap stream (protocol 1.0 map data), plus the
// column-wise decoder used to build libvxl maps directly.
//
// Payload layout (one zlib stream in version 1, one zstd frame in version 2,
// little endian):
//   u32 signature, u16 w, u16 h, u16 d, u8 quality,
//   geometry (one entry per column and 64 voxels of depth, snake order),
//   u32 jpegLength, JPEG atlas,
//   colour blocks (one per 8x8x8 cell holding flagged voxels).
//
// The decoder reads untrusted data, so every read is bounds checked and every
// allocation is bounded. Nothing here keeps global mutable state.

#include "ngmap.h"
#include "vxl.h"
#ifndef NGMAP_NO_ENCODER
#include "jpge.h"
#endif

#ifndef NGMAP_NO_ZLIB
#include <zlib.h>
#endif
#include <zstd/zstd.h>
#include <zstd/zstd_errors.h>

#include <climits>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_MAX_DIMENSIONS 16384
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#include "stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace ngmap {
namespace {

const uint32_t kSignature = 0x1145148Au;

// ---------------------------------------------------------------------------
// small helpers

struct Rgb {
    int r, g, b;
};

inline Rgb MakeRgb(int r, int g, int b) {
    Rgb c;
    c.r = r;
    c.g = g;
    c.b = b;
    return c;
}

inline uint32_t PackRgb(const Rgb& c) {
    return static_cast<uint32_t>(c.r) | (static_cast<uint32_t>(c.g) << 8) | (static_cast<uint32_t>(c.b) << 16);
}

#ifndef NGMAP_NO_ENCODER
inline Rgb UnpackRgb(uint32_t v) {
    return MakeRgb(static_cast<int>(v & 0xffu), static_cast<int>((v >> 8) & 0xffu), static_cast<int>((v >> 16) & 0xffu));
}

inline int Sqr(int v) { return v * v; }
#endif

// 8x8x8 cell flags: needs[cx][cy], bit j = layer z0 + j of that column.
typedef uint8_t Needs[8][8];

// ---------------------------------------------------------------------------
// Which voxels carry a colour. Both directions derive it from geometry only.

// The 10 voxels from z0 - 1 on (z0 a multiple of 8), voxel z0 - 1 in bit 0; 0
// where the column has none.
inline unsigned Window(const uint64_t* column, int words, int z0) {
    if (z0 == 0)
        return static_cast<unsigned>((column[0] << 1) & 0x3FFu);
    const int k = (z0 - 1) >> 6, shift = (z0 - 1) & 63;
    uint64_t v = column[k] >> shift;
    if (shift > 54 && k + 1 < words)
        v |= column[k + 1] << (64 - shift);
    return static_cast<unsigned>(v & 0x3FFu);
}

// Returns true when at least one voxel of the cell is flagged.
bool ComputeNeeds(const Map& m, int x0, int y0, int z0, Needs& out) {
    const int d = m.d;

    // Layers at and below the last real one count as solid "earth". The value
    // is merged into the raw column mask before it is shifted; that detail is
    // part of the format and only matters for very shallow maps.
    unsigned earth = 0;
    if (z0 + 8 >= d) {
        const int b = d - z0;
        if (b <= 0)
            earth = 0xFFFFu;
        else if (b < 16)
            earth = (0xFFFFu << b) & 0xFFFFu;
    }

    const uint64_t earthColumn = earth;
    const unsigned earthWindow = Window(&earthColumn, 1, z0 < 64 ? z0 : 64);

    unsigned win[10][10];
    for (int py = 0; py < 10; py++) {
        for (int px = 0; px < 10; px++) {
            const int xx = x0 + px - 1;
            const int yy = y0 + py - 1;
            unsigned col = earthWindow;
            if (xx >= 0 && yy >= 0 && xx < m.w && yy < m.h)
                col |= Window(m.Solid(xx, yy), m.words, z0);
            win[px][py] = col | earth;
        }
    }

    bool any = false;
    for (int cx = 0; cx < 8; cx++) {
        for (int cy = 0; cy < 8; cy++) {
            const int self = static_cast<int>(win[cx + 1][cy + 1]);
            const int west = static_cast<int>(win[cx][cy + 1]);
            const int east = static_cast<int>(win[cx + 2][cy + 1]);
            const int north = static_cast<int>(win[cx + 1][cy]);
            const int south = static_cast<int>(win[cx + 1][cy + 2]);
            const int exposed = (self & ~west) | (self & ~east) | (self & ~north) | (self & ~south) |
                                (self & ~(self >> 1)) | (self & ~(self << 1));
            const uint8_t v = static_cast<uint8_t>((exposed >> 1) & 0xFF);
            out[cx][cy] = v;
            if (v)
                any = true;
        }
    }
    return any;
}

// A column is stored as one geometry entry per 64 voxels of depth, from the
// top. Up to a depth of 64 that is the one entry the format always had.
inline int SliceDepth(const Map& m, int k) {
    const int left = m.d - 64 * k;
    return left < 64 ? left : 64;
}

// Cells are visited y-major, then x, then depth; odd columns of cells walk the
// depth bottom-up.
template <class F>
void ForEachCell(const Map& m, F fn) {
    const int padded = (m.d + 7) & ~7;
    for (int y0 = 0; y0 < m.h; y0 += 8) {
        for (int x0 = 0; x0 < m.w; x0 += 8) {
            const bool odd = ((x0 >> 3) & 1) != 0;
            for (int zz = 0; zz < m.d; zz += 8)
                fn(x0, y0, odd ? padded - 8 - zz : zz);
        }
    }
}

// Axis helpers. Axis 0/1/2 = X/Y/Z. A planar image uses (u,v) = (y,z) for X,
// (x,z) for Y and (x,y) for Z.
inline int AxisCoord(int axis, int x, int y, int z) { return axis == 0 ? x : (axis == 1 ? y : z); }
inline void PlaneCoord(int axis, int x, int y, int z, int& u, int& v) {
    if (axis == 0) {
        u = y;
        v = z;
    } else if (axis == 1) {
        u = x;
        v = z;
    } else {
        u = x;
        v = y;
    }
}

struct CellMaps {
    uint8_t line[3];   // per axis: which coordinates hold a flagged voxel
    uint8_t plane[3][8]; // per axis, per u: bit v set when pixel (u,v) is flagged
};

void ComputeMaps(const Needs& n, CellMaps& cm) {
    std::memset(&cm, 0, sizeof(cm));
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            const uint8_t v = n[x][y];
            if (!v)
                continue;
            cm.line[0] = static_cast<uint8_t>(cm.line[0] | (1u << x));
            cm.line[1] = static_cast<uint8_t>(cm.line[1] | (1u << y));
            cm.line[2] = static_cast<uint8_t>(cm.line[2] | v);
            cm.plane[0][y] = static_cast<uint8_t>(cm.plane[0][y] | v);
            cm.plane[1][x] = static_cast<uint8_t>(cm.plane[1][x] | v);
            cm.plane[2][x] = static_cast<uint8_t>(cm.plane[2][x] | (1u << y));
        }
    }
}

// ---------------------------------------------------------------------------
// Streaming reader of either version's payload

int VersionOf(const uint8_t* data, size_t size) {
    if (size >= 4 && data[0] == 0x28 && data[1] == 0xB5 && data[2] == 0x2F && data[3] == 0xFD)
        return NGMAP_VERSION_ZSTD;
    // zlib: deflate, and the header's check bits
    if (size >= 2 && (data[0] & 0x0F) == 8 && ((data[0] << 8) | data[1]) % 31 == 0)
        return NGMAP_VERSION_ZLIB;
    return 0;
}

class Inflater {
public:
    Inflater(const uint8_t* data, size_t size)
        : zstd_(NULL), buf_(kBufSize), pos_(0), len_(0), ended_(false), zlib_(false) {
        if (size > static_cast<size_t>(UINT_MAX))
            throw Error(NGMAP_ERR_TOO_LARGE, "stream too large");
        if (!data || size == 0)
            throw Error(NGMAP_ERR_CORRUPT, "empty stream");
        const int version = VersionOf(data, size);
        if (version == NGMAP_VERSION_ZSTD) {
            zstd_ = ZSTD_createDCtx();
            if (!zstd_)
                throw Error(NGMAP_ERR_NOMEM, "ZSTD_createDCtx failed");
            // a frame may ask for a window as large as its payload: no more
            // than our encoder's largest
            ZSTD_DCtx_setParameter(zstd_, ZSTD_d_windowLogMax, kWindowLog);
            in_.src = data;
            in_.size = size;
            in_.pos = 0;
#ifndef NGMAP_NO_ZLIB
        } else if (version == NGMAP_VERSION_ZLIB) {
            std::memset(&zs_, 0, sizeof(zs_));
            if (inflateInit(&zs_) != Z_OK)
                throw Error(NGMAP_ERR_NOMEM, "inflateInit failed");
            zlib_ = true;
            zs_.next_in = const_cast<Bytef*>(data);
            zs_.avail_in = static_cast<uInt>(size);
#endif
        } else {
            throw Error(NGMAP_ERR_CORRUPT, "not an ngmap stream");
        }
    }
    ~Inflater() {
#ifndef NGMAP_NO_ZLIB
        if (zlib_)
            inflateEnd(&zs_);
#endif
        ZSTD_freeDCtx(zstd_);
    }

    void Read(void* dst, size_t n) {
        uint8_t* p = static_cast<uint8_t*>(dst);
        while (n) {
            if (pos_ == len_)
                Refill();
            size_t take = len_ - pos_;
            if (take > n)
                take = n;
            std::memcpy(p, &buf_[pos_], take);
            pos_ += take;
            p += take;
            n -= take;
        }
    }
    uint8_t U8() {
        if (pos_ == len_)
            Refill();
        return buf_[pos_++];
    }
    unsigned U16() {
        const unsigned lo = U8();
        const unsigned hi = U8();
        return lo | (hi << 8);
    }
    uint32_t U32() {
        uint32_t v = 0;
        for (int i = 0; i < 4; i++)
            v |= static_cast<uint32_t>(U8()) << (8 * i);
        return v;
    }
    // Everything left, up to `limit` bytes, appended to out.
    void ReadRest(std::vector<uint8_t>& out, uint64_t limit) {
        for (;;) {
            if (pos_ == len_ && (ended_ || !Fill()))
                return;
            if (out.size() + (len_ - pos_) > limit)
                throw Error(NGMAP_ERR_TOO_LARGE, "payload too large");
            out.insert(out.end(), buf_.begin() + static_cast<long>(pos_), buf_.begin() + static_cast<long>(len_));
            pos_ = len_;
        }
    }

    enum { kWindowLog = 27 };

private:
    enum { kBufSize = 128 * 1024 };

    Inflater(const Inflater&);
    Inflater& operator=(const Inflater&);

    void Refill() {
        if (ended_ || !Fill())
            throw Error(NGMAP_ERR_CORRUPT, "unexpected end of data");
    }

    // The next bytes into buf_; false when the stream ended without any.
    bool Fill() {
        while (!ended_) {
            pos_ = 0;
            len_ = zstd_ ? FillZstd() : FillZlib();
            if (len_ > 0)
                return true;
        }
        return false;
    }

    size_t FillZstd() {
        ZSTD_outBuffer out = {&buf_[0], static_cast<size_t>(kBufSize), 0};
        const size_t rc = ZSTD_decompressStream(zstd_, &out, &in_);
        if (ZSTD_isError(rc))
            throw Error(ZSTD_getErrorCode(rc) == ZSTD_error_memory_allocation ? NGMAP_ERR_NOMEM : NGMAP_ERR_CORRUPT,
                        "bad compressed data");
        if (rc == 0)
            ended_ = true; // one frame, its checksum verified
        else if (out.pos == 0 && in_.pos == in_.size)
            throw Error(NGMAP_ERR_CORRUPT, "truncated data");
        return out.pos;
    }

#ifdef NGMAP_NO_ZLIB
    size_t FillZlib() { throw Error(NGMAP_ERR_INTERNAL, "no zlib"); }
#else
    size_t FillZlib() {
        zs_.next_out = &buf_[0];
        zs_.avail_out = static_cast<uInt>(kBufSize);
        const int rc = inflate(&zs_, Z_NO_FLUSH);
        if (rc == Z_STREAM_END)
            ended_ = true;
        else if (rc == Z_MEM_ERROR)
            throw Error(NGMAP_ERR_NOMEM, "out of memory");
        else if (rc != Z_OK)
            throw Error(NGMAP_ERR_CORRUPT, "bad compressed data");
        const size_t got = static_cast<size_t>(kBufSize) - zs_.avail_out;
        if (got == 0 && !ended_ && zs_.avail_in == 0)
            throw Error(NGMAP_ERR_CORRUPT, "truncated data");
        return got;
    }

    z_stream zs_;
#endif
    ZSTD_DCtx* zstd_;
    ZSTD_inBuffer in_;
    std::vector<uint8_t> buf_;
    size_t pos_, len_;
    bool ended_, zlib_;
};

// Decoded JPEG atlas (RGB), owned through stb's allocator.
class Atlas {
public:
    Atlas() : px_(NULL), w_(0), h_(0) {}
    ~Atlas() { Reset(); }
    void Reset() {
        if (px_)
            stbi_image_free(px_);
        px_ = NULL;
        w_ = h_ = 0;
    }
    void Load(const std::vector<uint8_t>& jpg, uint64_t maxTiles) {
        Reset();
        if (jpg.empty())
            return; // no atlas; a lossy block will fail later
        if (jpg.size() > static_cast<size_t>(INT_MAX))
            throw Error(NGMAP_ERR_CORRUPT, "jpeg too large");
        const int n = static_cast<int>(jpg.size());
        int w = 0, h = 0, comp = 0;
        if (!stbi_info_from_memory(&jpg[0], n, &w, &h, &comp))
            throw Error(NGMAP_ERR_CORRUPT, "bad jpeg");
        if (w < 8 || h < 8 || (w & 7) || (h & 7))
            throw Error(NGMAP_ERR_CORRUPT, "bad atlas size");
        if (static_cast<uint64_t>(w / 8) * static_cast<uint64_t>(h / 8) > maxTiles)
            throw Error(NGMAP_ERR_CORRUPT, "atlas too large");
        int w2 = 0, h2 = 0, c2 = 0;
        px_ = stbi_load_from_memory(&jpg[0], n, &w2, &h2, &c2, 3);
        if (!px_ || w2 != w || h2 != h) {
            Reset();
            throw Error(NGMAP_ERR_CORRUPT, "jpeg decode failed");
        }
        w_ = w;
        h_ = h;
    }
    bool Empty() const { return px_ == NULL; }
    int Cols() const { return w_ / 8; }
    int Rows() const { return h_ / 8; }
    // Pixel (x, y) of the top-down decoded image.
    Rgb At(int x, int y) const {
        const unsigned char* p = px_ + (static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(x)) * 3;
        return MakeRgb(p[0], p[1], p[2]);
    }

private:
    Atlas(const Atlas&);
    Atlas& operator=(const Atlas&);
    unsigned char* px_;
    int w_, h_;
};

// ---------------------------------------------------------------------------
// Decoder

// One entry: d (at most 64) voxels of a column.
void ReadGeometryColumn(Inflater& in, int d, uint64_t& solid) {
    solid = 0;
    const unsigned f = in.U8();
    if ((f & 1u) == 0) {
        int z = 0;
        bool fill = false;
        while (z < d) {
            unsigned b = in.U8();
            if (b & 0x80u) {
                fill = true;
                b &= 0x7Fu;
            }
            const int end = static_cast<int>(b);
            if (end <= z || end > d)
                throw Error(NGMAP_ERR_CORRUPT, "bad run list");
            if (fill) {
                for (int i = z; i < end; i++)
                    solid |= 1ull << i;
            }
            z = end;
            fill = !fill;
        }
    } else {
        for (int z = 0; z < d; z += 16) {
            if (f & (2u << (z / 16)))
                solid |= static_cast<uint64_t>(in.U16()) << z;
        }
    }
}

Rgb ReadRgb(Inflater& in) {
    const int r = in.U8();
    const int g = in.U8();
    const int b = in.U8();
    return MakeRgb(r, g, b);
}

struct Decoder {
    Inflater in;
    Map& map;
    Atlas atlas;
    uint64_t tile;

    Decoder(const uint8_t* data, size_t size, Map& m) : in(data, size), map(m), tile(0) {}

    void Run() {
        if (in.U32() != kSignature)
            throw Error(NGMAP_ERR_CORRUPT, "bad signature");
        const unsigned w = in.U16();
        const unsigned h = in.U16();
        const unsigned d = in.U16();
        if (!w || !h || !d)
            throw Error(NGMAP_ERR_CORRUPT, "invalid dimensions");
        CheckDimensions(static_cast<int>(w), static_cast<int>(h), static_cast<int>(d));
        const unsigned q = in.U8();
        if (q < 1 || q > 100)
            throw Error(NGMAP_ERR_CORRUPT, "bad quality");

        map.Resize(static_cast<int>(w), static_cast<int>(h), static_cast<int>(d));

        ReadGeometry();
        const uint64_t cells = MarkColoured();
        map.AllocateColors();
        ReadAtlas(cells);
        ReadColours();
    }

    void ReadGeometry() {
        for (int y = 0; y < map.h; y++) {
            for (int i = 0; i < map.w; i++) {
                const int x = (y & 1) ? map.w - 1 - i : i;
                uint64_t* column = map.Solid(x, y);
                for (int k = 0; k < map.words; k++) {
                    uint64_t s;
                    ReadGeometryColumn(in, SliceDepth(map, k), s);
                    column[k] = s & map.DepthMask(k);
                }
            }
        }
    }

    // Marks every flagged solid voxel in cmask; returns the number of cells
    // that carry a colour block.
    uint64_t MarkColoured() {
        uint64_t cells = 0;
        Needs needs;
        ForEachCell(map, [&](int x0, int y0, int z0) {
            if (!ComputeNeeds(map, x0, y0, z0, needs))
                return;
            cells++;
            const int mx = map.w - x0 < 8 ? map.w - x0 : 8;
            const int my = map.h - y0 < 8 ? map.h - y0 : 8;
            for (int cx = 0; cx < mx; cx++) {
                for (int cy = 0; cy < my; cy++) {
                    // a cell never straddles two words: z0 is a multiple of 8
                    const int k = z0 >> 6;
                    map.Colored(x0 + cx, y0 + cy)[k] |=
                        (static_cast<uint64_t>(needs[cx][cy]) << (z0 & 63)) & map.Solid(x0 + cx, y0 + cy)[k];
                }
            }
        });
        return cells;
    }

    void ReadAtlas(uint64_t cells) {
        const uint32_t len = in.U32();
        if (static_cast<uint64_t>(len) > 65536ull + 1024ull * cells)
            throw Error(NGMAP_ERR_CORRUPT, "jpeg too large");
        std::vector<uint8_t> jpg;
        uint8_t chunk[4096];
        uint32_t left = len;
        while (left) {
            const size_t n = left < sizeof(chunk) ? static_cast<size_t>(left) : sizeof(chunk);
            in.Read(chunk, n);
            jpg.insert(jpg.end(), chunk, chunk + n);
            left -= static_cast<uint32_t>(n);
        }
        atlas.Load(jpg, 2 * cells + 64);
    }

    void ReadColours() {
        Needs needs;
        ForEachCell(map, [&](int x0, int y0, int z0) {
            if (ComputeNeeds(map, x0, y0, z0, needs))
                ReadCell(needs, x0, y0, z0);
        });
    }

    void ReadCell(const Needs& needs, int x0, int y0, int z0) {
        CellMaps cm;
        ComputeMaps(needs, cm);

        enum Model { kConst, kLine, kPlane, kVolume };
        Model model = kConst;
        int axis = 0;
        Rgb constant = MakeRgb(0, 0, 0);
        Rgb line[8];
        Rgb img[8][8];
        Rgb vol[8][8][8];
        std::memset(line, 0, sizeof(line));
        std::memset(img, 0, sizeof(img));

        const unsigned f = in.U8();
        const unsigned kind = f & 0x0Fu;
        const unsigned sub = f & 0xF0u;

        if (kind == 0) {
            constant = ReadRgb(in);
        } else if (kind <= 3) {
            model = kLine;
            axis = static_cast<int>(kind) - 1;
            if (sub == 0x00) {
                const Rgb c1 = ReadRgb(in);
                const Rgb c2 = ReadRgb(in);
                for (int i = 0; i < 8; i++)
                    line[i] = MakeRgb((7 * c1.r + i * (c2.r - c1.r)) / 7, (7 * c1.g + i * (c2.g - c1.g)) / 7,
                                      (7 * c1.b + i * (c2.b - c1.b)) / 7);
            } else if (sub == 0x20) {
                for (int i = 0; i < 8; i++) {
                    if ((cm.line[axis] >> i) & 1)
                        line[i] = ReadRgb(in);
                }
            } else {
                throw Error(NGMAP_ERR_CORRUPT, "bad linear block");
            }
        } else if (kind <= 6) {
            model = kPlane;
            axis = static_cast<int>(kind) - 4;
            if (sub == 0x00) {
                const Rgb c1 = ReadRgb(in);
                const Rgb c2 = ReadRgb(in);
                const Rgb c3 = ReadRgb(in);
                const Rgb c4 = ReadRgb(in);
                for (int u = 0; u < 8; u++) {
                    const Rgb a = MakeRgb(7 * c1.r + u * (c2.r - c1.r), 7 * c1.g + u * (c2.g - c1.g),
                                          7 * c1.b + u * (c2.b - c1.b));
                    const Rgb b = MakeRgb(7 * c3.r + u * (c4.r - c3.r), 7 * c3.g + u * (c4.g - c3.g),
                                          7 * c3.b + u * (c4.b - c3.b));
                    for (int v = 0; v < 8; v++)
                        img[u][v] = MakeRgb((7 * a.r + v * (b.r - a.r)) / 49, (7 * a.g + v * (b.g - a.g)) / 49,
                                            (7 * a.b + v * (b.b - a.b)) / 49);
                }
            } else if (sub == 0x10) {
                LoadTile(img);
            } else if (sub == 0x20) {
                for (int u = 0; u < 8; u++) {
                    for (int k = 0; k < 8; k++) {
                        const int v = (u & 1) ? 7 - k : k;
                        if ((cm.plane[axis][u] >> v) & 1)
                            img[u][v] = ReadRgb(in);
                    }
                }
            } else {
                throw Error(NGMAP_ERR_CORRUPT, "bad planar block");
            }
        } else if (kind == 7) {
            if (sub != 0x10)
                throw Error(NGMAP_ERR_CORRUPT, "bad volumetric block");
            model = kVolume;
            std::memset(vol, 0, sizeof(vol));
            for (int x = 0; x < 8; x++) {
                for (int k = 0; k < 8; k++) {
                    const int y = (x & 1) ? 7 - k : k;
                    const unsigned nd = needs[x][y];
                    if (!nd)
                        continue;
                    for (int j = 0; j < 8; j++) {
                        const int z = (k & 1) ? 7 - j : j;
                        if ((nd >> z) & 1)
                            vol[x][y][z] = ReadRgb(in);
                    }
                }
            }
        } else {
            throw Error(NGMAP_ERR_CORRUPT, "unsupported block format");
        }

        const int mx = map.w - x0 < 8 ? map.w - x0 : 8;
        const int my = map.h - y0 < 8 ? map.h - y0 : 8;
        for (int x = 0; x < mx; x++) {
            for (int y = 0; y < my; y++) {
                const unsigned nd = needs[x][y];
                if (!nd)
                    continue;
                for (int z = 0; z < 8; z++) {
                    if (!((nd >> z) & 1))
                        continue;
                    Rgb c = constant;
                    if (model == kLine) {
                        c = line[AxisCoord(axis, x, y, z)];
                    } else if (model == kPlane) {
                        int u, v;
                        PlaneCoord(axis, x, y, z, u, v);
                        c = img[u][v];
                    } else if (model == kVolume) {
                        c = vol[x][y][z];
                    }
                    map.SetColor(x0 + x, y0 + y, z0 + z, PackRgb(c));
                }
            }
        }
    }

    void LoadTile(Rgb (&img)[8][8]) {
        if (atlas.Empty())
            throw Error(NGMAP_ERR_CORRUPT, "no atlas");
        const uint64_t cols = static_cast<uint64_t>(atlas.Cols());
        const uint64_t rows = static_cast<uint64_t>(atlas.Rows());
        const uint64_t tc = tile % cols;
        const uint64_t tr = tile / cols;
        if (tr >= rows)
            throw Error(NGMAP_ERR_CORRUPT, "atlas exhausted");
        tile++;
        const int px = static_cast<int>(tc) * 8;
        const int py = (static_cast<int>(rows) - 1 - static_cast<int>(tr)) * 8;
        for (int u = 0; u < 8; u++)
            for (int v = 0; v < 8; v++)
                img[u][v] = atlas.At(px + u, py + 7 - v);
    }
};

#ifndef NGMAP_NO_ENCODER
// ---------------------------------------------------------------------------
// Encoder

class Payload {
public:
    std::vector<uint8_t> bytes;
    void U8(unsigned v) { bytes.push_back(static_cast<uint8_t>(v)); }
    void U16(unsigned v) {
        U8(v & 0xFFu);
        U8((v >> 8) & 0xFFu);
    }
    void U32(uint32_t v) {
        for (int i = 0; i < 4; i++)
            U8((v >> (8 * i)) & 0xFFu);
    }
    void Rgb3(const Rgb& c) {
        U8(static_cast<unsigned>(c.r));
        U8(static_cast<unsigned>(c.g));
        U8(static_cast<unsigned>(c.b));
    }
};

void WriteGeometryColumn(Payload& out, uint64_t solid, int d) {
    // run-list form
    std::vector<uint8_t> runs;
    for (int z = 1; z < d; z++) {
        if (((solid >> z) & 1) != ((solid >> (z - 1)) & 1))
            runs.push_back(static_cast<uint8_t>(z));
    }
    runs.push_back(static_cast<uint8_t>(d));
    if (solid & 1)
        runs[0] = static_cast<uint8_t>(runs[0] | 0x80u);

    // 16-voxel slice form
    unsigned flags = 0;
    unsigned words[4];
    size_t nwords = 0;
    for (int k = 0; k * 16 < d; k++) {
        const unsigned w = static_cast<unsigned>((solid >> (16 * k)) & 0xFFFFu);
        if (w) {
            flags |= 2u << k;
            words[nwords++] = w;
        }
    }
    if (nwords > 0 && nwords * 2 < runs.size()) {
        out.U8(1u | flags);
        for (size_t i = 0; i < nwords; i++)
            out.U16(words[i]);
    } else {
        out.U8(0);
        out.bytes.insert(out.bytes.end(), runs.begin(), runs.end());
    }
}

struct Voxel {
    int x, y, z;
    Rgb c;
};

struct Spread {
    int lo[3], hi[3];
    bool used;
    Spread() : used(false) {
        for (int i = 0; i < 3; i++) {
            lo[i] = 255;
            hi[i] = 0;
        }
    }
    void Add(const Rgb& c) {
        const int v[3] = {c.r, c.g, c.b};
        for (int i = 0; i < 3; i++) {
            if (v[i] < lo[i])
                lo[i] = v[i];
            if (v[i] > hi[i])
                hi[i] = v[i];
        }
        used = true;
    }
    int Diversity() const {
        if (!used)
            return 0;
        return Sqr(hi[0] - lo[0]) + Sqr(hi[1] - lo[1]) + Sqr(hi[2] - lo[2]);
    }
};

inline int Clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

Rgb MeanOf(const int sum[3], int count) {
    if (count <= 0)
        return MakeRgb(0, 0, 0);
    return MakeRgb(sum[0] / count, sum[1] / count, sum[2] / count);
}

class JpegSink : public jpge::output_stream {
public:
    explicit JpegSink(std::vector<uint8_t>& v) : v_(v) {}
    virtual bool put_buf(const void* p, int len) {
        if (len < 0)
            return false;
        const uint8_t* b = static_cast<const uint8_t*>(p);
        v_.insert(v_.end(), b, b + len);
        return true;
    }

private:
    std::vector<uint8_t>& v_;
};

// The payload as a stream of the given version.
void Pack(const std::vector<uint8_t>& payload, int version, std::vector<uint8_t>& stream) {
#ifndef NGMAP_NO_ZLIB
    if (version == NGMAP_VERSION_ZLIB) {
        uLongf cap = compressBound(static_cast<uLong>(payload.size()));
        stream.resize(static_cast<size_t>(cap));
        if (compress2(&stream[0], &cap, &payload[0], static_cast<uLong>(payload.size()), 9) != Z_OK)
            throw Error(NGMAP_ERR_INTERNAL, "compress failed");
        stream.resize(static_cast<size_t>(cap));
        return;
    }
#endif
    if (version != NGMAP_VERSION_ZSTD)
        throw Error(NGMAP_ERR_ARGS, "no zlib");
    struct Context {
        ZSTD_CCtx* c;
        Context() : c(ZSTD_createCCtx()) {}
        ~Context() { ZSTD_freeCCtx(c); }
    } ctx;
    if (!ctx.c)
        throw std::bad_alloc();
    // up to a 1024 x 1024 map: as small as it gets, at up to half a second a MiB.
    // Beyond, a map's repeats matter more and the time would be minutes: a
    // lighter search over the whole payload
    const bool huge = payload.size() > (16u << 20);
    ZSTD_CCtx_setParameter(ctx.c, ZSTD_c_compressionLevel, huge ? 12 : 19);
    ZSTD_CCtx_setParameter(ctx.c, ZSTD_c_checksumFlag, 1);
    if (huge) {
        ZSTD_CCtx_setParameter(ctx.c, ZSTD_c_windowLog, Inflater::kWindowLog);
        ZSTD_CCtx_setParameter(ctx.c, ZSTD_c_enableLongDistanceMatching, 1);
    }
    stream.resize(ZSTD_compressBound(payload.size()));
    const size_t n = ZSTD_compress2(ctx.c, &stream[0], stream.size(), &payload[0], payload.size());
    if (ZSTD_isError(n))
        throw Error(ZSTD_getErrorCode(n) == ZSTD_error_memory_allocation ? NGMAP_ERR_NOMEM : NGMAP_ERR_INTERNAL,
                    "compress failed");
    stream.resize(n);
}

// The most a payload of this size can hold: every geometry entry at its
// longest, a raw block and its share of the JPEG in every cell.
uint64_t PayloadLimit(int w, int h, int d) {
    const uint64_t columns = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    const uint64_t cells = static_cast<uint64_t>((w + 7) / 8) * static_cast<uint64_t>((h + 7) / 8) *
                           static_cast<uint64_t>((d + 7) / 8);
    return 65536 + 1024 + columns * NGMAP_COLUMN_WORDS(static_cast<uint64_t>(d)) * 65 + cells * (1 + 512 * 3 + 1024);
}

struct Encoder {
    const Map& map;
    int quality;
    int limit; // L: error budget derived from the quality
    Payload blocks;
    std::vector<uint8_t> tiles; // 8x8 RGB tiles, 192 bytes each, index (v*8+u)*3

    Encoder(const Map& m, int q) : map(m), quality(q) {
        const int t = 34 - q / 3;
        limit = t * t;
    }

    void Run(std::vector<uint8_t>& stream) {
        Payload p;
        p.U32(kSignature);
        p.U16(static_cast<unsigned>(map.w));
        p.U16(static_cast<unsigned>(map.h));
        p.U16(static_cast<unsigned>(map.d));
        p.U8(static_cast<unsigned>(quality));
        for (int y = 0; y < map.h; y++) {
            for (int i = 0; i < map.w; i++) {
                const int x = (y & 1) ? map.w - 1 - i : i;
                const uint64_t* column = map.Solid(x, y);
                for (int k = 0; k < map.words; k++)
                    WriteGeometryColumn(p, column[k], SliceDepth(map, k));
            }
        }

        Needs needs;
        ForEachCell(map, [&](int x0, int y0, int z0) {
            if (ComputeNeeds(map, x0, y0, z0, needs))
                EncodeCell(needs, x0, y0, z0);
        });

        std::vector<uint8_t> jpg;
        EncodeAtlas(jpg);
        p.U32(static_cast<uint32_t>(jpg.size()));
        p.bytes.insert(p.bytes.end(), jpg.begin(), jpg.end());
        p.bytes.insert(p.bytes.end(), blocks.bytes.begin(), blocks.bytes.end());

        Pack(p.bytes, NGMAP_VERSION_ZSTD, stream);
    }

    void EncodeAtlas(std::vector<uint8_t>& jpg) {
        size_t n = tiles.size() / 192;
        if (n == 0)
            n = 1;
        size_t cols = 1;
        while (cols * cols < n)
            cols++;
        const size_t rows = (n + cols - 1) / cols;
        const size_t W = cols * 8, H = rows * 8;
        std::vector<uint8_t> rgb(W * H * 3, 0);
        for (size_t t = 0; t < tiles.size() / 192; t++) {
            const size_t c = t % cols, r = t / cols;
            for (size_t v = 0; v < 8; v++) {
                const size_t line = H - 1 - (8 * r + v);
                for (size_t u = 0; u < 8; u++) {
                    const uint8_t* src = &tiles[t * 192 + (v * 8 + u) * 3];
                    uint8_t* dst = &rgb[(line * W + 8 * c + u) * 3];
                    dst[0] = src[0];
                    dst[1] = src[1];
                    dst[2] = src[2];
                }
            }
        }
        JpegSink sink(jpg);
        jpge::params prm;
        prm.m_quality = quality;
        jpge::jpeg_encoder enc;
        if (!enc.init(&sink, static_cast<int>(W), static_cast<int>(H), 3, prm))
            throw Error(NGMAP_ERR_INTERNAL, "jpeg init failed");
        for (unsigned pass = 0; pass < enc.get_total_passes(); pass++) {
            for (size_t row = 0; row < H; row++) {
                if (!enc.process_scanline(&rgb[row * W * 3]))
                    throw Error(NGMAP_ERR_INTERNAL, "jpeg encode failed");
            }
            if (!enc.process_scanline(NULL))
                throw Error(NGMAP_ERR_INTERNAL, "jpeg finish failed");
        }
        enc.deinit();
    }

    // Worst per-group diversity when voxels are grouped by `key`.
    template <class K>
    static int WorstGroup(const std::vector<Voxel>& vox, K key) {
        Spread groups[64];
        for (size_t i = 0; i < vox.size(); i++)
            groups[key(vox[i])].Add(vox[i].c);
        int worst = 0;
        for (int g = 0; g < 64; g++) {
            const int dv = groups[g].Diversity();
            if (dv > worst)
                worst = dv;
        }
        return worst;
    }

    void EncodeCell(const Needs& needs, int x0, int y0, int z0) {
        std::vector<Voxel> vox;
        vox.reserve(64);
        for (int x = 0; x < 8; x++) {
            for (int y = 0; y < 8; y++) {
                for (int z = 0; z < 8; z++) {
                    if (!((needs[x][y] >> z) & 1))
                        continue;
                    Voxel v;
                    v.x = x;
                    v.y = y;
                    v.z = z;
                    v.c = UnpackRgb(map.GetColor(x0 + x, y0 + y, z0 + z));
                    vox.push_back(v);
                }
            }
        }

        // 1. constant colour
        Spread all;
        int sum[3] = {0, 0, 0};
        for (size_t i = 0; i < vox.size(); i++) {
            all.Add(vox[i].c);
            sum[0] += vox[i].c.r;
            sum[1] += vox[i].c.g;
            sum[2] += vox[i].c.b;
        }
        if (all.Diversity() * 6 <= limit) {
            blocks.U8(0x00);
            blocks.Rgb3(MeanOf(sum, static_cast<int>(vox.size())));
            return;
        }

        CellMaps cm;
        ComputeMaps(needs, cm);

        // 2. one-dimensional models
        int bestAxis = 0, best1 = 0;
        for (int a = 0; a < 3; a++) {
            const int dv = WorstGroup(vox, [a](const Voxel& v) { return AxisCoord(a, v.x, v.y, v.z); });
            if (a == 0 || dv < best1) {
                best1 = dv;
                bestAxis = a;
            }
        }
        if (best1 * 5 <= limit) {
            EncodeLine(vox, bestAxis);
            return;
        }

        // 3. planar / volumetric
        int bestPlane = 0, best2 = 0;
        for (int a = 0; a < 3; a++) {
            const int dv = WorstGroup(vox, [a](const Voxel& v) {
                int u, w;
                PlaneCoord(a, v.x, v.y, v.z, u, w);
                return u * 8 + w;
            });
            if (a == 0 || dv < best2) {
                best2 = dv;
                bestPlane = a;
            }
        }
        if (best2 > limit) {
            EncodeVolume(vox);
            return;
        }
        EncodePlane(vox, bestPlane, cm);
    }

    void EncodeLine(const std::vector<Voxel>& vox, int axis) {
        int sums[8][3];
        int cnt[8];
        std::memset(sums, 0, sizeof(sums));
        std::memset(cnt, 0, sizeof(cnt));
        for (size_t i = 0; i < vox.size(); i++) {
            const int k = AxisCoord(axis, vox[i].x, vox[i].y, vox[i].z);
            sums[k][0] += vox[i].c.r;
            sums[k][1] += vox[i].c.g;
            sums[k][2] += vox[i].c.b;
            cnt[k]++;
        }
        Rgb e[8];
        int used = 0;
        int tot[3] = {0, 0, 0};
        for (int i = 0; i < 8; i++) {
            e[i] = MeanOf(sums[i], cnt[i]);
            if (cnt[i]) {
                used++;
                tot[0] += e[i].r;
                tot[1] += e[i].g;
                tot[2] += e[i].b;
            }
        }
        const Rgb avg = MeanOf(tot, used);
        int coef[3] = {0, 0, 0};
        int num[3] = {0, 0, 0};
        int den = 0;
        for (int i = 0; i < 8; i++) {
            if (!cnt[i])
                continue;
            const int w = 2 * i - 7;
            num[0] += w * (e[i].r - avg.r);
            num[1] += w * (e[i].g - avg.g);
            num[2] += w * (e[i].b - avg.b);
            den += w * w;
        }
        if (den != 0) {
            for (int c = 0; c < 3; c++)
                coef[c] = (7 * num[c]) / den;
        }
        const Rgb c1 = MakeRgb(Clamp255(avg.r - coef[0]), Clamp255(avg.g - coef[1]), Clamp255(avg.b - coef[2]));
        const Rgb c2 = MakeRgb(Clamp255(avg.r + coef[0]), Clamp255(avg.g + coef[1]), Clamp255(avg.b + coef[2]));
        int worst = 0;
        for (int i = 0; i < 8; i++) {
            if (!cnt[i])
                continue;
            const int pr = (7 * c1.r + i * (c2.r - c1.r)) / 7;
            const int pg = (7 * c1.g + i * (c2.g - c1.g)) / 7;
            const int pb = (7 * c1.b + i * (c2.b - c1.b)) / 7;
            const int err = Sqr(pr - e[i].r) + Sqr(pg - e[i].g) + Sqr(pb - e[i].b);
            if (err > worst)
                worst = err;
        }
        const unsigned model = static_cast<unsigned>(axis) + 1;
        if (worst < limit) {
            blocks.U8(model);
            blocks.Rgb3(c1);
            blocks.Rgb3(c2);
        } else {
            blocks.U8(model | 0x20u);
            for (int i = 0; i < 8; i++)
                if (cnt[i])
                    blocks.Rgb3(e[i]);
        }
    }

    void EncodeVolume(const std::vector<Voxel>& vox) {
        Rgb col[8][8][8];
        bool has[8][8][8];
        std::memset(has, 0, sizeof(has));
        std::memset(col, 0, sizeof(col));
        for (size_t i = 0; i < vox.size(); i++) {
            col[vox[i].x][vox[i].y][vox[i].z] = vox[i].c;
            has[vox[i].x][vox[i].y][vox[i].z] = true;
        }
        blocks.U8(0x17);
        for (int x = 0; x < 8; x++) {
            for (int k = 0; k < 8; k++) {
                const int y = (x & 1) ? 7 - k : k;
                for (int j = 0; j < 8; j++) {
                    const int z = (k & 1) ? 7 - j : j;
                    if (has[x][y][z])
                        blocks.Rgb3(col[x][y][z]);
                }
            }
        }
    }

    void EncodePlane(const std::vector<Voxel>& vox, int axis, const CellMaps& cm) {
        int sums[8][8][3];
        int cnt[8][8];
        std::memset(sums, 0, sizeof(sums));
        std::memset(cnt, 0, sizeof(cnt));
        for (size_t i = 0; i < vox.size(); i++) {
            int u, v;
            PlaneCoord(axis, vox[i].x, vox[i].y, vox[i].z, u, v);
            sums[u][v][0] += vox[i].c.r;
            sums[u][v][1] += vox[i].c.g;
            sums[u][v][2] += vox[i].c.b;
            cnt[u][v]++;
        }
        Rgb img[8][8];
        int flagged = 0;
        std::vector<uint32_t> distinct;
        for (int u = 0; u < 8; u++) {
            for (int v = 0; v < 8; v++) {
                img[u][v] = MeanOf(sums[u][v], cnt[u][v]);
                if (!cnt[u][v])
                    continue;
                flagged++;
                const uint32_t p = PackRgb(img[u][v]);
                bool seen = false;
                for (size_t i = 0; i < distinct.size(); i++)
                    if (distinct[i] == p)
                        seen = true;
                if (!seen && distinct.size() < 16)
                    distinct.push_back(p);
            }
        }
        const unsigned model = static_cast<unsigned>(axis) + 4;
        if (quality < 100 && flagged > 5 && distinct.size() >= 14) {
            blocks.U8(model | 0x10u);
            const size_t base = tiles.size();
            tiles.resize(base + 192);
            for (int u = 0; u < 8; u++) {
                for (int v = 0; v < 8; v++) {
                    Rgb c = img[u][v];
                    if (!cnt[u][v]) {
                        int bestDist = 1000;
                        for (int a = 0; a < 8; a++) {
                            for (int b = 0; b < 8; b++) {
                                if (!cnt[a][b])
                                    continue;
                                const int dist = (a > u ? a - u : u - a) + (b > v ? b - v : v - b);
                                if (dist < bestDist) {
                                    bestDist = dist;
                                    c = img[a][b];
                                }
                            }
                        }
                    }
                    uint8_t* dst = &tiles[base + static_cast<size_t>(v * 8 + u) * 3];
                    dst[0] = static_cast<uint8_t>(c.r);
                    dst[1] = static_cast<uint8_t>(c.g);
                    dst[2] = static_cast<uint8_t>(c.b);
                }
            }
            return;
        }
        blocks.U8(model | 0x20u);
        for (int u = 0; u < 8; u++) {
            for (int k = 0; k < 8; k++) {
                const int v = (u & 1) ? 7 - k : k;
                if ((cm.plane[axis][u] >> v) & 1)
                    blocks.Rgb3(img[u][v]);
            }
        }
    }
};

#endif // NGMAP_NO_ENCODER

// ---------------------------------------------------------------------------
// C boundary helpers

uint8_t* ToMalloc(const uint8_t* src, size_t n) {
    uint8_t* p = static_cast<uint8_t*>(std::malloc(n ? n : 1));
    if (!p)
        throw std::bad_alloc();
    if (n)
        std::memcpy(p, src, n);
    return p;
}

int Fail(int code) { return code; }

void DecodeStream(const uint8_t* data, size_t size, Map& m) {
    Decoder dec(data, size, m);
    dec.Run();
}

} // namespace
} // namespace ngmap

extern "C" {

#ifndef NGMAP_NO_ENCODER
int ngmap_encode(const uint8_t* vxl, size_t vxl_size, int width, int height, int depth, int quality, uint8_t** out,
                 size_t* out_size) {
    if (!vxl || !out || !out_size || quality < 1 || quality > 100)
        return NGMAP_ERR_ARGS;
    *out = NULL;
    *out_size = 0;
    try {
        ngmap::Map map;
        ngmap::ParseVxl(vxl, vxl_size, width, height, depth, map);
        std::vector<uint8_t> stream;
        ngmap::Encoder enc(map, quality);
        enc.Run(stream);
        *out = ngmap::ToMalloc(stream.empty() ? NULL : &stream[0], stream.size());
        *out_size = stream.size();
        return NGMAP_OK;
    } catch (const ngmap::Error& e) {
        return ngmap::Fail(e.code);
    } catch (const std::bad_alloc&) {
        return NGMAP_ERR_NOMEM;
    } catch (...) {
        return NGMAP_ERR_INTERNAL;
    }
}

#endif

int ngmap_decode(const uint8_t* data, size_t size, uint8_t** vxl_out, size_t* vxl_size, int* width, int* height,
                 int* depth) {
    if (!data || !vxl_out || !vxl_size || !width || !height || !depth)
        return NGMAP_ERR_ARGS;
    *vxl_out = NULL;
    *vxl_size = 0;
    try {
        ngmap::Map map;
        ngmap::DecodeStream(data, size, map);
        std::vector<uint8_t> vxl = ngmap::WriteVxl(map);
        *vxl_out = ngmap::ToMalloc(vxl.empty() ? NULL : &vxl[0], vxl.size());
        *vxl_size = vxl.size();
        *width = map.w;
        *height = map.h;
        *depth = map.d;
        return NGMAP_OK;
    } catch (const ngmap::Error& e) {
        return ngmap::Fail(e.code);
    } catch (const std::bad_alloc&) {
        return NGMAP_ERR_NOMEM;
    } catch (...) {
        return NGMAP_ERR_INTERNAL;
    }
}

int ngmap_decode_columns(const uint8_t* data, size_t size, ngmap_size_fn on_size, ngmap_column_fn on_column,
                         void* user) {
    if (!data || !on_size || !on_column)
        return NGMAP_ERR_ARGS;
    try {
        ngmap::Map map;
        ngmap::DecodeStream(data, size, map);
        if (on_size(user, map.w, map.h, map.d) != 0)
            return NGMAP_ERR_ARGS;
        for (int y = 0; y < map.h; y++) {
            for (int x = 0; x < map.w; x++) {
                uint64_t colored[ngmap::kMaxWords];
                ngmap::VxlColored(map, x, y, colored);
                uint32_t colors[NGMAP_MAX_DEPTH];
                size_t n = 0;
                for (int z = 0; z < map.d; z++) {
                    if (!ngmap::TestBit(colored, z))
                        continue;
                    const uint32_t v = map.GetColor(x, y, z);
                    colors[n++] = 0x7F000000u | ((v & 0xFFu) << 16) | (v & 0xFF00u) | ((v >> 16) & 0xFFu);
                }
                on_column(user, x, y, map.Solid(x, y), colored, colors);
            }
        }
        return NGMAP_OK;
    } catch (const ngmap::Error& e) {
        return ngmap::Fail(e.code);
    } catch (const std::bad_alloc&) {
        return NGMAP_ERR_NOMEM;
    } catch (...) {
        return NGMAP_ERR_INTERNAL;
    }
}

int ngmap_version(const uint8_t* data, size_t size) { return data ? ngmap::VersionOf(data, size) : 0; }

#ifndef NGMAP_NO_ENCODER
int ngmap_repack(const uint8_t* data, size_t size, int version, uint8_t** out, size_t* out_size) {
    if (!data || !out || !out_size || (version != NGMAP_VERSION_ZLIB && version != NGMAP_VERSION_ZSTD))
        return NGMAP_ERR_ARGS;
    *out = NULL;
    *out_size = 0;
    try {
        std::vector<uint8_t> payload(10), stream;
        {
            ngmap::Inflater in(data, size);
            in.Read(&payload[0], payload.size());
            const uint32_t signature = payload[0] | payload[1] << 8 | payload[2] << 16 |
                                       static_cast<uint32_t>(payload[3]) << 24;
            const int w = payload[4] | payload[5] << 8, h = payload[6] | payload[7] << 8,
                      d = payload[8] | payload[9] << 8;
            if (signature != ngmap::kSignature || !w || !h || !d)
                throw ngmap::Error(NGMAP_ERR_CORRUPT, "bad header");
            ngmap::CheckDimensions(w, h, d);
            in.ReadRest(payload, ngmap::PayloadLimit(w, h, d));
        }
        ngmap::Pack(payload, version, stream);
        *out = ngmap::ToMalloc(&stream[0], stream.size());
        *out_size = stream.size();
        return NGMAP_OK;
    } catch (const ngmap::Error& e) {
        return ngmap::Fail(e.code);
    } catch (const std::bad_alloc&) {
        return NGMAP_ERR_NOMEM;
    } catch (...) {
        return NGMAP_ERR_INTERNAL;
    }
}

#endif

const char* ngmap_strerror(int err) {
    switch (err) {
    case NGMAP_OK:
        return "ok";
    case NGMAP_ERR_ARGS:
        return "invalid argument";
    case NGMAP_ERR_VXL:
        return "malformed vxl";
    case NGMAP_ERR_CORRUPT:
        return "malformed ngmap stream";
    case NGMAP_ERR_TOO_LARGE:
        return "map too large";
    case NGMAP_ERR_NOMEM:
        return "out of memory";
    case NGMAP_ERR_INTERNAL:
        return "internal error";
    default:
        return "unknown error";
    }
}

} // extern "C"
