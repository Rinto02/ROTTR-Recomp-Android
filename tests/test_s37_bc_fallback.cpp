// S37: block-compressed texture fallback.
//
// When the device does not advertise textureCompressionBC, the backend cannot
// upload a BC image and the texture has to be decoded to RGBA8 on the CPU. This
// test pins that conversion: block order, row pitch, clipping at the edges and
// the rejected inputs.
#include "rottr/bc_decode.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

// BC1 block that decodes to a solid colour: colour0 > colour1 selects the
// four-colour mode and every index is 0, which picks colour0.
void bc1Solid(uint8_t* block, uint16_t color) {
    block[0] = static_cast<uint8_t>(color & 0xFF);
    block[1] = static_cast<uint8_t>(color >> 8);
    block[2] = 0;
    block[3] = 0;
    std::memset(block + 4, 0, 4);
}

constexpr uint16_t kWhite = 0xFFFF;

}  // namespace

int main() {
    // ---- 1. A single block decodes to a tightly packed RGBA8 image. ----
    {
        uint8_t block[8] = {};
        bc1Solid(block, kWhite);
        std::vector<uint8_t> rgba;
        expect(rottr::rottr_bc_decode_rgba8(71, block, 4, 4, 0, rgba),
               "a BC1 block decodes through the fallback path");
        expect(rgba.size() == 4 * 4 * 4, "the decoded image is 4x4 RGBA8");
        bool allWhite = rgba.size() == 64;
        for (size_t i = 0; allWhite && i + 3 < rgba.size(); i += 4)
            allWhite = rgba[i] == 255 && rgba[i + 1] == 255 && rgba[i + 2] == 255 &&
                       rgba[i + 3] == 255;
        expect(allWhite, "the white BC1 block decodes to opaque white");
    }

    // ---- 2. Blocks are placed left-to-right, top-to-bottom. ----
    {
        uint8_t blocks[4][8] = {};
        bc1Solid(blocks[0], kWhite);   // (0,0)
        bc1Solid(blocks[1], 0x0000);   // (4,0) black
        bc1Solid(blocks[2], 0x0000);   // (0,4) black
        bc1Solid(blocks[3], kWhite);   // (4,4)
        std::vector<uint8_t> rgba;
        expect(rottr::rottr_bc_decode_rgba8(71, blocks, 8, 8, 0, rgba),
               "an 8x8 BC1 image decodes");
        expect(rgba.size() == 8 * 8 * 4, "the decoded image is 8x8 RGBA8");
        auto pixel = [&rgba](uint32_t x, uint32_t y) {
            return &rgba[(static_cast<size_t>(y) * 8 + x) * 4];
        };
        expect(pixel(0, 0)[0] == 255, "top-left block is white");
        expect(pixel(4, 0)[0] == 0, "top-right block is black");
        expect(pixel(0, 4)[0] == 0, "bottom-left block is black");
        expect(pixel(4, 4)[0] == 255, "bottom-right block is white");
    }

    // ---- 3. A row pitch larger than the tight one is honoured. ----
    {
        // 4x8 image: two rows of one block, padded to 32 bytes per row.
        std::vector<uint8_t> padded(64, 0xAA);
        bc1Solid(&padded[0], kWhite);
        bc1Solid(&padded[32], 0x0000);
        std::vector<uint8_t> rgba;
        expect(rottr::rottr_bc_decode_rgba8(71, padded.data(), 4, 8, 32, rgba),
               "a padded source row pitch decodes");
        expect(rgba[0] == 255, "the first padded row is decoded from offset 0");
        expect(rgba[(static_cast<size_t>(4) * 4 + 0) * 4] == 0,
               "the second padded row is decoded from the row pitch");
    }

    // ---- 4. A 4x4 subresource at the edge of a non-multiple-of-4 size. ----
    {
        uint8_t block[8] = {};
        bc1Solid(block, kWhite);
        std::vector<uint8_t> rgba;
        expect(rottr::rottr_bc_decode_rgba8(71, block, 3, 2, 0, rgba),
               "a partial block decodes");
        expect(rgba.size() == 3 * 2 * 4, "only the requested pixels are written");
        expect(rgba[3] == 255, "partial blocks keep their alpha");
    }

    // ---- 5. BC7 uses the same decoder as the direct API. ----
    {
        uint8_t block[16] = {};
        block[0] = 0x40;  // BC7 mode 6
        uint8_t direct[16 * 4] = {};
        expect(rottr::rottr_bc_decode(98, block, 4, 4, direct),
               "the direct BC7 decoder accepts the mode-6 block");
        std::vector<uint8_t> rgba;
        expect(rottr::rottr_bc_decode_rgba8(98, block, 4, 4, 0, rgba),
               "the fallback path accepts a BC7 block");
        expect(std::memcmp(rgba.data(), direct, sizeof(direct)) == 0,
               "BC7 fallback output matches the direct decode");
    }

    // ---- 6. Invalid inputs are rejected instead of producing blank data. ----
    {
        uint8_t block[16] = {};
        std::vector<uint8_t> rgba;
        expect(!rottr::rottr_bc_decode_rgba8(97, block, 4, 4, 0, rgba),
               "an unknown format is rejected");
        expect(!rottr::rottr_bc_decode_rgba8(71, nullptr, 4, 4, 0, rgba),
               "a null block pointer is rejected");
        expect(!rottr::rottr_bc_decode_rgba8(71, block, 0, 4, 0, rgba),
               "a zero width is rejected");
        expect(!rottr::rottr_bc_decode_rgba8(71, block, 8, 4, 8, rgba),
               "a row pitch smaller than one compressed row is rejected");
    }

    if (g_failures == 0) std::printf("S37 BC fallback: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
