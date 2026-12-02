#include "md5.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace vkBasalt
{
    std::string md5Hash(const std::string& msg)
    {
        uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;

        static const uint32_t K[64] = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
        static const uint32_t S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                       5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                       4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                       6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

        size_t origLen = msg.size();
        size_t newLen  = origLen + 1;
        while (newLen % 64 != 56)
            newLen++;

        std::vector<uint8_t> data(newLen + 8, 0);
        std::memcpy(data.data(), msg.data(), origLen);
        data[origLen]   = 0x80;
        uint64_t bitLen = static_cast<uint64_t>(origLen) * 8;
        std::memcpy(data.data() + newLen, &bitLen, 8);

        for (size_t offset = 0; offset < data.size(); offset += 64) {
            uint32_t M[16];
            for (int i = 0; i < 16; i++)
                M[i] = static_cast<uint32_t>(data[offset + i * 4])
                       | (static_cast<uint32_t>(data[offset + i * 4 + 1]) << 8)
                       | (static_cast<uint32_t>(data[offset + i * 4 + 2]) << 16)
                       | (static_cast<uint32_t>(data[offset + i * 4 + 3]) << 24);

            uint32_t A = h0, B = h1, C = h2, D = h3;
            for (int i = 0; i < 64; i++) {
                uint32_t F = 0, g = 0;
                if (i < 16) {
                    F = (B & C) | (~B & D);
                    g = i;
                } else if (i < 32) {
                    F = (D & B) | (~D & C);
                    g = (5 * i + 1) % 16;
                } else if (i < 48) {
                    F = B ^ C ^ D;
                    g = (3 * i + 5) % 16;
                } else {
                    F = C ^ (B | ~D);
                    g = (7 * i) % 16;
                }
                F = F + A + K[i] + M[g];
                A = D;
                D = C;
                C = B;
                B = B + ((F << S[i]) | (F >> (32 - S[i])));
            }
            h0 += A;
            h1 += B;
            h2 += C;
            h3 += D;
        }

        uint8_t digest[16];
        uint32_t hs[4] = {h0, h1, h2, h3};
        for (int i = 0; i < 4; i++) {
            digest[i * 4]     = hs[i] & 0xff;
            digest[i * 4 + 1] = (hs[i] >> 8) & 0xff;
            digest[i * 4 + 2] = (hs[i] >> 16) & 0xff;
            digest[i * 4 + 3] = (hs[i] >> 24) & 0xff;
        }
        char hex[33];
        for (int i = 0; i < 16; i++)
            std::sprintf(hex + i * 2, "%02x", digest[i]);
        hex[32] = 0;
        return std::string(hex);
    }
} // namespace vkBasalt
