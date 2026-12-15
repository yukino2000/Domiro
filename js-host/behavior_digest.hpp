#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace domiro::behavior {
inline std::string hexBytes(const std::uint8_t* data, std::size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out(size * 2, '0');
    for (std::size_t i = 0; i < size; ++i) {
        out[2*i] = digits[data[i] >> 4];
        out[2*i+1] = digits[data[i] & 15];
    }
    return out;
}

// SHA-256 (FIPS 180-4); pairing/integrity only, not release authentication.
class Sha256 {
public:
    void update(const void* input, std::size_t size) {
        if (!size) return;
        auto* data = static_cast<const std::uint8_t*>(input);
        length_ += size;
        if (used_) {
            const auto n = size < 64 - used_ ? size : 64 - used_;
            std::memcpy(tail_ + used_, data, n);
            used_ += n; data += n; size -= n;
            if (used_ != 64) return;
            block(tail_);
            used_ = 0;
        }
        for (; size >= 64; size -= 64, data += 64) block(data);
        if (size) std::memcpy(tail_, data, size);
        used_ = size;
    }
    std::string finish() {
        const auto bitCount = length_ * 8;
        const auto end = used_ < 56 ? 64u : 128u;
        tail_[used_++] = 0x80;
        std::memset(tail_ + used_, 0, end - used_);
        for (unsigned i = 0; i != 8; ++i) tail_[end-1-i] = std::uint8_t(bitCount >> (i*8));
        block(tail_);
        if (end == 128) block(tail_ + 64);
        std::array<std::uint8_t,32> output;
        for (unsigned i = 0; i != output.size(); ++i) output[i] = std::uint8_t(h[i/4] >> (24-8*(i%4)));
        return hexBytes(output.data(), output.size());
    }
private:
    std::uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    std::uint8_t tail_[128];
    std::uint64_t length_ = 0;
    std::size_t used_ = 0;

    void block(const std::uint8_t* data) {
    constexpr std::uint32_t k[] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    auto rotr = [](std::uint32_t n, unsigned bits) { return (n >> bits) | (n << (32 - bits)); };
        std::uint32_t w[64];
        for (unsigned i = 0; i != 16; ++i) {
            const auto* p = data + 4 * i;
            w[i] = (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
                   (std::uint32_t(p[2]) << 8) | p[3];
        }
        for (unsigned i = 16; i != 64; ++i) {
            const auto x = w[i-15], y = w[i-2];
            w[i] = w[i-16] + (rotr(x,7)^rotr(x,18)^(x>>3)) + w[i-7] + (rotr(y,17)^rotr(y,19)^(y>>10));
        }
        auto a=h[0], b=h[1], c=h[2], d=h[3], e=h[4], f=h[5], g=h[6], z=h[7];
        for (unsigned i = 0; i != 64; ++i) {
            const auto t1 = z + (rotr(e,6)^rotr(e,11)^rotr(e,25)) + ((e&f)^(~e&g)) + k[i] + w[i];
            const auto t2 = (rotr(a,2)^rotr(a,13)^rotr(a,22)) + ((a&b)^(a&c)^(b&c));
            z=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=z;
    }
};

inline std::string sha256(const void* input, std::size_t size) {
    Sha256 hash;
    hash.update(input, size);
    return hash.finish();
}
}
