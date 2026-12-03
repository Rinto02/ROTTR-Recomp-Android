// F7: BC1-BC7 block-compression decode fallback.
//
// BC6H is HDR; this RGBA8 fallback clamps decoded linear RGB to [0, 1]. A
// future floating-point upload path is required to preserve HDR range.
#include "rottr/bc_decode.h"

#include <cmath>
#include <cstdint>
#include <cstring>

#define BCDECDEF inline
#define BCDEC_IMPLEMENTATION
#include "bcdec.h"
#undef BCDEC_IMPLEMENTATION
#undef BCDECDEF

namespace rottr {
namespace {

inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

// Bytes per 4x4 block for the formats rottr_bc_decode handles; 0 if unknown.
uint32_t blockBytes(uint32_t format) {
    switch (format) {
        case 71: case 72:  // BC1
        case 80: case 81:  // BC4
            return 8;
        case 74: case 75:  // BC2
        case 77: case 78:  // BC3
        case 83: case 84:  // BC5
        case 95: case 96:  // BC6H
        case 98: case 99:  // BC7
            return 16;
        default:
            return 0;
    }
}

inline uint8_t floatToUnorm8(float value) {
    if (!std::isfinite(value) || value <= 0.0f) return 0;
    if (value >= 1.0f) return 255;
    return static_cast<uint8_t>(value * 255.0f + 0.5f);
}

// Decode one BC1/BC2/BC3 8-byte color block into 16 RGBA pixels.
void decodeColorBlock(const uint8_t* b, uint8_t* out /*16*4*/) {
    uint16_t c0 = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
    uint16_t c1 = (uint16_t)b[2] | ((uint16_t)b[3] << 8);
    uint32_t bits = (uint32_t)b[4] | ((uint32_t)b[5] << 8) |
                    ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    int r0 = (c0 >> 11) & 0x1f, g0 = (c0 >> 5) & 0x3f, b0 = c0 & 0x1f;
    int r1 = (c1 >> 11) & 0x1f, g1 = (c1 >> 5) & 0x3f, b1 = c1 & 0x1f;
    int R0 = (r0 << 3) | (r0 >> 2), G0 = (g0 << 2) | (g0 >> 4),
        B0 = (b0 << 3) | (b0 >> 2);
    int R1 = (r1 << 3) | (r1 >> 2), G1 = (g1 << 2) | (g1 >> 4),
        B1 = (b1 << 3) | (b1 >> 2);
    int R2, G2, B2, R3, G3, B3;
    uint8_t A2 = 255, A3 = 255;
    if (c0 > c1) {
        R2 = (2 * R0 + R1) / 3; G2 = (2 * G0 + G1) / 3; B2 = (2 * B0 + B1) / 3;
        R3 = (R0 + 2 * R1) / 3; G3 = (G0 + 2 * G1) / 3; B3 = (B0 + 2 * B1) / 3;
    } else {
        R2 = (R0 + R1) / 2; G2 = (G0 + G1) / 2; B2 = (B0 + B1) / 2;
        R3 = 0; G3 = 0; B3 = 0;
        A3 = 0;  // punch-through alpha for BC1
    }
    const int R[4] = {R0, R1, R2, R3};
    const int G[4] = {G0, G1, G2, G3};
    const int B[4] = {B0, B1, B2, B3};
    const uint8_t A[4] = {255, 255, A2, A3};
    for (int i = 0; i < 16; ++i) {
        int idx = (bits >> (2 * i)) & 3;
        out[i * 4 + 0] = clamp8(R[idx]);
        out[i * 4 + 1] = clamp8(G[idx]);
        out[i * 4 + 2] = clamp8(B[idx]);
        out[i * 4 + 3] = A[idx];
    }
}

void decodeAlphaBlock(const uint8_t* b, uint8_t* out /*16*/) {
    int a0 = b[0], a1 = b[1];
    int a[8];
    a[0] = a0; a[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i <= 6; ++i)
            a[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    } else {
        for (int i = 1; i <= 4; ++i)
            a[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        a[6] = 0; a[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= (uint64_t)b[2 + i] << (8 * i);
    for (int i = 0; i < 16; ++i) out[i] = (uint8_t)a[(bits >> (3 * i)) & 7];
}

}  // namespace

bool rottr_bc_decode(uint32_t format, const void* blocks, uint32_t width,
                     uint32_t height, void* rgba) {
    if (blocks == nullptr || rgba == nullptr || width == 0 || height == 0)
        return false;
    const uint8_t* src = static_cast<const uint8_t*>(blocks);
    uint8_t* dst = static_cast<uint8_t*>(rgba);
    const uint32_t bw = (width + 3) / 4;
    const uint32_t bh = (height + 3) / 4;

    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t block[16 * 4];
            uint8_t alpha[16];
            bool hasAlpha = false;
            switch (format) {
                case 71: case 72:  // BC1_UNORM / BC1_UNORM_SRGB
                    decodeColorBlock(src, block);
                    src += 8;
                    break;
                case 74: case 75:  // BC2
                    decodeAlphaBlock(src, alpha);
                    decodeColorBlock(src + 8, block);
                    src += 16;
                    hasAlpha = true;
                    break;
                case 77: case 78:  // BC3
                    decodeAlphaBlock(src, alpha);
                    decodeColorBlock(src + 8, block);
                    src += 16;
                    hasAlpha = true;
                    break;
                case 80: case 81:  // BC4
                    decodeAlphaBlock(src, alpha);
                    for (int i = 0; i < 16; ++i) {
                        block[i * 4 + 0] = alpha[i];
                        block[i * 4 + 1] = alpha[i];
                        block[i * 4 + 2] = alpha[i];
                        block[i * 4 + 3] = 255;
                    }
                    src += 8;
                    break;
                case 83: case 84:  // BC5
                    decodeAlphaBlock(src, alpha);
                    decodeAlphaBlock(src + 8, block);
                    for (int i = 0; i < 16; ++i) {
                        uint8_t r = alpha[i];
                        uint8_t g = block[i * 4 + 0];
                        block[i * 4 + 0] = r;
                        block[i * 4 + 1] = g;
                        block[i * 4 + 2] = 0;
                        block[i * 4 + 3] = 255;
                    }
                    src += 16;
                    break;
                case 95: case 96: {  // BC6H UF16 / SF16
                    float decoded[16 * 3];
                    bcdec_bc6h_float(src, decoded, 4 * 3, format == 96);
                    for (int i = 0; i < 16; ++i) {
                        block[i * 4 + 0] = floatToUnorm8(decoded[i * 3 + 0]);
                        block[i * 4 + 1] = floatToUnorm8(decoded[i * 3 + 1]);
                        block[i * 4 + 2] = floatToUnorm8(decoded[i * 3 + 2]);
                        block[i * 4 + 3] = 255;
                    }
                    src += 16;
                    break;
                }
                case 98: case 99:  // BC7 UNORM / UNORM_SRGB
                    bcdec_bc7(src, block, 4 * 4);
                    src += 16;
                    break;
                default:
                    return false;
            }
            if (hasAlpha) {
                for (int i = 0; i < 16; ++i) block[i * 4 + 3] = alpha[i];
            }
            for (uint32_t py = 0; py < 4; ++py) {
                for (uint32_t px = 0; px < 4; ++px) {
                    uint32_t x = bx * 4 + px;
                    uint32_t y = by * 4 + py;
                    if (x >= width || y >= height) continue;
                    int si = (py * 4 + px) * 4;
                    uint8_t* d = dst + ((uint32_t)y * width + x) * 4;
                    d[0] = block[si + 0];
                    d[1] = block[si + 1];
                    d[2] = block[si + 2];
                    d[3] = block[si + 3];
                }
            }
        }
    }
    return true;
}

bool rottr_bc_decode_rgba8(uint32_t format, const void* blocks, uint32_t width,
                           uint32_t height, uint32_t row_pitch,
                           std::vector<uint8_t>& rgba) {
    const uint32_t bytes = blockBytes(format);
    if (bytes == 0 || blocks == nullptr || width == 0 || height == 0) return false;

    const uint32_t blocksX = (width + 3) / 4;
    const uint32_t blocksY = (height + 3) / 4;
    const uint64_t tightRow = static_cast<uint64_t>(blocksX) * bytes;
    if (tightRow > UINT32_MAX) return false;
    const uint32_t sourceRow =
            row_pitch == 0 ? static_cast<uint32_t>(tightRow) : row_pitch;
    if (sourceRow < tightRow) return false;
    if (blocksX != 0 && blocksY > UINT32_MAX / blocksX) return false;

    rgba.assign(static_cast<size_t>(width) * height * 4, 0);
    const uint8_t* src = static_cast<const uint8_t*>(blocks);
    uint8_t tile[16 * 4];
    for (uint32_t by = 0; by < blocksY; ++by) {
        for (uint32_t bx = 0; bx < blocksX; ++bx) {
            const uint8_t* block = src + static_cast<size_t>(by) * sourceRow +
                                   static_cast<size_t>(bx) * bytes;
            if (!rottr_bc_decode(format, block, 4, 4, tile)) return false;
            for (uint32_t py = 0; py < 4; ++py) {
                const uint32_t y = by * 4 + py;
                if (y >= height) break;
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t x = bx * 4 + px;
                    if (x >= width) break;
                    std::memcpy(&rgba[(static_cast<size_t>(y) * width + x) * 4],
                                &tile[(py * 4 + px) * 4], 4);
                }
            }
        }
    }
    return true;
}

}  // namespace rottr