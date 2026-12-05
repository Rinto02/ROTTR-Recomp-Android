// S47: the documented-failure review of the "return 0 only" audit findings.
//
// Each case here used to return a success value (S_OK, STATUS_SUCCESS, 0) while
// doing no work, or returned 0 with no GetLastError. This test pins the honest
// result so a later edit cannot silently turn them back into fake success.
#include <cstdint>
#include <cstdio>

namespace rottr {
extern "C" uint64_t host_GetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DwmIsCompositionEnabled(uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t);
extern "C" uint64_t host_DwmGetWindowAttribute(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t);
extern "C" uint64_t host_DwmSetWindowAttribute(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t);
extern "C" uint64_t host_SendInput(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_ImmGetContext(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_EnableThemeDialogTexture(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t);
extern "C" uint64_t host_CallNtPowerInformation(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t);
extern "C" uint64_t host_X3DAudioInitialize(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t);
extern "C" uint64_t host_X3DAudioCalculate(uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t);
extern "C" uint64_t host_GetFileVersionInfoSizeW(uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t);
extern "C" uint64_t host_GetFileVersionInfoW(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t);
extern "C" uint64_t host_GetModuleFileNameExW(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t);
extern "C" uint64_t host_SetupDiGetClassDevsW(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t);
extern "C" uint64_t host_SetupDiEnumDeviceInterfaces(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t);
extern "C" uint64_t host_NormalizeString(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_timeKillEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_GetRawInputDeviceList(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t);
extern "C" uint64_t host_GetUserObjectInformationW(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t);
extern "C" uint64_t host_EnumDisplaySettingsW(uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t);
}  // namespace rottr

namespace {

constexpr uint64_t kE_NOTIMPL = 0x80004001u;
constexpr uint64_t kStatusNotImplemented = 0xC0000002u;

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

uint64_t lastError() {
    return rottr::host_GetLastError(0, 0, 0, 0, 0, 0, 0, 0);
}

void setLastError(uint64_t value) {
    rottr::host_SetLastError(value, 0, 0, 0, 0, 0, 0, 0);
}

}  // namespace

int main() {
    // HRESULT APIs must not answer S_OK without producing a result.
    expect(rottr::host_DwmIsCompositionEnabled(0, 0, 0, 0, 0, 0, 0, 0) ==
                   kE_NOTIMPL,
           "DwmIsCompositionEnabled must not claim S_OK without writing the flag");
    expect(rottr::host_DwmGetWindowAttribute(0, 0, 0, 0, 0, 0, 0, 0) ==
                   kE_NOTIMPL,
           "DwmGetWindowAttribute must not claim S_OK without writing the value");
    expect(rottr::host_DwmSetWindowAttribute(0, 0, 0, 0, 0, 0, 0, 0) ==
                   kE_NOTIMPL,
           "DwmSetWindowAttribute must not claim S_OK without a compositor");
    expect(rottr::host_SendInput(2, 0, 0, 0, 0, 0, 0, 0) == 0,
           "SendInput must not report inputs it never injected");
    expect(rottr::host_ImmGetContext(0, 0, 0, 0, 0, 0, 0, 0) == 0,
           "ImmGetContext must report that no IME context exists");
    expect(rottr::host_EnableThemeDialogTexture(0, 0, 0, 0, 0, 0, 0, 0) ==
                   kE_NOTIMPL,
           "EnableThemeDialogTexture must report the missing theme engine");
    expect(rottr::host_X3DAudioInitialize(0, 0, 0, 0, 0, 0, 0, 0) ==
                   kE_NOTIMPL,
           "X3DAudioInitialize must report that no 3D audio engine exists");
    expect(rottr::host_X3DAudioCalculate(0, 0, 0, 0, 0, 0, 0, 0) == kE_NOTIMPL,
           "X3DAudioCalculate must report that no DSP settings were produced");

    // NTSTATUS 0 means STATUS_SUCCESS, which this host cannot claim.
    expect(rottr::host_CallNtPowerInformation(0, 0, 0, 0, 0, 0, 0, 0) ==
                   kStatusNotImplemented,
           "CallNtPowerInformation must not return STATUS_SUCCESS");

    // Failure paths must publish their documented Win32 error.
    setLastError(0);
    expect(rottr::host_GetFileVersionInfoSizeW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 1812,
           "GetFileVersionInfoSizeW must report RESOURCE_TYPE_NOT_FOUND");
    setLastError(0);
    expect(rottr::host_GetFileVersionInfoW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 1812,
           "GetFileVersionInfoW must report RESOURCE_TYPE_NOT_FOUND");
    setLastError(0);
    expect(rottr::host_GetModuleFileNameExW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 6,
           "GetModuleFileNameExW must report ERROR_INVALID_HANDLE");
    setLastError(0);
    expect(rottr::host_SetupDiGetClassDevsW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 6,
           "SetupDiGetClassDevsW must report ERROR_INVALID_HANDLE");
    setLastError(0);
    expect(rottr::host_SetupDiEnumDeviceInterfaces(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 259,
           "SetupDiEnumDeviceInterfaces must report ERROR_NO_MORE_ITEMS");
    setLastError(0);
    expect(rottr::host_NormalizeString(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 87,
           "NormalizeString must report ERROR_INVALID_PARAMETER");
    setLastError(0);
    expect(rottr::host_GetUserObjectInformationW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 6,
           "GetUserObjectInformationW must report ERROR_INVALID_HANDLE");
    setLastError(0);
    expect(rottr::host_EnumDisplaySettingsW(0, 0, 0, 0, 0, 0, 0, 0) == 0 &&
                   lastError() == 50,
           "EnumDisplaySettingsW must report ERROR_NOT_SUPPORTED");

    // WINMM reports its own error namespace.
    expect(rottr::host_timeKillEvent(0, 0, 0, 0, 0, 0, 0, 0) == 11,
           "timeKillEvent must report MMSYSERR_INVALPARAM for unknown ids");

    // Raw input: no devices exist, and a null count pointer is an API error.
    setLastError(0);
    expect(rottr::host_GetRawInputDeviceList(0, 0, 0, 0, 0, 0, 0, 0) ==
                   static_cast<uint64_t>(-1) &&
                   lastError() == 87,
           "GetRawInputDeviceList must reject a null device count");
    setLastError(0x55);
    expect(rottr::host_GetRawInputDeviceList(0, 0x1000, 0, 0, 0, 0, 0, 0) == 0,
           "GetRawInputDeviceList must report zero devices, not an error");

    if (g_failures != 0) {
        std::fprintf(stderr, "FAIL: %d checks failed\n", g_failures);
        return 1;
    }
    std::puts("PASS: audit findings return documented failures");
    return 0;
}
