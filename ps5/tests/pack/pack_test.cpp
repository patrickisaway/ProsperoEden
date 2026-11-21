// PS5 Lichii - host check of the guest memory packing (src/common/host_memory.cpp, PS5 block): the platform layer
// mocked with mmap/mprotect, guest threads writing and checking units while passes pack and unpack them.
// Run: ps5/tests/pack/run.sh
// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE 1
#include <sys/mman.h>
#include <ucontext.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <mutex>
#include <thread>
#include <random>
#include <utility>
#include <cstring>
#include <vector>
#include <atomic>
#include <ps5platform/shm.h>
using u8 = uint8_t; using u16 = uint16_t; using u32 = uint32_t; using u64 = uint64_t; using s64 = int64_t;
extern "C" void sceKernelDebugOutText(int, const char* s) { fputs(s, stderr); }
extern "C" int32_t sceKernelAvailableDirectMemorySize(int64_t, int64_t, size_t, int64_t*, size_t*) { return 0; }
extern "C" int64_t sceKernelGetDirectMemorySize() { return 0; }
// mock platform: a unit is committed once made RW; decommit drops its pages
static std::mutex units_lock; static std::set<uintptr_t> units; static std::atomic<long> committed{0};
static int prot(int p) { return (p & 1 ? PROT_READ : 0) | (p & 2 ? PROT_WRITE : 0); }
extern "C" int ps5_vrange_reserve(size_t bytes, void* hint, size_t, void** base) {
    void* p = mmap(hint, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return -1; *base = p; return 0; }
extern "C" int ps5_vrange_release(void* base, size_t bytes) { return munmap(base, bytes); }
extern "C" int ps5_vrange_commit(void* a, size_t bytes, int p) {
    std::lock_guard l{units_lock};
    for (uintptr_t at = uintptr_t(a); at < uintptr_t(a) + bytes; at += 0x10000)
        if (units.insert(at).second) { ++committed; mprotect((void*)at, 0x10000, PROT_READ|PROT_WRITE); memset((void*)at, 0, 0x10000); }
    return mprotect(a, bytes, prot(p)); }
// Whole units, swapped in filled (mremap replaces the mapping at once), as the platform layer maps a filled view.
extern "C" int ps5_vrange_commit_copy(void* a, size_t bytes, int p, const void* contents) {
    std::lock_guard l{units_lock};
    for (uintptr_t at = uintptr_t(a); at < uintptr_t(a) + bytes; at += 0x10000) {
        if (!units.insert(at).second) continue;
        ++committed;
        void* fill = mmap(nullptr, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memcpy(fill, (const char*)contents + (at - uintptr_t(a)), 0x10000);
        mprotect(fill, 0x10000, prot(p));
        if (mremap(fill, 0x10000, 0x10000, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)at) == MAP_FAILED) return -1;
    }
    return 0; }
extern "C" int ps5_vrange_decommit(void* a, size_t bytes) {
    std::lock_guard l{units_lock};
    for (uintptr_t at = uintptr_t(a); at < uintptr_t(a) + bytes; at += 0x10000)
        if (units.erase(at)) { --committed; madvise((void*)at, 0x10000, MADV_DONTNEED); mprotect((void*)at, 0x10000, PROT_NONE); }
    return 0; }
extern "C" void ps5_shm_live(ps5_shm_stats* s) { s->committed_bytes = committed * 0x10000; }
#define __PROSPERO__ 1
#include "block.inc"
void Common::SetCurrentThreadName(const char*) {}

int main() {
    constexpr size_t Size = size_t{1} << 30, Unit = 0x10000, Units = 8192; // touch the first 512 MiB: a pass packs a quarter of it (PassUnits)
    auto* base = static_cast<u8*>(Common::Ps5ReserveBackedOnTouch(Size));
    // shadow: what each unit should hold; units are filled with compressible patterns, some random, some zero
    std::vector<u32> seed(Units);
    auto fill = [&](size_t i, u32 v) { seed[i] = v; auto* w = reinterpret_cast<u32*>(base + i * Unit);
        std::mt19937 r(v); for (size_t k = 0; k < Unit / 4; ++k) w[k] = (v % 3 == 0) ? r() : (v % 3 == 1 ? 0 : (u32)(k / 64) * v); };
    auto check = [&](size_t i) { auto* w = reinterpret_cast<const u32*>(base + i * Unit); u32 v = seed[i];
        std::mt19937 r(v); for (size_t k = 0; k < Unit / 4; ++k) { u32 e = (v % 3 == 0) ? r() : (v % 3 == 1 ? 0 : (u32)(k / 64) * v);
            if (w[k] != e) { fprintf(stderr, "MISMATCH unit %zu word %zu\n", i, k); std::abort(); } } };
    for (size_t i = 0; i < Units; ++i) fill(i, u32(i * 7 + 1));
    std::atomic<bool> stop{false};
    std::mutex shadow; // a unit's writer owns it: threads take disjoint quarters
    std::vector<std::thread> guests;
    for (int t = 0; t < 4; ++t) guests.emplace_back([&, t] {
        std::mt19937 r(t); size_t ops = 0;
        while (!stop) { size_t i = t * (Units / 4) + r() % (Units / 8); // half of each quarter is hot, half goes cold
            if (r() % 2) fill(i, r()); else check(i); ++ops; }
        fprintf(stderr, "guest %d: %zu ops\n", t, ops); });
    // Readers, all over the same cold units one behind another: several faults at once on one packed or swapped-out
    // unit, whose bytes are fetched without the trim mutex (nobody writes these units, so the check needs no lock).
    for (int t = 0; t < 4; ++t) guests.emplace_back([&, t] {
        size_t reads = 0;
        while (!stop) for (size_t q = 0; q < 4 && !stop; ++q) {
            if (t == 0) { std::vector<uintptr_t> ahead; // (brought back at once)
                for (size_t i = q * (Units / 4) + Units / 8; i < (q + 1) * (Units / 4); ++i) ahead.push_back(uintptr_t(base + i * Unit) + 123);
                Common::Ps5WarmUnits(ahead.data(), ahead.size()); }
            for (size_t i = q * (Units / 4) + Units / 8; i < (q + 1) * (Units / 4) && !stop; ++i) { check(i); ++reads; } }
        fprintf(stderr, "reader %d: %zu units\n", t, reads); });
    for (int pass = 0; pass < 24; ++pass) {
        auto [resident, trimmed] = Common::Ps5TrimZeroUnits(uintptr_t(base), Size, true);
        fprintf(stderr, "pass %d: resident %zu MiB, given back %zu MiB, packed %lu units in %lu KiB, unpacks %lu warms %lu refused %lu\n",
                pass, resident >> 20, trimmed >> 20, (unsigned long)g_ps5_pack.units.load(), (unsigned long)g_ps5_pack.pages.load() * 4,
                (unsigned long)g_ps5_pack.unpacks.load(), (unsigned long)g_ps5_pack.warms.load(), (unsigned long)g_ps5_pack.refused.load());
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    stop = true; for (auto& g : guests) g.join();
    for (size_t i = 0; i < Units; ++i) check(i);
    // clear-whole path and release
    Common::Ps5DecommitUnit(uintptr_t(base) + 5 * Unit);
    for (size_t k = 0; k < Unit; ++k) if (base[5 * Unit + k]) { fprintf(stderr, "decommitted unit not zero\n"); return 1; }
    Common::Ps5ReleaseBackedOnTouch(base, Size);
    fprintf(stderr, "swap store: %lu slots written, %lu found there, %lu read back, %lu units still swapped out\n",
            (unsigned long)g_ps5_pack.swap_writes.load(), (unsigned long)g_ps5_pack.swap_found.load(),
            (unsigned long)g_ps5_pack.swap_reads.load(), (unsigned long)g_ps5_pack.swapped.load());
    if (g_ps5_pack.swapped.load() != 0 || g_ps5_pack.swap_reads.load() == 0) { fprintf(stderr, "swap store not exercised or leaked\n"); return 1; }
    fprintf(stderr, "store pages after release: %lu\nOK\n", (unsigned long)g_ps5_pack.pages.load());
    return g_ps5_pack.pages.load() == 0 ? 0 : 1;
}
