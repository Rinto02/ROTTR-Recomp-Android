// F7: D3D11 creation entry points.
// Device and context COM methods are forwarded by com_proxy directly to the
// real DXVK objects. Keep this header limited to the two creation bridges.
#pragma once

#include <cstdint>

namespace rottr {

uint64_t rottr_d3d11_create_device(uint64_t out);
uint64_t rottr_d3d11_create_device_and_swap_chain();

}  // namespace rottr
