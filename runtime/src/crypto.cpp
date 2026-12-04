#include "rottr/crypto.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace rottr {
namespace {

inline uint32_t rotl32(uint32_t value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}
inline uint32_t rotr32(uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}
inline uint32_t loadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
inline void storeLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
inline uint32_t loadBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}
inline void storeBe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

// ===================== MD5 (RFC 1321) =====================
const uint32_t kMd5K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a,
    0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
    0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
    0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
    0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
    0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
const int kMd5Shift[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

void md5Block(uint32_t state[4], const uint8_t block[64]) {
    uint32_t m[16];
    for (int i = 0; i < 16; ++i) m[i] = loadLe32(block + i * 4);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (int i = 0; i < 64; ++i) {
        uint32_t f = 0;
        int g = 0;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) % 16;
        }
        const uint32_t tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + kMd5K[i] + m[g], kMd5Shift[i]);
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

// ===================== SHA-1 (FIPS 180-4) =====================
void sha1Block(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = loadBe32(block + i * 4);
    for (int i = 16; i < 80; ++i)
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f = 0, k = 0;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdc;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6;
        }
        const uint32_t tmp = rotl32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl32(b, 30);
        b = a;
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

// ===================== SHA-256 (FIPS 180-4) =====================
const uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

void sha256Block(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = loadBe32(block + i * 4);
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                            (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                            (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = h + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

// ===================== AES (FIPS-197) =====================
const uint8_t kSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};
const uint8_t kInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d,
};

uint8_t xtime(uint8_t value) {
    return static_cast<uint8_t>((value << 1) ^ ((value >> 7) * 0x1bU));
}
uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (int i = 0; i < 8; ++i) {
        if ((b & 1U) != 0) p = static_cast<uint8_t>(p ^ a);
        const bool high = (a & 0x80U) != 0;
        a = static_cast<uint8_t>(a << 1);
        if (high) a = static_cast<uint8_t>(a ^ 0x1bU);
        b = static_cast<uint8_t>(b >> 1);
    }
    return p;
}

}  // namespace

size_t hashDigestBytes(HashAlgorithm algorithm) {
    switch (algorithm) {
        case HashAlgorithm::Md5: return 16;
        case HashAlgorithm::Sha1: return 20;
        case HashAlgorithm::Sha256: return 32;
    }
    return 0;
}

bool HashStream::init(HashAlgorithm algorithm) {
    algorithm_ = algorithm;
    buffered_ = 0;
    totalBytes_ = 0;
    finalized_ = false;
    std::memset(state32_, 0, sizeof(state32_));
    std::memset(buffer_, 0, sizeof(buffer_));
    switch (algorithm) {
        case HashAlgorithm::Md5:
            state32_[0] = 0x67452301u;
            state32_[1] = 0xefcdab89u;
            state32_[2] = 0x98badcfeu;
            state32_[3] = 0x10325476u;
            break;
        case HashAlgorithm::Sha1:
            state32_[0] = 0x67452301u;
            state32_[1] = 0xefcdab89u;
            state32_[2] = 0x98badcfeu;
            state32_[3] = 0x10325476u;
            state32_[4] = 0xc3d2e1f0u;
            break;
        case HashAlgorithm::Sha256:
            state32_[0] = 0x6a09e667u;
            state32_[1] = 0xbb67ae85u;
            state32_[2] = 0x3c6ef372u;
            state32_[3] = 0xa54ff53au;
            state32_[4] = 0x510e527fu;
            state32_[5] = 0x9b05688cu;
            state32_[6] = 0x1f83d9abu;
            state32_[7] = 0x5be0cd19u;
            break;
        default:
            return false;
    }
    active_ = true;
    return true;
}

void HashStream::update(const void* data, size_t length) {
    if (!active_ || finalized_ || (data == nullptr && length != 0)) return;
    const uint8_t* input = static_cast<const uint8_t*>(data);
    totalBytes_ += length;
    while (length > 0) {
        const size_t take = std::min(length, sizeof(buffer_) - buffered_);
        std::memcpy(buffer_ + buffered_, input, take);
        buffered_ += take;
        input += take;
        length -= take;
        if (buffered_ == sizeof(buffer_)) {
            switch (algorithm_) {
                case HashAlgorithm::Md5: md5Block(state32_, buffer_); break;
                case HashAlgorithm::Sha1: sha1Block(state32_, buffer_); break;
                case HashAlgorithm::Sha256: sha256Block(state32_, buffer_); break;
            }
            buffered_ = 0;
        }
    }
}

void HashStream::finalize() {
    if (finalized_) return;
    finalized_ = true;
    const uint64_t bitLength = totalBytes_ * 8ULL;
    const uint8_t padByte = 0x80;
    uint8_t lengthBytes[8] = {0};
    const bool bigEndian = algorithm_ != HashAlgorithm::Md5;
    if (bigEndian) {
        for (int i = 0; i < 8; ++i)
            lengthBytes[i] = static_cast<uint8_t>(bitLength >> (56 - i * 8));
    } else {
        storeLe32(lengthBytes, static_cast<uint32_t>(bitLength));
        storeLe32(lengthBytes + 4, static_cast<uint32_t>(bitLength >> 32));
    }
    update(&padByte, 1);
    const uint8_t zero = 0;
    while (buffered_ != 56) update(&zero, 1);
    // update() bumps totalBytes_, but the length bytes were computed already.
    for (int i = 0; i < 8; ++i)
        buffer_[buffered_ + static_cast<size_t>(i)] = lengthBytes[i];
    buffered_ = 64;
    switch (algorithm_) {
        case HashAlgorithm::Md5: md5Block(state32_, buffer_); break;
        case HashAlgorithm::Sha1: sha1Block(state32_, buffer_); break;
        case HashAlgorithm::Sha256: sha256Block(state32_, buffer_); break;
    }
    buffered_ = 0;
}

bool HashStream::finish(void* out, size_t outSize) {
    if (!active_ || out == nullptr) return false;
    const size_t digestBytes = hashDigestBytes(algorithm_);
    if (outSize < digestBytes) return false;
    finalize();
    uint8_t* dst = static_cast<uint8_t*>(out);
    if (algorithm_ == HashAlgorithm::Md5) {
        for (int i = 0; i < 4; ++i) storeLe32(dst + i * 4, state32_[i]);
    } else if (algorithm_ == HashAlgorithm::Sha1) {
        for (int i = 0; i < 5; ++i) storeBe32(dst + i * 4, state32_[i]);
    } else {
        for (int i = 0; i < 8; ++i) storeBe32(dst + i * 4, state32_[i]);
    }
    active_ = false;
    return true;
}

bool hashOnce(HashAlgorithm algorithm, const void* data, size_t length,
              void* out, size_t outSize) {
    HashStream stream;
    if (!stream.init(algorithm)) return false;
    stream.update(data, length);
    return stream.finish(out, outSize);
}

bool Aes::setKey(const uint8_t* key, size_t keyLength) {
    if (key == nullptr) return false;
    int rounds = 0;
    switch (keyLength) {
        case 16: rounds = 10; break;
        case 24: rounds = 12; break;
        case 32: rounds = 14; break;
        default: return false;
    }
    rounds_ = rounds;
    const int totalWords = 4 * (rounds + 1);
    const int keyWords = static_cast<int>(keyLength / 4);
    std::memcpy(roundKeys_, key, keyLength);
    uint8_t rcon = 1;
    for (int word = keyWords; word < totalWords; ++word) {
        uint8_t temp[4];
        std::memcpy(temp, roundKeys_ + (word - 1) * 4, 4);
        if (word % keyWords == 0) {
            const uint8_t first = temp[0];
            temp[0] = static_cast<uint8_t>(kSbox[temp[1]] ^ rcon);
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[first];
            rcon = xtime(rcon);
        } else if (keyWords > 6 && word % keyWords == 4) {
            for (int i = 0; i < 4; ++i) temp[i] = kSbox[temp[i]];
        }
        for (int i = 0; i < 4; ++i)
            roundKeys_[word * 4 + i] =
                static_cast<uint8_t>(roundKeys_[(word - keyWords) * 4 + i] ^
                                     temp[i]);
    }
    return true;
}

void Aes::encryptBlock(const uint8_t input[16], uint8_t output[16]) const {
    if (rounds_ == 0) {
        std::memcpy(output, input, 16);
        return;
    }
    uint8_t state[16];
    for (int i = 0; i < 16; ++i) state[i] = static_cast<uint8_t>(input[i] ^ roundKeys_[i]);
    for (int round = 1; round <= rounds_; ++round) {
        // SubBytes
        for (int i = 0; i < 16; ++i) state[i] = kSbox[state[i]];
        // ShiftRows (column-major state: index = column * 4 + row)
        uint8_t tmp[16];
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                tmp[column * 4 + row] =
                    state[((column + row) % 4) * 4 + row];
            }
        }
        std::memcpy(state, tmp, 16);
        if (round != rounds_) {
            for (int column = 0; column < 4; ++column) {
                uint8_t* c = state + column * 4;
                const uint8_t a0 = c[0], a1 = c[1], a2 = c[2], a3 = c[3];
                c[0] = static_cast<uint8_t>(gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3);
                c[1] = static_cast<uint8_t>(a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3);
                c[2] = static_cast<uint8_t>(a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3));
                c[3] = static_cast<uint8_t>(gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2));
            }
        }
        const uint8_t* roundKey = roundKeys_ + round * 16;
        for (int i = 0; i < 16; ++i) state[i] = static_cast<uint8_t>(state[i] ^ roundKey[i]);
    }
    std::memcpy(output, state, 16);
}

void Aes::decryptBlock(const uint8_t input[16], uint8_t output[16]) const {
    if (rounds_ == 0) {
        std::memcpy(output, input, 16);
        return;
    }
    uint8_t state[16];
    const uint8_t* lastKey = roundKeys_ + rounds_ * 16;
    for (int i = 0; i < 16; ++i) state[i] = static_cast<uint8_t>(input[i] ^ lastKey[i]);
    for (int round = rounds_ - 1; round >= 0; --round) {
        // InvShiftRows
        uint8_t tmp[16];
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                tmp[((column + row) % 4) * 4 + row] = state[column * 4 + row];
            }
        }
        std::memcpy(state, tmp, 16);
        // InvSubBytes
        for (int i = 0; i < 16; ++i) state[i] = kInvSbox[state[i]];
        const uint8_t* roundKey = roundKeys_ + round * 16;
        for (int i = 0; i < 16; ++i) state[i] = static_cast<uint8_t>(state[i] ^ roundKey[i]);
        if (round != 0) {
            for (int column = 0; column < 4; ++column) {
                uint8_t* c = state + column * 4;
                const uint8_t a0 = c[0], a1 = c[1], a2 = c[2], a3 = c[3];
                c[0] = static_cast<uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^
                                            gmul(a2, 13) ^ gmul(a3, 9));
                c[1] = static_cast<uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^
                                            gmul(a2, 11) ^ gmul(a3, 13));
                c[2] = static_cast<uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^
                                            gmul(a2, 14) ^ gmul(a3, 11));
                c[3] = static_cast<uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^
                                            gmul(a2, 9) ^ gmul(a3, 14));
            }
        }
    }
    std::memcpy(output, state, 16);
}

bool secureRandom(void* buffer, size_t length) {
    if (buffer == nullptr || length == 0) return false;
    FILE* source = std::fopen("/dev/urandom", "rb");
    if (source == nullptr) return false;
    const size_t read = std::fread(buffer, 1, length, source);
    std::fclose(source);
    return read == length;
}

}  // namespace rottr
