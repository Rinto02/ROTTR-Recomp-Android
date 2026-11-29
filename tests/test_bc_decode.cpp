#include "rottr/bc_decode.h"

#include <cassert>
#include <cstdint>
#include <cstring>

int main() {
    uint8_t compressed[16] = {};
    uint8_t rgba[4 * 4 * 4] = {};

    // BC6H UF16 all-zero block decodes to black; alpha is synthesized as opaque.
    assert(rottr::rottr_bc_decode(95, compressed, 4, 4, rgba));
    for (int i = 0; i < 16; ++i) {
        assert(rgba[i * 4 + 0] == 0);
        assert(rgba[i * 4 + 1] == 0);
        assert(rgba[i * 4 + 2] == 0);
        assert(rgba[i * 4 + 3] == 255);
    }

    // BC7 mode 6 (unary mode bit 6) exercises the four-channel decoder.
    std::memset(compressed, 0, sizeof(compressed));
    compressed[0] = 0x40;
    assert(rottr::rottr_bc_decode(98, compressed, 4, 4, rgba));
    uint8_t repeated[sizeof(rgba)] = {};
    assert(rottr::rottr_bc_decode(98, compressed, 4, 4, repeated));
    assert(std::memcmp(rgba, repeated, sizeof(rgba)) == 0);

    assert(!rottr::rottr_bc_decode(97, compressed, 4, 4, rgba)); // typeless BC7
    return 0;
}
