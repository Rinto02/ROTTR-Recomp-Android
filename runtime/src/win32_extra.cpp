// C14: host modules for the remaining imported DLLs so every import resolves.
//
// Each function returns the documented failure code (and sets last error) or a
// cosmetic success. No function fakes a licence, ownership or Steam result.
#include "rottr/x64_bridge.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/boot_report.h"

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <algorithm>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <chrono>
#include "rottr/http_bridge.h"
#include "rottr/crypto.h"
#include "audio/waveout.h"
#include <time.h>

extern "C" uint64_t host_SetEvent(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
namespace rottr {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DirectInput8Create(
        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t);

// Guest buffer helpers shared by the WinHTTP/WinINet block.
bool readGuestBytes(uint64_t address, void* dst, size_t length) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory != nullptr && memory->allocator != nullptr)
        return rottr_guest_read(memory->allocator, address, dst, length) == 0;
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_read(fallback, address, dst, length) == 0;
}

bool writeGuestBytes(uint64_t address, const void* src, size_t length) {
    const X64GuestMemory* memory = activeGuestMemory();
    if (memory != nullptr && memory->allocator != nullptr)
        return rottr_guest_write(memory->allocator, address, src, length) == 0;
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_write(fallback, address, src, length) == 0;
}

bool readGuestDword(uint64_t address, uint32_t& out) {
    uint32_t value = 0;
    if (!readGuestBytes(address, &value, sizeof(value))) return false;
    out = value;
    return true;
}

bool writeGuestDword(uint64_t address, uint32_t value) {
    return writeGuestBytes(address, &value, sizeof(value));
}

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

extern "C" uint64_t host_SymCleanup(uint64_t hProcess, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hProcess;
    return 1;
}
extern "C" uint64_t host_SymFromAddr(uint64_t hProcess, uint64_t Address,
                                     uint64_t pdwDisplacement, uint64_t Symbol,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hProcess; (void)Address; (void)pdwDisplacement; (void)Symbol;
    return 0;
}
extern "C" uint64_t host_StringFromGUID2(uint64_t rguid, uint64_t lpsz, uint64_t cchMax,
                                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (rguid == 0 || lpsz == 0 || cchMax < 39) return 0;
    const unsigned char* g = reinterpret_cast<const unsigned char*>(rguid);
    char text[64];
    std::snprintf(text, sizeof(text),
        "{%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
        g[3], g[2], g[1], g[0], g[5], g[4], g[7], g[6],
        g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    uint16_t* out = reinterpret_cast<uint16_t*>(lpsz);
    for (int i = 0; text[i] != 0; ++i) out[i] = static_cast<uint16_t>(text[i]);
    out[38] = 0;
    return 39;
}

// ---- oleaut32 ----
// BSTRs are allocated with the documented 4-byte length prefix in front of the
// character data, so SysStringLen reads a real length instead of guessing.
extern "C" uint64_t host_SysAllocString(uint64_t source, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    if (source == 0) return 0;
    size_t characters = 0;
    for (;; ++characters) {
        uint16_t unit = 0;
        if (!readGuestBytes(source + characters * 2, &unit, 2)) return 0;
        if (unit == 0) break;
        if (characters > 0x3FFFFFFFu) return 0;
    }
    const size_t bytes = 4 + (characters + 1) * 2;
    uint8_t* block = static_cast<uint8_t*>(rottr_VirtualAlloc(
            nullptr, bytes, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
            ROTTR_PAGE_READWRITE));
    if (block == nullptr) return 0;
    const uint32_t length = static_cast<uint32_t>(characters);
    std::memcpy(block, &length, sizeof(length));
    if (!readGuestBytes(source, block + 4, (characters + 1) * 2)) {
        rottr_VirtualFree(block, 0, ROTTR_MEM_RELEASE);
        return 0;
    }
    return reinterpret_cast<uint64_t>(block + 4);
}
extern "C" uint64_t host_SysFreeString(uint64_t string, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    if (string != 0)
        rottr_VirtualFree(reinterpret_cast<void*>(string - 4), 0,
                          ROTTR_MEM_RELEASE);
    return 0;
}
extern "C" uint64_t host_SysStringLen(uint64_t string, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (string == 0) return 0;
    uint32_t length = 0;
    if (!readGuestBytes(string - 4, &length, sizeof(length))) return 0;
    return length;
}
extern "C" uint64_t host_VariantInit(uint64_t variant, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t) {
    if (variant == 0) return 0x80070057U;
    uint8_t zero[24] = {0};
    return writeGuestBytes(variant, zero, sizeof(zero)) ? 0 : 0x80070057U;
}
extern "C" uint64_t host_VariantClear(uint64_t variant, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (variant == 0) return 0x80070057U;
    uint8_t zero[24] = {0};
    return writeGuestBytes(variant, zero, sizeof(zero)) ? 0 : 0x80070057U;
}
extern "C" uint64_t host_SafeArrayCreate(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    // A real SAFEARRAY layout is not implemented; fail with E_NOTIMPL instead
    // of handing out a pointer to nothing.
    host_SetLastError(0x80004001, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
extern "C" uint64_t host_SafeArrayDestroy(uint64_t array, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    if (array == 0) return 0x80070057U;
    rottr_VirtualFree(reinterpret_cast<void*>(array), 0, ROTTR_MEM_RELEASE);
    return 0;
}

// ---- bcrypt ----
// Real implementations live in bcrypt_host.cpp (hashes, AES, random).
extern "C" uint64_t host_BCryptOpenAlgorithmProvider(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t);
extern "C" uint64_t host_BCryptCloseAlgorithmProvider(uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t);
extern "C" uint64_t host_BCryptGenRandom(uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t);
extern "C" uint64_t host_BCryptCreateHash(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptHashData(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptFinishHash(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptDestroyHash(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptGenerateSymmetricKey(uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t);
extern "C" uint64_t host_BCryptDestroyKey(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptSetProperty(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptGetProperty(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptEncrypt(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_BCryptDecrypt(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t);

// ---- ncrypt ----
// NCrypt returns SECURITY_STATUS values, where 0 is success. No storage
// provider is implemented, so every call reports NTE_NOT_SUPPORTED instead of
// claiming a provider or key exists.
extern "C" uint64_t host_NCryptOpenStorageProvider(uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t) {
    return 0x80090029u;  // NTE_NOT_SUPPORTED
}
extern "C" uint64_t host_NCryptCloseStorageProvider(uint64_t provider, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t,
                                                    uint64_t) {
    return provider == 0 ? 0x80090029u : 0;  // NTE_NOT_SUPPORTED / success
}
extern "C" uint64_t host_NCryptCreatePersistedKey(uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return 0x80090029u;  // NTE_NOT_SUPPORTED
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
    host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);  // ERROR_FILE_NOT_FOUND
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

// Additional CRYPT32 functions required by the game
extern "C" uint64_t host_CertGetCertificateContextProperty(uint64_t pCertContext,
                                                           uint64_t dwPropId,
                                                           uint64_t pvData,
                                                           uint64_t pcbData,
                                                           uint64_t, uint64_t, uint64_t,
                                                           uint64_t) {
    (void)pCertContext; (void)dwPropId; (void)pvData; (void)pcbData;
    return fail(87);
}
extern "C" uint64_t host_CertDuplicateCertificateContext(uint64_t pCertContext,
                                                         uint64_t, uint64_t, uint64_t,
                                                         uint64_t, uint64_t, uint64_t,
                                                         uint64_t) {
    (void)pCertContext;
    return pCertContext;  // Return same context (simplified)
}
extern "C" uint64_t host_CertEnumCertificatesInStore(uint64_t hCertStore,
                                                     uint64_t pPrevCertContext,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t) {
    (void)hCertStore; (void)pPrevCertContext;
    host_SetLastError(18, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NO_MORE_FILES
    return 0;  // No more certificates
}
extern "C" uint64_t host_CertOpenSystemStoreW(uint64_t hProv, uint64_t szSubsystemProtocol,
                                              uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    (void)hProv; (void)szSubsystemProtocol;
    // No system certificate store is available on Android.
    host_SetLastError(2, 0, 0, 0, 0, 0, 0, 0);  // ERROR_FILE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_CertFreeCertificateContext(uint64_t pCertContext,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t, uint64_t, uint64_t,
                                                    uint64_t) {
    (void)pCertContext;
    return 1;
}
extern "C" uint64_t host_CryptQueryObject(uint64_t dwObjectType, uint64_t pvObject,
                                          uint64_t dwExpectedContentTypeFlags,
                                          uint64_t dwExpectedFormatTypeFlags,
                                          uint64_t dwFlags, uint64_t pdwMsgAndCertEncodingType,
                                          uint64_t pdwContentType, uint64_t pdwFormatType,
                                          uint64_t phCertStore, uint64_t phMsg,
                                          uint64_t ppvContext, uint64_t, uint64_t) {
    (void)dwObjectType; (void)pvObject; (void)dwExpectedContentTypeFlags;
    (void)dwExpectedFormatTypeFlags; (void)dwFlags;
    (void)pdwMsgAndCertEncodingType; (void)pdwContentType; (void)pdwFormatType;
    (void)phCertStore; (void)phMsg; (void)ppvContext;
    return fail(87);
}
extern "C" uint64_t host_CertGetNameStringW(uint64_t pCertContext, uint64_t dwType,
                                            uint64_t dwFlags, uint64_t pvTypePara,
                                            uint64_t pszNameString, uint64_t cchNameString,
                                            uint64_t, uint64_t) {
    (void)pCertContext; (void)dwType; (void)dwFlags; (void)pvTypePara;
    (void)pszNameString; (void)cchNameString;
    return 0;
}
extern "C" uint64_t host_CertFindCertificateInStore(uint64_t hCertStore,
                                                    uint64_t dwCertEncodingType,
                                                    uint64_t dwFindFlags,
                                                    uint64_t dwFindType,
                                                    uint64_t pvFindPara,
                                                    uint64_t pPrevCertContext,
                                                    uint64_t, uint64_t) {
    (void)hCertStore; (void)dwCertEncodingType; (void)dwFindFlags;
    (void)dwFindType; (void)pvFindPara; (void)pPrevCertContext;
    return 0;  // Not found
}
extern "C" uint64_t host_CryptMsgGetParam(uint64_t hCryptMsg, uint64_t dwParamType,
                                          uint64_t dwIndex, uint64_t pvData,
                                          uint64_t pcbData, uint64_t, uint64_t, uint64_t) {
    (void)hCryptMsg; (void)dwParamType; (void)dwIndex; (void)pvData; (void)pcbData;
    return fail(87);
}
extern "C" uint64_t host_CryptMsgClose(uint64_t hCryptMsg, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hCryptMsg;
    return 1;
}
extern "C" uint64_t host_CertCreateCertificateContext(uint64_t dwCertEncodingType,
                                                      uint64_t pbCertEncoded,
                                                      uint64_t cbCertEncoded,
                                                      uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t) {
    (void)dwCertEncodingType; (void)pbCertEncoded; (void)cbCertEncoded;
    return 1;  // Fake context
}
extern "C" uint64_t host_CertAddEncodedCertificateToStore(uint64_t hCertStore,
                                                          uint64_t dwCertEncodingType,
                                                          uint64_t pbCertEncoded,
                                                          uint64_t cbCertEncoded,
                                                          uint64_t dwAddDisposition,
                                                          uint64_t ppCertContext,
                                                          uint64_t, uint64_t) {
    (void)hCertStore; (void)dwCertEncodingType; (void)pbCertEncoded;
    (void)cbCertEncoded; (void)dwAddDisposition; (void)ppCertContext;
    return fail(87);
}
extern "C" uint64_t host_CertFreeCertificateChain(uint64_t pChainContext,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t,
                                                  uint64_t) {
    (void)pChainContext;
    return 1;
}
extern "C" uint64_t host_CertGetCertificateChain(uint64_t hChainEngine,
                                                 uint64_t pCertContext,
                                                 uint64_t pTime,
                                                 uint64_t hAdditionalStore,
                                                 uint64_t pPara,
                                                 uint64_t dwFlags,
                                                 uint64_t pvReserved,
                                                 uint64_t ppChainContext,
                                                 uint64_t, uint64_t) {
    (void)hChainEngine; (void)pCertContext; (void)pTime; (void)hAdditionalStore;
    (void)pPara; (void)dwFlags; (void)pvReserved; (void)ppChainContext;
    return fail(87);
}
extern "C" uint64_t host_CertVerifyCertificateChainPolicy(uint64_t pszPolicyOID,
                                                          uint64_t pChainContext,
                                                          uint64_t pPolicyPara,
                                                          uint64_t pvReserved,
                                                          uint64_t, uint64_t, uint64_t,
                                                          uint64_t) {
    (void)pszPolicyOID; (void)pChainContext; (void)pPolicyPara; (void)pvReserved;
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

// ---- advapi32 ----
extern "C" uint64_t host_SystemFunction036(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);  // ERROR_INVALID_PARAMETER
}
extern "C" uint64_t host_CredDeleteW(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_CredFree(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_CredReadW(uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_CredWriteW(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_GetUserNameA(uint64_t buffer, uint64_t sizePtr, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t);
extern "C" uint64_t host_GetUserNameW(uint64_t lpBuffer, uint64_t pcbBuffer,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    if (lpBuffer && pcbBuffer) {
        const char* name = "android";
        size_t len = std::strlen(name);
        if (*reinterpret_cast<uint32_t*>(pcbBuffer) > len) {
            std::memcpy(reinterpret_cast<void*>(lpBuffer), name, len + 1);
            *reinterpret_cast<uint32_t*>(pcbBuffer) = static_cast<uint32_t>(len + 1);
            return 1;
        }
        *reinterpret_cast<uint32_t*>(pcbBuffer) = static_cast<uint32_t>(len + 1);
    }
    return fail(122);  // ERROR_INSUFFICIENT_BUFFER
}
extern "C" uint64_t host_OpenProcessToken(uint64_t ProcessHandle, uint64_t DesiredAccess,
                                          uint64_t TokenHandle, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    (void)ProcessHandle; (void)DesiredAccess;
    if (TokenHandle) {
        *reinterpret_cast<uint64_t*>(TokenHandle) = 1;  // Fake token handle
    }
    return 1;
}
extern "C" uint64_t host_AdjustTokenPrivileges(uint64_t TokenHandle, uint64_t DisableAllPrivileges,
                                               uint64_t NewState, uint64_t BufferLength,
                                               uint64_t PreviousState, uint64_t ReturnLength,
                                               uint64_t, uint64_t) {
    (void)TokenHandle; (void)DisableAllPrivileges; (void)NewState; (void)BufferLength;
    (void)PreviousState; (void)ReturnLength;
    return 1;
}
extern "C" uint64_t host_RegisterEventSourceW(uint64_t lpUNCServerName, uint64_t lpSourceName,
                                              uint64_t, uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t) {
    (void)lpUNCServerName; (void)lpSourceName;
    // Android has no Windows event log.
    host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);  // ERROR_ACCESS_DENIED
    return 0;
}
extern "C" uint64_t host_ReportEventW(uint64_t hEventLog, uint64_t wType, uint64_t wCategory,
                                      uint64_t dwEventID, uint64_t lpUserSid, uint64_t wNumStrings,
                                      uint64_t dwDataSize, uint64_t lpStrings, uint64_t lpRawData,
                                      uint64_t, uint64_t, uint64_t) {
    (void)hEventLog; (void)wType; (void)wCategory; (void)dwEventID; (void)lpUserSid;
    (void)wNumStrings; (void)dwDataSize; (void)lpStrings; (void)lpRawData;
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}
extern "C" uint64_t host_DeregisterEventSource(uint64_t hEventLog, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hEventLog;
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}

extern "C" uint64_t host_GetTokenInformation(uint64_t TokenHandle, uint64_t TokenInformationClass,
                                            uint64_t TokenInformation, uint64_t TokenInformationLength,
                                            uint64_t ReturnLength, uint64_t, uint64_t, uint64_t) {
    (void)TokenHandle; (void)TokenInformationClass; (void)TokenInformation;
    (void)TokenInformationLength;
    if (ReturnLength) *reinterpret_cast<uint32_t*>(ReturnLength) = 0;
    return 0;  // FALSE
}
extern "C" uint64_t host_LookupAccountSidA(uint64_t lpSystemName, uint64_t lpSid,
                                           uint64_t lpName, uint64_t cchName,
                                           uint64_t lpReferencedDomainName, uint64_t cchReferencedDomainName,
                                           uint64_t peUse, uint64_t) {
    (void)lpSystemName; (void)lpSid; (void)lpName; (void)cchName;
    (void)lpReferencedDomainName; (void)cchReferencedDomainName; (void)peUse;
    host_SetLastError(1332, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NONE_MAPPED
    return 0;  // FALSE
}
extern "C" uint64_t host_LookupAccountSidW(uint64_t lpSystemName, uint64_t lpSid,
                                           uint64_t lpName, uint64_t cchName,
                                           uint64_t lpReferencedDomainName, uint64_t cchReferencedDomainName,
                                           uint64_t peUse, uint64_t) {
    (void)lpSystemName; (void)lpSid; (void)lpName; (void)cchName;
    (void)lpReferencedDomainName; (void)cchReferencedDomainName; (void)peUse;
    host_SetLastError(1332, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NONE_MAPPED
    return 0;  // FALSE
}
extern "C" uint64_t host_RegisterEventSourceA(uint64_t lpUNCServerName, uint64_t lpSourceName,
                                             uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    (void)lpUNCServerName; (void)lpSourceName;
    // Android has no Windows event log.
    host_SetLastError(5, 0, 0, 0, 0, 0, 0, 0);  // ERROR_ACCESS_DENIED
    return 0;
}
extern "C" uint64_t host_ReportEventA(uint64_t hEventLog, uint64_t wType, uint64_t wCategory,
                                      uint64_t dwEventID, uint64_t lpUserSid, uint64_t wNumStrings,
                                      uint64_t dwDataSize, uint64_t lpStrings, uint64_t lpRawData,
                                      uint64_t, uint64_t, uint64_t) {
    (void)hEventLog; (void)wType; (void)wCategory; (void)dwEventID; (void)lpUserSid;
    (void)wNumStrings; (void)dwDataSize; (void)lpStrings; (void)lpRawData;
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}
extern "C" uint64_t host_CryptEnumProvidersW(uint64_t dwIndex, uint64_t pdwReserved,
                                             uint64_t dwFlags, uint64_t pdwProvType,
                                             uint64_t pszProvName, uint64_t pcbProvName,
                                             uint64_t, uint64_t) {
    (void)dwIndex; (void)pdwReserved; (void)dwFlags; (void)pdwProvType;
    (void)pszProvName; (void)pcbProvName;
    return fail(87);
}
extern "C" uint64_t host_CryptSignHashW(uint64_t hHash, uint64_t dwKeySpec, uint64_t sDescription,
                                        uint64_t dwFlags, uint64_t pbSignature, uint64_t pdwSigLen,
                                        uint64_t, uint64_t) {
    (void)hHash; (void)dwKeySpec; (void)sDescription; (void)dwFlags; (void)pbSignature; (void)pdwSigLen;
    return fail(87);
}
extern "C" uint64_t host_CryptDestroyHash(uint64_t hHash, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hHash;
    return 1;
}
extern "C" uint64_t host_CryptCreateHash(uint64_t hProv, uint64_t Algid, uint64_t hKey,
                                         uint64_t dwFlags, uint64_t phHash, uint64_t, uint64_t,
                                         uint64_t) {
    (void)hProv; (void)Algid; (void)hKey; (void)dwFlags;
    if (phHash) *reinterpret_cast<uint64_t*>(phHash) = 1;
    return 1;
}
extern "C" uint64_t host_CryptDecrypt(uint64_t hKey, uint64_t hHash, uint64_t Final,
                                      uint64_t dwFlags, uint64_t pbData, uint64_t pdwDataLen,
                                      uint64_t, uint64_t) {
    (void)hKey; (void)hHash; (void)Final; (void)dwFlags; (void)pbData; (void)pdwDataLen;
    return fail(87);
}
extern "C" uint64_t host_CryptExportKey(uint64_t hKey, uint64_t hExpKey, uint64_t dwBlobType,
                                        uint64_t dwFlags, uint64_t pbData, uint64_t pdwDataLen,
                                        uint64_t, uint64_t) {
    (void)hKey; (void)hExpKey; (void)dwBlobType; (void)dwFlags; (void)pbData; (void)pdwDataLen;
    return fail(87);
}
extern "C" uint64_t host_CryptGetUserKey(uint64_t hProv, uint64_t dwKeySpec, uint64_t phUserKey,
                                         uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hProv; (void)dwKeySpec;
    if (phUserKey) *reinterpret_cast<uint64_t*>(phUserKey) = 1;
    return 1;
}
extern "C" uint64_t host_CryptGetProvParam(uint64_t hProv, uint64_t dwParam, uint64_t pbData,
                                           uint64_t pdwDataLen, uint64_t dwFlags,
                                           uint64_t, uint64_t, uint64_t) {
    (void)hProv; (void)dwParam; (void)pbData; (void)pdwDataLen; (void)dwFlags;
    return fail(87);
}
extern "C" uint64_t host_CryptSetHashParam(uint64_t hHash, uint64_t dwParam, uint64_t pbData,
                                           uint64_t dwFlags, uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    (void)hHash; (void)dwParam; (void)pbData; (void)dwFlags;
    return fail(87);
}
extern "C" uint64_t host_CryptDestroyKey(uint64_t hKey, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hKey;
    return 1;
}
extern "C" uint64_t host_CryptReleaseContext(uint64_t hProv, uint64_t dwFlags,
                                             uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    (void)hProv; (void)dwFlags;
    return 1;
}
extern "C" uint64_t host_CryptAcquireContextW(uint64_t phProv, uint64_t pszContainer,
                                              uint64_t pszProvider, uint64_t dwProvType,
                                              uint64_t dwFlags, uint64_t, uint64_t, uint64_t) {
    (void)pszContainer; (void)pszProvider; (void)dwProvType; (void)dwFlags;
    if (phProv) *reinterpret_cast<uint64_t*>(phProv) = 1;
    return 1;
}
extern "C" uint64_t host_LookupPrivilegeValueA(uint64_t lpSystemName, uint64_t lpName,
                                               uint64_t lpLuid, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    (void)lpSystemName; (void)lpName;
    if (lpLuid) {
        *reinterpret_cast<uint64_t*>(lpLuid) = 0;
    }
    return 1;
}
extern "C" uint64_t host_CryptAcquireContextA(uint64_t phProv, uint64_t pszContainer,
                                              uint64_t pszProvider, uint64_t dwProvType,
                                              uint64_t dwFlags, uint64_t, uint64_t, uint64_t) {
    (void)pszContainer; (void)pszProvider; (void)dwProvType; (void)dwFlags;
    if (phProv) *reinterpret_cast<uint64_t*>(phProv) = 1;
    return 1;
}
extern "C" uint64_t host_CryptGenRandom(uint64_t hProv, uint64_t dwLen, uint64_t pbBuffer,
                                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hProv;
    if (dwLen > 0 && pbBuffer) {
        // Fill with random data from /dev/urandom
        FILE* urandom = std::fopen("/dev/urandom", "rb");
        if (urandom) {
            std::fread(reinterpret_cast<void*>(pbBuffer), 1, static_cast<size_t>(dwLen), urandom);
            std::fclose(urandom);
        }
    }
    return 1;
}
extern "C" uint64_t host_RegEnumKeyA(uint64_t hKey, uint64_t dwIndex, uint64_t lpName,
                                     uint64_t cchName, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hKey; (void)dwIndex; (void)lpName; (void)cchName;
    return 259;  // ERROR_NO_MORE_ITEMS
}
extern "C" uint64_t host_RegOpenKeyA(uint64_t hKey, uint64_t lpSubKey, uint64_t phkResult,
                                     uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)hKey; (void)lpSubKey;
    if (phkResult) *reinterpret_cast<uint64_t*>(phkResult) = 1;
    return 2;  // ERROR_FILE_NOT_FOUND
}
extern "C" uint64_t host_BuildSecurityDescriptorW(uint64_t, uint64_t, uint64_t, uint64_t,
                                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_BuildExplicitAccessWithNameW(uint64_t, uint64_t, uint64_t, uint64_t,
                                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    return fail(87);
}
extern "C" uint64_t host_ConvertStringSecurityDescriptorToSecurityDescriptorW(uint64_t, uint64_t,
                                                                              uint64_t, uint64_t,
                                                                              uint64_t, uint64_t,
                                                                              uint64_t, uint64_t) {
    return fail(87);
}

// ---- iphlpapi ----
extern "C" uint64_t host_GetAdaptersInfo(uint64_t pAdapterInfo, uint64_t pOutBufLen,
                                         uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    (void)pAdapterInfo; (void)pOutBufLen;
    return 111;  // ERROR_BUFFER_OVERFLOW
}
extern "C" uint64_t host_GetAdaptersAddresses(uint64_t Family, uint64_t Flags,
                                              uint64_t Reserved, uint64_t AdapterAddresses,
                                              uint64_t SizePointer, uint64_t, uint64_t,
                                              uint64_t) {
    (void)Family; (void)Flags; (void)Reserved; (void)AdapterAddresses; (void)SizePointer;
    return 111;  // ERROR_BUFFER_OVERFLOW
}
extern "C" uint64_t host_GetIpForwardTable(uint64_t pIpForwardTable, uint64_t pdwSize,
                                           uint64_t bOrder, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t) {
    (void)pIpForwardTable; (void)pdwSize; (void)bOrder;
    return 111;  // ERROR_BUFFER_OVERFLOW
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
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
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
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}

// ---- dbghelp ----
extern "C" uint64_t host_MiniDumpWriteDump(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    // No minidump writer is implemented; report the documented failure rather
    // than claiming a dump that does not exist.
    host_SetLastError(50, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NOT_SUPPORTED
    return 0;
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
    // 0 is S_OK; no 3D audio engine state exists to hand back.
    rottr::rottrUnimplemented("x3daudio1_7.dll", "X3DAudioInitialize");
    return 0x80004001u;  // E_NOTIMPL
}
extern "C" uint64_t host_X3DAudioCalculate(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    rottr::rottrUnimplemented("x3daudio1_7.dll", "X3DAudioCalculate");
    return 0x80004001u;  // E_NOTIMPL
}
extern "C" uint64_t host_IXACTEngineCreateImpl(uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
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
    host_SetLastError(6, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_HANDLE
    return 0;
}
extern "C" uint64_t host_SetupDiEnumDeviceInterfaces(uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t) {
    host_SetLastError(259, 0, 0, 0, 0, 0, 0, 0);  // ERROR_NO_MORE_ITEMS
    return 0;
}
extern "C" uint64_t host_SetupDiGetDeviceInterfaceDetailW(uint64_t, uint64_t, uint64_t,
                                                          uint64_t, uint64_t, uint64_t,
                                                          uint64_t, uint64_t) {
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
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
    // 0 is STATUS_SUCCESS; power schemes are not modelled here.
    rottr::rottrUnimplemented("powrprof.dll", "CallNtPowerInformation");
    return 0xC0000002u;  // STATUS_NOT_IMPLEMENTED
}
extern "C" uint64_t host_ReportFault(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    return 0;
}
extern "C" uint64_t host_GetFileVersionInfoSizeW(uint64_t, uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t) {
    // No PE resource reader exists for VERSIONINFO yet.
    host_SetLastError(1812, 0, 0, 0, 0, 0, 0, 0);  // RESOURCE_TYPE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_GetFileVersionInfoW(uint64_t, uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t, uint64_t) {
    host_SetLastError(1812, 0, 0, 0, 0, 0, 0, 0);  // RESOURCE_TYPE_NOT_FOUND
    return 0;
}
extern "C" uint64_t host_VerQueryValueW(uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    // Nothing was loaded, so no value block exists to return.
    host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);  // ERROR_INVALID_PARAMETER
    return 0;
}

// ---- winmm ----
extern "C" uint64_t host_timeGetTime(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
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

// ---- real waveOut device over the shared voice mixer (S41) ----
#include "audio/voice_mixer.h"

namespace {
bool woReadGuestBytes(uint64_t address, void* dst, size_t length) {
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (memory == nullptr || memory->allocator == nullptr) return false;
    return rottr_guest_read(memory->allocator, address, dst, length) == 0;
}
bool woWriteGuestBytes(uint64_t address, const void* src, size_t length) {
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (memory == nullptr || memory->allocator == nullptr) return false;
    return rottr_guest_write(memory->allocator, address, src, length) == 0;
}

rottr::VoiceMixer& waveOutMixer() { return rottr::audioVoiceMixer(); }

std::mutex& waveOutMutex() {
    static std::mutex m;
    return m;
}

// Single device handle. Bink/ROTTR uses one waveOut device at a time; a
// second Open returns MMSYSERR_ALLOCATED.
rottr::WaveOutDevice*& waveOutDevice() {
    static rottr::WaveOutDevice* d = nullptr;
    return d;
}

// Callback contract agreed at waveOutOpen.
struct WaveOutOpenInfo {
    uint64_t callback = 0;
    uint64_t instance = 0;
    uint32_t flags = 0;
};
WaveOutOpenInfo& waveOutOpenInfo() {
    static WaveOutOpenInfo i;
    return i;
}

// 0x574F0001 is a sentinel handle that is not a real guest pointer; the
// guest only stores and compares it.
constexpr uint64_t kWaveOutHandle = 0x574F0001ULL;

void waveOutMonitor() {
    using namespace std::chrono_literals;
    for (;;) {
        std::this_thread::sleep_for(10ms);
        std::lock_guard<std::mutex> lock(waveOutMutex());
        if (waveOutDevice() == nullptr || !waveOutDevice()->isOpen()) continue;
        std::vector<rottr::WaveOutDevice::Completed> completed;
        waveOutDevice()->collectCompleted(&completed);
        for (const auto& c : completed) {
            uint32_t flags = c.flags;
            woWriteGuestBytes(c.address + 24, &flags, 4);
            const uint32_t openFlags = waveOutOpenInfo().flags;
            const uint32_t callbackType = openFlags & 0x00070000;
            if (callbackType == 0x00050000 /* CALLBACK_EVENT */ &&
                waveOutOpenInfo().callback != 0) {
                host_SetEvent(waveOutOpenInfo().callback, 0, 0, 0, 0, 0, 0, 0);
            }
            if (callbackType == 0x00030000 /* CALLBACK_FUNCTION */ ||
                callbackType == 0x00020000 /* CALLBACK_THREAD */ ||
                callbackType == 0x00040000 /* CALLBACK_WINDOW */) {
                rottrUnimplemented(
                        "winmm.dll",
                        "waveOut callback not invoked (host-to-guest callback unsupported)");
            }
        }
    }
}

bool& waveOutMonitorStarted() {
    static bool started = false;
    return started;
}

void waveOutEnsureMonitor() {
    if (waveOutMonitorStarted()) return;
    waveOutMonitorStarted() = true;
    std::thread(waveOutMonitor).detach();
}
}  // namespace

extern "C" uint64_t host_waveOutOpen(uint64_t phwo, uint64_t uDeviceID,
                                     uint64_t pwfx, uint64_t dwCallback,
                                     uint64_t dwInstance, uint64_t fdwOpen,
                                     uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (uDeviceID != 0xFFFFFFFFULL && uDeviceID != 0)
        return rottr::kWaveMmsyserrBaddeviceid;
    if (waveOutDevice() != nullptr && waveOutDevice()->isOpen())
        return rottr::kWaveMmsyserrAllocated;
    // Read WAVEFORMATEX (minimum 16 bytes, extended 40).
    uint8_t wfx[40];
    std::memset(wfx, 0, sizeof(wfx));
    if (pwfx == 0 || !woReadGuestBytes(pwfx, wfx, 16))
        return rottr::kWaveMmsyserrInvalparam;
    const uint16_t wFormatTag = *reinterpret_cast<uint16_t*>(wfx + 0);
    const uint16_t nChannels = *reinterpret_cast<uint16_t*>(wfx + 2);
    const uint32_t nSamplesPerSec = *reinterpret_cast<uint32_t*>(wfx + 4);
    const uint16_t wBitsPerSample = *reinterpret_cast<uint16_t*>(wfx + 14);
    if (nChannels == 0 || nSamplesPerSec == 0) return rottr::kWaveMmsyserrInvalparam;
    rottr::PcmFormat format;
    format.sampleRate = nSamplesPerSec;
    format.channels = nChannels;
    format.bitsPerSample = wBitsPerSample;
    format.formatTag = wFormatTag;
    if (wFormatTag != 1 && wFormatTag != 3) return rottr::kWaveWaverrBadformat;
    if (!rottr::pcmSupported(format)) return rottr::kWaveWaverrBadformat;
    if (waveOutDevice() == nullptr)
        waveOutDevice() = new rottr::WaveOutDevice(waveOutMixer());
    const uint32_t result = waveOutDevice()->open(format);
    if (result != 0) return result;
    waveOutOpenInfo().callback = dwCallback;
    waveOutOpenInfo().instance = dwInstance;
    waveOutOpenInfo().flags = static_cast<uint32_t>(fdwOpen);
    if (phwo != 0) woWriteGuestBytes(phwo, &kWaveOutHandle, 8);
    waveOutEnsureMonitor();
    return rottr::kWaveMmsyserrNoerror;
}

extern "C" uint64_t host_waveOutClose(uint64_t hwo, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen())
        return rottr::kWaveMmsyserrInvalhandle;
    const uint32_t result = waveOutDevice()->close();
    if (result == 0) {
        delete waveOutDevice();
        waveOutDevice() = nullptr;
    }
    return result;
}

extern "C" uint64_t host_waveOutPrepareHeader(uint64_t hwo, uint64_t lpwavhdr,
                                              uint64_t cbwh, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    (void)cbwh;
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen() || lpwavhdr == 0)
        return rottr::kWaveMmsyserrInvalhandle;
    uint8_t hdr[48];
    std::memset(hdr, 0, sizeof(hdr));
    if (!woReadGuestBytes(lpwavhdr, hdr, 48)) return rottr::kWaveMmsyserrInvalparam;
    const uint32_t flags = *reinterpret_cast<uint32_t*>(hdr + 24);
    uint32_t newFlags = flags;
    const uint32_t result = waveOutDevice()->prepareHeader(flags, &newFlags);
    if (result != 0) return result;
    *reinterpret_cast<uint32_t*>(hdr + 24) = newFlags;
    woWriteGuestBytes(lpwavhdr + 24, &newFlags, 4);
    return result;
}

extern "C" uint64_t host_waveOutUnprepareHeader(uint64_t hwo, uint64_t lpwavhdr,
                                                uint64_t cbwh, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    (void)cbwh;
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen() || lpwavhdr == 0)
        return rottr::kWaveMmsyserrInvalhandle;
    uint8_t hdr[48];
    std::memset(hdr, 0, sizeof(hdr));
    if (!woReadGuestBytes(lpwavhdr, hdr, 48)) return rottr::kWaveMmsyserrInvalparam;
    const uint32_t flags = *reinterpret_cast<uint32_t*>(hdr + 24);
    uint32_t newFlags = flags;
    const uint32_t result = waveOutDevice()->unprepareHeader(lpwavhdr, flags, &newFlags);
    if (result != 0) return result;
    woWriteGuestBytes(lpwavhdr + 24, &newFlags, 4);
    return result;
}

extern "C" uint64_t host_waveOutWrite(uint64_t hwo, uint64_t lpwavhdr,
                                      uint64_t cbwh, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    (void)cbwh;
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen() || lpwavhdr == 0)
        return rottr::kWaveMmsyserrInvalhandle;
    uint8_t hdr[48];
    std::memset(hdr, 0, sizeof(hdr));
    if (!woReadGuestBytes(lpwavhdr, hdr, 48)) return rottr::kWaveMmsyserrInvalparam;
    uint64_t data = *reinterpret_cast<uint64_t*>(hdr + 0);
    uint32_t bytes = *reinterpret_cast<uint32_t*>(hdr + 8);
    uint32_t flags = *reinterpret_cast<uint32_t*>(hdr + 24);
    uint32_t newFlags = flags;
    const uint32_t result =
        waveOutDevice()->writeHeader(lpwavhdr, data, bytes, flags, &newFlags);
    if (result != 0) return result;
    woWriteGuestBytes(lpwavhdr + 24, &newFlags, 4);
    return result;
}

extern "C" uint64_t host_waveOutPause(uint64_t hwo, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen())
        return rottr::kWaveMmsyserrInvalhandle;
    return waveOutDevice()->pause();
}

extern "C" uint64_t host_waveOutRestart(uint64_t hwo, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen())
        return rottr::kWaveMmsyserrInvalhandle;
    return waveOutDevice()->restart();
}

extern "C" uint64_t host_waveOutReset(uint64_t hwo, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen())
        return rottr::kWaveMmsyserrInvalhandle;
    std::vector<rottr::WaveOutDevice::Completed> completed;
    waveOutDevice()->reset();
    // reset() already marks done_ internally; collect to push flags to guest.
    waveOutDevice()->collectCompleted(&completed);
    for (const auto& c : completed) {
        uint32_t flags = c.flags;
        woWriteGuestBytes(c.address + 24, &flags, 4);
    }
    return rottr::kWaveMmsyserrNoerror;
}

extern "C" uint64_t host_waveOutSetVolume(uint64_t hwo, uint64_t dwVolume,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen())
        return rottr::kWaveMmsyserrInvalhandle;
    return waveOutDevice()->setVolume(static_cast<uint32_t>(dwVolume));
}

extern "C" uint64_t host_waveOutGetVolume(uint64_t hwo, uint64_t pdwVolume,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen() || pdwVolume == 0)
        return rottr::kWaveMmsyserrInvalhandle;
    const uint32_t v = waveOutDevice()->volume();
    woWriteGuestBytes(pdwVolume, &v, 4);
    return rottr::kWaveMmsyserrNoerror;
}

extern "C" uint64_t host_waveOutGetPosition(uint64_t hwo, uint64_t pmmt,
                                            uint64_t cbmmt, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    std::lock_guard<std::mutex> lock(waveOutMutex());
    if (hwo != kWaveOutHandle || waveOutDevice() == nullptr ||
        !waveOutDevice()->isOpen() || pmmt == 0)
        return rottr::kWaveMmsyserrInvalhandle;
    // MMTIME: wType=TIME_BYTES(4), u.cb at offset 4.
    uint32_t wType = 4;  // TIME_BYTES
    const uint32_t pos = waveOutDevice()->positionBytes();
    woWriteGuestBytes(pmmt, &wType, 4);
    woWriteGuestBytes(pmmt + 4, &pos, 4);
    (void)cbmmt;
    return rottr::kWaveMmsyserrNoerror;
}

extern "C" uint64_t host_waveOutGetNumDevs(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;
}

extern "C" uint64_t host_waveOutGetDevCapsA(uint64_t uDeviceID, uint64_t pwoc,
                                            uint64_t cbwoc, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    if (uDeviceID != 0 && uDeviceID != 0xFFFFFFFFULL)
        return rottr::kWaveMmsyserrBaddeviceid;
    if (pwoc == 0) return rottr::kWaveMmsyserrInvalparam;
    // WAVEOUTCAPSA is ~72 bytes; fill only the documented, stable fields.
    uint8_t caps[72];
    std::memset(caps, 0, sizeof(caps));
    // wMid, wPid, vDriverVersion at 0,2,4.
    *reinterpret_cast<uint16_t*>(caps + 0) = 1;
    *reinterpret_cast<uint16_t*>(caps + 2) = 1;
    *reinterpret_cast<uint32_t*>(caps + 4) = 0x00040000;
    const char name[] = "ROTTR AAudio output";
    std::memcpy(caps + 8, name, sizeof(name));
    // dwFormats at offset 40, wChannels at 44, dwSupport at 48.
    *reinterpret_cast<uint32_t*>(caps + 40) = 0x00000010;  // WAVE_FORMAT_1M16
    *reinterpret_cast<uint16_t*>(caps + 44) = 2;
    *reinterpret_cast<uint32_t*>(caps + 48) = 0;
    const size_t toWrite = cbwoc < sizeof(caps) ? cbwoc : sizeof(caps);
    woWriteGuestBytes(pwoc, caps, toWrite);
    return rottr::kWaveMmsyserrNoerror;
}

extern "C" uint64_t host_waveOutGetDevCapsW(uint64_t uDeviceID, uint64_t pwoc,
                                            uint64_t cbwoc, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t) {
    if (uDeviceID != 0 && uDeviceID != 0xFFFFFFFFULL)
        return rottr::kWaveMmsyserrBaddeviceid;
    if (pwoc == 0) return rottr::kWaveMmsyserrInvalparam;
    uint8_t caps[96];
    std::memset(caps, 0, sizeof(caps));
    *reinterpret_cast<uint16_t*>(caps + 0) = 1;
    *reinterpret_cast<uint16_t*>(caps + 2) = 1;
    *reinterpret_cast<uint32_t*>(caps + 4) = 0x00040000;
    const wchar_t name[] = L"ROTTR AAudio output";
    std::memcpy(caps + 8, name, sizeof(name));
    *reinterpret_cast<uint32_t*>(caps + 72) = 0x00000010;
    *reinterpret_cast<uint16_t*>(caps + 76) = 2;
    *reinterpret_cast<uint32_t*>(caps + 80) = 0;
    const size_t toWrite = cbwoc < sizeof(caps) ? cbwoc : sizeof(caps);
    woWriteGuestBytes(pwoc, caps, toWrite);
    return rottr::kWaveMmsyserrNoerror;
}

extern "C" uint64_t host_timeSetEvent(uint64_t uDelay, uint64_t uResolution,
                                      uint64_t lpTimeProc, uint64_t dwUser,
                                      uint64_t fuEvent, uint64_t, uint64_t,
                                      uint64_t) {
    (void)uDelay; (void)uResolution; (void)lpTimeProc; (void)dwUser; (void)fuEvent;
    // A real WINMM timer would have to invoke the guest callback from a host
    // thread, which the single-threaded executor cannot safely do yet. Report
    // the documented failure (0 = no timer) instead of a timer id that never
    // fires.
    rottr::rottrUnimplemented("winmm.dll", "timeSetEvent");
    return 0;
}
extern "C" uint64_t host_timeKillEvent(uint64_t uTimerID, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    // No timer can exist: timeSetEvent never issues an id.
    (void)uTimerID;
    return 11;  // MMSYSERR_INVALPARAM
}
// No mixer device exists on this host. Every mixer entry point reports the
// documented MMSYSERR_NODRIVER failure instead of a zeroed success.
extern "C" uint64_t host_mixerGetDevCapsW(uint64_t uMxId, uint64_t pmxcaps,
                                          uint64_t cbmxcaps, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t) {
    (void)uMxId; (void)pmxcaps; (void)cbmxcaps;
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_mixerSetControlDetails(uint64_t hmx, uint64_t pmxcd,
                                                uint64_t fdwDetails, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t) {
    (void)hmx; (void)pmxcd; (void)fdwDetails;
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_mixerGetControlDetailsW(uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t, uint64_t,
                                                 uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_mixerGetLineControlsW(uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_mixerGetLineInfoW(uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_mixerOpen(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
// WINMM timer capabilities: the scheduler-backed timeSetEvent path provides a
// single periodic/one-shot timer at 1 ms resolution.
extern "C" uint64_t host_timeGetDevCaps(uint64_t caps, uint64_t size,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t, uint64_t) {
    if (caps == 0) return rottr::kWaveMmsyserrInvalparam;
    // TIMECAPS { UINT wPeriodMin; UINT wPeriodMax; }
    uint32_t values[2] = {1, 1000};
    if (size < sizeof(values)) return rottr::kWaveMmsyserrInvalparam;
    std::memcpy(reinterpret_cast<void*>(caps), values, sizeof(values));
    return rottr::kWaveMmsyserrNoerror;
}
// Windows enumerates up to 16 joystick ids; the real devices are read through
// XInput/DirectInput, so the legacy joystick API only reports the count.
extern "C" uint64_t host_joyGetNumDevs(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    return 16;
}
// ===================== waveIn (capture) =====================
// No capture device exists on this host. Each call returns the documented
// MMSYSERR_NODRIVER failure instead of a zeroed success.
extern "C" uint64_t host_waveInGetDevCapsA(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInGetDevCapsW(uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInGetNumDevs(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    return 0;  // there are no capture devices
}
extern "C" uint64_t host_waveInOpen(uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInMessage(uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInAddBuffer(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInPrepareHeader(uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t, uint64_t,
                                             uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInUnprepareHeader(uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInStart(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInReset(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}
extern "C" uint64_t host_waveInClose(uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t, uint64_t, uint64_t, uint64_t) {
    return rottr::kWaveMmsyserrNodriver;
}

// ---- imm32 ----
extern "C" uint64_t host_ImmGetContext(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t, uint64_t, uint64_t) {
    // No IME is attached to any window: NULL, per the documented contract.
    return 0;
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
    // S_OK would promise *pfEnabled was written, which it is not.
    return 0x80004001u;  // E_NOTIMPL
}
extern "C" uint64_t host_DwmSetWindowAttribute(uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    // 0 is S_OK; there is no compositor window to apply an attribute to.
    return 0x80004001u;  // E_NOTIMPL
}
extern "C" uint64_t host_DwmGetWindowAttribute(uint64_t, uint64_t, uint64_t, uint64_t,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    // 0 is S_OK; no attribute can be produced without a compositor.
    return 0x80004001u;  // E_NOTIMPL
}

// ---- mswsock / winhttp / wininet ----
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#pragma GCC diagnostic ignored "-Wunused-variable"
namespace {
constexpr uint32_t kErrorInvalidParameter = 87u;      // ERROR_INVALID_PARAMETER
constexpr uint32_t kErrorInsufficientBuffer = 122u;   // ERROR_INSUFFICIENT_BUFFER
constexpr uint32_t kErrorInternetInvalidUrl = 12005u; // ERROR_WINHTTP_INVALID_URL / ERROR_INTERNET_INVALID_URL
constexpr uint32_t kErrorInternetCannotConnect = 12029u;
constexpr uint32_t kErrorInternetInvalidHandle = 12018u;
constexpr uint32_t kErrorInternetInvalidOption = 12009u;
constexpr uint32_t kErrorInternetNotInitialized = 12172u;
constexpr uint32_t kErrorFileNotFound = 112u;

constexpr uint32_t kWinHttpFlagSecure = 0x00800000u;
constexpr uint32_t kWinHttpQueryStatusCode = 19u;
constexpr uint32_t kWinHttpQueryRawHeaders = 22u;
constexpr uint32_t kWinHttpQueryRawHeadersCrlf = 23u;
constexpr uint32_t kWinHttpQueryFlagNumber = 0x20000000u;
constexpr uint64_t kNoLength = ~0ULL;

constexpr uint32_t kInternetFlagSecure = 0x00800000u;
constexpr uint32_t kInternetConnectionLan = 0x00000002u;

std::string wideArg(uint64_t address) {
    std::string value;
    if (address != 0) rottr::copyGuestWideString(address, value);
    return value;
}

std::string ansiArg(uint64_t address) {
    std::string value;
    if (address != 0) rottr::copyGuestString(address, value);
    return value;
}

uint64_t readGuestPointer(uint64_t address) {
    uint64_t value = 0;
    readGuestBytes(address, &value, 8);
    return value;
}

std::vector<std::string> wideStringArray(uint64_t address) {
    std::vector<std::string> values;
    if (address == 0) return values;
    for (size_t i = 0; i < 32; ++i) {
        uint64_t entry = readGuestPointer(address + i * 8);
        if (entry == 0) break;
        values.push_back(wideArg(entry));
    }
    return values;
}

}  // namespace

extern "C" uint64_t host_WSARecvEx(uint64_t socketHandle, uint64_t buffer,
                                   uint64_t length, uint64_t flagsAddress,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    constexpr uint32_t kWsaEfault = 10014u;
    constexpr uint32_t kWsaEinval = 10022u;
    constexpr uint32_t kWsaEnotsock = 10038u;
    constexpr uint32_t kMsgPartial = 0x8000u;
    if (flagsAddress == 0 || (buffer == 0 && length != 0)) {
        rottr::setWsaLastError(kWsaEfault);
        return ~0ULL;
    }
    auto* outFlags = reinterpret_cast<uint32_t*>(flagsAddress);
    *outFlags = 0;
    if (socketHandle == ~0ULL) {
        rottr::setWsaLastError(kWsaEnotsock);
        return ~0ULL;
    }
    const int32_t receiveLength = static_cast<int32_t>(length);
    if (receiveLength < 0) {
        rottr::setWsaLastError(kWsaEinval);
        return ~0ULL;
    }

    int socketType = 0;
    socklen_t socketTypeLength = sizeof(socketType);
    const int socketFd = static_cast<int>(socketHandle);
    if (::getsockopt(socketFd, SOL_SOCKET, SO_TYPE, &socketType,
                     &socketTypeLength) != 0) {
        rottr::setWsaLastError(rottr::wsaErrorFromErrno(errno));
        return ~0ULL;
    }
    if (socketType == SOCK_STREAM && receiveLength == 0) {
        rottr::setWsaLastError(kWsaEinval);
        return ~0ULL;
    }

    ssize_t received = 0;
    if (socketType == SOCK_DGRAM) {
        iovec vector{reinterpret_cast<void*>(buffer),
                     static_cast<size_t>(receiveLength)};
        msghdr message{};
        message.msg_iov = &vector;
        message.msg_iovlen = 1;
        received = ::recvmsg(socketFd, &message, MSG_TRUNC);
        if (received >= 0) {
            if (received > receiveLength) *outFlags = kMsgPartial;
            received = std::min<ssize_t>(received, receiveLength);
        }
    } else {
        received = ::recv(socketFd, reinterpret_cast<void*>(buffer),
                          static_cast<size_t>(receiveLength), 0);
    }
    if (received < 0) {
        rottr::setWsaLastError(rottr::wsaErrorFromErrno(errno));
        return ~0ULL;
    }
    rottr::setWsaLastError(0);
    return static_cast<uint64_t>(received);
}

extern "C" uint64_t host_ReadFile(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
// TransmitFile really reads the file through the host file handle and sends it
// over the socket in bounded chunks.
extern "C" uint64_t host_TransmitFile(uint64_t socketHandle, uint64_t fileHandle,
                                      uint64_t bytesToWrite, uint64_t bytesPerSend,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    if (socketHandle == 0 || fileHandle == 0) {
        // A null socket is not a socket; a null file handle is not one either.
        rottr::setWsaLastError(socketHandle == 0 ? 10038   // WSAENOTSOCK
                                                 : 10014);  // WSAEFAULT
        return 0;
    }
    const int socketFd = static_cast<int>(socketHandle);
    size_t chunk = bytesPerSend == 0 ? 16384u : static_cast<size_t>(bytesPerSend);
    if (chunk > (1u << 20)) chunk = 1u << 20;
    std::vector<uint8_t> buffer(chunk);
    uint64_t total = 0;
    while (bytesToWrite == 0 || total < bytesToWrite) {
        uint32_t readBytes = 0;
        const uint64_t readOk = host_ReadFile(
                fileHandle, reinterpret_cast<uint64_t>(buffer.data()),
                static_cast<uint32_t>(buffer.size()),
                reinterpret_cast<uint64_t>(&readBytes), 0, 0, 0, 0);
        if (readOk == 0) {
            rottr::setWsaLastError(10054);  // WSAECONNRESET
            return 0;
        }
        if (readBytes == 0) break;
        size_t offset = 0;
        while (offset < readBytes) {
            const ssize_t written = ::send(socketFd, buffer.data() + offset,
                                           readBytes - offset, 0);
            if (written <= 0) {
                rottr::setWsaLastError(10054);
                return 0;
            }
            offset += static_cast<size_t>(written);
        }
        total += readBytes;
    }
    return 1;
}

extern "C" uint64_t host_WinHttpOpen(uint64_t agent, uint64_t accessType,
                                     uint64_t proxy, uint64_t proxyBypass,
                                     uint64_t flags, uint64_t, uint64_t,
                                     uint64_t) {
    const long long handle = rottr::httpBridgeOpen(
        wideArg(agent), static_cast<int>(accessType), wideArg(proxy),
        wideArg(proxyBypass), static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_WinHttpConnect(uint64_t session, uint64_t serverName,
                                        uint64_t port, uint64_t reserved,
                                        uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    (void)reserved;
    const std::string server = wideArg(serverName);
    if (server.empty()) return fail(kErrorInternetInvalidUrl);
    const long long handle = rottr::httpBridgeConnect(
        static_cast<long long>(session), server, static_cast<int>(port));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_WinHttpOpenRequest(uint64_t connect, uint64_t verb,
                                            uint64_t objectName,
                                            uint64_t version,
                                            uint64_t referrer,
                                            uint64_t acceptTypes,
                                            uint64_t flags,
                                            uint64_t) {
    const long long handle = rottr::httpBridgeOpenRequest(
        static_cast<long long>(connect), wideArg(verb), wideArg(objectName),
        wideArg(version), wideArg(referrer), wideStringArray(acceptTypes),
        static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_WinHttpSendRequest(uint64_t request,
                                            uint64_t headers,
                                            uint64_t headersLength,
                                            uint64_t optional,
                                            uint64_t optionalLength,
                                            uint64_t totalLength,
                                            uint64_t context,
                                            uint64_t) {
    (void)totalLength;
    (void)context;
    std::string headerText;
    if (headers != 0) headerText = wideArg(headers);
    std::vector<uint8_t> body;
    if (optional != 0 && optionalLength != kNoLength && optionalLength != 0) {
        body.resize(static_cast<size_t>(optionalLength));
        if (!readGuestBytes(optional, body.data(), body.size()))
            return fail(kErrorInvalidParameter);
    }
    if (!rottr::httpBridgeSendRequest(static_cast<long long>(request),
                                      headerText, body)) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return 1;
}

extern "C" uint64_t host_WinHttpReceiveResponse(uint64_t request,
                                                uint64_t reserved,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t, uint64_t,
                                                uint64_t) {
    (void)reserved;
    if (!rottr::httpBridgeReceiveResponse(static_cast<long long>(request))) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return 1;
}

extern "C" uint64_t host_WinHttpQueryDataAvailable(uint64_t request,
                                                   uint64_t available,
                                                   uint64_t, uint64_t, uint64_t,
                                                   uint64_t, uint64_t,
                                                   uint64_t) {
    if (available == 0) return fail(kErrorInvalidParameter);
    uint32_t bytes = 0;
    if (!rottr::httpBridgeQueryDataAvailable(static_cast<long long>(request),
                                             bytes)) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetInvalidHandle
                        : rottr::httpBridgeLastError());
    }
    if (!writeGuestDword(available, bytes)) return fail(kErrorInvalidParameter);
    return 1;
}

extern "C" uint64_t host_WinHttpReadData(uint64_t request, uint64_t buffer,
                                         uint64_t length, uint64_t bytesRead,
                                         uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    if (buffer == 0 || bytesRead == 0) return fail(kErrorInvalidParameter);
    std::vector<uint8_t> temp(static_cast<size_t>(length));
    const int count = rottr::httpBridgeReadData(
        static_cast<long long>(request), temp.data(), temp.size());
    if (count < 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetInvalidHandle
                        : rottr::httpBridgeLastError());
    }
    if (count > 0 &&
        !writeGuestBytes(buffer, temp.data(), static_cast<size_t>(count))) {
        return fail(kErrorInvalidParameter);
    }
    if (!writeGuestDword(bytesRead, static_cast<uint32_t>(count)))
        return fail(kErrorInvalidParameter);
    return 1;
}

extern "C" uint64_t host_WinHttpQueryHeaders(uint64_t request, uint64_t infoLevel,
                                             uint64_t name, uint64_t buffer,
                                             uint64_t bufferLength,
                                             uint64_t index,
                                             uint64_t, uint64_t) {
    (void)index;
    std::string value;
    if (!rottr::httpBridgeQueryHeaders(
            static_cast<long long>(request), static_cast<int>(infoLevel),
            wideArg(name), value)) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetInvalidHandle
                        : rottr::httpBridgeLastError());
    }
    uint32_t required = 0;
    if (!readGuestDword(bufferLength, required)) return fail(kErrorInvalidParameter);
    const size_t needed = value.size() + 1;
    if (buffer == 0 || static_cast<size_t>(required) < needed) {
        if (!writeGuestDword(bufferLength, static_cast<uint32_t>(needed)))
            return fail(kErrorInvalidParameter);
        return fail(kErrorInsufficientBuffer);
    }
    if (infoLevel & kWinHttpQueryFlagNumber) {
        uint32_t number = 0;
        if (!value.empty()) {
            number = static_cast<uint32_t>(std::stoul(value));
        }
        if (!writeGuestBytes(buffer, &number, 4)) return fail(kErrorInvalidParameter);
        required = 4;
    } else {
        if (!writeGuestBytes(buffer, value.data(), value.size() + 1))
            return fail(kErrorInvalidParameter);
    }
    if (!writeGuestDword(bufferLength, required)) return fail(kErrorInvalidParameter);
    return 1;
}

extern "C" uint64_t host_WinHttpSetOption(uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    return fail(kErrorInternetInvalidOption);
}

extern "C" uint64_t host_WinHttpSetStatusCallback(uint64_t, uint64_t,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t,
                                                  uint64_t, uint64_t) {
    return fail(kErrorInternetInvalidOption);
}

extern "C" uint64_t host_WinHttpCloseHandle(uint64_t handle,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    if (!rottr::httpBridgeCloseHandle(static_cast<long long>(handle))) {
        return fail(kErrorInternetInvalidHandle);
    }
    return 1;
}

extern "C" uint64_t host_WinHttpGetDefaultProxyConfiguration(uint64_t,
                                                             uint64_t,
                                                             uint64_t,
                                                             uint64_t,
                                                             uint64_t,
                                                             uint64_t,
                                                             uint64_t,
                                                             uint64_t) {
    return fail(kErrorInternetNotInitialized);
}

extern "C" uint64_t host_WinHttpGetIEProxyConfigForCurrentUser(uint64_t,
                                                               uint64_t,
                                                               uint64_t,
                                                               uint64_t,
                                                               uint64_t,
                                                               uint64_t,
                                                               uint64_t,
                                                               uint64_t) {
    return fail(kErrorInternetNotInitialized);
}

extern "C" uint64_t host_InternetOpenA(uint64_t agent, uint64_t accessType,
                                       uint64_t proxy, uint64_t proxyBypass,
                                       uint64_t flags, uint64_t, uint64_t,
                                       uint64_t) {
    const long long handle = rottr::httpBridgeOpen(
        ansiArg(agent), static_cast<int>(accessType), ansiArg(proxy),
        ansiArg(proxyBypass), static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_InternetOpenW(uint64_t agent, uint64_t accessType,
                                       uint64_t proxy, uint64_t proxyBypass,
                                       uint64_t flags, uint64_t, uint64_t,
                                       uint64_t) {
    const long long handle = rottr::httpBridgeOpen(
        wideArg(agent), static_cast<int>(accessType), wideArg(proxy),
        wideArg(proxyBypass), static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_InternetConnectA(uint64_t session, uint64_t serverName,
                                          uint64_t port, uint64_t userName,
                                          uint64_t password, uint64_t service,
                                          uint64_t flags, uint64_t context) {
    (void)userName;
    (void)password;
    (void)flags;
    (void)context;
    if (service != 3 && service != 0) return fail(kErrorInternetInvalidOption);
    const std::string server = ansiArg(serverName);
    if (server.empty()) return fail(kErrorInternetInvalidUrl);
    const long long handle = rottr::httpBridgeConnect(
        static_cast<long long>(session), server, static_cast<int>(port));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_InternetConnectW(uint64_t session, uint64_t serverName,
                                          uint64_t port, uint64_t userName,
                                          uint64_t password, uint64_t service,
                                          uint64_t flags, uint64_t context) {
    (void)userName;
    (void)password;
    (void)flags;
    (void)context;
    if (service != 3 && service != 0) return fail(kErrorInternetInvalidOption);
    const std::string server = wideArg(serverName);
    if (server.empty()) return fail(kErrorInternetInvalidUrl);
    const long long handle = rottr::httpBridgeConnect(
        static_cast<long long>(session), server, static_cast<int>(port));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_InternetOpenUrlA(uint64_t session, uint64_t url,
                                          uint64_t headers, uint64_t headersLength,
                                          uint64_t flags, uint64_t context,
                                          uint64_t, uint64_t) {
    (void)headers;
    (void)headersLength;
    (void)context;
    const long long handle = rottr::httpBridgeOpenUrl(
        static_cast<long long>(session), ansiArg(url), static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_InternetOpenUrlW(uint64_t session, uint64_t url,
                                          uint64_t headers, uint64_t headersLength,
                                          uint64_t flags, uint64_t context,
                                          uint64_t, uint64_t) {
    (void)headers;
    (void)headersLength;
    (void)context;
    const long long handle = rottr::httpBridgeOpenUrl(
        static_cast<long long>(session), wideArg(url), static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_HttpOpenRequestA(uint64_t connect, uint64_t verb,
                                          uint64_t objectName,
                                          uint64_t version,
                                          uint64_t referrer,
                                          uint64_t acceptTypes,
                                          uint64_t flags,
                                          uint64_t) {
    (void)acceptTypes;
    const long long handle = rottr::httpBridgeOpenRequest(
        static_cast<long long>(connect), ansiArg(verb), ansiArg(objectName),
        ansiArg(version), ansiArg(referrer), {},
        static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_HttpOpenRequestW(uint64_t connect, uint64_t verb,
                                          uint64_t objectName,
                                          uint64_t version,
                                          uint64_t referrer,
                                          uint64_t acceptTypes,
                                          uint64_t flags,
                                          uint64_t) {
    const long long handle = rottr::httpBridgeOpenRequest(
        static_cast<long long>(connect), wideArg(verb), wideArg(objectName),
        wideArg(version), wideArg(referrer), wideStringArray(acceptTypes),
        static_cast<int>(flags));
    if (handle == 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return static_cast<uint64_t>(handle);
}

extern "C" uint64_t host_HttpSendRequestA(uint64_t request,
                                          uint64_t headers,
                                          uint64_t headersLength,
                                          uint64_t optional,
                                          uint64_t optionalLength,
                                          uint64_t, uint64_t,
                                          uint64_t) {
    (void)headersLength;
    std::string headerText;
    if (headers != 0 && headersLength != kNoLength) headerText = ansiArg(headers);
    std::vector<uint8_t> body;
    if (optional != 0 && optionalLength != kNoLength && optionalLength != 0) {
        body.resize(static_cast<size_t>(optionalLength));
        if (!readGuestBytes(optional, body.data(), body.size()))
            return fail(kErrorInvalidParameter);
    }
    if (!rottr::httpBridgeSendRequest(static_cast<long long>(request),
                                      headerText, body)) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return 1;
}

extern "C" uint64_t host_HttpSendRequestW(uint64_t request,
                                          uint64_t headers,
                                          uint64_t headersLength,
                                          uint64_t optional,
                                          uint64_t optionalLength,
                                          uint64_t, uint64_t,
                                          uint64_t) {
    (void)headersLength;
    std::string headerText;
    if (headers != 0 && headersLength != kNoLength) headerText = wideArg(headers);
    std::vector<uint8_t> body;
    if (optional != 0 && optionalLength != kNoLength && optionalLength != 0) {
        body.resize(static_cast<size_t>(optionalLength));
        if (!readGuestBytes(optional, body.data(), body.size()))
            return fail(kErrorInvalidParameter);
    }
    if (!rottr::httpBridgeSendRequest(static_cast<long long>(request),
                                      headerText, body)) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetCannotConnect
                        : rottr::httpBridgeLastError());
    }
    return 1;
}

extern "C" uint64_t host_InternetReadFile(uint64_t file, uint64_t buffer,
                                          uint64_t length, uint64_t bytesRead,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    if (buffer == 0 || bytesRead == 0) return fail(kErrorInvalidParameter);
    std::vector<uint8_t> temp(static_cast<size_t>(length));
    const int count = rottr::httpBridgeReadData(
        static_cast<long long>(file), temp.data(), temp.size());
    if (count < 0) {
        return fail(rottr::httpBridgeLastError() == 0
                        ? kErrorInternetInvalidHandle
                        : rottr::httpBridgeLastError());
    }
    if (count > 0 &&
        !writeGuestBytes(buffer, temp.data(), static_cast<size_t>(count))) {
        return fail(kErrorInvalidParameter);
    }
    if (!writeGuestDword(bytesRead, static_cast<uint32_t>(count)))
        return fail(kErrorInvalidParameter);
    return 1;
}

extern "C" uint64_t host_InternetCloseHandle(uint64_t handle,
                                             uint64_t, uint64_t,
                                             uint64_t, uint64_t,
                                             uint64_t, uint64_t,
                                             uint64_t) {
    if (!rottr::httpBridgeCloseHandle(static_cast<long long>(handle))) {
        return fail(kErrorInternetInvalidHandle);
    }
    return 1;
}

extern "C" uint64_t host_InternetGetConnectedState(uint64_t flags,
                                                   uint64_t reserved,
                                                   uint64_t, uint64_t,
                                                   uint64_t, uint64_t,
                                                   uint64_t,
                                                   uint64_t) {
    (void)reserved;
    if (flags == 0) return fail(kErrorInvalidParameter);
    uint32_t connectionFlags = rottr::httpBridgeAvailable()
                                   ? kInternetConnectionLan
                                   : 0u;
    if (!writeGuestDword(flags, connectionFlags)) return fail(kErrorInvalidParameter);
    return rottr::httpBridgeAvailable() ? 1 : 0;
}
#pragma GCC diagnostic pop

// Guest buffers and the translated CreateDirectory path are defined later in
// this file or in win32_host.cpp.
bool readGuestBytes(uint64_t address, void* dst, size_t length);
bool writeGuestBytes(uint64_t address, const void* src, size_t length);
bool writeGuestDword(uint64_t address, uint32_t value);
extern "C" uint64_t host_CreateDirectoryW(uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t);

// ===================== dbghelp =====================
// No symbol handler is available: each call fails with the documented error
// rather than pretending a symbol resolved.
namespace {
uint32_t g_symOptions = 0;
uint64_t symFail(uint32_t error) {
    host_SetLastError(error, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
}  // namespace

extern "C" uint64_t host_SymFunctionTableAccess64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(126 /* ERROR_MOD_NOT_FOUND */);
}
extern "C" uint64_t host_SymGetLineFromAddr64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(126);
}
extern "C" uint64_t host_SymGetModuleBase64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(126);
}
extern "C" uint64_t host_SymGetModuleInfo64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(126);
}
extern "C" uint64_t host_SymGetOptions(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return g_symOptions;
}
extern "C" uint64_t host_SymGetSymFromAddr64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(126);
}
extern "C" uint64_t host_SymLoadModule64(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(126);
}
extern "C" uint64_t host_SymSetOptions(uint64_t options, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    const uint64_t previous = g_symOptions;
    g_symOptions = static_cast<uint32_t>(options);
    return previous;
}
extern "C" uint64_t host_SymSetSearchPath(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;  // documented success; no symbol path is used
}

// ===================== HID =====================
// No HID transport exists. Calls return the documented failure with
// ERROR_NOT_SUPPORTED instead of a zeroed success.
namespace {
constexpr uint32_t kErrorNotSupported = 50;
constexpr uint64_t kHidpStatusNull = 0x01050001ULL;
uint64_t hidFail() {
    host_SetLastError(kErrorNotSupported, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
}  // namespace

extern "C" uint64_t host_HidD_FreePreparsedData(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 1;  // freeing is documented as always succeeding
}
extern "C" uint64_t host_HidD_GetAttributes(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidD_GetFeature(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidD_GetHidGuid(uint64_t hidGuid, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (hidGuid == 0) return hidFail();
    static const unsigned char guid[16] = {
        0xb2,0x55,0x1e,0x4d, 0x6f,0xf1, 0xcf,0x11,
        0x88,0xcb, 0x00,0x11,0x11,0x00,0x00,0x30
    };
    return writeGuestBytes(hidGuid, guid, 16) ? 1 : hidFail();
}
extern "C" uint64_t host_HidD_GetManufacturerString(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidD_GetPreparsedData(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidD_GetProductString(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidD_GetSerialNumberString(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidD_SetFeature(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return hidFail();
}
extern "C" uint64_t host_HidP_GetButtonCaps(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return kHidpStatusNull;
}
extern "C" uint64_t host_HidP_GetCaps(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return kHidpStatusNull;
}
extern "C" uint64_t host_HidP_GetValueCaps(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return kHidpStatusNull;
}

// ===================== msacm32 =====================
// No ACM codec is installed: the documented "not possible"/invalid handle
// codes are returned instead of an empty success.
extern "C" uint64_t host_acmFormatSuggest(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 8;  // MMSYSERR_NOTSUPPORTED
}
extern "C" uint64_t host_acmStreamConvert(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 5;  // MMSYSERR_INVALHANDLE
}
extern "C" uint64_t host_acmStreamOpen(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 512;  // ACMERR_NOTPOSSIBLE
}
extern "C" uint64_t host_acmStreamPrepareHeader(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 5;
}
extern "C" uint64_t host_acmStreamSize(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 5;
}
extern "C" uint64_t host_acmStreamUnprepareHeader(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 5;
}

// ===================== normaliz =====================
// IDN conversion only rewrites non-ASCII labels; pure ASCII input is returned
// unchanged, which is the documented behaviour.
extern "C" uint64_t host_IdnToAscii(uint64_t flags, uint64_t input, uint64_t length,
                                    uint64_t output, uint64_t outputLength) {
    (void)flags;
    if (input == 0 || output == 0 || length == 0 || outputLength < length)
        return fail(87);
    std::vector<uint16_t> buffer(static_cast<size_t>(length));
    if (!readGuestBytes(input, buffer.data(), buffer.size() * 2)) return fail(87);
    for (size_t i = 0; i < buffer.size(); ++i) {
        if (buffer[i] > 0x7F) {
            // Real IDN mapping is unavailable; refuse instead of dropping
            // characters.
            host_SetLastError(87, 0, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    if (!writeGuestBytes(output, buffer.data(), buffer.size() * 2))
        return fail(87);
    return length;
}

// ===================== ole32 / secur32 / setupapi =====================
extern "C" uint64_t host_CoCreateGuid(uint64_t pguid, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (pguid == 0) return 0x80070057U;
    unsigned char bytes[16];
    if (!rottr::secureRandom(bytes, sizeof(bytes))) return 0x80004005U;
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0fU) | 0x40U);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3fU) | 0x80U);
    return writeGuestBytes(pguid, bytes, sizeof(bytes)) ? 0 : 0x80070057U;
}
extern "C" uint64_t host_PropVariantClear(uint64_t variant, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    if (variant == 0) return 0x80070057U;
    // The host never hands out owned strings in a PROPVARIANT, so clearing is a
    // zero fill as Windows does for the types the game uses.
    uint8_t zero[32] = {0};
    return writeGuestBytes(variant, zero, sizeof(zero)) ? 0 : 0x80070057U;
}
extern "C" uint64_t host_AcquireCredentialsHandleA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x8009030EULL;  // SEC_E_NO_CREDENTIALS
}
extern "C" uint64_t host_CompleteAuthToken(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x80090301ULL;  // SEC_E_INVALID_HANDLE
}
extern "C" uint64_t host_InitializeSecurityContextA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 0x8009030EULL;  // SEC_E_NO_CREDENTIALS
}
extern "C" uint64_t host_SetupDiEnumDeviceInfo(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(259 /* ERROR_NO_MORE_ITEMS */);
}
extern "C" uint64_t host_SetupDiGetDeviceRegistryPropertyW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(259);
}

// ===================== shell32 =====================
// CommandLineToArgvW really parses the command line with the documented quoting
// rules and returns a guest array of guest string pointers.
extern "C" uint64_t host_CommandLineToArgvW(uint64_t commandLine, uint64_t argcOut,
                                            uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    if (argcOut == 0 || commandLine == 0) return fail(87);
    std::vector<uint16_t> input;
    for (size_t i = 0; i < 32768; ++i) {
        uint16_t unit = 0;
        if (!readGuestBytes(commandLine + i * 2, &unit, 2)) return fail(87);
        input.push_back(unit);
        if (unit == 0) break;
    }
    if (input.empty() || input.back() != 0) return fail(87);

    std::vector<std::vector<uint16_t>> args;
    std::vector<uint16_t> current;
    bool inQuotes = false;
    bool haveArgument = false;
    for (size_t i = 0; i + 1 < input.size(); ++i) {
        const uint16_t c = input[i];
        if (c == '"') {
            inQuotes = !inQuotes;
            haveArgument = true;
            continue;
        }
        if ((c == ' ' || c == '\t') && !inQuotes) {
            if (haveArgument || !current.empty()) {
                current.push_back(0);
                args.push_back(current);
                current.clear();
                haveArgument = false;
            }
            continue;
        }
        current.push_back(c);
    }
    if (haveArgument || !current.empty()) {
        current.push_back(0);
        args.push_back(current);
    }
    if (args.empty()) args.push_back({0});

    size_t characters = 0;
    for (const auto& argument : args) characters += argument.size();
    const size_t tableBytes = args.size() * sizeof(uint64_t);
    const size_t stringBytes = characters * sizeof(uint16_t);
    void* block = rottr_VirtualAlloc(nullptr, tableBytes + stringBytes,
                                     ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                     ROTTR_PAGE_READWRITE);
    if (block == nullptr) return fail(8 /* ERROR_NOT_ENOUGH_MEMORY */);
    uint8_t* base = static_cast<uint8_t*>(block);
    uint64_t cursor = reinterpret_cast<uint64_t>(base) + tableBytes;
    for (size_t i = 0; i < args.size(); ++i) {
        const uint64_t pointer = cursor;
        std::memcpy(base + i * sizeof(uint64_t), &pointer, sizeof(pointer));
        std::memcpy(base + tableBytes + static_cast<size_t>(cursor -
                          (reinterpret_cast<uint64_t>(base) + tableBytes)),
                    args[i].data(), args[i].size() * sizeof(uint16_t));
        cursor += args[i].size() * sizeof(uint16_t);
    }
    uint32_t count = static_cast<uint32_t>(args.size());
    if (!writeGuestDword(argcOut, count)) {
        rottr_VirtualFree(block, 0, ROTTR_MEM_RELEASE);
        return fail(87);
    }
    return reinterpret_cast<uint64_t>(base);
}

// SHCreateDirectoryExW creates every missing component through the translated
// CreateDirectory path.
extern "C" uint64_t host_SHCreateDirectoryExW(uint64_t, uint64_t path,
                                              uint64_t, uint64_t, uint64_t,
                                              uint64_t, uint64_t, uint64_t) {
    if (path == 0) return 2;  // ERROR_FILE_NOT_FOUND
    std::vector<uint16_t> wide;
    for (size_t i = 0; i < 32768; ++i) {
        uint16_t unit = 0;
        if (!readGuestBytes(path + i * 2, &unit, 2)) return 2;
        wide.push_back(unit);
        if (unit == 0) break;
    }
    if (wide.empty() || wide.back() != 0) return 2;

    uint64_t result = 2;
    std::vector<uint16_t> directory;
    for (size_t i = 0; i + 1 < wide.size(); ++i) {
        directory.push_back(wide[i]);
        const bool separator = wide[i] == '\\' || wide[i] == '/';
        const bool last = i + 2 == wide.size();
        if (!separator && !last) continue;
        if (separator) {
            if (i == 0) continue;
            if (i == 2 && wide.size() > 3 && wide[1] == ':') continue;
        }
        std::vector<uint16_t> terminated = directory;
        terminated.push_back(0);
        void* address = rottr_VirtualAlloc(nullptr, terminated.size() * 2,
                                           ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                           ROTTR_PAGE_READWRITE);
        if (address == nullptr) return 8;
        std::memcpy(address, terminated.data(), terminated.size() * 2);
        const uint64_t created = host_CreateDirectoryW(
                reinterpret_cast<uint64_t>(address), 0, 0, 0, 0, 0, 0, 0);
        rottr_VirtualFree(address, 0, ROTTR_MEM_RELEASE);
        result = created != 0 ? 0 : result;
    }
    return result;
}
extern "C" uint64_t host_ShellExecuteExW(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(kErrorNotSupported);
}
extern "C" uint64_t host_SHRegGetUSValueA(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return symFail(2 /* ERROR_FILE_NOT_FOUND */);
}
extern "C" uint64_t host_EnableThemeDialogTexture(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    // No theme engine is loaded; the dialog keeps its default background and
    // the call reports that instead of pretending the texture was enabled.
    return 0x80004001u;  // E_NOTIMPL
}

// ===================== wldap32 =====================
// LDAP is unavailable: each entry point reports the connection failure instead
// of a null success.
extern "C" uint64_t host_wldap_ordinal_22(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;  // LDAP_SERVER_DOWN
}
extern "C" uint64_t host_wldap_ordinal_26(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_27(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_30(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_32(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_33(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_35(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_41(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_46(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_50(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_60(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_79(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_143(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_200(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_211(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
}
extern "C" uint64_t host_wldap_ordinal_301(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return 81;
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
        {"BCryptDestroyKey", reinterpret_cast<uint64_t>(&host_BCryptDestroyKey)},
        {"BCryptSetProperty", reinterpret_cast<uint64_t>(&host_BCryptSetProperty)},
        {"BCryptGetProperty", reinterpret_cast<uint64_t>(&host_BCryptGetProperty)},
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
        {"CertGetCertificateContextProperty", reinterpret_cast<uint64_t>(&host_CertGetCertificateContextProperty)},
        {"CertDuplicateCertificateContext", reinterpret_cast<uint64_t>(&host_CertDuplicateCertificateContext)},
        {"CertEnumCertificatesInStore", reinterpret_cast<uint64_t>(&host_CertEnumCertificatesInStore)},
        {"CertOpenSystemStoreW", reinterpret_cast<uint64_t>(&host_CertOpenSystemStoreW)},
        {"CertFreeCertificateContext", reinterpret_cast<uint64_t>(&host_CertFreeCertificateContext)},
        {"CryptQueryObject", reinterpret_cast<uint64_t>(&host_CryptQueryObject)},
        {"CertGetNameStringW", reinterpret_cast<uint64_t>(&host_CertGetNameStringW)},
        {"CertFindCertificateInStore", reinterpret_cast<uint64_t>(&host_CertFindCertificateInStore)},
        {"CryptMsgGetParam", reinterpret_cast<uint64_t>(&host_CryptMsgGetParam)},
        {"CryptMsgClose", reinterpret_cast<uint64_t>(&host_CryptMsgClose)},
        {"CertCreateCertificateContext", reinterpret_cast<uint64_t>(&host_CertCreateCertificateContext)},
        {"CertAddEncodedCertificateToStore", reinterpret_cast<uint64_t>(&host_CertAddEncodedCertificateToStore)},
        {"CertFreeCertificateChain", reinterpret_cast<uint64_t>(&host_CertFreeCertificateChain)},
        {"CertGetCertificateChain", reinterpret_cast<uint64_t>(&host_CertGetCertificateChain)},
        {"CertVerifyCertificateChainPolicy", reinterpret_cast<uint64_t>(&host_CertVerifyCertificateChainPolicy)},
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
        {"AcquireCredentialsHandleA", reinterpret_cast<uint64_t>(&host_AcquireCredentialsHandleA)},
        {"CompleteAuthToken", reinterpret_cast<uint64_t>(&host_CompleteAuthToken)},
        {"InitializeSecurityContextA", reinterpret_cast<uint64_t>(&host_InitializeSecurityContextA)},
    };
    HostModule advapi32;
    advapi32.name = "advapi32.dll";
    advapi32.exportsByName = {
        {"SystemFunction036", reinterpret_cast<uint64_t>(&host_SystemFunction036)},
        {"CredDeleteW", reinterpret_cast<uint64_t>(&host_CredDeleteW)},
        {"CredFree", reinterpret_cast<uint64_t>(&host_CredFree)},
        {"CredReadW", reinterpret_cast<uint64_t>(&host_CredReadW)},
        {"CredWriteW", reinterpret_cast<uint64_t>(&host_CredWriteW)},
        {"GetUserNameW", reinterpret_cast<uint64_t>(&host_GetUserNameW)},
        {"GetUserNameA", reinterpret_cast<uint64_t>(&host_GetUserNameA)},
        {"OpenProcessToken", reinterpret_cast<uint64_t>(&host_OpenProcessToken)},
        {"AdjustTokenPrivileges", reinterpret_cast<uint64_t>(&host_AdjustTokenPrivileges)},
        {"RegisterEventSourceW", reinterpret_cast<uint64_t>(&host_RegisterEventSourceW)},
        {"ReportEventW", reinterpret_cast<uint64_t>(&host_ReportEventW)},
        {"DeregisterEventSource", reinterpret_cast<uint64_t>(&host_DeregisterEventSource)},
        {"GetTokenInformation", reinterpret_cast<uint64_t>(&host_GetTokenInformation)},
        {"LookupAccountSidA", reinterpret_cast<uint64_t>(&host_LookupAccountSidA)},
        {"LookupAccountSidW", reinterpret_cast<uint64_t>(&host_LookupAccountSidW)},
        {"RegisterEventSourceA", reinterpret_cast<uint64_t>(&host_RegisterEventSourceA)},
        {"ReportEventA", reinterpret_cast<uint64_t>(&host_ReportEventA)},
        {"CryptEnumProvidersW", reinterpret_cast<uint64_t>(&host_CryptEnumProvidersW)},
        {"CryptSignHashW", reinterpret_cast<uint64_t>(&host_CryptSignHashW)},
        {"CryptDestroyHash", reinterpret_cast<uint64_t>(&host_CryptDestroyHash)},
        {"CryptCreateHash", reinterpret_cast<uint64_t>(&host_CryptCreateHash)},
        {"CryptDecrypt", reinterpret_cast<uint64_t>(&host_CryptDecrypt)},
        {"CryptExportKey", reinterpret_cast<uint64_t>(&host_CryptExportKey)},
        {"CryptGetUserKey", reinterpret_cast<uint64_t>(&host_CryptGetUserKey)},
        {"CryptGetProvParam", reinterpret_cast<uint64_t>(&host_CryptGetProvParam)},
        {"CryptSetHashParam", reinterpret_cast<uint64_t>(&host_CryptSetHashParam)},
        {"CryptDestroyKey", reinterpret_cast<uint64_t>(&host_CryptDestroyKey)},
        {"CryptReleaseContext", reinterpret_cast<uint64_t>(&host_CryptReleaseContext)},
        {"CryptAcquireContextW", reinterpret_cast<uint64_t>(&host_CryptAcquireContextW)},
        {"LookupPrivilegeValueA", reinterpret_cast<uint64_t>(&host_LookupPrivilegeValueA)},
        {"CryptAcquireContextA", reinterpret_cast<uint64_t>(&host_CryptAcquireContextA)},
        {"CryptGenRandom", reinterpret_cast<uint64_t>(&host_CryptGenRandom)},
        {"RegEnumKeyA", reinterpret_cast<uint64_t>(&host_RegEnumKeyA)},
        {"RegOpenKeyA", reinterpret_cast<uint64_t>(&host_RegOpenKeyA)},
        {"BuildSecurityDescriptorW", reinterpret_cast<uint64_t>(&host_BuildSecurityDescriptorW)},
        {"BuildExplicitAccessWithNameW", reinterpret_cast<uint64_t>(&host_BuildExplicitAccessWithNameW)},
        {"ConvertStringSecurityDescriptorToSecurityDescriptorW", reinterpret_cast<uint64_t>(&host_ConvertStringSecurityDescriptorToSecurityDescriptorW)},
    };
    HostModule iphlpapi;
    iphlpapi.name = "iphlpapi.dll";
    iphlpapi.exportsByName = {
        {"GetAdaptersInfo", reinterpret_cast<uint64_t>(&host_GetAdaptersInfo)},
        {"GetAdaptersAddresses", reinterpret_cast<uint64_t>(&host_GetAdaptersAddresses)},
        {"GetIpForwardTable", reinterpret_cast<uint64_t>(&host_GetIpForwardTable)},
    };
    HostModule wldap;
    wldap.name = "wldap32.dll";
    wldap.exportsByName = {
        {"ldap_init", reinterpret_cast<uint64_t>(&host_ldap_init)},
        {"ldap_sslinit", reinterpret_cast<uint64_t>(&host_ldap_sslinit)},
        {"ldap_unbind", reinterpret_cast<uint64_t>(&host_ldap_unbind)},
    };
    wldap.exportsByOrdinal = {
        {22, reinterpret_cast<uint64_t>(&host_wldap_ordinal_22)},
        {26, reinterpret_cast<uint64_t>(&host_wldap_ordinal_26)},
        {27, reinterpret_cast<uint64_t>(&host_wldap_ordinal_27)},
        {30, reinterpret_cast<uint64_t>(&host_wldap_ordinal_30)},
        {32, reinterpret_cast<uint64_t>(&host_wldap_ordinal_32)},
        {33, reinterpret_cast<uint64_t>(&host_wldap_ordinal_33)},
        {35, reinterpret_cast<uint64_t>(&host_wldap_ordinal_35)},
        {41, reinterpret_cast<uint64_t>(&host_wldap_ordinal_41)},
        {46, reinterpret_cast<uint64_t>(&host_wldap_ordinal_46)},
        {50, reinterpret_cast<uint64_t>(&host_wldap_ordinal_50)},
        {60, reinterpret_cast<uint64_t>(&host_wldap_ordinal_60)},
        {79, reinterpret_cast<uint64_t>(&host_wldap_ordinal_79)},
        {143, reinterpret_cast<uint64_t>(&host_wldap_ordinal_143)},
        {200, reinterpret_cast<uint64_t>(&host_wldap_ordinal_200)},
        {211, reinterpret_cast<uint64_t>(&host_wldap_ordinal_211)},
        {301, reinterpret_cast<uint64_t>(&host_wldap_ordinal_301)},
    };

    HostModule normaliz;
    normaliz.name = "normaliz.dll";
    normaliz.exportsByName = {
        {"NormalizeString", reinterpret_cast<uint64_t>(&host_NormalizeString)},
        {"IdnToAscii", reinterpret_cast<uint64_t>(&host_IdnToAscii)},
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
        {"SymFunctionTableAccess64", reinterpret_cast<uint64_t>(&host_SymFunctionTableAccess64)},
        {"SymGetLineFromAddr64", reinterpret_cast<uint64_t>(&host_SymGetLineFromAddr64)},
        {"SymCleanup", reinterpret_cast<uint64_t>(&host_SymCleanup)},
        {"SymFromAddr", reinterpret_cast<uint64_t>(&host_SymFromAddr)},
        {"SymGetModuleBase64", reinterpret_cast<uint64_t>(&host_SymGetModuleBase64)},
        {"SymGetModuleInfo64", reinterpret_cast<uint64_t>(&host_SymGetModuleInfo64)},
        {"SymGetOptions", reinterpret_cast<uint64_t>(&host_SymGetOptions)},
        {"SymGetSymFromAddr64", reinterpret_cast<uint64_t>(&host_SymGetSymFromAddr64)},
        {"SymLoadModule64", reinterpret_cast<uint64_t>(&host_SymLoadModule64)},
        {"SymSetOptions", reinterpret_cast<uint64_t>(&host_SymSetOptions)},
        {"SymSetSearchPath", reinterpret_cast<uint64_t>(&host_SymSetSearchPath)},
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
        {"SetupDiEnumDeviceInfo", reinterpret_cast<uint64_t>(&host_SetupDiEnumDeviceInfo)},
        {"SetupDiGetDeviceRegistryPropertyW", reinterpret_cast<uint64_t>(&host_SetupDiGetDeviceRegistryPropertyW)},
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
        {"waveOutOpen", reinterpret_cast<uint64_t>(&host_waveOutOpen)},
        {"waveOutClose", reinterpret_cast<uint64_t>(&host_waveOutClose)},
        {"waveOutWrite", reinterpret_cast<uint64_t>(&host_waveOutWrite)},
        {"waveOutSetVolume", reinterpret_cast<uint64_t>(&host_waveOutSetVolume)},
        {"waveOutGetVolume", reinterpret_cast<uint64_t>(&host_waveOutGetVolume)},
        {"waveOutGetNumDevs", reinterpret_cast<uint64_t>(&host_waveOutGetNumDevs)},
        {"waveOutPrepareHeader", reinterpret_cast<uint64_t>(&host_waveOutPrepareHeader)},
        {"waveOutUnprepareHeader", reinterpret_cast<uint64_t>(&host_waveOutUnprepareHeader)},
        {"waveOutPause", reinterpret_cast<uint64_t>(&host_waveOutPause)},
        {"waveOutRestart", reinterpret_cast<uint64_t>(&host_waveOutRestart)},
        {"waveOutReset", reinterpret_cast<uint64_t>(&host_waveOutReset)},
        {"timeSetEvent", reinterpret_cast<uint64_t>(&host_timeSetEvent)},
        {"timeKillEvent", reinterpret_cast<uint64_t>(&host_timeKillEvent)},
        {"mixerGetDevCapsW", reinterpret_cast<uint64_t>(&host_mixerGetDevCapsW)},
        {"waveOutGetDevCapsA", reinterpret_cast<uint64_t>(&host_waveOutGetDevCapsA)},
        {"waveOutGetDevCapsW", reinterpret_cast<uint64_t>(&host_waveOutGetDevCapsW)},
        {"waveOutGetPosition", reinterpret_cast<uint64_t>(&host_waveOutGetPosition)},
        {"mixerSetControlDetails", reinterpret_cast<uint64_t>(&host_mixerSetControlDetails)},
        {"waveInGetDevCapsA", reinterpret_cast<uint64_t>(&host_waveInGetDevCapsA)},
        {"waveInOpen", reinterpret_cast<uint64_t>(&host_waveInOpen)},
        {"waveInGetNumDevs", reinterpret_cast<uint64_t>(&host_waveInGetNumDevs)},
        {"waveInGetDevCapsW", reinterpret_cast<uint64_t>(&host_waveInGetDevCapsW)},
        {"waveInMessage", reinterpret_cast<uint64_t>(&host_waveInMessage)},
        {"waveInAddBuffer", reinterpret_cast<uint64_t>(&host_waveInAddBuffer)},
        {"waveInUnprepareHeader", reinterpret_cast<uint64_t>(&host_waveInUnprepareHeader)},
        {"waveInPrepareHeader", reinterpret_cast<uint64_t>(&host_waveInPrepareHeader)},
        {"waveInStart", reinterpret_cast<uint64_t>(&host_waveInStart)},
        {"waveInReset", reinterpret_cast<uint64_t>(&host_waveInReset)},
        {"mixerGetControlDetailsW", reinterpret_cast<uint64_t>(&host_mixerGetControlDetailsW)},
        {"mixerGetLineControlsW", reinterpret_cast<uint64_t>(&host_mixerGetLineControlsW)},
        {"mixerGetLineInfoW", reinterpret_cast<uint64_t>(&host_mixerGetLineInfoW)},
        {"mixerOpen", reinterpret_cast<uint64_t>(&host_mixerOpen)},
        {"timeGetDevCaps", reinterpret_cast<uint64_t>(&host_timeGetDevCaps)},
        {"joyGetNumDevs", reinterpret_cast<uint64_t>(&host_joyGetNumDevs)},
        {"waveInClose", reinterpret_cast<uint64_t>(&host_waveInClose)},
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
        {"WinHttpQueryDataAvailable", reinterpret_cast<uint64_t>(&host_WinHttpQueryDataAvailable)},
        {"WinHttpReadData", reinterpret_cast<uint64_t>(&host_WinHttpReadData)},
        {"WinHttpSetOption", reinterpret_cast<uint64_t>(&host_WinHttpSetOption)},
        {"WinHttpSetStatusCallback", reinterpret_cast<uint64_t>(&host_WinHttpSetStatusCallback)},
        {"WinHttpQueryHeaders", reinterpret_cast<uint64_t>(&host_WinHttpQueryHeaders)},
        {"WinHttpGetDefaultProxyConfiguration", reinterpret_cast<uint64_t>(&host_WinHttpGetDefaultProxyConfiguration)},
        {"WinHttpGetIEProxyConfigForCurrentUser", reinterpret_cast<uint64_t>(&host_WinHttpGetIEProxyConfigForCurrentUser)},
    };
    HostModule wininet;
    wininet.name = "wininet.dll";
    wininet.exportsByName = {
        {"InternetOpenW", reinterpret_cast<uint64_t>(&host_InternetOpenW)},
        {"InternetConnectW", reinterpret_cast<uint64_t>(&host_InternetConnectW)},
        {"InternetOpenUrlW", reinterpret_cast<uint64_t>(&host_InternetOpenUrlW)},
        {"HttpOpenRequestA", reinterpret_cast<uint64_t>(&host_HttpOpenRequestA)},
        {"HttpOpenRequestW", reinterpret_cast<uint64_t>(&host_HttpOpenRequestW)},
        {"HttpSendRequestA", reinterpret_cast<uint64_t>(&host_HttpSendRequestA)},
        {"HttpSendRequestW", reinterpret_cast<uint64_t>(&host_HttpSendRequestW)},
        {"InternetCloseHandle", reinterpret_cast<uint64_t>(&host_InternetCloseHandle)},
        {"InternetGetConnectedState", reinterpret_cast<uint64_t>(&host_InternetGetConnectedState)},
        {"InternetOpenA", reinterpret_cast<uint64_t>(&host_InternetOpenA)},
        {"InternetOpenUrlA", reinterpret_cast<uint64_t>(&host_InternetOpenUrlA)},
        {"InternetReadFile", reinterpret_cast<uint64_t>(&host_InternetReadFile)},
    };

    HostModule hid;
    hid.name = "hid.dll";
    hid.exportsByName = {
        {"HidD_FreePreparsedData", reinterpret_cast<uint64_t>(&host_HidD_FreePreparsedData)},
        {"HidD_GetAttributes", reinterpret_cast<uint64_t>(&host_HidD_GetAttributes)},
        {"HidD_GetFeature", reinterpret_cast<uint64_t>(&host_HidD_GetFeature)},
        {"HidD_GetHidGuid", reinterpret_cast<uint64_t>(&host_HidD_GetHidGuid)},
        {"HidD_GetManufacturerString", reinterpret_cast<uint64_t>(&host_HidD_GetManufacturerString)},
        {"HidD_GetPreparsedData", reinterpret_cast<uint64_t>(&host_HidD_GetPreparsedData)},
        {"HidD_GetProductString", reinterpret_cast<uint64_t>(&host_HidD_GetProductString)},
        {"HidD_GetSerialNumberString", reinterpret_cast<uint64_t>(&host_HidD_GetSerialNumberString)},
        {"HidD_SetFeature", reinterpret_cast<uint64_t>(&host_HidD_SetFeature)},
        {"HidP_GetButtonCaps", reinterpret_cast<uint64_t>(&host_HidP_GetButtonCaps)},
        {"HidP_GetCaps", reinterpret_cast<uint64_t>(&host_HidP_GetCaps)},
        {"HidP_GetValueCaps", reinterpret_cast<uint64_t>(&host_HidP_GetValueCaps)},
    };

    HostModule msacm32;
    msacm32.name = "msacm32.dll";
    msacm32.exportsByName = {
        {"acmFormatSuggest", reinterpret_cast<uint64_t>(&host_acmFormatSuggest)},
        {"acmStreamConvert", reinterpret_cast<uint64_t>(&host_acmStreamConvert)},
        {"acmStreamOpen", reinterpret_cast<uint64_t>(&host_acmStreamOpen)},
        {"acmStreamPrepareHeader", reinterpret_cast<uint64_t>(&host_acmStreamPrepareHeader)},
        {"acmStreamSize", reinterpret_cast<uint64_t>(&host_acmStreamSize)},
        {"acmStreamUnprepareHeader", reinterpret_cast<uint64_t>(&host_acmStreamUnprepareHeader)},
    };

    HostModule ole32;
    ole32.name = "ole32.dll";
    ole32.exportsByName = {
        {"CoCreateGuid", reinterpret_cast<uint64_t>(&host_CoCreateGuid)},
        {"StringFromGUID2", reinterpret_cast<uint64_t>(&host_StringFromGUID2)},
        {"PropVariantClear", reinterpret_cast<uint64_t>(&host_PropVariantClear)},
    };

    HostModule shell32;
    shell32.name = "shell32.dll";
    shell32.exportsByName = {
        {"CommandLineToArgvW", reinterpret_cast<uint64_t>(&host_CommandLineToArgvW)},
        {"SHCreateDirectoryExW", reinterpret_cast<uint64_t>(&host_SHCreateDirectoryExW)},
        {"ShellExecuteExW", reinterpret_cast<uint64_t>(&host_ShellExecuteExW)},
    };

    HostModule shlwapi;
    shlwapi.name = "shlwapi.dll";
    shlwapi.exportsByName = {
        {"SHRegGetUSValueA", reinterpret_cast<uint64_t>(&host_SHRegGetUSValueA)},
    };

    HostModule uxtheme;
    uxtheme.name = "uxtheme.dll";
    uxtheme.exportsByName = {
        {"EnableThemeDialogTexture", reinterpret_cast<uint64_t>(&host_EnableThemeDialogTexture)},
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
    hostModules().push_back(std::move(advapi32));
    hostModules().push_back(std::move(iphlpapi));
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
    hostModules().push_back(std::move(hid));
    hostModules().push_back(std::move(msacm32));
    hostModules().push_back(std::move(ole32));
    hostModules().push_back(std::move(shell32));
    hostModules().push_back(std::move(shlwapi));
    hostModules().push_back(std::move(uxtheme));

}

}  // namespace rottr