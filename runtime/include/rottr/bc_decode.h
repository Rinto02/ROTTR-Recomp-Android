// F7: BC1-BC7 block-compression decode fallback (see bc_decode.cpp).
#pragma once

#include <cstdint>

namespace rottr {

// Decodes BC1/BC2/BC3/BC4/BC5/BC7 blocks to RGBA8. BC6H UF16/SF16 is also
// decoded, but its HDR RGB values are clamped to [0, 1] by this RGBA8 API.
// `format` is a DXGI_FORMAT value: 71/72 BC1, 74/75 BC2, 77/78 BC3,
// 80/81 BC4, 83/84 BC5, 95/96 BC6H, and 98/99 BC7.
// Returns false for unsupported formats or invalid arguments.
bool rottr_bc_decode(uint32_t format, const void* blocks, uint32_t width,
                     uint32_t height, void* rgba);

}  // namespace rottr
