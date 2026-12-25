#include <kj/asset_media.hpp>

#include <algorithm>
#include <array>
#include <bit>

// Hashing dominates the time to open and save a large session, and x86-64 processors have instructions for it.
#if defined(__x86_64__) || defined(_M_X64)
#define KJ_SHA_X86 1
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#define KJ_SHA_TARGET
#else
#include <cpuid.h>
#define KJ_SHA_TARGET __attribute__((target("sha,sse4.1")))
#endif
#endif

namespace kj {
namespace {

constexpr std::array<std::uint32_t, 64> constants{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

using Compress = void (*)(std::array<std::uint32_t, 8>&, std::span<const std::uint8_t>);

void compress_block(std::array<std::uint32_t, 8>& digest, std::span<const std::uint8_t, 64> block) {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t i = 0; i < 16; ++i) {
        for (auto byte : block.subspan(i * 4, 4))
            words[i] = (words[i] << 8) | byte;
    }
    for (std::size_t i = 16; i < words.size(); ++i) {
        const auto x = words[i - 15], y = words[i - 2];
        const auto s0 = std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3);
        const auto s1 = std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = digest;
    for (std::size_t i = 0; i < words.size(); ++i) {
        const auto sum0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
        const auto sum1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
        const auto choice = (e & f) ^ (~e & g);
        const auto majority = (a & b) ^ (a & c) ^ (b & c);
        const auto first = h + sum1 + choice + constants[i] + words[i];
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + sum0 + majority;
    }
    const std::array state{a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < digest.size(); ++i) digest[i] += state[i];
}

// Whole blocks only.
void compress_portable(std::array<std::uint32_t, 8>& digest, std::span<const std::uint8_t> blocks) {
    for (; !blocks.empty(); blocks = blocks.subspan(64)) compress_block(digest, blocks.first<64>());
}

#ifdef KJ_SHA_X86
KJ_SHA_TARGET void compress_x86(std::array<std::uint32_t, 8>& digest, std::span<const std::uint8_t> blocks) {
    const auto load = [](const void* at) KJ_SHA_TARGET { return _mm_loadu_si128(static_cast<const __m128i*>(at)); };
    const auto big_endian = _mm_set_epi64x(0x0c0d0e0f08090a0bll, 0x0405060700010203ll);
    // The instructions hold the state as ABEF and CDGH.
    const auto low = _mm_shuffle_epi32(load(digest.data()), 0xb1);
    const auto high = _mm_shuffle_epi32(load(digest.data() + 4), 0x1b);
    auto abef = _mm_alignr_epi8(low, high, 8);
    auto cdgh = _mm_blend_epi16(high, low, 0xf0);
    for (; !blocks.empty(); blocks = blocks.subspan(64)) {
        const auto abef_before = abef, cdgh_before = cdgh;
        __m128i words[4];
        for (std::size_t i = 0; i < 4; ++i) words[i] = _mm_shuffle_epi8(load(blocks.data() + 16 * i), big_endian);
        for (std::size_t group = 0; group < 16; ++group) {
            const auto now = group % 4;
            if (group >= 4) {
                const auto last = words[(group + 3) % 4];
                const auto mixed = _mm_add_epi32(_mm_sha256msg1_epu32(words[now], words[(group + 1) % 4]),
                                                 _mm_alignr_epi8(last, words[(group + 2) % 4], 4));
                words[now] = _mm_sha256msg2_epu32(mixed, last);
            }
            const auto round = _mm_add_epi32(words[now], load(constants.data() + 4 * group));
            cdgh = _mm_sha256rnds2_epu32(cdgh, abef, round);
            abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_shuffle_epi32(round, 0x0e));
        }
        abef = _mm_add_epi32(abef, abef_before);
        cdgh = _mm_add_epi32(cdgh, cdgh_before);
    }
    const auto feba = _mm_shuffle_epi32(abef, 0x1b), dchg = _mm_shuffle_epi32(cdgh, 0xb1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(digest.data()), _mm_blend_epi16(feba, dchg, 0xf0));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(digest.data() + 4), _mm_alignr_epi8(dchg, feba, 8));
}

bool has_sha_instructions() noexcept {
    std::array<unsigned, 4> features{}, extended{};
#ifdef _MSC_VER
    std::array<int, 4> registers{};
    __cpuid(registers.data(), 0);
    if (registers[0] < 7) return false;
    __cpuid(registers.data(), 1);
    features[2] = static_cast<unsigned>(registers[2]);
    __cpuidex(registers.data(), 7, 0);
    extended[1] = static_cast<unsigned>(registers[1]);
#else
    if (!__get_cpuid(1, &features[0], &features[1], &features[2], &features[3]) ||
        !__get_cpuid_count(7, 0, &extended[0], &extended[1], &extended[2], &extended[3])) return false;
#endif
    // SSSE3, SSE4.1 and the SHA extensions.
    return (features[2] & (1u << 9)) && (features[2] & (1u << 19)) && (extended[1] & (1u << 29));
}
#endif

Compress best_compress() noexcept {
#ifdef KJ_SHA_X86
    if (has_sha_instructions()) return compress_x86;
#endif
    return compress_portable;
}

std::string digest_with(Compress compress, std::span<const std::uint8_t> bytes) {
    std::array<std::uint32_t, 8> digest{
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    auto bits = static_cast<std::uint64_t>(bytes.size()) * 8;
    const auto whole = bytes.size() / 64 * 64;
    compress(digest, bytes.first(whole));
    bytes = bytes.subspan(whole);
    std::array<std::uint8_t, 64> last{};
    std::ranges::copy(bytes, last.begin());
    last[bytes.size()] = 0x80;
    if (bytes.size() >= 56) {
        compress(digest, last);
        last.fill(0);
    }
    for (std::size_t i = 0; i < 8; ++i) {
        last[63 - i] = static_cast<std::uint8_t>(bits);
        bits >>= 8;
    }
    compress(digest, last);
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (auto word : digest)
        for (int shift = 28; shift >= 0; shift -= 4)
            result.push_back(hex[(word >> shift) & 15u]);
    return result;
}

} // namespace

std::string sha256(std::span<const std::uint8_t> bytes) {
    static const auto compress = best_compress();
    return digest_with(compress, bytes);
}

std::string sha256_portable(std::span<const std::uint8_t> bytes) { return digest_with(compress_portable, bytes); }

} // namespace kj
