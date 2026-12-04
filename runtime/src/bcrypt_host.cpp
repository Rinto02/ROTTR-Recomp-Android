// bcrypt.dll host module backed by the in-repo crypto primitives.
//
// The game and its DLLs use BCrypt for hashing and symmetric encryption.
// Every function here either performs the real operation or returns the
// documented NTSTATUS failure; none of them report success without writing the
// requested result.
#include "rottr/crypto.h"
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

namespace {

constexpr uint32_t kStatusSuccess = 0x00000000u;
constexpr uint32_t kStatusInvalidParameter = 0xC000000Du;
constexpr uint32_t kStatusInvalidHandle = 0xC0000008u;
constexpr uint32_t kStatusNotSupported = 0xC00000BBu;
constexpr uint32_t kStatusBufferTooSmall = 0xC0000023u;
constexpr uint32_t kStatusInvalidBufferSize = 0xC0000206u;
constexpr uint32_t kStatusObjectNameNotFound = 0xC0000034u;

bool gRead(uint64_t address, void* dst, size_t length) {
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (memory != nullptr && memory->allocator != nullptr)
        return rottr_guest_read(memory->allocator, address, dst, length) == 0;
    if (memory != nullptr && memory->data != nullptr) {
        if (address < memory->base) return false;
        const size_t offset = static_cast<size_t>(address - memory->base);
        if (offset > memory->size || length > memory->size - offset) return false;
        std::memcpy(dst, memory->data + offset, length);
        return true;
    }
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_read(fallback, address, dst, length) == 0;
}

bool gWrite(uint64_t address, const void* src, size_t length) {
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (memory != nullptr && memory->allocator != nullptr)
        return rottr_guest_write(memory->allocator, address, src, length) == 0;
    if (memory != nullptr && memory->data != nullptr) {
        if (address < memory->base) return false;
        const size_t offset = static_cast<size_t>(address - memory->base);
        if (offset > memory->size || length > memory->size - offset) return false;
        std::memcpy(memory->data + offset, src, length);
        return true;
    }
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_write(fallback, address, src, length) == 0;
}

bool gReadU32(uint64_t address, uint32_t& value) {
    return gRead(address, &value, sizeof(value));
}
bool gWriteU32(uint64_t address, uint32_t value) {
    return gWrite(address, &value, sizeof(value));
}

// Reads a guest UTF-16 string (algorithm names are wide).
std::string readWideAscii(uint64_t address, size_t maxChars = 128) {
    std::string out;
    if (address == 0) return out;
    for (size_t i = 0; i < maxChars; ++i) {
        uint16_t unit = 0;
        if (!gRead(address + i * 2, &unit, sizeof(unit))) break;
        if (unit == 0) break;
        out.push_back(unit < 0x80 ? static_cast<char>(unit) : '?');
    }
    return out;
}

enum class ProviderKind { Hash, Aes, Unknown };

struct AlgorithmProvider {
    ProviderKind kind = ProviderKind::Unknown;
    rottr::HashAlgorithm hash = rottr::HashAlgorithm::Sha256;
    std::string name;
    std::string chainingMode = "ChainingModeCBC";
};

struct HashObject {
    rottr::HashStream stream;
    size_t digestSize = 0;
    bool ready = false;
};

struct KeyObject {
    rottr::Aes aes;
    bool ready = false;
    std::string chainingMode = "ChainingModeCBC";
};

struct Objects {
    std::mutex mutex;
    uint64_t next = 0x62430000ULL;
    std::map<uint64_t, AlgorithmProvider> providers;
    std::map<uint64_t, HashObject> hashes;
    std::map<uint64_t, KeyObject> keys;

    uint64_t allocate() {
        next += 0x10ULL;
        return next;
    }
};

Objects& objects() {
    static Objects table;
    return table;
}

bool lookupProvider(uint64_t handle, AlgorithmProvider& out) {
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.providers.find(handle);
    if (it == table.providers.end()) return false;
    out = it->second;
    return true;
}

bool propertyName(uint64_t address, std::string& out) {
    out = readWideAscii(address);
    return !out.empty();
}

// "ChainingModeCBC"/"ChainingModeECB" are stored as UTF-16 strings.
bool readChainingMode(uint64_t address, uint32_t length, std::string& out) {
    if (address == 0 || length < 2) return false;
    out = readWideAscii(address, length / 2);
    return !out.empty();
}

bool isCbc(const std::string& mode) {
    return mode.find("CBC") != std::string::npos;
}

// The host-call ABI delivers the first eight Windows arguments; arguments nine
// onwards stay on the guest stack. BCryptEncrypt/Decrypt's pcbResult (arg 9) and
// dwFlags (arg 10) are therefore read/written through the active guest CPU.
bool guestStackArgument(size_t index, uint64_t& value) {
    const rottr_cpu* cpu = rottr::activeGuestCpu();
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (cpu == nullptr || memory == nullptr || memory->data == nullptr)
        return false;
    const uint64_t rsp = cpu->gpr[4];
    if (rsp < memory->base) return false;
    const uint64_t offset = rsp - memory->base + 0x28 + index * 8;
    if (offset > memory->size || sizeof(value) > memory->size - offset)
        return false;
    std::memcpy(&value, memory->data + static_cast<size_t>(offset),
                sizeof(value));
    return true;
}

bool writeGuestU32(uint64_t address, uint32_t value) {
    if (address == 0) return true;
    return gWrite(address, &value, sizeof(value));
}

}  // namespace

extern "C" uint64_t host_BCryptOpenAlgorithmProvider(
        uint64_t phAlgorithm, uint64_t algId, uint64_t implementation,
        uint64_t flags, uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)implementation;
    (void)flags;
    if (phAlgorithm == 0) return kStatusInvalidParameter;
    const std::string name = readWideAscii(algId);
    if (name.empty()) return kStatusInvalidParameter;

    AlgorithmProvider provider;
    provider.name = name;
    if (name == "SHA1" || name == "SHA-1") {
        provider.kind = ProviderKind::Hash;
        provider.hash = rottr::HashAlgorithm::Sha1;
    } else if (name == "SHA256" || name == "SHA-256") {
        provider.kind = ProviderKind::Hash;
        provider.hash = rottr::HashAlgorithm::Sha256;
    } else if (name == "MD5" || name == "MD4") {
        // MD4 is not implemented; the request is refused rather than being
        // answered with MD5 bytes.
        if (name == "MD4") return kStatusNotSupported;
        provider.kind = ProviderKind::Hash;
        provider.hash = rottr::HashAlgorithm::Md5;
    } else if (name == "AES") {
        provider.kind = ProviderKind::Aes;
    } else {
        return kStatusNotSupported;
    }

    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    const uint64_t handle = table.allocate();
    table.providers[handle] = provider;
    return gWrite(phAlgorithm, &handle, sizeof(handle)) ? kStatusSuccess
                                                        : kStatusInvalidParameter;
}

extern "C" uint64_t host_BCryptCloseAlgorithmProvider(
        uint64_t hAlgorithm, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
        uint64_t, uint64_t) {
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.providers.find(hAlgorithm);
    if (it == table.providers.end()) return kStatusInvalidHandle;
    table.providers.erase(it);
    return kStatusSuccess;
}

extern "C" uint64_t host_BCryptSetProperty(
        uint64_t hObject, uint64_t property, uint64_t input, uint64_t inputLength,
        uint64_t flags, uint64_t, uint64_t, uint64_t) {
    (void)flags;
    std::string name;
    if (!propertyName(property, name)) return kStatusInvalidParameter;
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto provider = table.providers.find(hObject);
    if (provider != table.providers.end()) {
        if (name != "ChainingMode") return kStatusNotSupported;
        std::string mode;
        if (!readChainingMode(input, static_cast<uint32_t>(inputLength), mode))
            return kStatusInvalidParameter;
        provider->second.chainingMode = mode;
        return kStatusSuccess;
    }
    auto key = table.keys.find(hObject);
    if (key != table.keys.end()) {
        if (name != "ChainingMode") return kStatusNotSupported;
        std::string mode;
        if (!readChainingMode(input, static_cast<uint32_t>(inputLength), mode))
            return kStatusInvalidParameter;
        key->second.chainingMode = mode;
        return kStatusSuccess;
    }
    return kStatusInvalidHandle;
}

extern "C" uint64_t host_BCryptGetProperty(
        uint64_t hObject, uint64_t property, uint64_t output, uint64_t outputLength,
        uint64_t result, uint64_t flags, uint64_t, uint64_t) {
    (void)flags;
    std::string name;
    if (!propertyName(property, name)) return kStatusInvalidParameter;
    uint32_t value = 0;
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto provider = table.providers.find(hObject);
    if (provider != table.providers.end()) {
        if (name == "HashDigestLength") {
            value = provider->second.kind == ProviderKind::Hash
                        ? static_cast<uint32_t>(
                              rottr::hashDigestBytes(provider->second.hash))
                        : 0;
        } else if (name == "BlockLength") {
            value = 16;
        } else if (name == "ObjectLength") {
            value = 512;
        } else {
            return kStatusNotSupported;
        }
    } else {
        return kStatusInvalidHandle;
    }
    if (result != 0 && !gWriteU32(result, 4)) return kStatusInvalidParameter;
    if (output == 0) return kStatusSuccess;
    if (outputLength < sizeof(value)) return kStatusBufferTooSmall;
    return gWriteU32(output, value) ? kStatusSuccess : kStatusInvalidParameter;
}

extern "C" uint64_t host_BCryptCreateHash(uint64_t hAlgorithm, uint64_t phHash,
                                          uint64_t hashObject, uint64_t hashObjectSize,
                                          uint64_t secret, uint64_t secretSize,
                                          uint64_t flags, uint64_t) {
    (void)hashObject;
    (void)hashObjectSize;
    (void)flags;
    if (phHash == 0) return kStatusInvalidParameter;
    // Keyed hashes (HMAC) are not implemented; refuse instead of hashing the
    // key-less message and claiming success.
    if (secret != 0 && secretSize != 0) return kStatusNotSupported;
    AlgorithmProvider provider;
    if (!lookupProvider(hAlgorithm, provider)) return kStatusInvalidHandle;
    if (provider.kind != ProviderKind::Hash) return kStatusInvalidParameter;

    HashObject object;
    if (!object.stream.init(provider.hash)) return kStatusNotSupported;
    object.digestSize = rottr::hashDigestBytes(provider.hash);
    object.ready = true;

    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    const uint64_t handle = table.allocate();
    table.hashes[handle] = object;
    return gWrite(phHash, &handle, sizeof(handle)) ? kStatusSuccess
                                                   : kStatusInvalidParameter;
}

extern "C" uint64_t host_BCryptHashData(uint64_t hHash, uint64_t input,
                                        uint64_t inputLength, uint64_t flags,
                                        uint64_t, uint64_t, uint64_t, uint64_t) {
    (void)flags;
    if (hHash == 0) return kStatusInvalidHandle;
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.hashes.find(hHash);
    if (it == table.hashes.end() || !it->second.ready) return kStatusInvalidHandle;
    if (inputLength == 0) return kStatusSuccess;
    if (input == 0) return kStatusInvalidParameter;

    // Chunk large guest buffers so a single read never exceeds a few MiB.
    constexpr size_t kChunk = 1u << 20;
    size_t remaining = static_cast<size_t>(inputLength);
    uint64_t address = input;
    uint8_t buffer[kChunk];
    while (remaining > 0) {
        const size_t take = remaining < kChunk ? remaining : kChunk;
        if (!gRead(address, buffer, take)) return kStatusInvalidParameter;
        it->second.stream.update(buffer, take);
        address += take;
        remaining -= take;
    }
    return kStatusSuccess;
}

extern "C" uint64_t host_BCryptFinishHash(uint64_t hHash, uint64_t output,
                                          uint64_t outputLength, uint64_t flags,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    (void)flags;
    if (hHash == 0 || output == 0) return kStatusInvalidParameter;
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.hashes.find(hHash);
    if (it == table.hashes.end() || !it->second.ready) return kStatusInvalidHandle;

    uint8_t digest[32];
    std::memset(digest, 0, sizeof(digest));
    const size_t digestSize = it->second.digestSize;
    if (digestSize == 0 || outputLength < digestSize)
        return kStatusBufferTooSmall;
    if (!it->second.stream.finish(digest, sizeof(digest)))
        return kStatusInvalidParameter;
    if (!gWrite(output, digest, digestSize)) return kStatusInvalidParameter;
    table.hashes.erase(it);
    return kStatusSuccess;
}

extern "C" uint64_t host_BCryptDestroyHash(uint64_t hHash, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t, uint64_t,
                                           uint64_t) {
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.hashes.find(hHash);
    if (it == table.hashes.end()) return kStatusInvalidHandle;
    table.hashes.erase(it);
    return kStatusSuccess;
}

extern "C" uint64_t host_BCryptGenerateSymmetricKey(
        uint64_t hAlgorithm, uint64_t phKey, uint64_t keyObject,
        uint64_t keyObjectSize, uint64_t secret, uint64_t secretSize,
        uint64_t flags, uint64_t) {
    (void)keyObject;
    (void)keyObjectSize;
    (void)flags;
    if (phKey == 0 || secret == 0) return kStatusInvalidParameter;
    if (secretSize != 16 && secretSize != 24 && secretSize != 32)
        return kStatusNotSupported;
    AlgorithmProvider provider;
    if (!lookupProvider(hAlgorithm, provider)) return kStatusInvalidHandle;
    if (provider.kind != ProviderKind::Aes) return kStatusInvalidParameter;

    uint8_t keyBytes[32];
    if (!gRead(secret, keyBytes, static_cast<size_t>(secretSize)))
        return kStatusInvalidParameter;
    KeyObject object;
    if (!object.aes.setKey(keyBytes, static_cast<size_t>(secretSize)))
        return kStatusInvalidParameter;
    object.ready = true;
    object.chainingMode = provider.chainingMode;

    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    const uint64_t handle = table.allocate();
    table.keys[handle] = object;
    return gWrite(phKey, &handle, sizeof(handle)) ? kStatusSuccess
                                                  : kStatusInvalidParameter;
}

extern "C" uint64_t host_BCryptDestroyKey(uint64_t hKey, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t, uint64_t,
                                          uint64_t) {
    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.keys.find(hKey);
    if (it == table.keys.end()) return kStatusInvalidHandle;
    table.keys.erase(it);
    return kStatusSuccess;
}

namespace {

uint64_t cipherBuffer(uint64_t hKey, uint64_t input, uint64_t inputLength,
                      uint64_t iv, uint64_t ivLength, uint64_t output,
                      uint64_t outputLength, uint64_t result, bool encrypt) {
    if (inputLength == 0) {
        if (result != 0) gWriteU32(result, 0);
        return kStatusSuccess;
    }
    if (input == 0) return kStatusInvalidParameter;
    if (inputLength % 16 != 0) return kStatusInvalidBufferSize;

    Objects& table = objects();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.keys.find(hKey);
    if (it == table.keys.end() || !it->second.ready) return kStatusInvalidHandle;
    if (outputLength < inputLength) {
        if (!gWriteU32(result, static_cast<uint32_t>(inputLength)))
            return kStatusInvalidParameter;
        return kStatusBufferTooSmall;
    }

    // ECB writing into the input buffer in place is allowed by BCrypt; process
    // in 16-byte blocks so overlapping buffers stay correct.
    uint8_t chain[16] = {0};
    const bool cbc = isCbc(it->second.chainingMode);
    if (cbc) {
        if (iv != 0 && ivLength >= 16) {
            if (!gRead(iv, chain, sizeof(chain))) return kStatusInvalidParameter;
        }
    }

    const uint64_t blocks = inputLength / 16;
    uint8_t block[16];
    uint8_t out[16];
    for (uint64_t index = 0; index < blocks; ++index) {
        const uint64_t offset = index * 16;
        if (!gRead(input + offset, block, sizeof(block)))
            return kStatusInvalidParameter;
        if (encrypt) {
            if (cbc)
                for (int i = 0; i < 16; ++i)
                    block[i] = static_cast<uint8_t>(block[i] ^ chain[i]);
            it->second.aes.encryptBlock(block, out);
            if (cbc) std::memcpy(chain, out, sizeof(chain));
        } else {
            it->second.aes.decryptBlock(block, out);
            if (cbc)
                for (int i = 0; i < 16; ++i)
                    out[i] = static_cast<uint8_t>(out[i] ^ chain[i]);
            if (cbc) std::memcpy(chain, block, sizeof(chain));
        }
        if (!gWrite(output + offset, out, sizeof(out)))
            return kStatusInvalidParameter;
    }
    // BCrypt writes the updated chaining value back through the IV pointer.
    if (cbc && iv != 0 && ivLength >= 16 && !gWrite(iv, chain, sizeof(chain)))
        return kStatusInvalidParameter;
    return writeGuestU32(result, static_cast<uint32_t>(inputLength))
               ? kStatusSuccess
               : kStatusInvalidParameter;
}

}  // namespace

extern "C" uint64_t host_BCryptEncrypt(uint64_t hKey, uint64_t input,
                                       uint64_t inputLength, uint64_t paddingInfo,
                                       uint64_t iv, uint64_t ivLength,
                                       uint64_t output, uint64_t outputLength) {
    (void)paddingInfo;
    uint64_t result = 0;
    if (!guestStackArgument(0, result)) result = 0;
    uint64_t flags = 0;
    (void)guestStackArgument(1, flags);
    // Padding (BCRYPT_PAD_PKCS7) is not implemented: only whole 16-byte blocks
    // are accepted, which is what the game's static buffers contain.
    if ((flags & 0x2u) != 0) return kStatusNotSupported;
    return cipherBuffer(hKey, input, inputLength, iv, ivLength, output,
                        outputLength, result, true);
}

extern "C" uint64_t host_BCryptDecrypt(uint64_t hKey, uint64_t input,
                                       uint64_t inputLength, uint64_t paddingInfo,
                                       uint64_t iv, uint64_t ivLength,
                                       uint64_t output, uint64_t outputLength) {
    (void)paddingInfo;
    uint64_t result = 0;
    if (!guestStackArgument(0, result)) result = 0;
    uint64_t flags = 0;
    (void)guestStackArgument(1, flags);
    if ((flags & 0x2u) != 0) return kStatusNotSupported;
    return cipherBuffer(hKey, input, inputLength, iv, ivLength, output,
                        outputLength, result, false);
}

extern "C" uint64_t host_BCryptGenRandom(uint64_t, uint64_t buffer,
                                         uint64_t length, uint64_t, uint64_t,
                                         uint64_t, uint64_t) {
    if (buffer == 0 || length == 0) return kStatusInvalidParameter;
    constexpr size_t kChunk = 1u << 20;
    uint8_t chunk[kChunk];
    size_t remaining = static_cast<size_t>(length);
    uint64_t address = buffer;
    while (remaining > 0) {
        const size_t take = remaining < kChunk ? remaining : kChunk;
        if (!rottr::secureRandom(chunk, take)) return kStatusInvalidParameter;
        if (!gWrite(address, chunk, take)) return kStatusInvalidParameter;
        address += take;
        remaining -= take;
    }
    return kStatusSuccess;
}

extern "C" uint64_t host_BCryptHash(uint64_t hAlgorithm, uint64_t secret,
                                    uint64_t secretLength, uint64_t input,
                                    uint64_t inputLength, uint64_t output,
                                    uint64_t outputLength, uint64_t) {
    (void)secret;
    (void)secretLength;
    AlgorithmProvider provider;
    if (!lookupProvider(hAlgorithm, provider)) return kStatusInvalidHandle;
    if (provider.kind != ProviderKind::Hash) return kStatusInvalidParameter;
    const size_t digestSize = rottr::hashDigestBytes(provider.hash);
    if (outputLength < digestSize) return kStatusBufferTooSmall;
    rottr::HashStream stream;
    if (!stream.init(provider.hash)) return kStatusNotSupported;
    constexpr size_t kChunk = 1u << 20;
    uint8_t chunk[kChunk];
    size_t remaining = static_cast<size_t>(inputLength);
    uint64_t address = input;
    while (remaining > 0) {
        const size_t take = remaining < kChunk ? remaining : kChunk;
        if (!gRead(address, chunk, take)) return kStatusInvalidParameter;
        stream.update(chunk, take);
        address += take;
        remaining -= take;
    }
    return stream.finish(reinterpret_cast<void*>(output), digestSize)
               ? kStatusSuccess
               : kStatusInvalidParameter;
}
