// Real, in-repo cryptographic primitives used by the Windows host modules.
//
// The guest game and its DLLs call BCrypt/CryptGenRandom/RtlGenRandom for
// hashing and symmetric encryption. Those calls must either compute the real
// result or fail; this header holds the implementations the host modules use.
//
// Everything here is plain C++ with no dependency beyond the standard library.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rottr {

enum class HashAlgorithm {
    Md5,
    Sha1,
    Sha256,
};

// Digest length in bytes for the algorithm, 0 for an unknown algorithm.
size_t hashDigestBytes(HashAlgorithm algorithm);

// Streaming hash state. init() must succeed before update()/finish().
class HashStream {
public:
    bool init(HashAlgorithm algorithm);
    void update(const void* data, size_t length);
    // Writes the digest to `out`. `outSize` must be at least
    // hashDigestBytes(algorithm); returns false otherwise.
    bool finish(void* out, size_t outSize);

private:
    void finalize();

    HashAlgorithm algorithm_ = HashAlgorithm::Sha256;
    bool active_ = false;
    bool finalized_ = false;
    uint32_t state32_[8] = {0};
    uint8_t buffer_[64] = {0};
    size_t buffered_ = 0;
    uint64_t totalBytes_ = 0;
};

bool hashOnce(HashAlgorithm algorithm, const void* data, size_t length,
              void* out, size_t outSize);

// AES block cipher (FIPS-197) for 128/192/256-bit keys. Operates on single
// 16-byte blocks; callers implement the chaining mode.
class Aes {
public:
    // Accepts 16, 24 or 32 byte keys. Returns false for any other length or a
    // null pointer.
    bool setKey(const uint8_t* key, size_t keyLength);
    bool ready() const { return rounds_ > 0; }
    void encryptBlock(const uint8_t input[16], uint8_t output[16]) const;
    void decryptBlock(const uint8_t input[16], uint8_t output[16]) const;

private:
    uint8_t roundKeys_[240] = {0};
    int rounds_ = 0;
};

// Fill `length` bytes at `buffer` from the OS entropy source (/dev/urandom).
// Never reports success without writing every byte.
bool secureRandom(void* buffer, size_t length);

}  // namespace rottr
