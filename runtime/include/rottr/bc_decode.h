// F7: BC1-BC5 block-compression decode fallback (see bc_decode.cpp).
#pragma once

#include <cstdint>

namespace rottr {

// Decodes BC1/BC2/BC3/BC4/BC5 blocks to RGBA8. \p format is a DXGI_FORMAT
// value (71/72 BC1, 74/75 BC2, 77/78 BC3, 80/81 BC4, 83/84 BC5). Returns false
// for unsupported formats (BC6H/BC7) or invalid arguments.
bool rottr_bc_decode(uint32_t format, const void* blocks, uint32_t width,
                     uint32_t height, void* rgba);

}  // namespace rottr