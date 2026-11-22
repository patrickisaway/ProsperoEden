// PS5 Lichii - memcmp for the whole executable. The system library's compares a byte at a time: 14 ns for 8
// bytes, 218 ns for 2 KiB, where 32 bytes at a time take 3 and 38; it was 2.6% of the GPU back thread in a race
// (docs/ps5/gpu-thread.md). Its memcpy is as fast as one written here, and is left alone.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstddef>
#include <cstdint>

#include <immintrin.h>

#include <chrono>
#include <cstring>

#include "platform.h"

extern "C" {

// (no_builtin: the compiler must not turn this into a call of memcmp)
__attribute__((no_builtin)) int ps5_fast_memcmp(const void* left, const void* right, size_t size) {
    const auto* a = static_cast<const unsigned char*>(left);
    const auto* b = static_cast<const unsigned char*>(right);
    size_t at = 0;
    for (; at + 32 <= size; at += 32) {
        const uint32_t differ = ~static_cast<uint32_t>(_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + at)),
                              _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + at)))));
        if (differ != 0) {
            at += static_cast<size_t>(__builtin_ctz(differ));
            return static_cast<int>(a[at]) - static_cast<int>(b[at]);
        }
    }
    for (; at + 8 <= size; at += 8) {
        const uint64_t x = *reinterpret_cast<const uint64_t __attribute__((may_alias, aligned(1)))*>(a + at);
        const uint64_t y = *reinterpret_cast<const uint64_t __attribute__((may_alias, aligned(1)))*>(b + at);
        if (x != y) {
            at += static_cast<size_t>(__builtin_ctzll(x ^ y)) >> 3;
            return static_cast<int>(a[at]) - static_cast<int>(b[at]);
        }
    }
    for (; at < size; ++at) {
        if (a[at] != b[at]) {
            return static_cast<int>(a[at]) - static_cast<int>(b[at]);
        }
    }
    return 0;
}

} // extern "C"

// Under these names it takes the place of the system library's for every caller in the executable. Hidden, and by
// the assembler (the attribute on a definition of memcmp did not hide it): a visible one becomes an export of the
// executable, which the converter to the console's format refuses.
__asm__(".globl memcmp\n.hidden memcmp\n.set memcmp, ps5_fast_memcmp\n"
        ".globl bcmp\n.hidden bcmp\n.set bcmp, ps5_fast_memcmp\n");

// Our memcmp against a byte loop, for every size to 300 at four offsets with a differing byte at each of several
// places, and what a compare of equal buffers costs. Run by the fastmem probe (/data/lichii-new/fastmem-probe.txt).
// (The system library's, measured before ours took its name: 14, 16, 21, 30, 65, 218, 856 and 6,930 ns for these
// sizes.)
void Ps5FastMemSelfCheck() {
    static unsigned char left[1 << 17], right[1 << 17];
    for (size_t i = 0; i < sizeof(left); ++i) {
        left[i] = right[i] = static_cast<unsigned char>(i * 131 + (i >> 8));
    }
    const auto plain = [](const volatile unsigned char* a, const volatile unsigned char* b, size_t size) {
        for (size_t at = 0; at < size; ++at) {
            if (a[at] != b[at]) {
                return a[at] < b[at] ? -1 : 1;
            }
        }
        return 0;
    };
    int wrong = 0;
    for (size_t size = 0; size <= 300; ++size) {
        for (size_t offset = 0; offset < 4; ++offset) {
            wrong += ps5_fast_memcmp(left + offset, right + offset, size) != 0;
            for (size_t at = 0; at < size; at += 1 + size / 7) {
                right[offset + at] ^= 0x40;
                const int ours = ps5_fast_memcmp(left + offset, right + offset, size);
                wrong += (ours < 0 ? -1 : ours > 0) != plain(left + offset, right + offset, size);
                right[offset + at] ^= 0x40;
            }
        }
    }
    say("probe: memcmp: %d wrong results (0 expected)", wrong);
    for (const size_t size : {size_t{8}, size_t{24}, size_t{64}, size_t{160}, size_t{512}, size_t{2048}, size_t{8192},
                              size_t{65536}}) {
        const int rounds = static_cast<int>((size_t{64} << 20) / (size + 64));
        unsigned sink = 0;
        const auto begin = std::chrono::steady_clock::now();
        for (int round = 0; round < rounds; ++round) {
            sink += static_cast<unsigned>(std::memcmp(left + (round & 63), right + (round & 63), size));
        }
        const double ns =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count() / rounds;
        say("probe: memcmp of %zu equal bytes: %.1f ns (%u)", size, ns, sink);
    }
}
