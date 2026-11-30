// F2/F3: default COM dispatch.
//
// The generated per-method thunks (com_thunks_gen.cpp) forward to
// rottr_com_dispatch. Until the COM proxy runtime (F3) installs the real
// implementation, this weak definition returns E_NOTIMPL and logs UNIMPL so a
// guest COM call fails cleanly instead of crashing. F3 provides a strong
// definition that overrides this one.
#include <cstdint>

#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
#include <android/log.h>
#define ROTTR_COM_LOG(msg) \
  __android_log_print(ANDROID_LOG_WARN, "rottr.com", "%s", msg)
#else
#include <cstdio>
#define ROTTR_COM_LOG(msg) std::fprintf(stderr, "[rottr.com] %s\n", msg)
#endif

namespace rottr {

__attribute__((weak)) uint64_t rottr_com_dispatch(
    uint32_t ifaceId, uint32_t slot, uint64_t thisPtr,
    uint64_t r1, uint64_t r2, uint64_t r3, uint64_t r4,
    uint64_t r5, uint64_t r6, uint64_t r7, uint64_t r8,
    uint64_t r9, uint64_t r10, uint64_t r11, uint64_t r12,
    uint64_t r13, uint64_t r14, uint64_t r15,
    uint64_t xmm0, uint64_t xmm1, uint64_t xmm2, uint64_t xmm3) {
  (void)ifaceId; (void)slot; (void)thisPtr;
  (void)r1; (void)r2; (void)r3; (void)r4;
  (void)r5; (void)r6; (void)r7; (void)r8;
  (void)r9; (void)r10; (void)r11; (void)r12;
  (void)r13; (void)r14; (void)r15;
  (void)xmm0; (void)xmm1; (void)xmm2; (void)xmm3;
  ROTTR_COM_LOG("UNIMPL rottr_com_dispatch (COM proxy not installed)");
  return 0x80004001u;  // E_NOTIMPL
}

}  // namespace rottr