// F7: D3D11 device/context dispatch.
//
// The F2-generated thunk table already contains every ID3D11Device(1..5) and
// ID3D11DeviceContext(1..4) method. Their thunks call rottr_com_dispatch, which
// routes device/context interface ids here. rottr_d3d11_dispatch looks the
// method up by (interface, slot) and forwards to the gfx::d3d11 Device /
// ImmediateContext, answering CheckFeatureSupport / CheckFormatSupport /
// CheckMultisampleQualityLevels and BC1-BC7 support. Any method without a
// specific handler returns E_FAIL (a documented failure, never UNIMPL).
#pragma once

#include <cstdint>

namespace rottr {

// True when \p ifaceId is one of the D3D11 device/context interfaces.
bool rottr_d3d11_is_iface(uint32_t ifaceId);

// Strong dispatch for device/context thunks.
uint64_t rottr_d3d11_dispatch(uint32_t ifaceId, uint32_t slot, uint64_t thisPtr,
                              uint64_t r1, uint64_t r2, uint64_t r3, uint64_t r4,
                              uint64_t r5, uint64_t r6, uint64_t r7, uint64_t r8);

// Creates a guest device (and its immediate context) object. Returns S_OK and
// writes the guest device pointer to \p out.
uint64_t rottr_d3d11_create_device(uint64_t out);
uint64_t rottr_d3d11_create_device_and_swap_chain();

}  // namespace rottr