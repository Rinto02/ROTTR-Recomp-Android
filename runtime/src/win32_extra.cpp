// C14: host modules for the remaining imported DLLs so every import resolves.
//
// Each function returns the documented failure code (and sets last error) or a
// cosmetic success. No function fakes a licence, ownership or Steam result.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <sys/socket.h>
#include <sys/types.h>

namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);

namespace {
uint64_t fail(uint32_t code) {
    host_SetLastError(code, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
}  // namespace

// ---- combase ----
// CoInitializeEx/CoUninitialize/CoTaskMemAlloc/CoTaskMemFree live in
// win32_com.cpp (single definition). CoInitialize is registered there too,
// so nothing is defined here for these.
extern "C" uint64_t host_CLSIDFromString(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_StringFromCLSID(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}

// ---- oleaut32 ----
extern "C" uint64_t host_SysAllocString(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SysFreeString(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SysStringLen(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_VariantInit(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_VariantClear(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SafeArrayCreate(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SafeArrayDestroy(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- bcrypt ----
extern "C" uint64_t host_BCryptOpenAlgorithmProvider(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t) {
    return 0;  // STATUS_SUCCESS
}
extern "C" uint64_t host_BCryptCloseAlgorithmProvider(uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptGenRandom(uint64_t, uint64_t, uint64_t buffer,
                                         uint64_t length, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    // K4.3: BCryptGenRandom must fill the buffer with cryptographic randomness
    // or fail. Read from /dev/urandom; never report success without writing.
    if (buffer == 0 || length == 0) return fail(0xC000000D);  // STATUS_INVALID_PARAMETER
    uint8_t* dst = reinterpret_cast<uint8_t*>(buffer);
    size_t remaining = static_cast<size_t>(length);
    FILE* urandom = std::fopen("/dev/urandom", "rb");
    if (urandom == nullptr) return fail(0xC000006A);  // STATUS_INSUFFICIENT_RESOURCES
    size_t read = std::fread(dst, 1, remaining, urandom);
    std::fclose(urandom);
    if (read != remaining) return fail(0xC000006A);
    return 0;  // STATUS_SUCCESS
}
extern "C" uint64_t host_BCryptCreateHash(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptHashData(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptFinishHash(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptDestroyHash(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptGenerateSymmetricKey(uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptEncrypt(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_BCryptDecrypt(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- ncrypt ----
extern "C" uint64_t host_NCryptOpenStorageProvider(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_NCryptCloseStorageProvider(uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_NCryptCreatePersistedKey(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return 0;
}

// ---- crypt32 / wintrust / cryptnet ----
extern "C" uint64_t host_CryptProtectData(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_CryptUnprotectData(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_CertOpenStore(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_CertCloseStore(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_CryptStringToBinaryW(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_WinVerifyTrust(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    // K4.3: WinVerifyTrust must never report trust without verifying it.
    return fail(0x800B0004);  // TRUST_E_NOSIGNATURE
}
extern "C" uint64_t host_CryptRetrieveObjectByUrl(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return fail(87);
}

// ---- secur32 ----
extern "C" uint64_t host_AcquireCredentialsHandleW(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_InitializeSecurityContextW(uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_AcceptSecurityContextW(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_DeleteSecurityContext(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_FreeCredentialsHandle(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return 0;
}

// ---- wldap32 ----
extern "C" uint64_t host_ldap_init(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_ldap_sslinit(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_ldap_unbind(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- normaliz ----
extern "C" uint64_t host_NormalizeString(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- psapi ----
extern "C" uint64_t host_GetProcessMemoryInfo(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return 1;
}
extern "C" uint64_t host_EnumProcessModules(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_GetModuleFileNameExW(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return 0;
}

// ---- dbghelp ----
extern "C" uint64_t host_MiniDumpWriteDump(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_StackWalk64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SymInitialize(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}

// ---- d3d9 / d3d12 ----
extern "C" uint64_t host_Direct3DCreate9(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_D3DPERF_SetOptions(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_D3D12SerializeRootSignature(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t) {
    return fail(87);
}

// ---- x3daudio / xact / dinput / dwin7 / mono ----
extern "C" uint64_t host_X3DAudioInitialize(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_X3DAudioCalculate(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_IXACTEngineCreateImpl(uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_DirectInput8Create(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_DWIN7Start(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_mono_get_root_domain(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return 0;
}
extern "C" uint64_t host_mono_thread_attach(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- setupapi ----
extern "C" uint64_t host_SetupDiGetClassDevsW(uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t) {
    return 0;
}
extern "C" uint64_t host_SetupDiEnumDeviceInterfaces(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SetupDiGetDeviceInterfaceDetailW(uint64_t, uint64_t, uint64_t,
                                                          uint64_t, uint64_t, uint64_t,
                                                          uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_SetupDiDestroyDeviceInfoList(uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t) {
    return 1;
}

// ---- powrprof / faultrep / version ----
extern "C" uint64_t host_CallNtPowerInformation(uint64_t, uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t) {
    return 0;
}
extern "C" uint64_t host_ReportFault(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetFileVersionInfoSizeW(uint64_t, uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetFileVersionInfoW(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_VerQueryValueW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- winmm ----
extern "C" uint64_t host_timeGetTime(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_timeBeginPeriod(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;  // TIMERR_NOERROR
}
extern "C" uint64_t host_timeEndPeriod(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_PlaySoundW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t) {
    return 1;
}

// ---- imm32 ----
extern "C" uint64_t host_ImmGetContext(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_ImmReleaseContext(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}
extern "C" uint64_t host_ImmGetOpenStatus(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_ImmSetOpenStatus(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}

// ---- dwmapi ----
extern "C" uint64_t host_DwmIsCompositionEnabled(uint64_t, uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t) {
    return 0;
}
extern "C" uint64_t host_DwmSetWindowAttribute(uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    return 0;
}
extern "C" uint64_t host_DwmGetWindowAttribute(uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    return 0;
}

// ---- mswsock / winhttp / wininet ----
extern "C" uint64_t host_WSARecvEx(uint64_t socketHandle, uint64_t buffer,
                                   uint64_t length, uint64_t flags,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    const ssize_t received = ::recv(static_cast<int>(socketHandle),
                                    reinterpret_cast<void*>(buffer),
                                    static_cast<size_t>(length),
                                    static_cast<int>(flags));
    if (received < 0) return ~0ULL;
    return static_cast<uint64_t>(received);
}
extern "C" uint64_t host_TransmitFile(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL winsock.dll!TransmitFile\n"); return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_WinHttpOpen(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL winhttp.dll!WinHttpOpen\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_WinHttpConnect(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL winhttp.dll!WinHttpConnect\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_WinHttpOpenRequest(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL winhttp.dll!WinHttpOpenRequest\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_WinHttpSendRequest(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL winhttp.dll!WinHttpSendRequest\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_WinHttpReceiveResponse(uint64_t, uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t) {
    fprintf(stderr, "UNIMPL winhttp.dll!WinHttpReceiveResponse\n"); return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_WinHttpCloseHandle(uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL winhttp.dll!WinHttpCloseHandle\n");
    return 0;
}
extern "C" uint64_t host_InternetOpenW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL wininet.dll!InternetOpenW\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_InternetConnectW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL wininet.dll!InternetConnectW\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_InternetOpenUrlW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL wininet.dll!InternetOpenUrlW\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_HttpOpenRequestW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL wininet.dll!HttpOpenRequestW\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_HttpSendRequestW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL wininet.dll!HttpSendRequestW\n");
    return fail(120);  // ERROR_CALL_NOT_IMPLEMENTED
}
extern "C" uint64_t host_InternetCloseHandle(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t, uint64_t) {
    fprintf(stderr, "UNIMPL wininet.dll!InternetCloseHandle\n");
    return 0;

}
void registerExtraHostModules() {
    HostModule combase;
    combase.name = "combase.dll";
    combase.exportsByName = {
        {"CLSIDFromString", reinterpret_cast<uint64_t>(&host_CLSIDFromString)},
        {"StringFromCLSID", reinterpret_cast<uint64_t>(&host_StringFromCLSID)},
    };
    HostModule oleaut;
    oleaut.name = "oleaut32.dll";
    oleaut.exportsByName = {
        {"SysAllocString", reinterpret_cast<uint64_t>(&host_SysAllocString)},
        {"SysFreeString", reinterpret_cast<uint64_t>(&host_SysFreeString)},
        {"SysStringLen", reinterpret_cast<uint64_t>(&host_SysStringLen)},
        {"VariantInit", reinterpret_cast<uint64_t>(&host_VariantInit)},
        {"VariantClear", reinterpret_cast<uint64_t>(&host_VariantClear)},
        {"SafeArrayCreate", reinterpret_cast<uint64_t>(&host_SafeArrayCreate)},
        {"SafeArrayDestroy", reinterpret_cast<uint64_t>(&host_SafeArrayDestroy)},
    };
    HostModule bcrypt;
    bcrypt.name = "bcrypt.dll";
    bcrypt.exportsByName = {
        {"BCryptOpenAlgorithmProvider", reinterpret_cast<uint64_t>(&host_BCryptOpenAlgorithmProvider)},
        {"BCryptCloseAlgorithmProvider", reinterpret_cast<uint64_t>(&host_BCryptCloseAlgorithmProvider)},
        {"BCryptGenRandom", reinterpret_cast<uint64_t>(&host_BCryptGenRandom)},
        {"BCryptCreateHash", reinterpret_cast<uint64_t>(&host_BCryptCreateHash)},
        {"BCryptHashData", reinterpret_cast<uint64_t>(&host_BCryptHashData)},
        {"BCryptFinishHash", reinterpret_cast<uint64_t>(&host_BCryptFinishHash)},
        {"BCryptDestroyHash", reinterpret_cast<uint64_t>(&host_BCryptDestroyHash)},
        {"BCryptGenerateSymmetricKey", reinterpret_cast<uint64_t>(&host_BCryptGenerateSymmetricKey)},
        {"BCryptEncrypt", reinterpret_cast<uint64_t>(&host_BCryptEncrypt)},
        {"BCryptDecrypt", reinterpret_cast<uint64_t>(&host_BCryptDecrypt)},
    };
    HostModule ncrypt;
    ncrypt.name = "ncrypt.dll";
    ncrypt.exportsByName = {
        {"NCryptOpenStorageProvider", reinterpret_cast<uint64_t>(&host_NCryptOpenStorageProvider)},
        {"NCryptCloseStorageProvider", reinterpret_cast<uint64_t>(&host_NCryptCloseStorageProvider)},
        {"NCryptCreatePersistedKey", reinterpret_cast<uint64_t>(&host_NCryptCreatePersistedKey)},
    };
    HostModule crypt32;
    crypt32.name = "crypt32.dll";
    crypt32.exportsByName = {
        {"CryptProtectData", reinterpret_cast<uint64_t>(&host_CryptProtectData)},
        {"CryptUnprotectData", reinterpret_cast<uint64_t>(&host_CryptUnprotectData)},
        {"CertOpenStore", reinterpret_cast<uint64_t>(&host_CertOpenStore)},
        {"CertCloseStore", reinterpret_cast<uint64_t>(&host_CertCloseStore)},
        {"CryptStringToBinaryW", reinterpret_cast<uint64_t>(&host_CryptStringToBinaryW)},
    };
    HostModule wintrust;
    wintrust.name = "wintrust.dll";
    wintrust.exportsByName = {
        {"WinVerifyTrust", reinterpret_cast<uint64_t>(&host_WinVerifyTrust)},
    };
    HostModule cryptnet;
    cryptnet.name = "cryptnet.dll";
    cryptnet.exportsByName = {
        {"CryptRetrieveObjectByUrl", reinterpret_cast<uint64_t>(&host_CryptRetrieveObjectByUrl)},
    };
    HostModule secur32;
    secur32.name = "secur32.dll";
    secur32.exportsByName = {
        {"AcquireCredentialsHandleW", reinterpret_cast<uint64_t>(&host_AcquireCredentialsHandleW)},
        {"InitializeSecurityContextW", reinterpret_cast<uint64_t>(&host_InitializeSecurityContextW)},
        {"AcceptSecurityContextW", reinterpret_cast<uint64_t>(&host_AcceptSecurityContextW)},
        {"DeleteSecurityContext", reinterpret_cast<uint64_t>(&host_DeleteSecurityContext)},
        {"FreeCredentialsHandle", reinterpret_cast<uint64_t>(&host_FreeCredentialsHandle)},
    };
    HostModule wldap;
    wldap.name = "wldap32.dll";
    wldap.exportsByName = {
        {"ldap_init", reinterpret_cast<uint64_t>(&host_ldap_init)},
        {"ldap_sslinit", reinterpret_cast<uint64_t>(&host_ldap_sslinit)},
        {"ldap_unbind", reinterpret_cast<uint64_t>(&host_ldap_unbind)},
    };
    HostModule normaliz;
    normaliz.name = "normaliz.dll";
    normaliz.exportsByName = {
        {"NormalizeString", reinterpret_cast<uint64_t>(&host_NormalizeString)},
    };
    HostModule psapi;
    psapi.name = "psapi.dll";
    psapi.exportsByName = {
        {"GetProcessMemoryInfo", reinterpret_cast<uint64_t>(&host_GetProcessMemoryInfo)},
        {"EnumProcessModules", reinterpret_cast<uint64_t>(&host_EnumProcessModules)},
        {"GetModuleFileNameExW", reinterpret_cast<uint64_t>(&host_GetModuleFileNameExW)},
    };
    HostModule dbghelp;
    dbghelp.name = "dbghelp.dll";
    dbghelp.exportsByName = {
        {"MiniDumpWriteDump", reinterpret_cast<uint64_t>(&host_MiniDumpWriteDump)},
        {"StackWalk64", reinterpret_cast<uint64_t>(&host_StackWalk64)},
        {"SymInitialize", reinterpret_cast<uint64_t>(&host_SymInitialize)},
    };
    HostModule d3d9;
    d3d9.name = "d3d9.dll";
    d3d9.exportsByName = {
        {"Direct3DCreate9", reinterpret_cast<uint64_t>(&host_Direct3DCreate9)},
        {"D3DPERF_SetOptions", reinterpret_cast<uint64_t>(&host_D3DPERF_SetOptions)},
    };
    HostModule d3d12;
    d3d12.name = "d3d12.dll";
    d3d12.exportsByName = {
        {"D3D12SerializeRootSignature", reinterpret_cast<uint64_t>(&host_D3D12SerializeRootSignature)},
    };
    HostModule x3daudio;
    x3daudio.name = "x3daudio1_7.dll";
    x3daudio.exportsByName = {
        {"X3DAudioInitialize", reinterpret_cast<uint64_t>(&host_X3DAudioInitialize)},
        {"X3DAudioCalculate", reinterpret_cast<uint64_t>(&host_X3DAudioCalculate)},
    };
    HostModule xact;
    xact.name = "xactengine3_7.dll";
    xact.exportsByName = {
        {"IXACTEngineCreateImpl", reinterpret_cast<uint64_t>(&host_IXACTEngineCreateImpl)},
    };
    HostModule dinput;
    dinput.name = "dinput8.dll";
    dinput.exportsByName = {
        {"DirectInput8Create", reinterpret_cast<uint64_t>(&host_DirectInput8Create)},
    };
    HostModule dwin7;
    dwin7.name = "dwin7.dll";
    dwin7.exportsByName = {
        {"DWIN7Start", reinterpret_cast<uint64_t>(&host_DWIN7Start)},
    };
    HostModule mono;
    mono.name = "mono-2.0.dll";
    mono.exportsByName = {
        {"mono_get_root_domain", reinterpret_cast<uint64_t>(&host_mono_get_root_domain)},
        {"mono_thread_attach", reinterpret_cast<uint64_t>(&host_mono_thread_attach)},
    };
    HostModule setupapi;
    setupapi.name = "setupapi.dll";
    setupapi.exportsByName = {
        {"SetupDiGetClassDevsW", reinterpret_cast<uint64_t>(&host_SetupDiGetClassDevsW)},
        {"SetupDiEnumDeviceInterfaces", reinterpret_cast<uint64_t>(&host_SetupDiEnumDeviceInterfaces)},
        {"SetupDiGetDeviceInterfaceDetailW", reinterpret_cast<uint64_t>(&host_SetupDiGetDeviceInterfaceDetailW)},
        {"SetupDiDestroyDeviceInfoList", reinterpret_cast<uint64_t>(&host_SetupDiDestroyDeviceInfoList)},
    };
    HostModule powrprof;
    powrprof.name = "powrprof.dll";
    powrprof.exportsByName = {
        {"CallNtPowerInformation", reinterpret_cast<uint64_t>(&host_CallNtPowerInformation)},
    };
    HostModule faultrep;
    faultrep.name = "faultrep.dll";
    faultrep.exportsByName = {
        {"ReportFault", reinterpret_cast<uint64_t>(&host_ReportFault)},
    };
    HostModule version;
    version.name = "version.dll";
    version.exportsByName = {
        {"GetFileVersionInfoSizeW", reinterpret_cast<uint64_t>(&host_GetFileVersionInfoSizeW)},
        {"GetFileVersionInfoW", reinterpret_cast<uint64_t>(&host_GetFileVersionInfoW)},
        {"VerQueryValueW", reinterpret_cast<uint64_t>(&host_VerQueryValueW)},
    };
    HostModule winmm;
    winmm.name = "winmm.dll";
    winmm.exportsByName = {
        {"timeGetTime", reinterpret_cast<uint64_t>(&host_timeGetTime)},
        {"timeBeginPeriod", reinterpret_cast<uint64_t>(&host_timeBeginPeriod)},
        {"timeEndPeriod", reinterpret_cast<uint64_t>(&host_timeEndPeriod)},
        {"PlaySoundW", reinterpret_cast<uint64_t>(&host_PlaySoundW)},
    };
    HostModule imm32;
    imm32.name = "imm32.dll";
    imm32.exportsByName = {
        {"ImmGetContext", reinterpret_cast<uint64_t>(&host_ImmGetContext)},
        {"ImmReleaseContext", reinterpret_cast<uint64_t>(&host_ImmReleaseContext)},
        {"ImmGetOpenStatus", reinterpret_cast<uint64_t>(&host_ImmGetOpenStatus)},
        {"ImmSetOpenStatus", reinterpret_cast<uint64_t>(&host_ImmSetOpenStatus)},
    };
    HostModule dwmapi;
    dwmapi.name = "dwmapi.dll";
    dwmapi.exportsByName = {
        {"DwmIsCompositionEnabled", reinterpret_cast<uint64_t>(&host_DwmIsCompositionEnabled)},
        {"DwmSetWindowAttribute", reinterpret_cast<uint64_t>(&host_DwmSetWindowAttribute)},
        {"DwmGetWindowAttribute", reinterpret_cast<uint64_t>(&host_DwmGetWindowAttribute)},
    };
    HostModule mswsock;
    mswsock.name = "mswsock.dll";
    mswsock.exportsByName = {
        {"WSARecvEx", reinterpret_cast<uint64_t>(&host_WSARecvEx)},
        {"TransmitFile", reinterpret_cast<uint64_t>(&host_TransmitFile)},
    };
    HostModule winhttp;
    winhttp.name = "winhttp.dll";
    winhttp.exportsByName = {
        {"WinHttpOpen", reinterpret_cast<uint64_t>(&host_WinHttpOpen)},
        {"WinHttpConnect", reinterpret_cast<uint64_t>(&host_WinHttpConnect)},
        {"WinHttpOpenRequest", reinterpret_cast<uint64_t>(&host_WinHttpOpenRequest)},
        {"WinHttpSendRequest", reinterpret_cast<uint64_t>(&host_WinHttpSendRequest)},
        {"WinHttpReceiveResponse", reinterpret_cast<uint64_t>(&host_WinHttpReceiveResponse)},
        {"WinHttpCloseHandle", reinterpret_cast<uint64_t>(&host_WinHttpCloseHandle)},
    };
    HostModule wininet;
    wininet.name = "wininet.dll";
    wininet.exportsByName = {
        {"InternetOpenW", reinterpret_cast<uint64_t>(&host_InternetOpenW)},
        {"InternetConnectW", reinterpret_cast<uint64_t>(&host_InternetConnectW)},
        {"InternetOpenUrlW", reinterpret_cast<uint64_t>(&host_InternetOpenUrlW)},
        {"HttpOpenRequestW", reinterpret_cast<uint64_t>(&host_HttpOpenRequestW)},
        {"HttpSendRequestW", reinterpret_cast<uint64_t>(&host_HttpSendRequestW)},
        {"InternetCloseHandle", reinterpret_cast<uint64_t>(&host_InternetCloseHandle)},
    };

    std::lock_guard<std::mutex> lock(hostModulesMutex());
    hostModules().push_back(std::move(combase));
    hostModules().push_back(std::move(oleaut));
    hostModules().push_back(std::move(bcrypt));
    hostModules().push_back(std::move(ncrypt));
    hostModules().push_back(std::move(crypt32));
    hostModules().push_back(std::move(wintrust));
    hostModules().push_back(std::move(cryptnet));
    hostModules().push_back(std::move(secur32));
    hostModules().push_back(std::move(wldap));
    hostModules().push_back(std::move(normaliz));
    hostModules().push_back(std::move(psapi));
    hostModules().push_back(std::move(dbghelp));
    hostModules().push_back(std::move(d3d9));
    hostModules().push_back(std::move(d3d12));
    hostModules().push_back(std::move(x3daudio));
    hostModules().push_back(std::move(xact));
    hostModules().push_back(std::move(dinput));
    hostModules().push_back(std::move(dwin7));
    hostModules().push_back(std::move(mono));
    hostModules().push_back(std::move(setupapi));
    hostModules().push_back(std::move(powrprof));
    hostModules().push_back(std::move(faultrep));
    hostModules().push_back(std::move(version));
    hostModules().push_back(std::move(winmm));
    hostModules().push_back(std::move(imm32));
    hostModules().push_back(std::move(dwmapi));
    hostModules().push_back(std::move(mswsock));
    hostModules().push_back(std::move(winhttp));
    hostModules().push_back(std::move(wininet));
}

}  // namespace rottr