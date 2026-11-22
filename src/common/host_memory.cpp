// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef _WIN32

#include <iterator>
#include "common/container/unordered_map.h"
#include <boost/icl/separate_interval_set.hpp>
#include <windows.h>
#include <psapi.h>
#include <vector>
#include "common/dynamic_library.h"

#else // ^^^ Windows ^^^ vvv POSIX vvv

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <boost/icl/interval_set.hpp>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "common/scope_exit.h"

#if defined(__linux__)
#include <sys/random.h>
#elif defined(__APPLE__)
#include <sys/types.h>
#include <sys/random.h>
#include <mach/vm_map.h>
#include <mach/mach.h>
#elif defined(__FreeBSD__)
#include <sys/shm.h>
#elif defined(__OPENORBIS__)
#include <orbis/libkernel.h>
#endif

#ifdef __PROSPERO__
// PS5: the guest's DRAM is a reserved range of the platform layer, backed with direct memory 64 KiB at a time as it
// is first touched (ps5platform/shm.h). Plain anonymous memory would be charged to the title's flexible budget, a
// few hundred MiB, and the console has no fastmem views of a lazily backed object, so there is no fastmem yet.
#include <signal.h>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <unordered_map>
#include <shared_mutex>
#include <limits>
#include <thread>
#include <fmt/format.h>
#include "common/host_memory.h"
#include "common/thread.h"
#include <unistd.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <memory>
#include <vector>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <string>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <ps5platform/context.h>
#include <ps5platform/kernel.h>
#include <ps5platform/klog.h>
#include <ps5platform/shm.h>
#define ZSTD_STATIC_LINKING_ONLY // (a decompression context in static storage: the fault handler unpacks)
#include <zstd.h>

extern "C" int32_t sceKernelAvailableDirectMemorySize(int64_t search_start, int64_t search_end, size_t alignment,
                                                     int64_t* start, size_t* size);
extern "C" int64_t sceKernelGetDirectMemorySize();

namespace {
constexpr uintptr_t PS5_COMMIT_UNIT = 0x10000; // (the platform layer's direct-memory unit)
// The learned prefetch (below Ps5WarmUnits).
void Ps5NoteFault(uintptr_t base, u64 content);
void Ps5HashTableInsert(u64 content, u32 index);
void Ps5PrefetchStart(uintptr_t base);
void Ps5PrefetchSave(uintptr_t base);
// Packing, after ProsperoEden's CRAM pack (src/guest_memory_service.inc there), per 64 KiB unit: a pass makes a backed
// unit no-access (cold); still untouched at the next pass, it is compressed into the store and given back, and its
// next touch unpacks it. A touch that undoes it leaves the unit alone for 2, 4 ... 64 passes. Large ranges only (the
// guest's DRAM); every field is under its unit's lock (Ps5UnitLock).
struct Ps5PackState {
    explicit Ps5PackState(size_t units)
        : cold(new u64[(units + 63) / 64]()), packed(new u32[units]()), packed_size(new u16[units]()),
          wait(new u8[units]()), level(new u8[units]()), unpackable(new u64[(units + 63) / 64]()),
          swapped(new u32[units]()), moves(new u16[units]()), hash(new u64[units]()), gone(new u8[units]()) {}
    std::unique_ptr<u64[]> cold;       // a bit per unit backed and no-access since the last pass
    std::unique_ptr<u32[]> packed;     // the store page + 1 where a packed unit's bytes are, 0 when not packed
    std::unique_ptr<u16[]> packed_size; // their packed (zstd) size
    std::unique_ptr<u8[]> wait, level;  // passes to leave a unit alone, and how long the next wait is (2^level)
    std::unique_ptr<u64[]> unpackable;  // a bit per unit that stayed cold, would not pack and was not swapped out
    std::unique_ptr<u32[]> swapped;     // the swap store's slot + 1 where a unit's bytes are, 0 when not there
    // Counts a unit's packs and swap-outs: a fault that fetched its bytes without the trim mutex (Ps5FetchUnit) puts
    // them back only if the unit is still packed as it was then.
    std::unique_ptr<u16[]> moves;
    // The content hash (Ps5Hash) of a unit's bytes when it was last packed or swapped out, 0 before: the learned
    // prefetch finds units by it, as the swap store does.
    std::unique_ptr<u64[]> hash;
    std::unique_ptr<u8[]> gone; // why a unit was last given back whole: 0 never, 1 zero at a pass, 2 cleared for the guest
};
constexpr size_t PS5_PACK_MIN_RANGE = size_t{1} << 30;
// Every live HostMemory's range (the emulator holds several at once): base 0 is a free slot.
struct Ps5GuestRange {
    std::atomic<uintptr_t> base{}, size{};
    std::atomic<std::atomic<u64>*> committed{}; // (a bit per 64 KiB unit backed now, for the zero trim)
    std::atomic<Ps5PackState*> pack{};
    std::atomic<bool> exec{}; // (a JIT's code cache: its units are backed read, write and execute)
    // (diagnostics) new units backed here since the memory line, and the last one's fault: address, code, write
    std::atomic<u64> new_units{}, last_address{}, last_rip{};
    // The packed range's units are backed here and not by the platform library (Ps5Back): the direct memory + 1 of
    // each, 0 while it has none, and the protection it was last given (0xff: not known).
    std::atomic<std::atomic<s64>*> direct{};
    std::atomic<std::atomic<u8>*> given{};
};
constexpr size_t PS5_MAX_GUEST_RANGES = 256;
Ps5GuestRange g_ps5_guest_ranges[PS5_MAX_GUEST_RANGES];
// The direct memory + 1 of an own unit (Ps5Back), 0 for one that has none or is the platform library's.
s64 Ps5OwnDirect(uintptr_t unit) {
    for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t base = range.base.load(std::memory_order_acquire);
        if (base != 0 && unit - base < range.size.load(std::memory_order_acquire)) {
            const auto* const direct = range.direct.load(std::memory_order_acquire);
            return direct != nullptr ? direct[(unit - base) / PS5_COMMIT_UNIT].load(std::memory_order_acquire) : 0;
        }
    }
    return 0;
}
// Held while a unit is backed, checked for zeros or given back: a unit the trim checks is read only meanwhile, and a
// write to it waits here, then finds it given back (and backs it again, zero) or writable again. One lock for 64 units
// (a word of Ps5PackState's bit arrays), hashed into a table: faults in different parts of guest memory, and the
// packing pass, no longer wait for one another. (One mutex for everything held a third of the fault time in T-44860's
// the field.) Nothing takes two of them at once.
constexpr size_t PS5_UNIT_LOCKS = 1024;
std::mutex g_ps5_unit_locks[PS5_UNIT_LOCKS];
std::mutex& Ps5UnitLock(uintptr_t base, size_t index) {
    const u64 key = (static_cast<u64>(base) >> 16) + index / 64;
    return g_ps5_unit_locks[(key * 0x9E3779B97F4A7C15ull) >> 54];
}
// The pack store's allocation (Ps5StoreAlloc, Ps5StoreFree), taken under a unit's lock.
std::mutex g_ps5_store_mutex;
// Ranges larger than the view area holds belong at 0x10_0000_0000 and above: lower, a 14 GiB range is granted at
// 0x9_0000_0000 but direct memory cannot be mapped into it (EINVAL; PS5_PayloadSDK's platform/docs/PROBE.md).
// From 0x80_0000_0000, past the guest's 39-bit address space: a page entry holds host minus guest address, and 0
// reads as no pointer, so guest memory backed at its own address (seen from 0x10_0000_0000: T-4C3F0's heap
// at 0x11_89C0_0000) asserted and crashed the game.
std::atomic<uintptr_t> g_ps5_next_hint{0x80'0000'0000};
// Released bases, tried first, as mmap reuses a freed hole: Lichii replaces the guest memory (4 GiB, then the Switch 2
// game's 14 GiB) while pointers into the first one are still held; on Linux the second lands where the first was.
std::mutex g_ps5_released_mutex;
std::vector<uintptr_t> g_ps5_released;

// On; EDEN_PS5_OWN_UNITS=0 leaves the packed range's units to the platform library, as before.
bool Ps5OwnUnitsWanted() {
    static const bool wanted = [] {
        const char* const value = std::getenv("EDEN_PS5_OWN_UNITS");
        return !(value != nullptr && value[0] == '0');
    }();
    return wanted;
}

void Ps5AddRange(uintptr_t base, uintptr_t size, bool exec = false) {
    const size_t words = (size / PS5_COMMIT_UNIT + 63) / 64;
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        uintptr_t free = 0;
        if (range.base.load(std::memory_order_relaxed) == 0) {
            range.size.store(size, std::memory_order_release);
            delete[] range.committed.exchange(new std::atomic<u64>[words](), std::memory_order_acq_rel);
            delete range.pack.exchange(size >= PS5_PACK_MIN_RANGE ? new Ps5PackState(size / PS5_COMMIT_UNIT) : nullptr,
                                       std::memory_order_acq_rel);
            const bool own = size >= PS5_PACK_MIN_RANGE && !exec && Ps5OwnUnitsWanted();
            delete[] range.direct.exchange(own ? new std::atomic<s64>[size / PS5_COMMIT_UNIT]() : nullptr,
                                           std::memory_order_acq_rel);
            delete[] range.given.exchange(own ? new std::atomic<u8>[size / PS5_COMMIT_UNIT]() : nullptr,
                                          std::memory_order_acq_rel);
            range.exec.store(exec, std::memory_order_release);
            if (range.base.compare_exchange_strong(free, base, std::memory_order_acq_rel)) {
                if (size >= PS5_PACK_MIN_RANGE && !exec) {
                    Ps5PrefetchStart(base);
                }
                return;
            }
        }
    }
    char line[112];
    std::snprintf(line, sizeof(line), "PS5 guest memory: more than %zu ranges, %#lx is not backed on touch\n",
                  PS5_MAX_GUEST_RANGES, static_cast<unsigned long>(base));
    sceKernelDebugOutText(0, line);
}

// The pack store: a reserved range of 4 KiB pages, backed 64 KiB at a time while any page in it holds packed bytes.
constexpr size_t PS5_STORE_PAGE = 4096;
constexpr size_t PS5_STORE_BYTES = size_t{8} << 30;
constexpr size_t PS5_STORE_PAGES = PS5_STORE_BYTES / PS5_STORE_PAGE;
constexpr size_t PS5_PACK_MAX_PAGES = 12; // (a unit that does not pack to 48 KiB stays as it is)
uintptr_t g_ps5_store = 0;
u64 g_ps5_store_used[PS5_STORE_PAGES / 64];
u8 g_ps5_store_unit_pages[PS5_STORE_BYTES / PS5_COMMIT_UNIT];
size_t g_ps5_store_cursor = 0;
struct {
    std::atomic<u64> units{}, pages{}, packs{}, unpacks{}, warms{}, refused{}, failures{};
    std::atomic<u64> store_units{}; // the store's 64 KiB units backed now (its pages in use, and the gaps between them)
    std::atomic<u64> unpackable{};  // units marked in Ps5PackState::unpackable
    std::atomic<u64> swapped{}, swap_writes{}, swap_found{}, swap_reads{}; // units in the swap store now; slots
                                                                           // written, found there, read back
} g_ps5_pack;
// (never reset: the stutter trace) zstd decompression of packed units, and the commits that put units back with their
// bytes, in ns
std::atomic<u64> g_ps5_decompress_ns{}, g_ps5_commit_copy_ns{}, g_ps5_commit_copies{};
u64 Ps5MonotonicNs();

// The swap store: cold units that would not pack, on the console's SSD (<cache>/swap). store.bin is 64 KiB slots,
// index.bin their contents' hashes in slot order. A slot is found by its contents and both files stay between runs,
// so what a run finds there again (a game's own data, loaded as it was last time) costs no write; a slot is never
// rewritten. Writes are kept under 4 GiB an hour with 512 MiB to start, and the store under 8 GiB: at three hours a
// day that is under 5 TB a year, of the hundreds a drive like the console's is made for. EDEN_PS5_SWAP=0 turns it off.
constexpr size_t PS5_SWAP_SLOTS = (size_t{8} << 30) / PS5_COMMIT_UNIT;
constexpr size_t PS5_SWAP_TABLE = PS5_SWAP_SLOTS * 2; // (a power of two)
constexpr s64 PS5_SWAP_BURST = s64{512} << 20, PS5_SWAP_PER_SECOND = (s64{4} << 30) / 3600;
int g_ps5_swap_store = -1, g_ps5_swap_index = -1; // -1: not opened yet; -2: no store
u32 g_ps5_swap_slots = 0;
u32 g_ps5_swap_table[PS5_SWAP_TABLE]; // slot + 1 by hash, open addressing
u64 g_ps5_swap_hash[PS5_SWAP_SLOTS];
s64 g_ps5_swap_budget = PS5_SWAP_BURST;

u64 Ps5Hash(const u8* bytes) {
    u64 hash = 0x9E3779B97F4A7C15ull;
    for (size_t at = 0; at < PS5_COMMIT_UNIT; at += 8) {
        u64 word;
        std::memcpy(&word, bytes + at, 8);
        hash = (hash ^ word) * 0xFF51AFD7ED558CCDull;
        hash ^= hash >> 29;
    }
    return hash;
}

void Ps5SwapInsert(u64 hash, u32 slot) {
    size_t at = hash & (PS5_SWAP_TABLE - 1);
    while (g_ps5_swap_table[at] != 0) {
        at = (at + 1) & (PS5_SWAP_TABLE - 1);
    }
    g_ps5_swap_table[at] = slot + 1;
}

// (the pass's thread) The files, and the slots earlier runs left in them.
bool Ps5SwapOpen() {
    if (g_ps5_swap_store != -1) {
        return g_ps5_swap_store >= 0;
    }
    g_ps5_swap_store = -2;
    const char* const off = std::getenv("EDEN_PS5_SWAP");
    const char* const cache = std::getenv("XDG_CACHE_HOME");
    if ((off != nullptr && off[0] == '0') || cache == nullptr) {
        return false;
    }
    const std::string folder = std::string{cache} + "/swap";
    mkdir(folder.c_str(), 0777);
    const int store = open((folder + "/store.bin").c_str(), O_RDWR | O_CREAT, 0666);
    const int index = open((folder + "/index.bin").c_str(), O_RDWR | O_CREAT, 0666);
    struct stat status{};
    if (store < 0 || index < 0 || fstat(store, &status) != 0) {
        if (store >= 0) {
            close(store);
        }
        if (index >= 0) {
            close(index);
        }
        return false;
    }
    // A slot counts when both its hash and all of its bytes are there (a run may have ended between the two).
    const size_t whole = (std::min)(static_cast<size_t>(status.st_size) / PS5_COMMIT_UNIT, PS5_SWAP_SLOTS);
    const ssize_t read_bytes = pread(index, g_ps5_swap_hash, whole * sizeof(u64), 0);
    g_ps5_swap_slots = read_bytes > 0 ? static_cast<u32>(static_cast<size_t>(read_bytes) / sizeof(u64)) : 0;
    for (u32 slot = 0; slot < g_ps5_swap_slots; ++slot) {
        Ps5SwapInsert(g_ps5_swap_hash[slot], slot);
    }
    g_ps5_swap_index = index;
    g_ps5_swap_store = store;
    return true;
}

// (the pass's thread, no lock held) The slot holding these 64 KiB, written now if the store has none and the write
// budget allows: SIZE_MAX when it is not in the store.
size_t Ps5SwapOut(const u8* bytes) {
    if (!Ps5SwapOpen()) {
        return SIZE_MAX;
    }
    static u8 check[PS5_COMMIT_UNIT];
    const u64 hash = Ps5Hash(bytes);
    for (size_t at = hash & (PS5_SWAP_TABLE - 1); g_ps5_swap_table[at] != 0; at = (at + 1) & (PS5_SWAP_TABLE - 1)) {
        const u32 slot = g_ps5_swap_table[at] - 1;
        if (g_ps5_swap_hash[slot] == hash &&
            pread(g_ps5_swap_store, check, PS5_COMMIT_UNIT, static_cast<off_t>(slot) * PS5_COMMIT_UNIT) ==
                static_cast<ssize_t>(PS5_COMMIT_UNIT) &&
            std::memcmp(check, bytes, PS5_COMMIT_UNIT) == 0) {
            g_ps5_pack.swap_found.fetch_add(1, std::memory_order_relaxed);
            return slot;
        }
    }
    if (g_ps5_swap_slots == PS5_SWAP_SLOTS || g_ps5_swap_budget < static_cast<s64>(PS5_COMMIT_UNIT)) {
        return SIZE_MAX;
    }
    const u32 slot = g_ps5_swap_slots;
    if (pwrite(g_ps5_swap_store, bytes, PS5_COMMIT_UNIT, static_cast<off_t>(slot) * PS5_COMMIT_UNIT) !=
            static_cast<ssize_t>(PS5_COMMIT_UNIT) ||
        pwrite(g_ps5_swap_index, &hash, sizeof(hash), static_cast<off_t>(slot) * sizeof(hash)) != sizeof(hash)) {
        return SIZE_MAX;
    }
    g_ps5_swap_budget -= static_cast<s64>(PS5_COMMIT_UNIT);
    g_ps5_swap_hash[slot] = hash;
    Ps5SwapInsert(hash, slot);
    ++g_ps5_swap_slots;
    g_ps5_pack.swap_writes.fetch_add(1, std::memory_order_relaxed);
    return slot;
}

// (diagnostics) Where the last pass's time went: the pass's thread writes, the memory line reads.
struct Ps5PassTimes {
    u64 lock_wait_us, hold_us, hold_max_us, pack_us, swap_us, units;
};
Ps5PassTimes g_ps5_pass_times{};
// The same, never reset, for the stutter trace: lock hold, lock wait, packing and swap time (us), and the longest
// hold since its last frame.
std::atomic<u64> g_ps5_pass_hold_total_us{}, g_ps5_pass_wait_total_us{}, g_ps5_pass_pack_total_us{},
    g_ps5_pass_swap_total_us{}, g_ps5_pass_frame_max_us{};

u64 Ps5NowUs() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

// How long the trim mutex is held, counted when it goes out of scope (it is declared after the lock) or is stopped.
struct Ps5HoldTimer {
    u64 since = Ps5NowUs();
    bool running = true;
    void Stop() {
        if (running) {
            const u64 held = Ps5NowUs() - since;
            g_ps5_pass_times.hold_us += held;
            g_ps5_pass_times.hold_max_us = (std::max)(g_ps5_pass_times.hold_max_us, held);
            g_ps5_pass_hold_total_us.fetch_add(held, std::memory_order_relaxed);
            if (held > g_ps5_pass_frame_max_us.load(std::memory_order_relaxed)) {
                g_ps5_pass_frame_max_us.store(held, std::memory_order_relaxed);
            }
            running = false;
        }
    }
    void Start() {
        since = Ps5NowUs();
        running = true;
    }
    ~Ps5HoldTimer() {
        Stop();
    }
};

// Next fit over the store's pages, backing the units the run starts to use: the first page, or SIZE_MAX when full.
size_t Ps5StoreAlloc(size_t pages) {
    std::scoped_lock store_lock{g_ps5_store_mutex};
    size_t run = 0;
    for (size_t step = 0, at = g_ps5_store_cursor; step < PS5_STORE_PAGES + pages; ++step, ++at) {
        if (at == PS5_STORE_PAGES) {
            at = 0;
            run = 0;
        }
        if (g_ps5_store_used[at / 64] & (u64{1} << (at % 64))) {
            run = 0;
            continue;
        }
        if (++run < pages) {
            continue;
        }
        const size_t first = at + 1 - pages;
        const size_t unit_low = first * PS5_STORE_PAGE / PS5_COMMIT_UNIT, unit_high = at * PS5_STORE_PAGE / PS5_COMMIT_UNIT;
        for (size_t unit = unit_low; unit <= unit_high; ++unit) {
            if (g_ps5_store_unit_pages[unit] != 0) {
                continue;
            }
            if (ps5_vrange_commit(reinterpret_cast<void*>(g_ps5_store + unit * PS5_COMMIT_UNIT), PS5_COMMIT_UNIT,
                                  PS5_SHM_READ | PS5_SHM_WRITE) != 0) {
                for (size_t undo = unit_low; undo < unit; ++undo) {
                    if (g_ps5_store_unit_pages[undo] == 0) {
                        ps5_vrange_decommit(reinterpret_cast<void*>(g_ps5_store + undo * PS5_COMMIT_UNIT),
                                            PS5_COMMIT_UNIT);
                        g_ps5_pack.store_units.fetch_sub(1, std::memory_order_relaxed);
                    }
                }
                return SIZE_MAX;
            }
            g_ps5_pack.store_units.fetch_add(1, std::memory_order_relaxed);
        }
        for (size_t page = first; page <= at; ++page) {
            g_ps5_store_used[page / 64] |= u64{1} << (page % 64);
            ++g_ps5_store_unit_pages[page * PS5_STORE_PAGE / PS5_COMMIT_UNIT];
        }
        g_ps5_store_cursor = at + 1 == PS5_STORE_PAGES ? 0 : at + 1;
        g_ps5_pack.pages.fetch_add(pages, std::memory_order_relaxed);
        return first;
    }
    return SIZE_MAX;
}

void Ps5StoreFree(size_t first, size_t pages) {
    std::scoped_lock store_lock{g_ps5_store_mutex};
    for (size_t page = first; page < first + pages; ++page) {
        g_ps5_store_used[page / 64] &= ~(u64{1} << (page % 64));
        const size_t unit = page * PS5_STORE_PAGE / PS5_COMMIT_UNIT;
        if (--g_ps5_store_unit_pages[unit] == 0) {
            ps5_vrange_decommit(reinterpret_cast<void*>(g_ps5_store + unit * PS5_COMMIT_UNIT), PS5_COMMIT_UNIT);
            g_ps5_pack.store_units.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    g_ps5_pack.pages.fetch_sub(pages, std::memory_order_relaxed);
}

size_t Ps5StorePages(size_t bytes) {
    return (bytes + PS5_STORE_PAGE - 1) / PS5_STORE_PAGE;
}

// A unit that would not stay packed is left alone for a while, longer each time.
void Ps5Backoff(Ps5PackState& pack, size_t index) {
    pack.wait[index] = static_cast<u8>(2u << pack.level[index]);
    if (pack.level[index] < 5) {
        ++pack.level[index];
    }
}
// A touch undid the unit's packing (or cooling).
void Ps5SetUnpackable(Ps5PackState& pack, size_t index, bool unpackable) {
    const u64 bit = u64{1} << (index % 64);
    if (((pack.unpackable[index / 64] & bit) != 0) != unpackable) {
        pack.unpackable[index / 64] ^= bit;
        unpackable ? g_ps5_pack.unpackable.fetch_add(1, std::memory_order_relaxed)
                   : g_ps5_pack.unpackable.fetch_sub(1, std::memory_order_relaxed);
    }
}

void Ps5Warmed(Ps5PackState& pack, size_t index) {
    Ps5SetUnpackable(pack, index, false);
    Ps5Backoff(pack, index);
    g_ps5_pack.warms.fetch_add(1, std::memory_order_relaxed);
}

// Where a fault fetches a unit's bytes without the trim mutex: the decompression and the read from the swap store
// were most of what every other faulting thread waited for (T-44860's the field: 4.6 s of 15.6 s of faults in 110 s).
// A few, claimed by the handler; with none free the unit is fetched under the mutex into the first, as before.
struct Ps5FaultScratch {
    std::atomic<bool> busy{};
    ZSTD_DCtx* dctx{};
    alignas(64) char unit[PS5_COMMIT_UNIT];
    char packed[PS5_PACK_MAX_PAGES * PS5_STORE_PAGE];
    alignas(64) char workspace[size_t{256} << 10]; // (no allocation in a fault handler)
};
Ps5FaultScratch g_ps5_fault_scratch[8];
Ps5FaultScratch* Ps5ClaimScratch() {
    for (size_t at = 0; at < std::size(g_ps5_fault_scratch); ++at) {
        if (!g_ps5_fault_scratch[at].busy.exchange(true, std::memory_order_acquire)) {
            return &g_ps5_fault_scratch[at];
        }
    }
    return nullptr;
}

// A packed unit's bytes from their copy in `scratch.packed`, or a swapped-out unit's from the store's `slot`, into
// `scratch.unit`. Needs no lock: the copy is the scratch's own, and a slot of the swap store keeps its contents.
bool Ps5FetchUnit(Ps5FaultScratch& scratch, size_t packed_bytes, size_t slot) {
    if (packed_bytes != 0) {
        if (scratch.dctx == nullptr) {
            scratch.dctx = ZSTD_initStaticDCtx(scratch.workspace, sizeof(scratch.workspace));
        }
        const u64 begin = Ps5MonotonicNs();
        const bool ok = scratch.dctx != nullptr && ZSTD_decompressDCtx(scratch.dctx, scratch.unit, PS5_COMMIT_UNIT,
                                                                       scratch.packed, packed_bytes) == PS5_COMMIT_UNIT;
        g_ps5_decompress_ns.fetch_add(Ps5MonotonicNs() - begin, std::memory_order_relaxed);
        return ok;
    }
    const off_t offset = static_cast<off_t>(slot) * PS5_COMMIT_UNIT;
    size_t done = 0;
    while (done < PS5_COMMIT_UNIT) {
        const ssize_t got = pread(g_ps5_swap_store, scratch.unit + done, PS5_COMMIT_UNIT - done, offset + done);
        if (got > 0) {
            done += static_cast<size_t>(got);
        } else if (got == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

// Under the trim mutex: the fetched bytes, back in the unit (backed again, read-write). Committed with them: a unit
// backed first and filled after would show other threads zeros (or the memory's last use) and lose their writes.

// ---- The fastmem window (EDEN_PS5_FASTMEM=1; docs/ps5/critical-path.md) ---------------------------------------
// The guest's address space, reserved once, where the JIT reads and writes guest memory with one instruction. A
// 16 KiB page of it is a second view of the page of the guest's DRAM mapped there, made when it is first touched.
// Only guest mappings whose address and DRAM offset differ by a multiple of 16 KiB can be shown this way, and only
// the first of a DRAM page's mappings; the rest is left reserved, and the JIT falls back to its page table lookup at
// the instruction that touches it. A view follows its unit: none while the unit is given back, packed or swapped
// out (the view goes before the unit does), no access while it is cold, read only while the pass looks at it.
// Every view and level changes under its unit's lock.
extern "C" int32_t sceKernelVirtualQuery(const void* address, int flags, void* info, size_t info_size);
extern "C" int32_t sceKernelMprotect(const void* address, size_t length, int protection);
extern "C" bool (*dynarmic_fault_prehook)(int, siginfo_t*, void*);
constexpr uintptr_t PS5_WINDOW_PAGE = 0x4000;
// Where the window is: reserved once, before any touch-backed range (Ps5PlaceWindow), low in the part of the
// address space direct memory maps into (about 0x10_0000_0000 to 0x100_0000_0000), with the touch-backed ranges
// handed out above it. 0: none.
// 256 GiB: the guest's code, alias, stack and heap regions are under it (T-44860's heap is at 0x21_0620_0000 and
// ends under 0x23_0000_0000); an address past it takes the JIT's range check to the callbacks.
constexpr uintptr_t PS5_WINDOW_BYTES = uintptr_t{1} << Common::Ps5WindowBits;
uintptr_t g_ps5_window_place = 0;
std::atomic<bool> g_ps5_window_taken{};
// On; EDEN_PS5_FASTMEM=0 turns the window off (the JIT then takes its plain tables for every access).
bool Ps5FastmemWanted() {
    static const bool wanted = [] {
        const char* const value = std::getenv("EDEN_PS5_FASTMEM");
        return !(value != nullptr && value[0] == '0');
    }();
    return wanted;
}
constexpr size_t PS5_WINDOW_LEAF = 4096; // (pages a leaf: 64 MiB of the window)
struct Ps5WindowPage {
    std::atomic<u32> backing{}; // the DRAM's 16 KiB page shown here + 1, 0 for none
    std::atomic<u8> guest{};    // the guest's access to its four 4 KiB pages: bit 2i read, bit 2i+1 write
    std::atomic<u8> shown{};    // a view is mapped here
    std::atomic<u8> parts{};    // the 4 KiB pages of it the guest has mapped (bit i)
    // Its mapped pages do not share one console page (two mappings meet here and one is not a moved page, or the
    // guest's memory does not line up): no view while any of them stays mapped.
    std::atomic<u8> dead{};
    std::atomic<u32> next{};    // another window page showing the same DRAM page + 1 (a second mapping: a stack)
};
struct Ps5Window {
    uintptr_t base{}, size{}, backing_base{}, backing_size{};
    uintptr_t arena_begin{}; // (offset in the backing) where the moved ranges' pages start: past the guest's DRAM
    std::unique_ptr<std::atomic<Ps5WindowPage*>[]> leaves;
    std::unique_ptr<std::atomic<u32>[]> reverse; // by DRAM page: the first window page showing it + 1 (then next)
    std::unique_ptr<std::atomic<u8>[]> level;    // by DRAM unit: 0 not backed, 1 no access, 2 read, 3 read and write
    std::shared_mutex map_mutex;                 // Map and Unmap alone; Protect with other Protects
    std::atomic<u64> shows{}, hides{}, faults{}, mirrored{}, skipped{}, protects{}, protect_calls{};
    // What a fault in the window came to: 0 a view made, 1 its unit brought back, 2 no mapping shown here, 3 the
    // guest's own protection (4 on a write), 5 no view could be made, 6 shown already.
    std::atomic<u64> outcome[7]{};
    std::atomic<u64> left_out[3]{}; // (diagnostics) window pages a Map left dead, by why
    std::atomic<u64> dead_faults[6]{}; // (diagnostics) faults on pages with no view, by why
    std::atomic<u64> excluded{};       // window pages taken out for the GPU's caching
    std::unique_ptr<std::atomic<u32>[]> unmapped; // (diagnostics) faults with no mapping shown, by 64 MiB of window
    Ps5WindowPage* Find(size_t page) const {
        if (page / PS5_WINDOW_LEAF >= size / PS5_WINDOW_PAGE / PS5_WINDOW_LEAF) {
            return nullptr;
        }
        Ps5WindowPage* const leaf = leaves[page / PS5_WINDOW_LEAF].load(std::memory_order_acquire);
        return leaf != nullptr ? leaf + page % PS5_WINDOW_LEAF : nullptr;
    }
};
constexpr size_t PS5_MAX_WINDOWS = 4;
std::atomic<Ps5Window*> g_ps5_windows[PS5_MAX_WINDOWS];

Ps5Window* Ps5WindowOfBacking(uintptr_t address) {
    for (const auto& slot : g_ps5_windows) {
        Ps5Window* const window = slot.load(std::memory_order_acquire);
        if (window != nullptr && address - window->backing_base < window->backing_size) {
            return window;
        }
    }
    return nullptr;
}

// The guest's access with the pages it has not mapped left out of the count: they are padding of a moved range
// (Ps5ArenaAllocate), which nothing else holds.
u8 Ps5WindowGuest(const Ps5WindowPage& record) {
    u8 guest = record.guest.load(std::memory_order_relaxed);
    const u8 parts = record.parts.load(std::memory_order_relaxed);
    for (size_t i = 0; i < 4; ++i) {
        if ((parts >> i & 1) == 0) {
            guest |= static_cast<u8>(3u << (2 * i));
        }
    }
    return guest;
}

// What a view may allow: the least of what the guest gives its four pages and what the unit's level gives.
int Ps5WindowProtection(u8 guest, u8 level) {
    const bool read = (guest & 0x55) == 0x55 && level >= 2;
    const bool write = read && (guest & 0xAA) == 0xAA && level >= 3;
    return (read ? PS5_SHM_READ : 0) | (write ? PS5_SHM_WRITE : 0);
}

// The unit's views take the level's access. (The unit's lock is held.)
void Ps5WindowLevel(void* unit_pointer, int protection) {
    const auto unit = reinterpret_cast<uintptr_t>(unit_pointer);
    Ps5Window* const window = Ps5WindowOfBacking(unit);
    if (window == nullptr) {
        return;
    }
    const size_t page = (unit - window->backing_base) / PS5_WINDOW_PAGE;
    const u8 level = (protection & PS5_SHM_WRITE) ? 3 : ((protection & PS5_SHM_READ) ? 2 : 1);
    window->level[page / 4].store(level, std::memory_order_relaxed);
    for (size_t i = 0; i < 4; ++i) {
        for (u32 shown_at = window->reverse[page + i].load(std::memory_order_relaxed); shown_at != 0;) {
            Ps5WindowPage* const record = window->Find(shown_at - 1);
            if (record == nullptr) {
                break;
            }
            if (record->shown.load(std::memory_order_relaxed) != 0) {
                sceKernelMprotect(reinterpret_cast<void*>(window->base + (shown_at - 1) * PS5_WINDOW_PAGE),
                                  PS5_WINDOW_PAGE, Ps5WindowProtection(Ps5WindowGuest(*record), level));
            }
            shown_at = record->next.load(std::memory_order_relaxed);
        }
    }
}

// The unit's views go, before its memory does. (The unit's lock is held.)
void Ps5WindowHide(void* unit_pointer) {
    const auto unit = reinterpret_cast<uintptr_t>(unit_pointer);
    Ps5Window* const window = Ps5WindowOfBacking(unit);
    if (window == nullptr) {
        return;
    }
    const size_t page = (unit - window->backing_base) / PS5_WINDOW_PAGE;
    window->level[page / 4].store(0, std::memory_order_relaxed);
    for (size_t i = 0; i < 4; ++i) {
        for (u32 shown_at = window->reverse[page + i].load(std::memory_order_relaxed); shown_at != 0;) {
            Ps5WindowPage* const record = window->Find(shown_at - 1);
            if (record == nullptr) {
                break;
            }
            if (record->shown.exchange(0, std::memory_order_relaxed) != 0) {
                ps5_shm_unmap(reinterpret_cast<void*>(window->base + (shown_at - 1) * PS5_WINDOW_PAGE),
                              PS5_WINDOW_PAGE, PS5_SHM_KEEP_RESERVED);
                window->hides.fetch_add(1, std::memory_order_relaxed);
            }
            shown_at = record->next.load(std::memory_order_relaxed);
        }
    }
}

// Views of the unit's pages that are mapped in the guest and not shown yet. (The unit's lock is held, and the unit
// is backed.) The kernel names the direct memory behind the unit; a view is that memory mapped again.
bool Ps5WindowShow(Ps5Window& window, size_t unit_index) {
    const uintptr_t unit = window.backing_base + unit_index * PS5_COMMIT_UNIT;
    const u8 level = window.level[unit_index].load(std::memory_order_relaxed);
    const s64 own_direct = Ps5OwnDirect(unit);
    bool all = true;
    for (size_t i = 0; i < 4; ++i) {
      for (u32 shown_at = window.reverse[unit_index * 4 + i].load(std::memory_order_relaxed), following = 0;
           shown_at != 0; shown_at = following) {
        Ps5WindowPage* const record = window.Find(shown_at - 1);
        if (record == nullptr) {
            break;
        }
        following = record->next.load(std::memory_order_relaxed);
        if (record->shown.load(std::memory_order_relaxed) != 0) {
            continue;
        }
        // (a page at a time: a unit whose pages differ in protection is several mappings to the kernel)
        const uintptr_t page = unit + i * PS5_WINDOW_PAGE;
        u64 info[9]{};
        int32_t queried = -1;
        if (own_direct != 0) { // (the unit's memory is known here: no query)
            info[0] = unit;
            info[1] = unit + PS5_COMMIT_UNIT;
            info[2] = static_cast<u64>(own_direct - 1);
            queried = 0;
        } else {
            queried = sceKernelVirtualQuery(reinterpret_cast<void*>(page), 0, info, sizeof(info));
        }
        int mapped = -1;
        if (queried == 0 && page >= info[0] && page + PS5_WINDOW_PAGE <= info[1]) {
            const ps5_shm direct{static_cast<int64_t>(info[2] + (page - info[0])), PS5_WINDOW_PAGE};
            void* view = nullptr;
            mapped = ps5_shm_map(&direct, 0, PS5_WINDOW_PAGE,
                                 reinterpret_cast<void*>(window.base + (shown_at - 1) * PS5_WINDOW_PAGE),
                                 Ps5WindowProtection(Ps5WindowGuest(*record), level), PS5_SHM_FIXED, &view);
        }
        if (mapped == 0) {
            record->shown.store(1, std::memory_order_relaxed);
            window.shows.fetch_add(1, std::memory_order_relaxed);
        } else {
            all = false;
            static std::atomic<u32> reported{};
            if (reported.fetch_add(1, std::memory_order_relaxed) < 16) {
                char line[192];
                std::snprintf(line, sizeof(line),
                              "PS5 fastmem window: no view of %#lx at %#lx: query %#x [%#lx, %#lx) +%#lx, map %#x\n",
                              static_cast<unsigned long>(page),
                              static_cast<unsigned long>(window.base + (shown_at - 1) * PS5_WINDOW_PAGE),
                              static_cast<unsigned>(queried), static_cast<unsigned long>(info[0]),
                              static_cast<unsigned long>(info[1]), static_cast<unsigned long>(info[2]),
                              static_cast<unsigned>(mapped));
                sceKernelDebugOutText(0, line);
            }
        }
      }
    }
    return all;
}

// Backing a unit of the packed range. On the console a new mapping costs about 2 us and an unmap or a protection
// change 26-54 us (docs/ps5/kernel-calls.md); the platform library's commit maps a view to fill the unit, unmaps
// it, maps the unit and sets its protection, 83 us in a fault. Here a stock of zeroed units is kept mapped in a
// staging range by a helper thread, and a fault maps one of them at its address: one cheap call. A unit that comes
// back with contents (unpacked, read from the swap store) is filled through its staging view first.
constexpr size_t PS5_STOCK_SLOTS = 512;
constexpr s64 PS5_STOCK_BUSY = std::numeric_limits<s64>::min();
struct Ps5Stock {
    std::atomic<uintptr_t> staging{};
    // A slot: 0 empty (the helper fills it), the direct memory + 1 of a zeroed unit mapped at the slot, or busy while
    // a fault takes it.
    std::atomic<s64> slots[PS5_STOCK_SLOTS]{};
    std::atomic<u32> next{};
    std::atomic<u64> taken{}, missed{}, made{};
    std::atomic<u64> committed{}; // bytes backed through here
};
Ps5Stock g_ps5_stock;

int Ps5AllocateUnit(int64_t& direct) {
    return sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), PS5_COMMIT_UNIT, PS5_COMMIT_UNIT,
                                         PS5_KERNEL_DIRECT_TYPE_CPU, &direct);
}

void Ps5StockHelper() {
    // Placed with the guest's ranges, far from where the kernel puts mappings of its own choice: a unit given back
    // while a slot still shows it leaves the slot's address free until the next unit is mapped there, and down
    // there another thread's mapping took such a place (a crash 27 s into two field runs).
    void* staging = nullptr;
    const uintptr_t hint = g_ps5_next_hint.fetch_add(size_t{1} << 30); // (hints stay 1 GiB apart)
    if (ps5_vrange_reserve(PS5_STOCK_SLOTS * PS5_COMMIT_UNIT, reinterpret_cast<void*>(hint), PS5_COMMIT_UNIT,
                           &staging) != 0) {
        return;
    }
    g_ps5_stock.staging.store(reinterpret_cast<uintptr_t>(staging), std::memory_order_release);
    for (;;) {
        bool filled = false, short_of_memory = false;
        for (size_t slot = 0; slot < PS5_STOCK_SLOTS && !short_of_memory; ++slot) {
            if (g_ps5_stock.slots[slot].load(std::memory_order_relaxed) != 0) {
                continue;
            }
            int64_t direct = -1;
            if (Ps5AllocateUnit(direct) != 0) {
                short_of_memory = true; // (the pool is empty for the moment: faults take their own way meanwhile)
                break;
            }
            // Over the view of the unit the slot held last, which is the guest's now and is not written from here.
            void* at = static_cast<u8*>(staging) + slot * PS5_COMMIT_UNIT;
            if (sceKernelMapDirectMemory(&at, PS5_COMMIT_UNIT, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE,
                                         PS5_KERNEL_MAP_FIXED, direct, PS5_WINDOW_PAGE) != 0) {
                sceKernelReleaseDirectMemory(direct, PS5_COMMIT_UNIT);
                short_of_memory = true;
                break;
            }
            std::memset(at, 0, PS5_COMMIT_UNIT); // (direct memory comes back with what it held)
            g_ps5_stock.slots[slot].store(direct + 1, std::memory_order_release);
            g_ps5_stock.made.fetch_add(1, std::memory_order_relaxed);
            filled = true;
        }
        if (!filled) {
            usleep(short_of_memory ? 5000 : 300);
        }
    }
}

// A zeroed unit out of the stock: its direct memory, with its slot busy until Ps5StockDone. -1 for none.
s64 Ps5StockTake(size_t& slot) {
    if (g_ps5_stock.staging.load(std::memory_order_acquire) == 0) {
        return -1;
    }
    const u32 from = g_ps5_stock.next.fetch_add(1, std::memory_order_relaxed);
    for (size_t tried = 0; tried < PS5_STOCK_SLOTS; ++tried) {
        slot = (from + tried) % PS5_STOCK_SLOTS;
        s64 value = g_ps5_stock.slots[slot].load(std::memory_order_relaxed);
        if (value > 0 && g_ps5_stock.slots[slot].compare_exchange_strong(value, PS5_STOCK_BUSY,
                                                                         std::memory_order_acq_rel)) {
            g_ps5_stock.taken.fetch_add(1, std::memory_order_relaxed);
            return value - 1;
        }
    }
    g_ps5_stock.missed.fetch_add(1, std::memory_order_relaxed);
    return -1;
}
void Ps5StockDone(size_t slot) {
    g_ps5_stock.slots[slot].store(0, std::memory_order_release);
}

// The range that keeps its own units and the unit's index in it, or nullptr.
Ps5GuestRange* Ps5OwnRange(uintptr_t unit, size_t& index) {
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t base = range.base.load(std::memory_order_acquire);
        if (base != 0 && unit - base < range.size.load(std::memory_order_acquire)) {
            index = (unit - base) / PS5_COMMIT_UNIT;
            return range.direct.load(std::memory_order_acquire) != nullptr ? &range : nullptr;
        }
    }
    return nullptr;
}

// Under the unit's lock: the unit gets memory, zero or holding `contents`, with read and write access.
int Ps5Back(Ps5GuestRange& range, size_t index, void* unit, const void* contents) {
    constexpr int kReadWrite = PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE;
    size_t slot = 0;
    int64_t direct = Ps5StockTake(slot);
    const bool stocked = direct >= 0;
    if (stocked) {
        if (contents != nullptr) {
            std::memcpy(reinterpret_cast<void*>(g_ps5_stock.staging.load(std::memory_order_relaxed) +
                                                slot * PS5_COMMIT_UNIT),
                        contents, PS5_COMMIT_UNIT);
        }
    } else {
        // None in stock: as the platform library does it, through a view of this unit's own.
        if (const int result = Ps5AllocateUnit(direct); result != 0) {
            return result;
        }
        void* fill = nullptr;
        if (const int result = sceKernelMapDirectMemory(&fill, PS5_COMMIT_UNIT, kReadWrite, 0, direct, PS5_WINDOW_PAGE);
            result != 0) {
            sceKernelReleaseDirectMemory(direct, PS5_COMMIT_UNIT);
            return result;
        }
        if (contents != nullptr) {
            std::memcpy(fill, contents, PS5_COMMIT_UNIT);
        } else {
            std::memset(fill, 0, PS5_COMMIT_UNIT);
        }
        sceKernelMunmap(fill, PS5_COMMIT_UNIT);
    }
    void* at = unit;
    const int result =
        sceKernelMapDirectMemory(&at, PS5_COMMIT_UNIT, kReadWrite, PS5_KERNEL_MAP_FIXED, direct, PS5_WINDOW_PAGE);
    if (stocked) {
        Ps5StockDone(slot);
    }
    if (result != 0 || at != unit) {
        if (result == 0) {
            sceKernelMunmap(at, PS5_COMMIT_UNIT);
        }
        sceKernelReleaseDirectMemory(direct, PS5_COMMIT_UNIT);
        return result != 0 ? result : PS5_SHM_NO_PLACE;
    }
    range.direct.load(std::memory_order_relaxed)[index].store(direct + 1, std::memory_order_release);
    range.given.load(std::memory_order_relaxed)[index].store(PS5_SHM_READ | PS5_SHM_WRITE, std::memory_order_relaxed);
    g_ps5_stock.committed.fetch_add(PS5_COMMIT_UNIT, std::memory_order_relaxed);
    return 0;
}

// An own unit with no access is parked: its mapping is taken away and its memory kept. Bringing it back is then a
// map (2 us) where giving a protected unit its access again is a protection change (26 us, and 26 more for each of
// its views in the window: a warm's fault cost 120 us). Its views go when it is parked and are made again at its
// next touch through the window. EDEN_PS5_PARK=0: no access by protection, as before.
constexpr u8 PS5_GIVEN_PARKED = 0xfe;
bool Ps5ParkWanted() {
    static const bool wanted = [] {
        const char* const value = std::getenv("EDEN_PS5_PARK");
        return !(value != nullptr && value[0] == '0');
    }();
    return wanted;
}

// A unit of the guest's DRAM takes a protection, and its views with it; or is given back, its views first.
int Ps5UnitProtect(void* unit, int protection) {
    size_t index = 0;
    int result;
    bool parked = false;
    if (Ps5GuestRange* const range = Ps5OwnRange(reinterpret_cast<uintptr_t>(unit), index)) {
        constexpr int kReadWrite = PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE;
        const int wanted = protection & (PS5_SHM_READ | PS5_SHM_WRITE);
        result = 0;
        auto& given = range->given.load(std::memory_order_relaxed)[index];
        auto& direct = range->direct.load(std::memory_order_relaxed)[index];
        if (direct.load(std::memory_order_acquire) == 0) {
            result = Ps5Back(*range, index, unit, nullptr);
        } else if (given.load(std::memory_order_relaxed) == PS5_GIVEN_PARKED && wanted != 0) {
            void* at = unit;
            result = sceKernelMapDirectMemory(&at, PS5_COMMIT_UNIT, kReadWrite, PS5_KERNEL_MAP_FIXED,
                                              direct.load(std::memory_order_relaxed) - 1, PS5_WINDOW_PAGE);
            if (result == 0) {
                given.store(PS5_SHM_READ | PS5_SHM_WRITE, std::memory_order_relaxed);
            }
        }
        parked = given.load(std::memory_order_relaxed) == PS5_GIVEN_PARKED;
        if (result == 0 && !parked && given.load(std::memory_order_relaxed) != wanted) {
            if (wanted == 0 && Ps5ParkWanted()) {
                // A reservation over the mapping, in one call: an unmap first would leave the address free for
                // another thread's mapping to land on for a moment (it did: a crash 27 s into a field run).
                Ps5WindowHide(unit);
                void* placed = unit;
                result = sceKernelReserveVirtualRange(&placed, PS5_COMMIT_UNIT, PS5_KERNEL_MAP_FIXED, PS5_COMMIT_UNIT);
                if (result == 0) {
                    given.store(PS5_GIVEN_PARKED, std::memory_order_relaxed);
                    parked = true;
                }
            } else {
                result = sceKernelMprotect(unit, PS5_COMMIT_UNIT, wanted); // (the same bits as the kernel's)
                if (result == 0) {
                    given.store(static_cast<u8>(wanted), std::memory_order_relaxed);
                }
            }
        }
    } else {
        result = ps5_vrange_commit(unit, PS5_COMMIT_UNIT, protection);
    }
    if (result == 0 && !parked) {
        Ps5WindowLevel(unit, protection);
    }
    return result;
}

// The packing pass reads a parked unit through a view of its own: 64 of them side by side, taken away in one call.
// A unit given back meanwhile loses its view first (Ps5ScratchDrop): releasing its memory would unmap the view and
// leave that address free for another thread's mapping, which the next reset would then replace.
constexpr size_t PS5_SCRATCH_SLOTS = 64;
std::mutex g_ps5_scratch_mutex;
uintptr_t g_ps5_scratch = 0;
size_t g_ps5_scratch_used = 0;
uintptr_t g_ps5_scratch_units[PS5_SCRATCH_SLOTS];
const u8* Ps5ScratchView(Ps5GuestRange& range, size_t index, uintptr_t unit) {
    std::scoped_lock lock{g_ps5_scratch_mutex};
    if (g_ps5_scratch == 0) {
        void* reserved = nullptr;
        const uintptr_t hint = g_ps5_next_hint.fetch_add(size_t{1} << 30); // (hints stay 1 GiB apart)
        if (ps5_vrange_reserve(PS5_SCRATCH_SLOTS * PS5_COMMIT_UNIT, reinterpret_cast<void*>(hint), PS5_COMMIT_UNIT,
                               &reserved) != 0) {
            return nullptr;
        }
        g_ps5_scratch = reinterpret_cast<uintptr_t>(reserved);
    }
    if (g_ps5_scratch_used == PS5_SCRATCH_SLOTS) {
        void* placed = reinterpret_cast<void*>(g_ps5_scratch);
        if (sceKernelReserveVirtualRange(&placed, PS5_SCRATCH_SLOTS * PS5_COMMIT_UNIT, PS5_KERNEL_MAP_FIXED,
                                         PS5_COMMIT_UNIT) != 0) {
            return nullptr;
        }
        g_ps5_scratch_used = 0;
    }
    const s64 direct = range.direct.load(std::memory_order_relaxed)[index].load(std::memory_order_acquire);
    if (direct == 0) {
        return nullptr;
    }
    void* at = reinterpret_cast<void*>(g_ps5_scratch + g_ps5_scratch_used * PS5_COMMIT_UNIT);
    if (sceKernelMapDirectMemory(&at, PS5_COMMIT_UNIT, PS5_KERNEL_PROT_CPU_READ, PS5_KERNEL_MAP_FIXED, direct - 1,
                                 PS5_WINDOW_PAGE) != 0) {
        return nullptr;
    }
    g_ps5_scratch_units[g_ps5_scratch_used++] = unit;
    return static_cast<const u8*>(at);
}
void Ps5ScratchDrop(uintptr_t unit) {
    std::scoped_lock lock{g_ps5_scratch_mutex};
    for (size_t slot = 0; slot < g_ps5_scratch_used; ++slot) {
        if (g_ps5_scratch_units[slot] == unit) {
            void* placed = reinterpret_cast<void*>(g_ps5_scratch + slot * PS5_COMMIT_UNIT);
            sceKernelReserveVirtualRange(&placed, PS5_COMMIT_UNIT, PS5_KERNEL_MAP_FIXED, PS5_COMMIT_UNIT);
            g_ps5_scratch_units[slot] = 0;
        }
    }
}
int Ps5UnitGiveBack(void* unit) {
    Ps5WindowHide(unit);
    size_t index = 0;
    if (Ps5GuestRange* const range = Ps5OwnRange(reinterpret_cast<uintptr_t>(unit), index)) {
        auto& direct = range->direct.load(std::memory_order_relaxed)[index];
        const s64 held = direct.load(std::memory_order_acquire);
        if (held == 0) {
            return 0;
        }
        int result = 0;
        if (range->given.load(std::memory_order_relaxed)[index].load(std::memory_order_relaxed) != PS5_GIVEN_PARKED) {
            void* placed = unit;
            result = sceKernelReserveVirtualRange(&placed, PS5_COMMIT_UNIT, PS5_KERNEL_MAP_FIXED, PS5_COMMIT_UNIT);
            if (result != 0) {
                return result;
            }
        }
        Ps5ScratchDrop(reinterpret_cast<uintptr_t>(unit));
        sceKernelReleaseDirectMemory(held - 1, PS5_COMMIT_UNIT);
        direct.store(0, std::memory_order_release);
        g_ps5_stock.committed.fetch_sub(PS5_COMMIT_UNIT, std::memory_order_relaxed);
        return result;
    }
    return ps5_vrange_decommit(unit, PS5_COMMIT_UNIT);
}

// Under the window's map lock: the record's view and its place in its console page's list go.
void Ps5WindowDrop(Ps5Window& window, Ps5WindowPage& record, uintptr_t page) {
    const u32 backing = record.backing.load(std::memory_order_relaxed);
    if (backing == 0) {
        return;
    }
    std::scoped_lock unit_lock{Ps5UnitLock(window.backing_base, (backing - 1) / 4)};
    record.backing.store(0, std::memory_order_release);
    if (record.shown.exchange(0, std::memory_order_relaxed) != 0) {
        ps5_shm_unmap(reinterpret_cast<void*>(window.base + page * PS5_WINDOW_PAGE), PS5_WINDOW_PAGE,
                      PS5_SHM_KEEP_RESERVED);
        window.hides.fetch_add(1, std::memory_order_relaxed);
    }
    record.guest.store(0, std::memory_order_relaxed);
    const u32 after = record.next.exchange(0, std::memory_order_relaxed);
    if (window.reverse[backing - 1].load(std::memory_order_relaxed) == page + 1) {
        window.reverse[backing - 1].store(after, std::memory_order_relaxed);
        return;
    }
    for (u32 at = window.reverse[backing - 1].load(std::memory_order_relaxed); at != 0;) {
        Ps5WindowPage* const other = window.Find(at - 1);
        if (other == nullptr) {
            break;
        }
        const u32 following = other->next.load(std::memory_order_relaxed);
        if (following == page + 1) {
            other->next.store(after, std::memory_order_relaxed);
            break;
        }
        at = following;
    }
}

// Under the record's unit lock: its view, if there is one, takes what its parts now allow.
void Ps5WindowReapply(Ps5Window& window, Ps5WindowPage& record, uintptr_t page, u32 backing) {
    if (record.shown.load(std::memory_order_relaxed) != 0) {
        sceKernelMprotect(reinterpret_cast<void*>(window.base + page * PS5_WINDOW_PAGE), PS5_WINDOW_PAGE,
                          Ps5WindowProtection(Ps5WindowGuest(record),
                                              window.level[backing / 4].load(std::memory_order_relaxed)));
    }
}

// A window page shows one console page, so the guest's 4 KiB pages in it must all be in that one page at their own
// places: a mapping that covers it whole and lines up, or moved pages (Ps5ArenaMapPart keeps one console page per
// window page, whatever mappings its parts belong to). Anything else leaves it dead until all its pages are unmapped.
void Ps5WindowMap(Ps5Window& window, uintptr_t address, uintptr_t offset, uintptr_t length, bool read, bool write) {
    if (address + length > window.size || offset + length > window.backing_size) {
        window.skipped.fetch_add(length, std::memory_order_relaxed);
        return;
    }
    std::unique_lock lock{window.map_mutex};
    const bool lines_up = ((address - offset) & (PS5_WINDOW_PAGE - 1)) == 0;
    const bool moved = offset >= window.arena_begin;
    const uintptr_t end = address + length;
    const u8 access = static_cast<u8>((read ? 1u : 0u) | (write ? 2u : 0u));
    for (uintptr_t page = address / PS5_WINDOW_PAGE; page * PS5_WINDOW_PAGE < end; ++page) {
        auto& leaf = window.leaves[page / PS5_WINDOW_LEAF];
        if (leaf.load(std::memory_order_relaxed) == nullptr) {
            leaf.store(new Ps5WindowPage[PS5_WINDOW_LEAF](), std::memory_order_release);
        }
        Ps5WindowPage& record = leaf.load(std::memory_order_relaxed)[page % PS5_WINDOW_LEAF];
        u8 parts = 0, guest = 0;
        for (size_t i = 0; i < 4; ++i) {
            if (const uintptr_t part = page * PS5_WINDOW_PAGE + i * 0x1000; part >= address && part < end) {
                parts |= static_cast<u8>(1u << i);
                guest |= static_cast<u8>(access << (2 * i));
            }
        }
        const u32 backing = lines_up ? static_cast<u32>((offset + page * PS5_WINDOW_PAGE - address) / PS5_WINDOW_PAGE) : 0;
        const bool usable = lines_up && (parts == 0xF || moved);
        const u8 before = record.parts.load(std::memory_order_relaxed);
        record.parts.store(before | parts, std::memory_order_relaxed);
        if (before == 0 && usable) {
            std::scoped_lock unit_lock{Ps5UnitLock(window.backing_base, backing / 4)};
            record.dead.store(0, std::memory_order_relaxed);
            record.guest.store(guest, std::memory_order_relaxed);
            record.next.store(window.reverse[backing].load(std::memory_order_relaxed), std::memory_order_relaxed);
            window.reverse[backing].store(static_cast<u32>(page + 1), std::memory_order_relaxed);
            record.backing.store(backing + 1, std::memory_order_release);
            window.mirrored.fetch_add(PS5_WINDOW_PAGE, std::memory_order_relaxed);
        } else if (before != 0 && usable && moved && record.dead.load(std::memory_order_relaxed) == 0 &&
                   record.backing.load(std::memory_order_relaxed) == backing + 1) {
            std::scoped_lock unit_lock{Ps5UnitLock(window.backing_base, backing / 4)};
            // (more of the same moved page: its part takes this mapping's access, whatever an earlier one left)
            u8 merged = record.guest.load(std::memory_order_relaxed);
            for (size_t i = 0; i < 4; ++i) {
                if ((parts >> i & 1) != 0) {
                    merged = static_cast<u8>((merged & ~(3u << (2 * i))) | (access << (2 * i)));
                }
            }
            record.guest.store(merged, std::memory_order_relaxed);
            Ps5WindowReapply(window, record, page, backing);
        } else {
            // (diagnostics) why: 0 does not line up, 1 an end of a mapping that is not moved, 2 parts that disagree
            const size_t why = !lines_up ? 0 : (!usable ? 1 : 2);
            Ps5WindowDrop(window, record, page);
            record.dead.store(static_cast<u8>(1 + why), std::memory_order_relaxed);
            window.skipped.fetch_add(PS5_WINDOW_PAGE, std::memory_order_relaxed);
            window.left_out[why].fetch_add(1, std::memory_order_relaxed);
            if (static std::atomic<u32> told[3]{}; length >= (16u << 10) && told[why].fetch_add(1) < 12) {
                char line[192];
                std::snprintf(line, sizeof(line),
                              "PS5 fastmem window: left out (%zu) guest %#lx +%#lx at backing %#lx%s, page %#lx had "
                              "parts %#x\n",
                              why, static_cast<unsigned long>(address), static_cast<unsigned long>(length),
                              static_cast<unsigned long>(offset), moved ? " (moved)" : "",
                              static_cast<unsigned long>(page * PS5_WINDOW_PAGE), before);
                sceKernelDebugOutText(0, line);
            }
        }
    }
}

void Ps5WindowUnmap(Ps5Window& window, uintptr_t address, uintptr_t length) {
    std::unique_lock lock{window.map_mutex};
    const uintptr_t end = address + length;
    for (uintptr_t page = address / PS5_WINDOW_PAGE; page * PS5_WINDOW_PAGE < end; ++page) {
        Ps5WindowPage* const record = window.Find(page);
        if (record == nullptr) {
            page = (page / PS5_WINDOW_LEAF + 1) * PS5_WINDOW_LEAF - 1; // (nothing in this leaf)
            continue;
        }
        u8 parts = record->parts.load(std::memory_order_relaxed);
        if (parts == 0) {
            continue;
        }
        u8 gone = 0;
        for (size_t i = 0; i < 4; ++i) {
            if (const uintptr_t part = page * PS5_WINDOW_PAGE + i * 0x1000; part >= address && part < end) {
                gone |= static_cast<u8>(1u << i);
            }
        }
        parts &= static_cast<u8>(~gone);
        record->parts.store(parts, std::memory_order_relaxed);
        const u32 backing = record->backing.load(std::memory_order_relaxed);
        if (parts == 0) {
            Ps5WindowDrop(window, *record, page);
            record->dead.store(0, std::memory_order_relaxed);
        } else if (backing != 0 && (backing - 1) * PS5_WINDOW_PAGE < window.arena_begin) {
            // What is left of a mapping that covered the page: its console page holds other memory beside it.
            Ps5WindowDrop(window, *record, page);
            record->dead.store(4, std::memory_order_relaxed);
        } else if (backing != 0) {
            std::scoped_lock unit_lock{Ps5UnitLock(window.backing_base, (backing - 1) / 4)};
            u8 guest = record->guest.load(std::memory_order_relaxed);
            for (size_t i = 0; i < 4; ++i) {
                if ((gone >> i & 1) != 0) {
                    guest &= static_cast<u8>(~(3u << (2 * i)));
                }
            }
            record->guest.store(guest, std::memory_order_relaxed);
            Ps5WindowReapply(window, *record, page, backing - 1);
        }
    }
}

// Pages the GPU caches, or read-traps, leave the window until they are unmapped: their accesses take the tables,
// where the mark is a table entry. As views they took a protection change each time the caching began or ended,
// 26-43 us a call whatever its size (docs/ps5/kernel-calls.md), 146,000 calls in a T-44860 field run, on the guest's
// threads.
void Ps5WindowExclude(Ps5Window& window, uintptr_t address, uintptr_t length) {
    std::shared_lock lock{window.map_mutex};
    const uintptr_t end = address + length;
    for (uintptr_t page = address / PS5_WINDOW_PAGE; page * PS5_WINDOW_PAGE < end; ++page) {
        Ps5WindowPage* const record = window.Find(page);
        if (record == nullptr) {
            page = (page / PS5_WINDOW_LEAF + 1) * PS5_WINDOW_LEAF - 1;
            continue;
        }
        if (record->backing.load(std::memory_order_relaxed) == 0) {
            continue; // (out already, or nothing here)
        }
        Ps5WindowDrop(window, *record, page);
        record->dead.store(5, std::memory_order_relaxed);
        window.excluded.fetch_add(1, std::memory_order_relaxed);
    }
}

// The guest's access to its pages in [address, address + length), which a view's is the least of. A unit's views
// change under its lock, in one call where they are next to each other.
void Ps5WindowProtect(Ps5Window& window, uintptr_t address, uintptr_t length, bool read, bool write) {
    std::shared_lock lock{window.map_mutex};
    window.protects.fetch_add(1, std::memory_order_relaxed);
    const uintptr_t end = address + length;
    const u8 access = static_cast<u8>((read ? 1u : 0u) | (write ? 2u : 0u));
    for (uintptr_t page = address / PS5_WINDOW_PAGE; page * PS5_WINDOW_PAGE < end;) {
        Ps5WindowPage* const first = window.Find(page);
        const u32 backing = first != nullptr ? first->backing.load(std::memory_order_relaxed) : 0;
        if (backing == 0) {
            ++page;
            continue;
        }
        const size_t unit = (backing - 1) / 4;
        std::scoped_lock unit_lock{Ps5UnitLock(window.backing_base, unit)};
        const u8 level = window.level[unit].load(std::memory_order_relaxed);
        uintptr_t run = 0, run_pages = 0;
        int run_protection = 0;
        const auto flush = [&] {
            if (run_pages != 0) {
                sceKernelMprotect(reinterpret_cast<void*>(window.base + run * PS5_WINDOW_PAGE),
                                  run_pages * PS5_WINDOW_PAGE, run_protection);
                window.protect_calls.fetch_add(1, std::memory_order_relaxed);
                run_pages = 0;
            }
        };
        // This unit's pages, while they follow one another in the window.
        for (; page * PS5_WINDOW_PAGE < end; ++page) {
            Ps5WindowPage* const record = window.Find(page);
            const u32 at = record != nullptr ? record->backing.load(std::memory_order_relaxed) : 0;
            if (at == 0 || (at - 1) / 4 != unit) {
                break;
            }
            u8 guest = record->guest.load(std::memory_order_relaxed);
            const u8 parts = record->parts.load(std::memory_order_relaxed);
            for (size_t i = 0; i < 4; ++i) {
                const uintptr_t part = page * PS5_WINDOW_PAGE + i * 0x1000;
                if (part >= address && part < end && (parts >> i & 1) != 0) {
                    guest = static_cast<u8>((guest & ~(3u << (2 * i))) | (access << (2 * i)));
                }
            }
            const u8 before = Ps5WindowGuest(*record);
            if (guest == record->guest.load(std::memory_order_relaxed)) {
                flush();
                continue;
            }
            record->guest.store(guest, std::memory_order_relaxed);
            guest = Ps5WindowGuest(*record);
            if (record->shown.load(std::memory_order_relaxed) == 0 ||
                Ps5WindowProtection(guest, level) == Ps5WindowProtection(before, level)) {
                flush();
                continue;
            }
            const int protection = Ps5WindowProtection(guest, level);
            if (run_pages != 0 && (run + run_pages != page || run_protection != protection)) {
                flush();
            }
            if (run_pages == 0) {
                run = page;
                run_protection = protection;
            }
            ++run_pages;
        }
        flush();
    }
}

bool Ps5PutBack(Ps5PackState& pack, size_t index, void* unit, const char* bytes) {
    const u64 begin = Ps5MonotonicNs();
    size_t own_index = 0;
    Ps5GuestRange* const own = Ps5OwnRange(reinterpret_cast<uintptr_t>(unit), own_index);
    const int committed =
        own != nullptr && own->direct.load(std::memory_order_relaxed)[own_index].load(std::memory_order_acquire) == 0
            ? Ps5Back(*own, own_index, unit, bytes)
            : ps5_vrange_commit_copy(unit, PS5_COMMIT_UNIT, PS5_SHM_READ | PS5_SHM_WRITE, bytes);
    if (committed == 0) {
        Ps5WindowLevel(unit, PS5_SHM_READ | PS5_SHM_WRITE);
    }
    g_ps5_commit_copy_ns.fetch_add(Ps5MonotonicNs() - begin, std::memory_order_relaxed);
    g_ps5_commit_copies.fetch_add(1, std::memory_order_relaxed);
    if (committed != 0) {
        return false;
    }
    if (pack.packed[index] != 0) {
        Ps5StoreFree(pack.packed[index] - 1, Ps5StorePages(pack.packed_size[index]));
        pack.packed[index] = 0;
        g_ps5_pack.units.fetch_sub(1, std::memory_order_relaxed);
        g_ps5_pack.unpacks.fetch_add(1, std::memory_order_relaxed);
    } else {
        pack.swapped[index] = 0;
        g_ps5_pack.swapped.fetch_sub(1, std::memory_order_relaxed);
        g_ps5_pack.swap_reads.fetch_add(1, std::memory_order_relaxed);
    }
    Ps5Warmed(pack, index);
    return true;
}

// Under the trim mutex: a unit given back whole, packed or not, holds nothing in the store.
void Ps5DropPacked(Ps5PackState& pack, size_t index) {
    pack.cold[index / 64] &= ~(u64{1} << (index % 64));
    Ps5SetUnpackable(pack, index, false);
    if (pack.swapped[index] != 0) { // (its slot stays: the store is found by contents)
        pack.swapped[index] = 0;
        g_ps5_pack.swapped.fetch_sub(1, std::memory_order_relaxed);
    }
    if (pack.packed[index] != 0) {
        Ps5StoreFree(pack.packed[index] - 1, Ps5StorePages(pack.packed_size[index]));
        pack.packed[index] = 0;
        g_ps5_pack.units.fetch_sub(1, std::memory_order_relaxed);
    }
}

void Ps5RemoveRange(uintptr_t base) {
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        uintptr_t expected = base;
        if (range.base.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
            return;
        }
    }
}
std::atomic<u64> g_ps5_touch_commits{};
constexpr size_t PS5_COMMIT_LOG = 1 << 16; // (bring-up diagnostics: the units committed, for the fault scan)
uintptr_t g_ps5_commit_log[PS5_COMMIT_LOG];
struct sigaction g_ps5_previous_segv{}, g_ps5_previous_bus{}, g_ps5_previous_ill{};

void Ps5ChainFault(int signal, siginfo_t* info, void* context) {
    const struct sigaction& previous =
        signal == SIGBUS ? g_ps5_previous_bus : (signal == SIGILL ? g_ps5_previous_ill : g_ps5_previous_segv);
    if ((previous.sa_flags & SA_SIGINFO) && previous.sa_sigaction) {
        previous.sa_sigaction(signal, info, context);
    } else if (previous.sa_handler != SIG_DFL && previous.sa_handler != SIG_IGN) {
        previous.sa_handler(signal);
    } else {
        // (the console's crash report names the real fault: the default action, at the same instruction)
        sigaction(signal, &previous, nullptr);
    }
}

std::atomic<u32> g_ps5_commit_failures{0}; // in a row

// (how long threads spend in the fault handler, the wait for the trim mutex included: logged with the memory line)
std::atomic<u64> g_ps5_fault_ns{}, g_ps5_fault_wait_ns{}, g_ps5_fault_longest_ns{}, g_ps5_faults{};
// (by what the fault did: a packed unit unpacked, a swapped one read back, a cold one warmed, a new one backed)
std::atomic<u64> g_ps5_fault_kind_ns[4]{}, g_ps5_fault_kinds[4]{};
// (new units by Ps5PackState::gone, 3 for a range that is not packed)
std::atomic<u64> g_ps5_fault_new_why[4]{};
// (the GPU thread that makes textures: its share, the wait for the lock included, and its longest run of them)
std::atomic<uintptr_t> g_ps5_fault_thread{};
std::atomic<u64> g_ps5_fault_thread_ns{}, g_ps5_fault_thread_count{};
std::atomic<u64> g_ps5_fault_thread_kind_ns[4]{}, g_ps5_fault_thread_kinds[4]{};
std::atomic<u64> g_ps5_fault_total_ns{}, g_ps5_fault_thread_total_ns{}; // (never reset: the stutter trace takes differences)
// (never reset either: per kind, the marked thread's count, the lock waits, and the longest fault since the trace's
// last frame)
std::atomic<u64> g_ps5_fault_kind_total[4]{}, g_ps5_fault_kind_total_ns[4]{}, g_ps5_fault_thread_total{};
std::atomic<u64> g_ps5_fault_wait_total_ns{}, g_ps5_fault_frame_longest_ns{};
// When the last fault began (Ps5MonotonicNs), for a packing pass that steps aside from faults.
std::atomic<u64> g_ps5_last_fault_ns{};
// (the marked thread's faults by Ps5FaultSite and kind: count and ns, never reset)
constexpr size_t PS5_FAULT_SITES = static_cast<size_t>(Common::Ps5FaultSite::Count);
std::atomic<u64> g_ps5_fault_site_count[PS5_FAULT_SITES][4]{}, g_ps5_fault_site_ns[PS5_FAULT_SITES][4]{};
thread_local u8 t_ps5_fault_site = 0;
thread_local u64 t_ps5_fault_taken_ns = 0;
u64 Ps5MonotonicNs() {
    struct timespec now {};
    clock_gettime(CLOCK_MONOTONIC, &now); // (async-signal-safe)
    return static_cast<u64>(now.tv_sec) * 1'000'000'000ULL + static_cast<u64>(now.tv_nsec);
}

void Ps5CommitOnTouch(int signal, siginfo_t* info, void* context) {
    const uintptr_t address = reinterpret_cast<uintptr_t>(info->si_addr);
    uintptr_t base = 0, size = 0;
    for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t at = range.base.load(std::memory_order_acquire);
        if (at != 0 && address - at < range.size.load(std::memory_order_acquire)) {
            base = at;
            size = range.size.load(std::memory_order_relaxed);
            break;
        }
    }
    if (base != 0 && signal != SIGILL) {
        void* unit = reinterpret_cast<void*>(address & ~(PS5_COMMIT_UNIT - 1));
        const size_t index = (reinterpret_cast<uintptr_t>(unit) - base) / PS5_COMMIT_UNIT;
        const u64 fault_begin = Ps5MonotonicNs();
        g_ps5_last_fault_ns.store(fault_begin, std::memory_order_relaxed);
        std::unique_lock trim_lock{Ps5UnitLock(base, index)};
        const u64 fault_locked = Ps5MonotonicNs();
        Ps5GuestRange* owner = nullptr;
        for (Ps5GuestRange& range : g_ps5_guest_ranges) {
            if (range.base.load(std::memory_order_acquire) == base) {
                owner = &range;
                break;
            }
        }
        Ps5PackState* const pack = owner != nullptr ? owner->pack.load(std::memory_order_acquire) : nullptr;
        int result = 0;
        size_t kind = 3;
        if (pack != nullptr && (pack->packed[index] != 0 || pack->swapped[index] != 0)) {
            const bool was_packed = pack->packed[index] != 0;
            kind = was_packed ? 0 : 1;
            const size_t packed_bytes = was_packed ? pack->packed_size[index] : 0;
            const size_t slot = was_packed ? 0 : pack->swapped[index] - 1;
            // None free: the access is made again after a moment. (Waiting here would hold this unit's lock, which a
            // fault holding a scratch may need to finish.)
            Ps5FaultScratch* const scratch = Ps5ClaimScratch();
            if (scratch == nullptr) {
                trim_lock.unlock();
                usleep(20);
                return;
            }
            if (was_packed) { // (its bytes in the store are only its own while its lock is held)
                std::memcpy(scratch->packed,
                            reinterpret_cast<const void*>(g_ps5_store + (pack->packed[index] - 1) * PS5_STORE_PAGE),
                            packed_bytes);
            }
            const u32 place = was_packed ? pack->packed[index] : pack->swapped[index];
            const u16 moves = pack->moves[index];
            trim_lock.unlock();
            const bool fetched = Ps5FetchUnit(*scratch, packed_bytes, slot);
            trim_lock.lock();
            // Another thread put it back meanwhile, or the range went: the access is made again and finds out.
            Ps5PackState* now = nullptr;
            for (Ps5GuestRange& range : g_ps5_guest_ranges) {
                if (range.base.load(std::memory_order_acquire) == base) {
                    now = range.pack.load(std::memory_order_acquire);
                }
            }
            const bool still = now == pack && pack->moves[index] == moves &&
                               (was_packed ? pack->packed[index] : pack->swapped[index]) == place;
            if (still) {
                result = fetched && Ps5PutBack(*pack, index, unit, scratch->unit) ? 0 : -1;
            }
            scratch->busy.store(false, std::memory_order_release);
            if (!still) {
                return;
            }
            if (result != 0) {
                sceKernelDebugOutText(0, was_packed ? "PS5 guest memory: a packed unit could not be unpacked\n"
                                                    : "PS5 guest memory: a swapped-out unit could not be read back\n");
            }
        } else if (pack != nullptr && (pack->cold[index / 64] & (u64{1} << (index % 64)))) {
            kind = 2;
            pack->cold[index / 64] &= ~(u64{1} << (index % 64));
            Ps5Warmed(*pack, index);
            result = Ps5UnitProtect(unit, PS5_SHM_READ | PS5_SHM_WRITE);
        } else {
            const bool exec = owner != nullptr && owner->exec.load(std::memory_order_acquire);
            result = Ps5UnitProtect(unit, PS5_SHM_READ | PS5_SHM_WRITE | (exec ? PS5_SHM_EXEC : 0));
            g_ps5_fault_new_why[pack != nullptr ? pack->gone[index] & 3 : 3].fetch_add(1, std::memory_order_relaxed);
            if (owner != nullptr) {
                owner->new_units.fetch_add(1, std::memory_order_relaxed);
                owner->last_address.store(address, std::memory_order_relaxed);
                owner->last_rip.store(static_cast<const ucontext_t*>(context)->uc_mcontext.mc_rip |
                                          (static_cast<u64>(static_cast<const ucontext_t*>(context)->uc_mcontext.mc_err & 7)
                                           << 60),
                                      std::memory_order_relaxed);
            }
        }
        if (result == 0) {
            if (auto* bits = owner != nullptr ? owner->committed.load(std::memory_order_acquire) : nullptr) {
                bits[index / 64].fetch_or(u64{1} << (index % 64), std::memory_order_relaxed);
            }
            const u64 n = g_ps5_touch_commits.fetch_add(1, std::memory_order_relaxed);
            g_ps5_commit_log[n % PS5_COMMIT_LOG] = reinterpret_cast<uintptr_t>(unit);
            g_ps5_commit_failures.store(0, std::memory_order_relaxed);
            const u64 fault_ns = Ps5MonotonicNs() - fault_begin;
            g_ps5_faults.fetch_add(1, std::memory_order_relaxed);
            t_ps5_fault_taken_ns += fault_ns;
            g_ps5_fault_ns.fetch_add(fault_ns, std::memory_order_relaxed);
            g_ps5_fault_total_ns.fetch_add(fault_ns, std::memory_order_relaxed);
            g_ps5_fault_wait_ns.fetch_add(fault_locked - fault_begin, std::memory_order_relaxed);
            g_ps5_fault_kinds[kind].fetch_add(1, std::memory_order_relaxed);
            if (reinterpret_cast<uintptr_t>(pthread_self()) == g_ps5_fault_thread.load(std::memory_order_relaxed)) {
                g_ps5_fault_thread_count.fetch_add(1, std::memory_order_relaxed);
                g_ps5_fault_thread_total.fetch_add(1, std::memory_order_relaxed);
                g_ps5_fault_site_count[t_ps5_fault_site][kind].fetch_add(1, std::memory_order_relaxed);
                g_ps5_fault_site_ns[t_ps5_fault_site][kind].fetch_add(fault_ns, std::memory_order_relaxed);
                g_ps5_fault_thread_ns.fetch_add(fault_ns, std::memory_order_relaxed);
                g_ps5_fault_thread_total_ns.fetch_add(fault_ns, std::memory_order_relaxed);
                g_ps5_fault_thread_kinds[kind].fetch_add(1, std::memory_order_relaxed);
                g_ps5_fault_thread_kind_ns[kind].fetch_add(fault_ns, std::memory_order_relaxed);
            }
            g_ps5_fault_kind_ns[kind].fetch_add(fault_ns - (fault_locked - fault_begin), std::memory_order_relaxed);
            g_ps5_fault_kind_total[kind].fetch_add(1, std::memory_order_relaxed);
            if (kind <= 1) {
                Ps5NoteFault(base, pack->hash[index]);
            }
            g_ps5_fault_kind_total_ns[kind].fetch_add(fault_ns, std::memory_order_relaxed);
            g_ps5_fault_wait_total_ns.fetch_add(fault_locked - fault_begin, std::memory_order_relaxed);
            if (fault_ns > g_ps5_fault_frame_longest_ns.load(std::memory_order_relaxed)) {
                g_ps5_fault_frame_longest_ns.store(fault_ns, std::memory_order_relaxed);
            }
            if (fault_ns > g_ps5_fault_longest_ns.load(std::memory_order_relaxed)) {
                g_ps5_fault_longest_ns.store(fault_ns, std::memory_order_relaxed);
            }
            return; // (the access is made again, now backed)
        }
        // The pool is empty for the moment (an area load's GPU peak: T-44860's the forest takes 1.9 GiB it gives back
        // seconds later): the access is made again after a wait, for about 10 s of them before it is a failure.
        if (const u32 failures = g_ps5_commit_failures.fetch_add(1, std::memory_order_relaxed); failures < 5000) {
            trim_lock.unlock();
            if (failures == 0) {
                sceKernelDebugOutText(0, "PS5 guest memory: no direct memory for a unit, waiting for some\n");
            }
            usleep(2000);
            return;
        }
        char line[96]; // (write, not printf: this is a signal handler)
        const int length = std::snprintf(line, sizeof(line), "PS5 guest memory: commit at %#lx failed: %#x\n",
                                         static_cast<unsigned long>(address), static_cast<unsigned>(result));
        if (length > 0) {
            sceKernelDebugOutText(0, line); // (a raw write to descriptor 2 does not reach klog on the console)
        }
    }
    {
        char line[128]; // (write, not printf: this is a signal handler)
        const int length = std::snprintf(line, sizeof(line), "PS5 guest memory: fault at %#lx not backed (%lu commits)\n",
                                         static_cast<unsigned long>(address),
                                         static_cast<unsigned long>(g_ps5_touch_commits.load(std::memory_order_relaxed)));
        if (length > 0) {
            sceKernelDebugOutText(0, line); // (a raw write to descriptor 2 does not reach klog on the console)
        }
    }
    { // (bring-up diagnostics: the faulting code, for JIT faults the crash report cannot name)
        const auto* const uc = static_cast<const ucontext_t*>(context);
        const auto* const rip = reinterpret_cast<const u8*>(uc->uc_mcontext.mc_rip);
        char line[256];
        if (rip < reinterpret_cast<const u8*>(0x3000000)) { // shortcut: the title image's bound, fixed
            // (the title's own code is execute-only: the crash report names it)
            std::snprintf(line, sizeof(line), "PS5 fault in the title's code at %p\n", static_cast<const void*>(rip));
            sceKernelDebugOutText(0, line);
            Ps5ChainFault(signal, info, context);
            return;
        }
        int at = std::snprintf(line, sizeof(line), "PS5 fault code at %p:", static_cast<const void*>(rip));
        for (int i = -48; i < 16 && at < 240; ++i) {
            at += std::snprintf(line + at, sizeof(line) - at, i == 0 ? " [%02x" : (i == 1 ? "] %02x" : " %02x"), rip[i]);
        }
        std::snprintf(line + at, sizeof(line) - at, "\n");
        sceKernelDebugOutText(0, line);
        // Is the code's memory also a touch-backed unit (the same direct memory mapped twice)? The small ranges'
        // units, at the same offset in 64 KiB, compared with the code (reading one commits it: this run is over).
        const uintptr_t offset = reinterpret_cast<uintptr_t>(rip) & (PS5_COMMIT_UNIT - 1);
        if (offset >= 32 && offset + 32 <= PS5_COMMIT_UNIT) {
            for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
                const uintptr_t at_base = range.base.load(std::memory_order_acquire);
                const uintptr_t at_size = range.size.load(std::memory_order_acquire);
                if (at_base == 0 || at_size > (64u << 20)) {
                    continue;
                }
                for (uintptr_t unit = at_base; unit < at_base + at_size; unit += PS5_COMMIT_UNIT) {
                    if (std::memcmp(reinterpret_cast<const void*>(unit + offset - 32), rip - 32, 64) == 0) {
                        std::snprintf(line, sizeof(line), "PS5 fault code: the same bytes at %#lx (range %#lx)\n",
                                      static_cast<unsigned long>(unit + offset), static_cast<unsigned long>(at_base));
                        sceKernelDebugOutText(0, line);
                    }
                }
            }
        }
        if (offset >= 32 && offset + 32 <= PS5_COMMIT_UNIT) {
            const u64 n = (std::min<u64>)(g_ps5_touch_commits.load(std::memory_order_relaxed), PS5_COMMIT_LOG);
            for (u64 i = 0; i < n; ++i) {
                const uintptr_t unit = g_ps5_commit_log[i];
                if (unit != 0 && std::memcmp(reinterpret_cast<const void*>(unit + offset - 32), rip - 32, 64) == 0) {
                    std::snprintf(line, sizeof(line), "PS5 fault code: the same bytes in committed unit %#lx\n",
                                  static_cast<unsigned long>(unit));
                    sceKernelDebugOutText(0, line);
                }
            }
        }
        sceKernelDebugOutText(0, "PS5 fault code: scan done\n");
    }
    Ps5ChainFault(signal, info, context);
}


// A fault in a fastmem window, before the JIT's own handler sees it (its fallback is the page table lookup): a page
// not shown yet, or whose unit is cold, packed, swapped out or never touched, is brought back as a touch of the
// unit itself would bring it, and shown. Anything else is the guest's own protection (a page the GPU caches) or
// memory the window cannot show: left to the JIT.
bool Ps5WindowFault(int signal, siginfo_t* info, void* context) {
    const auto address = reinterpret_cast<uintptr_t>(info->si_addr);
    // Guest memory touched at its own address (a page table access in JIT code among them): the handler below,
    // before the JIT's looks for a fastmem access where there is none.
    for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t at = range.base.load(std::memory_order_acquire);
        if (at != 0 && address - at < range.size.load(std::memory_order_acquire)) {
            Ps5CommitOnTouch(signal, info, context);
            return true;
        }
    }
    Ps5Window* window = nullptr;
    for (const auto& slot : g_ps5_windows) {
        Ps5Window* const at = slot.load(std::memory_order_acquire);
        if (at != nullptr && address - at->base < at->size) {
            window = at;
        }
    }
    if (window == nullptr) {
        return false;
    }
    Ps5WindowPage* const record = window->Find((address - window->base) / PS5_WINDOW_PAGE);
    const u32 backing = record != nullptr ? record->backing.load(std::memory_order_acquire) : 0;
    const auto count = [window](size_t outcome) { window->outcome[outcome].fetch_add(1, std::memory_order_relaxed); };
    if ((window->faults.load(std::memory_order_relaxed) & 0x3fff) == 0x3fff) {
        char line[448];
        std::snprintf(line, sizeof(line),
                      "PS5 fastmem window: faults: %llu views made, %llu units brought back, %llu not mapped here, "
                      "%llu guest protection (%llu writes), %llu no view, %llu shown already; %llu protects in %llu "
                      "calls; pages left out: %llu not lined up, %llu ends, %llu disagree, %llu cached; faults "
                      "there: %llu %llu %llu %llu %llu %llu\n",
                      static_cast<unsigned long long>(window->outcome[0].load()),
                      static_cast<unsigned long long>(window->outcome[1].load()),
                      static_cast<unsigned long long>(window->outcome[2].load()),
                      static_cast<unsigned long long>(window->outcome[3].load()),
                      static_cast<unsigned long long>(window->outcome[4].load()),
                      static_cast<unsigned long long>(window->outcome[5].load()),
                      static_cast<unsigned long long>(window->outcome[6].load()),
                      static_cast<unsigned long long>(window->protects.load()),
                      static_cast<unsigned long long>(window->protect_calls.load()),
                      static_cast<unsigned long long>(window->left_out[0].load()),
                      static_cast<unsigned long long>(window->left_out[1].load()),
                      static_cast<unsigned long long>(window->left_out[2].load()),
                      static_cast<unsigned long long>(window->excluded.load()),
                      static_cast<unsigned long long>(window->dead_faults[0].load()),
                      static_cast<unsigned long long>(window->dead_faults[1].load()),
                      static_cast<unsigned long long>(window->dead_faults[2].load()),
                      static_cast<unsigned long long>(window->dead_faults[3].load()),
                      static_cast<unsigned long long>(window->dead_faults[4].load()),
                      static_cast<unsigned long long>(window->dead_faults[5].load()));
        sceKernelDebugOutText(0, line);
        // Where the faults with no mapping shown were: the eight busiest 64 MiB of the guest's address space.
        const size_t leaves = window->size / PS5_WINDOW_PAGE / PS5_WINDOW_LEAF;
        int at = std::snprintf(line, sizeof(line), "PS5 fastmem window: not mapped here, by guest address:");
        u32 limit = ~u32{0};
        for (int rank = 0; rank < 8 && at < 220; ++rank) {
            size_t best = leaves;
            u32 best_count = 0;
            for (size_t leaf = 0; leaf < leaves; ++leaf) {
                const u32 n = window->unmapped[leaf].load(std::memory_order_relaxed);
                if (n > best_count && n < limit) {
                    best = leaf;
                    best_count = n;
                }
            }
            if (best == leaves) {
                break;
            }
            limit = best_count;
            at += std::snprintf(line + at, sizeof(line) - at, " %#lx:%u",
                                static_cast<unsigned long>(best * PS5_WINDOW_LEAF * PS5_WINDOW_PAGE), best_count);
        }
        std::snprintf(line + at, sizeof(line) - at, "\n");
        sceKernelDebugOutText(0, line);
    }
    window->faults.fetch_add(1, std::memory_order_relaxed);
    if (backing == 0) {
        // (diagnostics) by what left the page out: 0 nothing mapped, 1 not lined up, 2 an end, 3 parts disagree, 4
        // what a partial unmap left
        window->dead_faults[record != nullptr ? (std::min)(record->dead.load(std::memory_order_relaxed), u8{5}) : 0]
            .fetch_add(1, std::memory_order_relaxed);
        count(2);
        window->unmapped[(address - window->base) / PS5_WINDOW_PAGE / PS5_WINDOW_LEAF].fetch_add(
            1, std::memory_order_relaxed);
        return false;
    }
    const bool write = (static_cast<const ucontext_t*>(context)->uc_mcontext.mc_err & 2) != 0;
    const size_t unit_index = (backing - 1) / 4;
    for (int attempt = 0; attempt < 2; ++attempt) {
        {
            std::scoped_lock lock{Ps5UnitLock(window->backing_base, unit_index)};
            if (record->backing.load(std::memory_order_relaxed) != backing) {
                return true; // (unmapped meanwhile: the access is made again and finds out)
            }
            if ((record->parts.load(std::memory_order_relaxed) >> ((address >> 12) & 3) & 1) == 0) {
                count(2);
                return false; // (padding at a moved range's end: not the guest's)
            }
            const u8 guest = Ps5WindowGuest(*record);
            if ((guest & (write ? 0xAA : 0x55)) != (write ? 0xAA : 0x55)) {
                count(3);
                if (write) {
                    count(4);
                }
                return false; // (the guest's own protection)
            }
            if (window->level[unit_index].load(std::memory_order_relaxed) == 3) {
                if (record->shown.load(std::memory_order_relaxed) != 0) {
                    // Shown and allowed: another thread got here first. (A fault that keeps coming back here is
                    // one this cannot explain: the JIT's.)
                    static std::atomic<uintptr_t> last{};
                    static std::atomic<u32> repeats{};
                    if (last.exchange(address, std::memory_order_relaxed) != address) {
                        repeats.store(0, std::memory_order_relaxed);
                    }
                    count(6);
                    const u32 repeat = repeats.fetch_add(1, std::memory_order_relaxed);
                    if (static std::atomic<u32> told{}; repeat == 32 && told.fetch_add(1) < 24) { // (diagnostics)
                        const uintptr_t view = address & ~(PS5_WINDOW_PAGE - 1);
                        u64 info[9]{};
                        const int32_t queried = sceKernelVirtualQuery(reinterpret_cast<void*>(view), 0, info, sizeof(info));
                        char line[224];
                        std::snprintf(line, sizeof(line),
                                      "PS5 fastmem window: stuck at guest %#lx (%s, error %#lx): parts %#x guest %#x "
                                      "dead %u backing %#x; the view: query %#x [%#lx, %#lx) protection %#x\n",
                                      static_cast<unsigned long>(address - window->base), write ? "write" : "read",
                                      static_cast<unsigned long>(static_cast<const ucontext_t*>(context)->uc_mcontext.mc_err),
                                      record->parts.load(), record->guest.load(), record->dead.load(), backing - 1,
                                      static_cast<unsigned>(queried), static_cast<unsigned long>(info[0]),
                                      static_cast<unsigned long>(info[1]), static_cast<unsigned>(info[3] & 0xffffffff));
                        sceKernelDebugOutText(0, line);
                    }
                    return repeat < 64;
                }
                Ps5WindowShow(*window, unit_index);
                const bool shown = record->shown.load(std::memory_order_relaxed) != 0;
                count(shown ? 0 : 5);
                return shown; // (no view: the JIT's fallback)
            }
        }
        // Not backed, cold, or the pass has it: as a touch of the unit's own address.
        count(1);
        siginfo_t touch = *info;
        touch.si_addr = reinterpret_cast<void*>(window->backing_base + (backing - 1) * PS5_WINDOW_PAGE +
                                                (address & (PS5_WINDOW_PAGE - 1)));
        Ps5CommitOnTouch(signal, &touch, context);
    }
    return true;
}

void Ps5InstallCommitOnTouch() {
    static std::once_flag once;
    std::call_once(once, [] {
        struct sigaction action{};
        action.sa_sigaction = Ps5CommitOnTouch;
        action.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigemptyset(&action.sa_mask);
        sigaction(SIGSEGV, &action, &g_ps5_previous_segv);
        sigaction(SIGBUS, &action, &g_ps5_previous_bus);
        sigaction(SIGILL, &action, &g_ps5_previous_ill); // (bring-up diagnostics only)
        dynarmic_fault_prehook = &Ps5WindowFault; // (the JIT's handler is installed over this one, later)
        if (Ps5OwnUnitsWanted()) {
            std::thread{Ps5StockHelper}.detach();
        }
    });
}

// EDEN_PS5_FASTMEM=1: a window as large as the guest's address space over a DRAM range, or null.
void* Ps5WindowCreate(void* backing, size_t backing_size, size_t arena_size, size_t window_size) {
    if (!Ps5FastmemWanted() || backing == nullptr || window_size < (size_t{1} << 32) || backing_size < PS5_PACK_MIN_RANGE) {
        return nullptr;
    }
    const size_t dram_size = backing_size;
    backing_size += arena_size;
    window_size = (std::min<size_t>)(window_size, PS5_WINDOW_BYTES);
    if (g_ps5_window_place == 0 || g_ps5_window_taken.exchange(true)) {
        std::fprintf(stderr, "PS5 fastmem window: none for the DRAM at %p (its place is %s)\n", backing,
                     g_ps5_window_place == 0 ? "not reserved" : "taken");
        return nullptr;
    }
    void* const base = reinterpret_cast<void*>(g_ps5_window_place);
    auto* const window = new Ps5Window;
    window->base = reinterpret_cast<uintptr_t>(base);
    window->size = window_size;
    window->backing_base = reinterpret_cast<uintptr_t>(backing);
    window->backing_size = backing_size;
    window->arena_begin = dram_size;
    const size_t leaves = window_size / PS5_WINDOW_PAGE / PS5_WINDOW_LEAF;
    window->leaves = std::make_unique<std::atomic<Ps5WindowPage*>[]>(leaves);
    window->reverse = std::make_unique<std::atomic<u32>[]>(backing_size / PS5_WINDOW_PAGE);
    window->level = std::make_unique<std::atomic<u8>[]>(backing_size / PS5_COMMIT_UNIT);
    window->unmapped = std::make_unique<std::atomic<u32>[]>(leaves);
    for (auto& slot : g_ps5_windows) {
        Ps5Window* free = nullptr;
        if (slot.compare_exchange_strong(free, window, std::memory_order_acq_rel)) {
            std::fprintf(stderr, "PS5 fastmem window: %zu GiB at %p over the DRAM at %p\n", window_size >> 30, base,
                         backing);
            return base;
        }
    }
    g_ps5_window_taken.store(false);
    delete window;
    return nullptr;
}

void Ps5WindowDestroy(void* base) {
    for (auto& slot : g_ps5_windows) {
        Ps5Window* const window = slot.load(std::memory_order_acquire);
        if (window == nullptr || window->base != reinterpret_cast<uintptr_t>(base)) {
            continue;
        }
        Ps5WindowUnmap(*window, 0, window->size);
        slot.store(nullptr, std::memory_order_release);
        std::fprintf(stderr,
                     "PS5 fastmem window: gone; %llu MiB of mappings shown, %llu MiB left out, %llu views made, %llu "
                     "removed, %llu faults\n",
                     static_cast<unsigned long long>(window->mirrored.load() >> 20),
                     static_cast<unsigned long long>(window->skipped.load() >> 20),
                     static_cast<unsigned long long>(window->shows.load()),
                     static_cast<unsigned long long>(window->hides.load()),
                     static_cast<unsigned long long>(window->faults.load()));
        g_ps5_window_taken.store(false); // (its place stays reserved, for the next DRAM)
        // (the records stay: a fault handler may still read them)
        return;
    }
}

Ps5Window* Ps5WindowAt(const void* base) {
    for (const auto& slot : g_ps5_windows) {
        Ps5Window* const window = slot.load(std::memory_order_acquire);
        if (window != nullptr && window->base == reinterpret_cast<uintptr_t>(base)) {
            return window;
        }
    }
    return nullptr;
}
} // namespace

namespace Common {
// The moved ranges' pages: 64 KiB units past the guest's DRAM in the same reservation, so the fault handler and the
// window treat them as they treat the DRAM's. The packing pass does not look at them.
namespace {
std::mutex g_ps5_arena_mutex;
std::unique_ptr<u64[]> g_ps5_arena_used; // a bit a 16 KiB page
size_t g_ps5_arena_next = 0;
// By the guest's address / 16 KiB: the arena page shown there, and how many of its 4 KiB pages are mapped.
std::unordered_map<u64, std::pair<u32, u32>> g_ps5_arena_pages;
} // namespace

bool Ps5UnitHoldsData(uintptr_t address) {
    for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t base = range.base.load(std::memory_order_acquire);
        if (base == 0 || address - base >= range.size.load(std::memory_order_acquire)) {
            continue;
        }
        const size_t index = (address - base) / PS5_COMMIT_UNIT;
        const auto* const bits = range.committed.load(std::memory_order_acquire);
        const Ps5PackState* const pack = range.pack.load(std::memory_order_acquire);
        return bits == nullptr || (bits[index / 64].load(std::memory_order_relaxed) >> (index % 64) & 1) != 0 ||
               (pack != nullptr && (pack->packed[index] != 0 || pack->swapped[index] != 0));
    }
    return true;
}

size_t HostMemory::Ps5ArenaMapPart(u64 guest_address) {
    if (virtual_base == nullptr || Ps5WindowAt(virtual_base) == nullptr) {
        return 0;
    }
    constexpr size_t total = Ps5ArenaBytes / PS5_WINDOW_PAGE;
    std::scoped_lock lock{g_ps5_arena_mutex};
    if (!g_ps5_arena_used) {
        g_ps5_arena_used = std::make_unique<u64[]>((total + 63) / 64);
    }
    auto [it, fresh] = g_ps5_arena_pages.try_emplace(guest_address / PS5_WINDOW_PAGE);
    if (fresh) {
        size_t page = g_ps5_arena_next;
        for (size_t tried = 0; tried < total && (g_ps5_arena_used[page / 64] >> (page % 64) & 1) != 0; ++tried) {
            page = (page + 1) % total;
        }
        if ((g_ps5_arena_used[page / 64] >> (page % 64) & 1) != 0) {
            g_ps5_arena_pages.erase(it);
            return 0; // (full)
        }
        g_ps5_arena_used[page / 64] |= u64{1} << (page % 64);
        g_ps5_arena_next = (page + 1) % total;
        it->second = {static_cast<u32>(page), 0};
    }
    ++it->second.second;
    return backing_size + it->second.first * PS5_WINDOW_PAGE + (guest_address & (PS5_WINDOW_PAGE - 1) & ~size_t{0xFFF});
}

void HostMemory::Ps5ArenaUnmapPart(u64 guest_address) {
    std::scoped_lock lock{g_ps5_arena_mutex};
    const auto it = g_ps5_arena_pages.find(guest_address / PS5_WINDOW_PAGE);
    if (it == g_ps5_arena_pages.end()) {
        return;
    }
    // Every part that is not mapped reads zero: the next mapping here starts from that, and the packing pass
    // gives back a unit left all zero. (Not given back here: memory a game maps and unmaps all the time would
    // take a fault a unit each time round.)
    const size_t page = it->second.first;
    u8* const part = backing_base + backing_size + page * PS5_WINDOW_PAGE + (guest_address & 0x3000);
    if (Ps5UnitHoldsData(reinterpret_cast<uintptr_t>(part))) {
        std::memset(part, 0, 0x1000);
    }
    if (--it->second.second == 0) {
        g_ps5_arena_pages.erase(it);
        g_ps5_arena_used[page / 64] &= ~(u64{1} << (page % 64));
        g_ps5_arena_next = (std::min)(g_ps5_arena_next, page);
    }
}

void HostMemory::Ps5WindowExcludeRange(size_t virtual_offset, size_t length) {
    if (Ps5Window* const window = virtual_base ? Ps5WindowAt(virtual_base) : nullptr; window && length != 0) {
        Ps5WindowExclude(*window, virtual_offset, length);
    }
}

void HostMemory::Ps5GiveBack(size_t offset, size_t length) {
    const size_t begin = (offset + PS5_COMMIT_UNIT - 1) & ~(PS5_COMMIT_UNIT - 1);
    for (size_t at = begin; at + PS5_COMMIT_UNIT <= offset + length; at += PS5_COMMIT_UNIT) {
        if (const auto unit = reinterpret_cast<uintptr_t>(backing_base) + at; Ps5UnitHoldsData(unit)) {
            Ps5DecommitUnit(unit);
        }
    }
}

void HostMemory::Ps5ArenaCopy(size_t to_offset, size_t from_offset, size_t length) {
    // A piece at a time that lies in one 64 KiB unit on both sides. A source unit that holds nothing is zero: its
    // bytes are not read (that would back it), and the destination is zeroed where it holds something (a moved
    // page shared with a neighbour keeps what an earlier mapping of this part left).
    for (size_t done = 0; done < length;) {
        const uintptr_t from = reinterpret_cast<uintptr_t>(backing_base) + from_offset + done;
        const uintptr_t to = reinterpret_cast<uintptr_t>(backing_base) + to_offset + done;
        const size_t step = (std::min)({length - done, PS5_COMMIT_UNIT - (from & (PS5_COMMIT_UNIT - 1)),
                                        PS5_COMMIT_UNIT - (to & (PS5_COMMIT_UNIT - 1))});
        if (Ps5UnitHoldsData(from)) {
            std::memcpy(reinterpret_cast<void*>(to), reinterpret_cast<const void*>(from), step);
        } else if (Ps5UnitHoldsData(to)) {
            std::memset(reinterpret_cast<void*>(to), 0, step);
        }
        done += step;
    }
}

void* Ps5ReserveBackedOnTouch(size_t size) {
    constexpr uintptr_t step = 1ull << 30;
    static std::once_flag window_once;
    std::call_once(window_once, [] {
        if (!Ps5FastmemWanted()) {
            return;
        }
        // The window's place: above the touch-backed ranges (from 0x80_0000_0000: a page entry holds host minus guest
        // address, and 0 reads as no pointer) and inside where direct memory maps (to about 0x100_0000_0000). Not
        // lower: the Vulkan driver keeps its device memory in 256 GiB from 0x40_0000_0000, a reservation at a hint
        // replaces what was reserved there, and a window at 0x24_0000_0000 took the driver's buffers' places (a GPU
        // fault in one race, "no memory for a staging buffer" in two).
        for (uintptr_t at = 0xa0'0000'0000; at + PS5_WINDOW_BYTES <= 0x100'0000'0000 && g_ps5_window_place == 0;
             at += 0x4'0000'0000) {
            if (ps5_vrange_reserve_at(reinterpret_cast<void*>(at), PS5_WINDOW_BYTES) == 0) {
                g_ps5_window_place = at;
            }
        }
        std::fprintf(stderr, "PS5 fastmem window: its place is %#lx, touch-backed ranges from %#lx\n",
                     static_cast<unsigned long>(g_ps5_window_place),
                     static_cast<unsigned long>(g_ps5_next_hint.load()));
    });
    void* reserved = nullptr;
    int result = -1;
    uintptr_t hint = 0;
    {
        std::scoped_lock lock{g_ps5_released_mutex};
        std::sort(g_ps5_released.begin(), g_ps5_released.end());
        for (auto it = g_ps5_released.begin(); it != g_ps5_released.end(); ++it) {
            // (a hint whose free space is too small is refused, not moved: then the next one)
            if (ps5_vrange_reserve(size, reinterpret_cast<void*>(*it), PS5_COMMIT_UNIT, &reserved) == 0) {
                if (reinterpret_cast<uintptr_t>(reserved) == *it) {
                    hint = *it;
                    result = 0;
                    g_ps5_released.erase(it);
                    break;
                }
                ps5_vrange_release(reserved, size);
            }
            reserved = nullptr;
        }
    }
    if (result != 0) {
        hint = g_ps5_next_hint.fetch_add((size + step - 1) & ~(step - 1));
        result = ps5_vrange_reserve(size, reinterpret_cast<void*>(hint), PS5_COMMIT_UNIT, &reserved);
    }
    { // (bring-up diagnostics)
        char line[128];
        std::snprintf(line, sizeof(line), "PS5 touch range: %#zx bytes at %p (hint %#lx): %#x\n", size, reserved,
                      static_cast<unsigned long>(hint), static_cast<unsigned>(result));
        sceKernelDebugOutText(0, line);
    }
    if (result != 0) {
        return nullptr;
    }
    Ps5AddRange(reinterpret_cast<uintptr_t>(reserved), size);
    Ps5InstallCommitOnTouch();
    return reserved;
}

// A JIT's code cache, backed as code is written into it: `size` bytes of read, write and execute memory reserved
// within 2 GiB above `anchor` (the title's code, which the cache and it reach with 32-bit offsets), or nullptr. A
// cache sized for the most a game may need then costs what the game's code takes: T-44860 needs room for
// 320 MiB a core once Link moves, six cores of it, and uses a part.
void* Ps5ReserveCodeOnTouch(size_t size, uintptr_t anchor) {
    constexpr uintptr_t Step = uintptr_t{1} << 20; // (six caches of 320 MiB leave little of the 2 GiB over)
    static std::mutex mutex;
    static uintptr_t next = 0;
    std::scoped_lock lock{mutex};
    const uintptr_t limit = anchor + (uintptr_t{2} << 30) - (uintptr_t{16} << 20);
    size = (size + PS5_COMMIT_UNIT - 1) & ~(PS5_COMMIT_UNIT - 1);
    for (uintptr_t at = next != 0 ? next : (anchor + Step) & ~(Step - 1); at + size <= limit;
         at += Step) {
        void* reserved = nullptr;
        if (ps5_vrange_reserve(size, reinterpret_cast<void*>(at), PS5_COMMIT_UNIT, &reserved) != 0) {
            continue;
        }
        const auto base = reinterpret_cast<uintptr_t>(reserved);
        if (base < anchor || base + size > limit) {
            ps5_vrange_release(reserved, size);
            continue;
        }
        next = (base + size + Step - 1) & ~(Step - 1);
        Ps5AddRange(base, size, true);
        Ps5InstallCommitOnTouch();
        char line[112];
        std::snprintf(line, sizeof(line), "PS5 JIT code: %#zx bytes reserved at %p, backed as they are written\n", size,
                      reserved);
        sceKernelDebugOutText(0, line);
        return reserved;
    }
    return nullptr;
}

void Ps5ReleaseBackedOnTouch(void* base, size_t size) {
    Ps5PrefetchSave(reinterpret_cast<uintptr_t>(base));
    bool code = false;
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        if (range.base.load(std::memory_order_acquire) == reinterpret_cast<uintptr_t>(base)) {
            code = range.exec.load(std::memory_order_acquire);
        }
        Ps5PackState* const pack = range.pack.load(std::memory_order_acquire);
        if (pack != nullptr && range.base.load(std::memory_order_acquire) == reinterpret_cast<uintptr_t>(base)) {
            for (size_t index = 0; index < size / PS5_COMMIT_UNIT; ++index) {
                std::scoped_lock lock{Ps5UnitLock(reinterpret_cast<uintptr_t>(base), index)};
                Ps5DropPacked(*pack, index);
            }
        }
    }
    std::atomic<s64>* own_units = nullptr;
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        if (range.base.load(std::memory_order_acquire) == reinterpret_cast<uintptr_t>(base)) {
            own_units = range.direct.exchange(nullptr, std::memory_order_acq_rel);
        }
    }
    Ps5RemoveRange(reinterpret_cast<uintptr_t>(base));
    ps5_vrange_release(base, size);
    if (own_units != nullptr) { // (kept by the range itself: their memory goes with it)
        for (size_t index = 0; index < size / PS5_COMMIT_UNIT; ++index) {
            if (const s64 held = own_units[index].load(std::memory_order_relaxed); held != 0) {
                sceKernelReleaseDirectMemory(held - 1, PS5_COMMIT_UNIT);
                g_ps5_stock.committed.fetch_sub(PS5_COMMIT_UNIT, std::memory_order_relaxed);
            }
        }
        delete[] own_units;
    }
    if (code) {
        return; // (not a place for guest memory to come back to)
    }
    std::scoped_lock lock{g_ps5_released_mutex};
    g_ps5_released.push_back(reinterpret_cast<uintptr_t>(base));
}

// A whole unit the guest's kernel clears: given back instead of written with zeros (it reads zero when next touched).
bool Ps5DecommitUnit(uintptr_t unit) {
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t base = range.base.load(std::memory_order_acquire);
        if (base == 0 || unit - base >= range.size.load(std::memory_order_acquire)) {
            continue;
        }
        const size_t index = (unit - base) / PS5_COMMIT_UNIT;
        std::scoped_lock lock{Ps5UnitLock(base, index)};
        if (Ps5UnitGiveBack(reinterpret_cast<void*>(unit)) != 0) {
            return false;
        }
        if (auto* bits = range.committed.load(std::memory_order_acquire)) {
            bits[index / 64].fetch_and(~(u64{1} << (index % 64)), std::memory_order_relaxed);
        }
        if (Ps5PackState* const pack = range.pack.load(std::memory_order_acquire)) {
            Ps5DropPacked(*pack, index);
            pack->gone[index] = 2;
        }
        return true;
    }
    return false;
}

u64 Ps5OwnUnitBytes() {
    return g_ps5_stock.committed.load(std::memory_order_relaxed);
}

u64 Ps5TakeFaultNs() {
    return std::exchange(t_ps5_fault_taken_ns, 0);
}

// Backed, and neither cold, packed nor swapped out: clearing it in place costs a memset, where giving it back costs
// the call and then a fault to back it again at its next touch.
bool Ps5UnitWarm(uintptr_t unit) {
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        const uintptr_t base = range.base.load(std::memory_order_acquire);
        if (base == 0 || unit - base >= range.size.load(std::memory_order_acquire)) {
            continue;
        }
        const size_t index = (unit - base) / PS5_COMMIT_UNIT;
        const auto* const bits = range.committed.load(std::memory_order_acquire);
        if (bits == nullptr || (bits[index / 64].load(std::memory_order_relaxed) >> (index % 64) & 1) == 0) {
            return false;
        }
        const Ps5PackState* const pack = range.pack.load(std::memory_order_acquire);
        return pack == nullptr || ((pack->cold[index / 64] >> (index % 64) & 1) == 0 && pack->packed[index] == 0 &&
                                   pack->swapped[index] == 0);
    }
    return false;
}

// The units of [base, base + size) backed now that hold only zeros, given back; with pack_cold, the others made cold,
// and those still cold from the last pass packed: {bytes looked at, bytes given back}.
// EDEN_PS5_PASS_YIELD=1: the pass waits until no fault has begun for 2 ms (at most 50 ms a unit) before it takes
// the trim mutex, so that faults (a new area's textures on the GPU thread) do not queue behind it.
std::atomic<u64> g_ps5_pass_yield_total_us{};
void Ps5PassStepAside() {
    static const bool yield = [] {
        const char* const value = std::getenv("EDEN_PS5_PASS_YIELD");
        return value != nullptr && value[0] == '1';
    }();
    if (!yield) {
        return;
    }
    constexpr u64 Quiet = 2'000'000, Longest = 50'000'000;
    const u64 begin = Ps5MonotonicNs();
    for (u64 now = begin; now - begin < Longest; now = Ps5MonotonicNs()) {
        const u64 last = g_ps5_last_fault_ns.load(std::memory_order_relaxed);
        if (now - (std::min)(now, last) >= Quiet) {
            break;
        }
        usleep(500);
    }
    g_ps5_pass_yield_total_us.fetch_add((Ps5MonotonicNs() - begin) / 1000, std::memory_order_relaxed);
}

std::pair<size_t, size_t> Ps5TrimZeroUnits(uintptr_t base, size_t size, bool pack_cold) {
    std::atomic<u64>* bits = nullptr;
    Ps5PackState* pack = nullptr;
    Ps5GuestRange* own = nullptr; // (the range, where its units are its own: Ps5Back)
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        if (range.base.load(std::memory_order_acquire) == base) {
            bits = range.committed.load(std::memory_order_acquire);
            pack = range.pack.load(std::memory_order_acquire);
            own = range.direct.load(std::memory_order_acquire) != nullptr ? &range : nullptr;
        }
    }
    if (bits == nullptr) {
        return {0, 0};
    }
    if (pack != nullptr && g_ps5_store == 0) {
        void* store = nullptr;
        const uintptr_t hint = g_ps5_next_hint.fetch_add(PS5_STORE_BYTES);
        if (ps5_vrange_reserve(PS5_STORE_BYTES, reinterpret_cast<void*>(hint), PS5_COMMIT_UNIT, &store) == 0) {
            g_ps5_store = reinterpret_cast<uintptr_t>(store);
        }
    }
    if (g_ps5_store == 0) {
        pack_cold = false;
    }
    // The swap store's write budget, for the time since the last pass.
    static auto budget_at = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const s64 elapsed_ms = static_cast<s64>(std::chrono::duration_cast<std::chrono::milliseconds>(now - budget_at).count());
    g_ps5_swap_budget = (std::min)(PS5_SWAP_BURST, g_ps5_swap_budget + elapsed_ms * PS5_SWAP_PER_SECOND / 1000);
    budget_at = now;
    static u8 copy[PS5_COMMIT_UNIT];
    // zstd, not LZ4: T-44860's cold memory packed 2.2:1 with LZ4 and 2.5:1 with zstd, and more of it packs at all. Level 1:
    // at 3 the passes took 3-20 s where LZ4's took 1-5, too slow to free memory while an area loads.
    static char packed[ZSTD_COMPRESSBOUND(PS5_COMMIT_UNIT)];
    static ZSTD_CCtx* const cctx = ZSTD_createCCtx();
    size_t resident = 0, trimmed = 0;
    const size_t units = size / PS5_COMMIT_UNIT, words = (units + 63) / 64;
    // (A slice of the units a pass was tried: a round took minutes, and T-44860's the forest load emptied the pool before one
    // was over. Passes over all of them cost ~1 fps of 42 before that load.)
    for (size_t word = 0; word < words; ++word) {
        u64 set = bits[word].load(std::memory_order_relaxed);
        while (set != 0) {
            const size_t index = word * 64 + static_cast<size_t>(std::countr_zero(set));
            const u64 bit = u64{1} << (index % 64);
            set &= set - 1;
            resident += PS5_COMMIT_UNIT;
            auto* unit = reinterpret_cast<u8*>(base + index * PS5_COMMIT_UNIT);
            Ps5PassStepAside();
            const u64 asked = Ps5NowUs();
            std::unique_lock lock{Ps5UnitLock(base, index)};
            Ps5HoldTimer hold;
            g_ps5_pass_times.lock_wait_us += hold.since - asked;
            g_ps5_pass_wait_total_us.fetch_add(hold.since - asked, std::memory_order_relaxed);
            ++g_ps5_pass_times.units;
            if ((bits[word].load(std::memory_order_relaxed) & bit) == 0) {
                continue;
            }
            const bool cold = pack != nullptr && (pack->cold[word] & bit) != 0;
            if (!cold && pack != nullptr && pack->wait[index] != 0) {
                --pack->wait[index];
                continue;
            }
            // Read only while it is looked at: a write meanwhile waits in the fault handler for the lock. An own unit
            // is parked instead (one call where this and the cooling below were two) and read through a view of
            // the pass's own.
            const u8* look = unit;
            if (own != nullptr && Ps5ParkWanted()) {
                if (Ps5UnitProtect(unit, 0) != 0) {
                    continue;
                }
                look = Ps5ScratchView(*own, index, reinterpret_cast<uintptr_t>(unit));
                if (look == nullptr) {
                    Ps5UnitProtect(unit, PS5_SHM_READ | PS5_SHM_WRITE);
                    continue;
                }
            } else if (Ps5UnitProtect(unit, PS5_SHM_READ) != 0) {
                continue;
            }
            const auto* words = reinterpret_cast<const u64*>(look);
            bool zero = true;
            for (size_t i = 0; i < PS5_COMMIT_UNIT / sizeof(u64) && zero; i += 8) {
                zero = (words[i] | words[i + 1] | words[i + 2] | words[i + 3] | words[i + 4] | words[i + 5] |
                        words[i + 6] | words[i + 7]) == 0;
            }
            if (zero && Ps5UnitGiveBack(unit) == 0) {
                bits[word].fetch_and(~bit, std::memory_order_relaxed);
                if (pack != nullptr) {
                    pack->cold[word] &= ~bit;
                    pack->gone[index] = 1;
                }
                trimmed += PS5_COMMIT_UNIT;
                continue;
            }
            if (!cold) {
                // Cold: no access until the next pass; a touch before then warms it (the fault handler).
                if (pack_cold && pack != nullptr && Ps5UnitProtect(unit, 0) == 0) {
                    pack->cold[word] |= bit;
                } else {
                    Ps5UnitProtect(unit, PS5_SHM_READ | PS5_SHM_WRITE);
                }
                continue;
            }
            // Untouched for a whole pass: copied out (it reads none again meanwhile), packed without the lock.
            u64 content = 0;
            if (pack_cold) {
                std::memcpy(copy, look, PS5_COMMIT_UNIT);
                content = Ps5Hash(copy);
            }
            Ps5UnitProtect(unit, 0);
            if (!pack_cold) {
                continue;
            }
            hold.Stop();
            lock.unlock();
            const u64 pack_begin = Ps5NowUs();
            const size_t packed_bytes =
                cctx == nullptr ? 0 : ZSTD_compressCCtx(cctx, packed, sizeof(packed), copy, PS5_COMMIT_UNIT, 1);
            const int bytes = ZSTD_isError(packed_bytes) ? 0 : static_cast<int>(packed_bytes);
            const size_t pages = bytes > 0 ? Ps5StorePages(static_cast<size_t>(bytes)) : PS5_PACK_MAX_PAGES + 1;
            const u64 swap_begin = Ps5NowUs();
            g_ps5_pass_times.pack_us += swap_begin - pack_begin;
            g_ps5_pass_pack_total_us.fetch_add(swap_begin - pack_begin, std::memory_order_relaxed);
            // What will not pack goes to the swap store.
            const size_t slot = pages > PS5_PACK_MAX_PAGES ? Ps5SwapOut(copy) : SIZE_MAX;
            const u64 relock = Ps5NowUs();
            g_ps5_pass_times.swap_us += relock - swap_begin;
            g_ps5_pass_swap_total_us.fetch_add(relock - swap_begin, std::memory_order_relaxed);
            lock.lock();
            hold.Start();
            g_ps5_pass_times.lock_wait_us += hold.since - relock;
            g_ps5_pass_wait_total_us.fetch_add(hold.since - relock, std::memory_order_relaxed);
            if ((pack->cold[word] & bit) == 0 || (bits[word].load(std::memory_order_relaxed) & bit) == 0) {
                continue; // (touched, or given back, meanwhile)
            }
            if (slot != SIZE_MAX && Ps5UnitGiveBack(unit) == 0) {
                pack->swapped[index] = static_cast<u32>(slot + 1);
                pack->hash[index] = content;
                Ps5HashTableInsert(content, static_cast<u32>(index));
                ++pack->moves[index];
                pack->cold[word] &= ~bit;
                pack->level[index] = 0;
                Ps5SetUnpackable(*pack, index, false);
                bits[word].fetch_and(~bit, std::memory_order_relaxed);
                g_ps5_pack.swapped.fetch_add(1, std::memory_order_relaxed);
                trimmed += PS5_COMMIT_UNIT;
                continue;
            }
            const size_t first = pages <= PS5_PACK_MAX_PAGES ? Ps5StoreAlloc(pages) : SIZE_MAX;
            if (first != SIZE_MAX && Ps5UnitGiveBack(unit) == 0) {
                std::memcpy(reinterpret_cast<void*>(g_ps5_store + first * PS5_STORE_PAGE), packed,
                            static_cast<size_t>(bytes));
                pack->packed[index] = static_cast<u32>(first + 1);
                pack->hash[index] = content;
                Ps5HashTableInsert(content, static_cast<u32>(index));
                ++pack->moves[index];
                pack->packed_size[index] = static_cast<u16>(bytes);
                pack->cold[word] &= ~bit;
                pack->level[index] = 0;
                Ps5SetUnpackable(*pack, index, false);
                bits[word].fetch_and(~bit, std::memory_order_relaxed);
                g_ps5_pack.units.fetch_add(1, std::memory_order_relaxed);
                g_ps5_pack.packs.fetch_add(1, std::memory_order_relaxed);
                trimmed += PS5_COMMIT_UNIT;
                continue;
            }
            if (first != SIZE_MAX) {
                Ps5StoreFree(first, pages);
            }
            (pages > PS5_PACK_MAX_PAGES ? g_ps5_pack.refused : g_ps5_pack.failures)
                .fetch_add(1, std::memory_order_relaxed);
            Ps5SetUnpackable(*pack, index, pages > PS5_PACK_MAX_PAGES);
            pack->cold[word] &= ~bit;
            Ps5Backoff(*pack, index);
            Ps5UnitProtect(unit, PS5_SHM_READ | PS5_SHM_WRITE);
        }
    }
    return {resident, trimmed};
}

// Memory about to be read whole (a texture's bytes, wherever its pages are): the packed and swapped-out units among
// `addresses` are brought back by several threads at once, each through the fault handler, which fetches a unit's bytes without the trim mutex. Left to the
// reader alone, they came back one fault after another: T-44860's the field spent 135 ms of a 247 ms frame on them
// where it first drew new terrain. Nothing waits: a unit a helper has not reached is the reader's fault as before.
constexpr size_t PS5_WARM_MAX = 4096; // (256 MiB of units a call)
uintptr_t g_ps5_warm_units[PS5_WARM_MAX];
// (Ps5WarmUnits, under g_ps5_warm_mutex: the swapped-out units it was asked for, and a run of them read at once)
struct Ps5SwappedUnit {
    uintptr_t unit, base;
    size_t index;
    u32 slot;
    u16 moves;
    Ps5PackState* pack;
};
Ps5SwappedUnit g_ps5_warm_swapped[PS5_WARM_MAX];
constexpr size_t PS5_BULK_UNITS = 32; // (2 MiB a read)
alignas(64) char g_ps5_bulk[PS5_BULK_UNITS * PS5_COMMIT_UNIT];
std::atomic<u64> g_ps5_bulk_units{}, g_ps5_bulk_reads{}; // (never reset: the stutter trace)
std::atomic<size_t> g_ps5_warm_count{}, g_ps5_warm_next{};
std::atomic<u64> g_ps5_warm_job{}, g_ps5_warm_calls{}, g_ps5_warm_brought{}, g_ps5_warm_asked{};
std::atomic<u64> g_ps5_warm_brought_total{}; // (never reset: the stutter trace)
std::mutex g_ps5_warm_mutex;

void Ps5WarmTouch() {
    for (;;) {
        const size_t at = g_ps5_warm_next.fetch_add(1, std::memory_order_relaxed);
        if (at >= g_ps5_warm_count.load(std::memory_order_acquire)) {
            return;
        }
        // (a list a later call replaced meanwhile still names units to bring back)
        const volatile char* const unit = reinterpret_cast<const volatile char*>(g_ps5_warm_units[at]);
        [[maybe_unused]] const char touched = *unit;
    }
}

void Ps5WarmUnits(const uintptr_t* addresses, size_t addresses_count) {
    constexpr size_t Fewest = 2; // (units worth waking the helpers for: an area's images are mostly small)
    g_ps5_warm_asked.fetch_add(1, std::memory_order_relaxed);
    std::unique_lock job{g_ps5_warm_mutex, std::try_to_lock};
    if (!job || addresses_count < Fewest) {
        return;
    }
    size_t count = 0, swapped_count = 0;
    Ps5SwappedUnit* const swapped = g_ps5_warm_swapped;
    {
        g_ps5_warm_count.store(0, std::memory_order_release);
        uintptr_t last = 0;
        for (size_t at = 0; at < addresses_count && count < PS5_WARM_MAX; ++at) {
            const uintptr_t unit = addresses[at] & ~(PS5_COMMIT_UNIT - 1);
            if (unit == last) {
                continue;
            }
            last = unit;
            for (Ps5GuestRange& range : g_ps5_guest_ranges) {
                const uintptr_t base = range.base.load(std::memory_order_acquire);
                const Ps5PackState* const pack = range.pack.load(std::memory_order_acquire);
                if (base == 0 || pack == nullptr || unit - base >= range.size.load(std::memory_order_acquire)) {
                    continue;
                }
                const size_t index = (unit - base) / PS5_COMMIT_UNIT;
                std::scoped_lock lock{Ps5UnitLock(base, index)};
                if (pack->swapped[index] != 0 && swapped_count < PS5_WARM_MAX) {
                    swapped[swapped_count++] = {unit, base, index, pack->swapped[index] - 1u, pack->moves[index],
                                                range.pack.load(std::memory_order_acquire)};
                } else if (pack->packed[index] != 0 || pack->swapped[index] != 0) {
                    g_ps5_warm_units[count++] = unit;
                }
                break;
            }
        }
    }
    // Units swapped out together sit in consecutive slots of the swap store (it only appends): a run of them is
    // read at once and put back here, one read instead of one a unit. The rest go to the helpers.
    std::sort(swapped, swapped + swapped_count,
              [](const Ps5SwappedUnit& a, const Ps5SwappedUnit& b) { return a.slot < b.slot; });
    for (size_t first = 0; first < swapped_count;) {
        size_t end = first + 1;
        while (end < swapped_count && end - first < PS5_BULK_UNITS && swapped[end].slot == swapped[end - 1].slot + 1) {
            ++end;
        }
        if (end - first < 2 || g_ps5_swap_store < 0) {
            for (size_t at = first; at < end && count < PS5_WARM_MAX; ++at) {
                g_ps5_warm_units[count++] = swapped[at].unit;
            }
            first = end;
            continue;
        }
        const size_t bytes = (end - first) * PS5_COMMIT_UNIT;
        size_t done = 0;
        while (done < bytes) {
            const ssize_t got = pread(g_ps5_swap_store, g_ps5_bulk + done, bytes - done,
                                      static_cast<off_t>(swapped[first].slot) * PS5_COMMIT_UNIT + done);
            if (got > 0) {
                done += static_cast<size_t>(got);
            } else if (got == 0 || errno != EINTR) {
                break;
            }
        }
        for (size_t at = first; at < end; ++at) {
            const Ps5SwappedUnit& unit = swapped[at];
            std::scoped_lock lock{Ps5UnitLock(unit.base, unit.index)};
            // (still swapped out as it was: else a fault or the pass moved it meanwhile)
            if (done == bytes && unit.pack->swapped[unit.index] == unit.slot + 1 &&
                unit.pack->moves[unit.index] == unit.moves &&
                Ps5PutBack(*unit.pack, unit.index, reinterpret_cast<void*>(unit.unit),
                           g_ps5_bulk + (at - first) * PS5_COMMIT_UNIT)) {
                g_ps5_bulk_units.fetch_add(1, std::memory_order_relaxed);
            }
        }
        g_ps5_bulk_reads.fetch_add(1, std::memory_order_relaxed);
        first = end;
    }
    if (count < Fewest) {
        return;
    }
    static const bool started = [] {
        // (EDEN_PS5_WARM_HELPERS: how many, 3 by default; a swap-in mostly waits for the SSD)
        const char* const helpers_text = std::getenv("EDEN_PS5_WARM_HELPERS");
        const int helpers = helpers_text != nullptr ? std::clamp(std::atoi(helpers_text), 1, 16) : 3;
        for (int helper = 0; helper < helpers; ++helper) {
            std::thread{[] {
                Common::SetCurrentThreadName("Ps5Warm");
                u64 seen = 0;
                for (;;) {
                    // (an atomic's wait, not a condition variable: one with waiters cannot be destroyed at exit)
                    g_ps5_warm_job.wait(seen, std::memory_order_acquire);
                    seen = g_ps5_warm_job.load(std::memory_order_acquire);
                    Ps5WarmTouch();
                }
            }}.detach();
        }
        return true;
    }();
    (void)started;
    g_ps5_warm_calls.fetch_add(1, std::memory_order_relaxed);
    g_ps5_warm_brought.fetch_add(count, std::memory_order_relaxed);
    g_ps5_warm_brought_total.fetch_add(count, std::memory_order_relaxed);
    g_ps5_warm_next.store(0, std::memory_order_relaxed);
    g_ps5_warm_count.store(count, std::memory_order_release);
    g_ps5_warm_job.fetch_add(1, std::memory_order_release);
    g_ps5_warm_job.notify_all();
    Ps5WarmTouch();
}

} // Common, for the file's own prefetch below
namespace {

// Learned prefetch of guest memory (EDEN_PS5_PREFETCH=1 turns it on). A game brings back the same packed and
// swapped-out data in the same order each time it does the same thing: T-4C3F0's race start unpacks ~600 MB of
// course data in two frames, ~250 ms of them on the GPU thread. The data is found by its contents (Ps5PackState::hash,
// the swap store's hash), not where it sits: only 26-49% of T-4C3F0's units were in the same place from one launch to the
// next. Each session records the content hashes of the units the faults brought back, in order, with the time since
// its first, into <cache>/swap/fault-order2.bin when it ends (not during play: a write on /data stops file operations
// for ~2 s). The next session, a fault on a unit whose contents the last one also brought back makes this thread bring
// back, ahead, the units holding what followed there within PS5_PREFETCH_LEAD_MS. Only the timing of a unpack changes.
constexpr size_t PS5_FAULT_RING = size_t{1} << 16;
constexpr size_t PS5_PREFETCH_MAX = size_t{1} << 18; // (units a session records: 16 GiB of guest memory)
// (10 s: a game's loading faults come seconds before the burst they announce; a unit brought back is left alone for
// a pass or two after)
constexpr u32 PS5_PREFETCH_LEAD_MS = 10000;
std::atomic<u64> g_ps5_fault_ring[PS5_FAULT_RING]; // (content hashes; 0 not written yet)
std::atomic<u64> g_ps5_fault_ring_head{};
std::atomic<uintptr_t> g_ps5_prefetch_base{};
std::atomic<bool> g_ps5_prefetch_on{};
std::atomic<u64> g_ps5_prefetch_brought{}, g_ps5_prefetch_dropped{}, g_ps5_prefetch_known{}, g_ps5_prefetch_faults{};
struct Ps5OrderEntry {
    u64 content;
    u32 ms;
    u32 reserved;
};
std::mutex g_ps5_prefetch_mutex; // (the order recorded this session)
std::vector<Ps5OrderEntry> g_ps5_prefetch_order;

// Content hash -> the unit last packed or swapped out with it. Written by the packing pass alone (one writer), read by
// the prefetch, which checks the unit's own hash before using an entry. Emptied when three quarters full.
constexpr size_t PS5_HASH_TABLE = size_t{1} << 19;
struct Ps5HashSlot {
    std::atomic<u64> content;
    std::atomic<u32> index;
};
Ps5HashSlot g_ps5_hash_table[PS5_HASH_TABLE];
size_t g_ps5_hash_used = 0; // (the pass's thread)

void Ps5HashTableInsert(u64 content, u32 index) {
    if (content == 0) {
        return;
    }
    if (g_ps5_hash_used > PS5_HASH_TABLE / 4 * 3) {
        for (Ps5HashSlot& slot : g_ps5_hash_table) {
            slot.content.store(0, std::memory_order_relaxed);
        }
        g_ps5_hash_used = 0;
    }
    for (size_t at = content & (PS5_HASH_TABLE - 1);; at = (at + 1) & (PS5_HASH_TABLE - 1)) {
        Ps5HashSlot& slot = g_ps5_hash_table[at];
        const u64 there = slot.content.load(std::memory_order_relaxed);
        if (there == 0 || there == content) {
            slot.index.store(index, std::memory_order_relaxed);
            slot.content.store(content, std::memory_order_release);
            g_ps5_hash_used += there == 0 ? 1 : 0;
            return;
        }
    }
}

// The unit last packed or swapped out with these contents, or UINT32_MAX.
u32 Ps5HashTableFind(u64 content) {
    for (size_t at = content & (PS5_HASH_TABLE - 1), probes = 0; probes < 64; at = (at + 1) & (PS5_HASH_TABLE - 1), ++probes) {
        const Ps5HashSlot& slot = g_ps5_hash_table[at];
        const u64 there = slot.content.load(std::memory_order_acquire);
        if (there == content) {
            return slot.index.load(std::memory_order_relaxed);
        }
        if (there == 0) {
            break;
        }
    }
    return UINT32_MAX;
}

// In the fault handler: no allocation, no lock.
void Ps5NoteFault(uintptr_t base, u64 content) {
    if (!g_ps5_prefetch_on.load(std::memory_order_relaxed) || content == 0) {
        return;
    }
    // (the range of the first unit brought back: only the guest's memory is packed, and other large ranges, the GPU
    // page tables among them, come first)
    uintptr_t expected = 0;
    if (!g_ps5_prefetch_base.compare_exchange_strong(expected, base, std::memory_order_acq_rel) &&
        expected != base) {
        return;
    }
    const u64 at = g_ps5_fault_ring_head.fetch_add(1, std::memory_order_acq_rel);
    g_ps5_fault_ring[at % PS5_FAULT_RING].store(content, std::memory_order_release);
}

std::string Ps5PrefetchPath() {
    const char* const cache = std::getenv("XDG_CACHE_HOME");
    return cache != nullptr ? std::string{cache} + "/swap/fault-order2.bin" : std::string{};
}

// Touches the unit holding these contents if it is packed or swapped out, so the fault handler brings it back on this
// thread.
bool Ps5PrefetchUnit(uintptr_t base, u64 content) {
    const u32 index = Ps5HashTableFind(content);
    if (index == UINT32_MAX) {
        return false;
    }
    Ps5PackState* pack = nullptr;
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        if (range.base.load(std::memory_order_acquire) == base) {
            pack = range.pack.load(std::memory_order_acquire);
            if (index >= range.size.load(std::memory_order_acquire) / PS5_COMMIT_UNIT) {
                return false;
            }
        }
    }
    if (pack == nullptr) {
        return false;
    }
    {
        std::scoped_lock lock{Ps5UnitLock(base, index)};
        if ((pack->packed[index] == 0 && pack->swapped[index] == 0) || pack->hash[index] != content) {
            return false;
        }
    }
    const volatile char* const unit = reinterpret_cast<const volatile char*>(base + size_t{index} * PS5_COMMIT_UNIT);
    [[maybe_unused]] const char touched = *unit;
    return true;
}

void Ps5PrefetchLoop() {
    Common::SetCurrentThreadName("Ps5Prefetch");
    uintptr_t base = 0;
    // Last session's order, and each content's first place in it (sorted for lookups).
    std::vector<Ps5OrderEntry> last;
    if (const std::string path = Ps5PrefetchPath(); !path.empty()) {
        if (const int file = open(path.c_str(), O_RDONLY); file >= 0) {
            struct stat status{};
            if (fstat(file, &status) == 0 && status.st_size > 0) {
                last.resize((std::min)(static_cast<size_t>(status.st_size) / sizeof(last[0]), PS5_PREFETCH_MAX));
                const ssize_t got = pread(file, last.data(), last.size() * sizeof(last[0]), 0);
                last.resize(got > 0 ? static_cast<size_t>(got) / sizeof(last[0]) : 0);
            }
            close(file);
        }
    }
    std::vector<std::pair<u64, u32>> where; // (content, place in last)
    where.reserve(last.size());
    for (u32 at = 0; at < last.size(); ++at) {
        where.emplace_back(last[at].content, at);
    }
    std::stable_sort(where.begin(), where.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    char line[128];
    std::snprintf(line, sizeof(line), "PS5 prefetch: %zu units in last session's order\n", last.size());
    sceKernelDebugOutText(0, line);
    {
        std::scoped_lock lock{g_ps5_prefetch_mutex};
        g_ps5_prefetch_order.reserve(PS5_PREFETCH_MAX);
    }
    u64 tail = 0, first_ns = 0;
    size_t cursor = 0; // (the next place in last to bring back)
    std::vector<u64> ahead;
    while (g_ps5_prefetch_on.load(std::memory_order_acquire)) {
        base = g_ps5_prefetch_base.load(std::memory_order_acquire);
        const u64 head = g_ps5_fault_ring_head.load(std::memory_order_acquire);
        if (head == tail && ahead.empty()) {
            usleep(1000);
            continue;
        }
        if (head - tail > PS5_FAULT_RING) { // (the handler lapped this thread)
            g_ps5_prefetch_dropped.fetch_add(head - tail - PS5_FAULT_RING, std::memory_order_relaxed);
            tail = head - PS5_FAULT_RING;
        }
        for (; tail != head; ++tail) {
            auto& slot = g_ps5_fault_ring[tail % PS5_FAULT_RING];
            u64 content = slot.load(std::memory_order_acquire);
            for (int spin = 0; content == 0 && spin < 1000; ++spin) { // (claimed, not written yet)
                content = slot.load(std::memory_order_acquire);
            }
            slot.store(0, std::memory_order_relaxed);
            if (content == 0) {
                continue;
            }
            const u64 now = Ps5MonotonicNs();
            if (first_ns == 0) {
                first_ns = now;
            }
            {
                std::scoped_lock lock{g_ps5_prefetch_mutex};
                if (g_ps5_prefetch_order.size() < PS5_PREFETCH_MAX) {
                    g_ps5_prefetch_order.push_back({content, static_cast<u32>((now - first_ns) / 1'000'000), 0});
                }
            }
            // What followed these contents last time, within the lead, from where they first came.
            g_ps5_prefetch_faults.fetch_add(1, std::memory_order_relaxed);
            const auto it = std::lower_bound(where.begin(), where.end(), std::pair<u64, u32>{content, 0});
            if (it == where.end() || it->first != content) {
                continue;
            }
            g_ps5_prefetch_known.fetch_add(1, std::memory_order_relaxed); // (contents last session also brought back)
            const u32 until = last[it->second].ms + PS5_PREFETCH_LEAD_MS;
            for (cursor = (std::max)(cursor, static_cast<size_t>(it->second) + 1);
                 cursor < last.size() && last[cursor].ms <= until && ahead.size() < 8192; ++cursor) {
                ahead.push_back(last[cursor].content);
            }
        }
        // Bring back what is queued, oldest first, a few at a time between looks at the ring.
        size_t done = 0;
        for (; done < ahead.size() && done < 64; ++done) {
            if (Ps5PrefetchUnit(base, ahead[done])) {
                g_ps5_prefetch_brought.fetch_add(1, std::memory_order_relaxed);
            }
        }
        ahead.erase(ahead.begin(), ahead.begin() + static_cast<std::ptrdiff_t>(done));
    }
}

void Ps5PrefetchStart(uintptr_t) {
    // Off unless EDEN_PS5_PREFETCH=1: in T-4C3F0 only 26-49% of the units a session brings back sit where the last
    // session's did, and it brought back 300-1,300 ahead of the ~5,000 a race start needs (docs/ps5/guest-memory-faults.md).
    const char* const on = std::getenv("EDEN_PS5_PREFETCH");
    static std::atomic<bool> started{};
    if (!(on != nullptr && on[0] == '1') || Ps5PrefetchPath().empty() || started.exchange(true)) {
        return;
    }
    g_ps5_prefetch_on.store(true, std::memory_order_release);
    std::thread{Ps5PrefetchLoop}.detach();
}

// At the session's end (the guest memory goes): this session's order replaces the last one.
void Ps5PrefetchSave(uintptr_t base) {
    if (base == 0 || g_ps5_prefetch_base.load(std::memory_order_acquire) != base) {
        return;
    }
    g_ps5_prefetch_on.store(false, std::memory_order_release);
    std::vector<Ps5OrderEntry> order;
    {
        std::scoped_lock lock{g_ps5_prefetch_mutex};
        order.swap(g_ps5_prefetch_order);
    }
    if (order.size() < 1024) {
        return; // (a short session keeps the last long one's)
    }
    const std::string path = Ps5PrefetchPath();
    rename(path.c_str(), (path + ".prev").c_str()); // (kept for comparing sessions; at the end, not during play)
    if (const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666); file >= 0) {
        [[maybe_unused]] const ssize_t written = write(file, order.data(), order.size() * sizeof(order[0]));
        close(file);
    }
    char line[192];
    std::snprintf(line, sizeof(line),
                  "PS5 prefetch: %zu units recorded (%llu of %llu faults on contents last session's order had), %llu "
                  "brought ahead\n",
                  order.size(), static_cast<unsigned long long>(g_ps5_prefetch_known.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_ps5_prefetch_faults.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(g_ps5_prefetch_brought.load(std::memory_order_relaxed)));
    sceKernelDebugOutText(0, line);
}

} // anonymous namespace
namespace Common {

void Ps5PrefetchSessionEnd() {
    Ps5PrefetchSave(g_ps5_prefetch_base.load(std::memory_order_acquire));
}

std::pair<u64, u64> Ps5FaultTimes() {
    return {g_ps5_fault_total_ns.load(std::memory_order_relaxed),
            g_ps5_fault_thread_total_ns.load(std::memory_order_relaxed)};
}

void Ps5MemoryFrameText(std::string* out) {
    struct Totals {
        u64 kinds[4], kind_ns[4], thread, thread_ns, wait_ns, hold, pass_wait, pack, swap, packs, unpacks, warms,
            swap_writes, swap_reads, warm_brought, yield, bulk_units, bulk_reads, decompress_ns, commit_ns, commits,
            prefetched;
    };
    const auto load = [](const std::atomic<u64>& value) { return value.load(std::memory_order_relaxed); };
    Totals now{};
    for (size_t kind = 0; kind < 4; ++kind) {
        now.kinds[kind] = load(g_ps5_fault_kind_total[kind]);
        now.kind_ns[kind] = load(g_ps5_fault_kind_total_ns[kind]);
    }
    now.thread = load(g_ps5_fault_thread_total);
    now.thread_ns = load(g_ps5_fault_thread_total_ns);
    now.wait_ns = load(g_ps5_fault_wait_total_ns);
    now.hold = load(g_ps5_pass_hold_total_us);
    now.pass_wait = load(g_ps5_pass_wait_total_us);
    now.pack = load(g_ps5_pass_pack_total_us);
    now.swap = load(g_ps5_pass_swap_total_us);
    now.packs = load(g_ps5_pack.packs);
    now.unpacks = load(g_ps5_pack.unpacks);
    now.warms = load(g_ps5_pack.warms);
    now.swap_writes = load(g_ps5_pack.swap_writes);
    now.swap_reads = load(g_ps5_pack.swap_reads);
    now.warm_brought = load(g_ps5_warm_brought_total);
    now.yield = load(g_ps5_pass_yield_total_us);
    now.bulk_units = load(g_ps5_bulk_units);
    now.bulk_reads = load(g_ps5_bulk_reads);
    now.decompress_ns = load(g_ps5_decompress_ns);
    now.commit_ns = load(g_ps5_commit_copy_ns);
    now.commits = load(g_ps5_commit_copies);
    now.prefetched = load(g_ps5_prefetch_brought);
    u64 site_count[PS5_FAULT_SITES][4], site_ns[PS5_FAULT_SITES][4];
    for (size_t site = 0; site < PS5_FAULT_SITES; ++site) {
        for (size_t kind = 0; kind < 4; ++kind) {
            site_count[site][kind] = load(g_ps5_fault_site_count[site][kind]);
            site_ns[site][kind] = load(g_ps5_fault_site_ns[site][kind]);
        }
    }
    static u64 last_site_count[PS5_FAULT_SITES][4]{}, last_site_ns[PS5_FAULT_SITES][4]{};
    const u64 longest_ns = g_ps5_fault_frame_longest_ns.exchange(0, std::memory_order_relaxed);
    const u64 hold_max_us = g_ps5_pass_frame_max_us.exchange(0, std::memory_order_relaxed);
    static Totals last{};
    const Totals was = std::exchange(last, now);
    // The marked thread's faults by site: count x ms, and the kinds within (count x ms).
    std::string sites;
    static constexpr const char* site_names[PS5_FAULT_SITES] = {"other", "texture_scan", "texture_upload",
                                                                 "buffer_upload"};
    static constexpr const char* short_kinds[4] = {"unpack", "swap_in", "cold", "new"};
    for (size_t site = 0; site < PS5_FAULT_SITES; ++site) {
        u64 count = 0, ns = 0;
        std::string kinds;
        for (size_t kind = 0; kind < 4; ++kind) {
            const u64 c = site_count[site][kind] - last_site_count[site][kind];
            const u64 n = site_ns[site][kind] - last_site_ns[site][kind];
            last_site_count[site][kind] = site_count[site][kind];
            last_site_ns[site][kind] = site_ns[site][kind];
            if (c != 0) {
                kinds += fmt::format("{}{}:{}x{:.1f}", kinds.empty() ? "" : ",", short_kinds[kind], c,
                                     static_cast<double>(n) / 1e6);
            }
            count += c;
            ns += n;
        }
        if (count != 0) {
            sites += fmt::format("{}{}:{}x{:.1f}({})", sites.empty() ? "" : ",", site_names[site], count,
                                 static_cast<double>(ns) / 1e6, kinds);
        }
    }
    if (out == nullptr) {
        return;
    }
    const auto ms = [](u64 ns) { return static_cast<double>(ns) / 1e6; };
    const auto ms_us = [](u64 us) { return static_cast<double>(us) / 1e3; };
    // A fault's kind: a packed unit unpacked, a swapped-out one read back, a cold one made accessible, a new one
    // backed.
    static constexpr const char* kind_names[4] = {"unpack", "swap_in", "cold", "new"};
    std::string faults;
    for (size_t kind = 0; kind < 4; ++kind) {
        if (const u64 count = now.kinds[kind] - was.kinds[kind]; count != 0) {
            faults += fmt::format("{}{}:{}x{:.1f}", faults.empty() ? "" : ",", kind_names[kind], count,
                                  ms(now.kind_ns[kind] - was.kind_ns[kind]));
        }
    }
    *out += fmt::format("faults={} lock_wait={:.1f} back:{}x{:.1f} back_sites={} longest={:.1f} pass=hold:{:.1f},longest:{:.1f},"
                        "wait:{:.1f},pack:{:.1f},swap:{:.1f},aside:{:.1f} packs={} unpacks={} warms={} swap=out:{},in:{} "
                        "warmed={} bulk={}/{} put_back=decompress:{:.1f},commit:{}x{:.1f} prefetched={}",
                        faults.empty() ? "none" : faults, ms(now.wait_ns - was.wait_ns), now.thread - was.thread,
                        ms(now.thread_ns - was.thread_ns), sites.empty() ? "none" : sites, ms(longest_ns), ms_us(now.hold - was.hold),
                        ms_us(hold_max_us), ms_us(now.pass_wait - was.pass_wait), ms_us(now.pack - was.pack),
                        ms_us(now.swap - was.swap), ms_us(now.yield - was.yield), now.packs - was.packs, now.unpacks - was.unpacks,
                        now.warms - was.warms, now.swap_writes - was.swap_writes, now.swap_reads - was.swap_reads,
                        now.warm_brought - was.warm_brought, now.bulk_units - was.bulk_units,
                        now.bulk_reads - was.bulk_reads, ms(now.decompress_ns - was.decompress_ns),
                        now.commits - was.commits, ms(now.commit_ns - was.commit_ns),
                        now.prefetched - was.prefetched);
}

u64 Ps5UnitHash(const void* unit) {
    return Ps5Hash(static_cast<const u8*>(unit));
}

void Ps5SwappedUnitHashes(const uintptr_t* units, size_t count, u64* hashes) {
    for (size_t at = 0; at < count; ++at) {
        hashes[at] = 0;
        for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
            const uintptr_t base = range.base.load(std::memory_order_acquire);
            const Ps5PackState* const pack = range.pack.load(std::memory_order_acquire);
            if (base == 0 || units[at] - base >= range.size.load(std::memory_order_acquire)) {
                continue;
            }
            if (pack != nullptr) {
                const size_t index = (units[at] - base) / PS5_COMMIT_UNIT;
                std::scoped_lock lock{Ps5UnitLock(base, index)};
                if (const u32 slot = pack->swapped[index]; slot != 0) {
                    hashes[at] = g_ps5_swap_hash[slot - 1];
                }
            }
            break;
        }
    }
}

Ps5FaultSite Ps5SetFaultSite(Ps5FaultSite site) {
    return static_cast<Ps5FaultSite>(std::exchange(t_ps5_fault_site, static_cast<u8>(site)));
}

void Ps5MarkFaultThread() {
    g_ps5_fault_thread.store(reinterpret_cast<uintptr_t>(pthread_self()), std::memory_order_relaxed);
}

// For dynarmic's code allocator, which does not use this library's headers (C names, whatever the namespace).
extern "C" void* ps5_code_reserve_on_touch(size_t size, uintptr_t anchor) {
    return Ps5ReserveCodeOnTouch(size, anchor);
}
extern "C" void ps5_code_release_on_touch(void* base, size_t size) {
    Ps5ReleaseBackedOnTouch(base, (size + PS5_COMMIT_UNIT - 1) & ~(PS5_COMMIT_UNIT - 1));
}
} // namespace Common
#endif

// FreeBSD
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
// Solaris 11 and illumos
#ifndef MAP_ALIGNED_SUPER
#define MAP_ALIGNED_SUPER 0
#endif
// macOS
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

#endif // ^^^ POSIX ^^^

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <utility>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/div_ceil.h"
#include "common/free_region_manager.h"
#include "common/host_memory.h"
#include "common/thread.h"
#include "common/logging.h"

#if defined(__ANDROID__) && __ANDROID_API__ < 30
#include <sys/syscall.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
static int memfd_create(const char* name, unsigned int flags) {
    return syscall(__NR_memfd_create, name, flags);
}
#endif

namespace Common {

thread_local HostMemory::AllocationTestControl* HostMemory::allocation_test_control{};

[[maybe_unused]] constexpr size_t PageAlignment = 0x1000;
[[maybe_unused]] constexpr int BackingAttempts = 5; // fastmem backing allocation tries (Windows)
[[maybe_unused]] constexpr size_t HugePageSize = 0x200000;

#ifdef _WIN32

// Manually imported for MinGW compatibility
#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER 0x00040000
#endif
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER 0x00004000
#endif
#ifndef MEM_COALESCE_PLACEHOLDERS
#define MEM_COALESCE_PLACEHOLDERS 0x00000001
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER 0x00000002
#endif

using PFN_CreateFileMapping2 = _Ret_maybenull_ HANDLE(WINAPI*)(
    _In_ HANDLE File, _In_opt_ SECURITY_ATTRIBUTES* SecurityAttributes, _In_ ULONG DesiredAccess,
    _In_ ULONG PageProtection, _In_ ULONG AllocationAttributes, _In_ ULONG64 MaximumSize,
    _In_opt_ PCWSTR Name,
    _Inout_updates_opt_(ParameterCount) MEM_EXTENDED_PARAMETER* ExtendedParameters,
    _In_ ULONG ParameterCount);

using PFN_VirtualAlloc2 = _Ret_maybenull_ PVOID(WINAPI*)(
    _In_opt_ HANDLE Process, _In_opt_ PVOID BaseAddress, _In_ SIZE_T Size,
    _In_ ULONG AllocationType, _In_ ULONG PageProtection,
    _Inout_updates_opt_(ParameterCount) MEM_EXTENDED_PARAMETER* ExtendedParameters,
    _In_ ULONG ParameterCount);

using PFN_MapViewOfFile3 = _Ret_maybenull_ PVOID(WINAPI*)(
    _In_ HANDLE FileMapping, _In_opt_ HANDLE Process, _In_opt_ PVOID BaseAddress,
    _In_ ULONG64 Offset, _In_ SIZE_T ViewSize, _In_ ULONG AllocationType, _In_ ULONG PageProtection,
    _Inout_updates_opt_(ParameterCount) MEM_EXTENDED_PARAMETER* ExtendedParameters,
    _In_ ULONG ParameterCount);

using PFN_UnmapViewOfFile2 = BOOL(WINAPI*)(_In_ HANDLE Process, _In_ PVOID BaseAddress,
                                           _In_ ULONG UnmapFlags);

template <typename T>
static void GetFuncAddress(Common::DynamicLibrary& dll, const char* name, T& pfn) {
    if (!dll.GetSymbol(name, &pfn)) {
        LOG_CRITICAL(HW_Memory, "Failed to load {}", name);
    }
}

class HostMemory::Impl {
public:
    explicit Impl(size_t backing_size_, size_t virtual_size_)
        : backing_size{backing_size_}
        , virtual_size{virtual_size_}
        , process{GetCurrentProcess()}
        , kernelbase_dll("Kernelbase")
    {}

    bool Init() {
        if (allocation_test_control) {
            ++allocation_test_control->fastmem_attempts;
            if (allocation_test_control->fail_fastmem) {
                return false;
            }
        }
        if (!kernelbase_dll.IsOpen()) {
            LOG_CRITICAL(HW_Memory, "Failed to load Kernelbase.dll");
            return false;
        }
        GetFuncAddress(kernelbase_dll, "CreateFileMapping2", pfn_CreateFileMapping2);
        GetFuncAddress(kernelbase_dll, "VirtualAlloc2", pfn_VirtualAlloc2);
        GetFuncAddress(kernelbase_dll, "MapViewOfFile3", pfn_MapViewOfFile3);
        GetFuncAddress(kernelbase_dll, "UnmapViewOfFile2", pfn_UnmapViewOfFile2);

        if (!pfn_CreateFileMapping2 || !pfn_VirtualAlloc2 || !pfn_MapViewOfFile3 || !pfn_UnmapViewOfFile2) {
            LOG_CRITICAL(HW_Memory, "Failed to find functions for virtual allocs");
            return false;
        }

        // Allocate backing file map. SEC_COMMIT charges all of it to the commit limit up front, and
        // when the free commit is only just above its size the call fails with
        // ERROR_NO_SYSTEM_RESOURCES without growing a system-managed page file. The emulator then
        // runs the whole session without fastmem (Ocarina of Time: 20-25% fewer fps). A private
        // commit of the same size does grow the page file, so make one, release it and try again.
        for (int attempt = 1; attempt <= BackingAttempts && !backing_handle; ++attempt) {
            backing_handle = pfn_CreateFileMapping2(INVALID_HANDLE_VALUE, nullptr, FILE_MAP_WRITE | FILE_MAP_READ, PAGE_READWRITE, SEC_COMMIT, backing_size, nullptr, nullptr, 0);
            if (backing_handle) {
                if (attempt > 1) {
                    LOG_INFO(HW_Memory, "Allocated {} MiB of backing memory on attempt {}", backing_size >> 20, attempt);
                }
                break;
            }
            const DWORD error = GetLastError();
            MEMORYSTATUSEX status{};
            status.dwLength = sizeof(status);
            GlobalMemoryStatusEx(&status);
            LOG_WARNING(HW_Memory, "Failed to allocate {} MiB of backing memory (attempt {}, error {}, {} MiB of commit free)",
                        backing_size >> 20, attempt, error, status.ullAvailPageFile >> 20);
            if (void* const probe = VirtualAlloc(nullptr, backing_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
                VirtualFree(probe, 0, MEM_RELEASE);
            }
            if (attempt < BackingAttempts) {
                Sleep(50);
            }
        }
        if (!backing_handle) {
            LOG_CRITICAL(HW_Memory, "Failed to allocate {} MiB of backing memory", backing_size >> 20);
            return false;
        }
        // Allocate a virtual memory for the backing file map as placeholder
        backing_base = static_cast<u8*>(pfn_VirtualAlloc2(process, nullptr, backing_size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
        if (!backing_base) {
            Release();
            LOG_CRITICAL(HW_Memory, "Failed to reserve {} MiB of virtual memory", backing_size >> 20);
            return false;
        }
        // Map backing placeholder
        void* const ret = pfn_MapViewOfFile3(backing_handle, process, backing_base, 0, backing_size, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0);
        if (ret != backing_base) {
            Release();
            LOG_CRITICAL(HW_Memory, "Failed to map {} MiB of virtual memory", backing_size >> 20);
            return false;
        }
        // Allocate virtual address placeholder
        virtual_base = static_cast<u8*>(pfn_VirtualAlloc2(process, nullptr, virtual_size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
        if (!virtual_base) {
            Release();
            LOG_CRITICAL(HW_Memory, "Failed to reserve {} GiB of virtual memory", virtual_size >> 30);
            return false;
        }
        return true;
    }

    ~Impl() {
        Release();
    }

    void* Allocate(size_t size) {
        if (allocation_test_control) {
            ++allocation_test_control->fallback_attempts;
            if (allocation_test_control->fail_fallback) {
                return nullptr;
            }
        }
        auto* ptr = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (ptr == nullptr) {
            LOG_CRITICAL(HW_Memory, "Failed to allocate fallback buffer with size {:#x}, error {}", size, GetLastError());
        }
        return ptr;
    }

    void Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms) {
        std::unique_lock lock{placeholder_mutex};
        if (!IsNiechePlaceholder(virtual_offset, length)) {
            Split(virtual_offset, length);
        }
        ASSERT(placeholders.find({virtual_offset, virtual_offset + length}) == placeholders.end());
        TrackPlaceholder(virtual_offset, host_offset, length);

        MapView(virtual_offset, host_offset, length);
    }

    void Unmap(size_t virtual_offset, size_t length) {
        std::scoped_lock lock{placeholder_mutex};

        // Unmap until there are no more placeholders
        while (UnmapOnePlaceholder(virtual_offset, length)) {
        }
    }

    void Protect(size_t virtual_offset, size_t length, bool read, bool write, bool execute) {
        DWORD new_flags{};
        if (read && write) {
            new_flags = PAGE_READWRITE;
        } else if (read && !write) {
            new_flags = PAGE_READONLY;
        } else if (!read && !write) {
            new_flags = PAGE_NOACCESS;
        } else {
            UNIMPLEMENTED_MSG("Protection flag combination read={} write={}", read, write);
        }
        const size_t virtual_end = virtual_offset + length;

        // Nearly every call protects a range inside one mapped view, which VirtualProtect does
        // whole without the lock. It refuses a range that reaches a placeholder or a second view
        // (one Map or Unmap is making or taking apart, or a range across views): those take the
        // lock below, which gives the whole range the same flags. Map and Unmap hold the lock
        // across their kernel calls, which slow down when a game maps memory in bulk (zone
        // changes): write-trap protections, thousands a second, then queued behind them.
        DWORD old_flags{};
        if (VirtualProtect(virtual_base + virtual_offset, length, new_flags, &old_flags)) {
            return;
        }

        std::scoped_lock lock{placeholder_mutex};
        auto [it, end] = placeholders.equal_range({virtual_offset, virtual_end});
        while (it != end) {
            const size_t offset = (std::max)(it->lower(), virtual_offset);
            const size_t protect_length = (std::min)(it->upper(), virtual_end) - offset;
            if (!VirtualProtect(virtual_base + offset, protect_length, new_flags, &old_flags)) {
                LOG_CRITICAL(HW_Memory, "Failed to change virtual memory protect rules");
            }
            ++it;
        }
    }

    struct BackingRun {
        size_t virtual_offset;
        size_t length;
        size_t backing_offset;
    };

    /// Appends the mapped parts of [virtual_offset, virtual_offset + length) with the backing
    /// offsets they map, looked up under one lock.
    void FindBackingRuns(size_t virtual_offset, size_t length, std::vector<BackingRun>& runs) {
        const size_t virtual_end = virtual_offset + length;
        std::scoped_lock lock{placeholder_mutex};
        auto [it, end] = placeholders.equal_range({virtual_offset, virtual_end});
        for (; it != end; ++it) {
            const auto host_pointer_it = placeholder_host_pointers.find(it->lower());
            if (host_pointer_it == placeholder_host_pointers.end()) {
                continue;
            }
            const size_t begin = (std::max)(it->lower(), virtual_offset);
            const size_t run_end = (std::min)(it->upper(), virtual_end);
            runs.push_back({begin, run_end - begin, host_pointer_it->second + begin - it->lower()});
        }
    }

    const size_t backing_size; ///< Size of the backing memory in bytes
    const size_t virtual_size; ///< Size of the virtual address placeholder in bytes

    u8* backing_base{};
    u8* virtual_base{};

private:
    /// Release all resources in the object
    void Release() {
        if (!placeholders.empty()) {
            for (const auto& placeholder : placeholders) {
                if (!pfn_UnmapViewOfFile2(process, virtual_base + placeholder.lower(),
                                          MEM_PRESERVE_PLACEHOLDER)) {
                    LOG_CRITICAL(HW_Memory, "Failed to unmap virtual memory placeholder");
                }
            }
            Coalesce(0, virtual_size);
        }
        if (virtual_base) {
            if (!VirtualFree(virtual_base, 0, MEM_RELEASE)) {
                LOG_CRITICAL(HW_Memory, "Failed to free virtual memory");
            }
            virtual_base = nullptr;
        }
        if (backing_base) {
            if (!pfn_UnmapViewOfFile2(process, backing_base, MEM_PRESERVE_PLACEHOLDER)) {
                LOG_CRITICAL(HW_Memory, "Failed to unmap backing memory placeholder");
            }
            if (!VirtualFreeEx(process, backing_base, 0, MEM_RELEASE)) {
                LOG_CRITICAL(HW_Memory, "Failed to free backing memory");
            }
            backing_base = nullptr;
        }
        if (backing_handle && backing_handle != INVALID_HANDLE_VALUE) {
            if (!CloseHandle(backing_handle)) {
                LOG_CRITICAL(HW_Memory, "Failed to free backing memory file handle");
            }
            backing_handle = nullptr;
        }
    }

    /// Unmap one placeholder in the given range (partial unmaps are supported)
    /// Return true when there are no more placeholders to unmap
    bool UnmapOnePlaceholder(size_t virtual_offset, size_t length) {
        const auto it = placeholders.find({virtual_offset, virtual_offset + length});
        const auto begin = placeholders.begin();
        const auto end = placeholders.end();
        if (it == end) {
            return false;
        }
        const size_t placeholder_begin = it->lower();
        const size_t placeholder_end = it->upper();
        const size_t unmap_begin = (std::max)(virtual_offset, placeholder_begin);
        const size_t unmap_end = (std::min)(virtual_offset + length, placeholder_end);
        ASSERT(unmap_begin >= placeholder_begin && unmap_begin < placeholder_end);
        ASSERT(unmap_end <= placeholder_end && unmap_end > placeholder_begin);

        const auto host_pointer_it = placeholder_host_pointers.find(placeholder_begin);
        ASSERT(host_pointer_it != placeholder_host_pointers.end());
        const size_t host_offset = host_pointer_it->second;

        const bool split_left = unmap_begin > placeholder_begin;
        const bool split_right = unmap_end < placeholder_end;

        if (!pfn_UnmapViewOfFile2(process, virtual_base + placeholder_begin,
                                  MEM_PRESERVE_PLACEHOLDER)) {
            LOG_CRITICAL(HW_Memory, "Failed to unmap placeholder");
        }
        // If we have to remap memory regions due to partial unmaps, we are in a data race as
        // Windows doesn't support remapping memory without unmapping first. Avoid adding any extra
        // logic within the panic region described below.

        // Panic region, we are in a data race right now
        if (split_left || split_right) {
            Split(unmap_begin, unmap_end - unmap_begin);
        }
        if (split_left) {
            MapView(placeholder_begin, host_offset, unmap_begin - placeholder_begin);
        }
        if (split_right) {
            MapView(unmap_end, host_offset + unmap_end - placeholder_begin,
                    placeholder_end - unmap_end);
        }
        // End panic region

        size_t coalesce_begin = unmap_begin;
        if (!split_left) {
            // Try to coalesce pages to the left
            coalesce_begin = it == begin ? 0 : std::prev(it)->upper();
            if (coalesce_begin != placeholder_begin) {
                Coalesce(coalesce_begin, unmap_end - coalesce_begin);
            }
        }
        if (!split_right) {
            // Try to coalesce pages to the right
            const auto next = std::next(it);
            const size_t next_begin = next == end ? virtual_size : next->lower();
            if (placeholder_end != next_begin) {
                // We can coalesce to the right
                Coalesce(coalesce_begin, next_begin - coalesce_begin);
            }
        }
        // Remove and reinsert placeholder trackers
        UntrackPlaceholder(it);
        if (split_left) {
            TrackPlaceholder(placeholder_begin, host_offset, unmap_begin - placeholder_begin);
        }
        if (split_right) {
            TrackPlaceholder(unmap_end, host_offset + unmap_end - placeholder_begin,
                             placeholder_end - unmap_end);
        }
        return true;
    }

    void MapView(size_t virtual_offset, size_t host_offset, size_t length) {
        if (!pfn_MapViewOfFile3(backing_handle, process, virtual_base + virtual_offset, host_offset,
                                length, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)) {
            LOG_CRITICAL(HW_Memory, "Failed to map placeholder");
        }
    }

    void Split(size_t virtual_offset, size_t length) {
        if (!VirtualFreeEx(process, reinterpret_cast<LPVOID>(virtual_base + virtual_offset), length,
                           MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            LOG_CRITICAL(HW_Memory, "Failed to split placeholder");
        }
    }

    void Coalesce(size_t virtual_offset, size_t length) {
        if (!VirtualFreeEx(process, reinterpret_cast<LPVOID>(virtual_base + virtual_offset), length,
                           MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
            LOG_CRITICAL(HW_Memory, "Failed to coalesce placeholders");
        }
    }

    void TrackPlaceholder(size_t virtual_offset, size_t host_offset, size_t length) {
        placeholders.insert({virtual_offset, virtual_offset + length});
        placeholder_host_pointers.emplace(virtual_offset, host_offset);
    }

    void UntrackPlaceholder(boost::icl::separate_interval_set<size_t>::iterator it) {
        placeholder_host_pointers.erase(it->lower());
        placeholders.erase(it);
    }

    /// Return true when a given memory region is a "nieche" and the placeholders don't have to be
    /// split.
    bool IsNiechePlaceholder(size_t virtual_offset, size_t length) const {
        const auto it = placeholders.upper_bound({virtual_offset, virtual_offset + length});
        if (it != placeholders.end() && it->lower() == virtual_offset + length) {
            return it == placeholders.begin() ? virtual_offset == 0
                                              : std::prev(it)->upper() == virtual_offset;
        }
        return false;
    }

    HANDLE process{};        ///< Current process handle
    HANDLE backing_handle{}; ///< File based backing memory

    DynamicLibrary kernelbase_dll;
    PFN_CreateFileMapping2 pfn_CreateFileMapping2{};
    PFN_VirtualAlloc2 pfn_VirtualAlloc2{};
    PFN_MapViewOfFile3 pfn_MapViewOfFile3{};
    PFN_UnmapViewOfFile2 pfn_UnmapViewOfFile2{};

    std::mutex placeholder_mutex;                                 ///< Mutex for placeholders
    boost::icl::separate_interval_set<size_t> placeholders;       ///< Mapped placeholders
    ::Common::unordered_map<size_t, size_t> placeholder_host_pointers; ///< Placeholder backing offset
};

#elif defined(__OPENORBIS__) || defined(__managarm__) || defined(__PROSPERO__)
// None of the luxuries of POSIX, all of the suffering
// For managarm: see https://github.com/managarm/managarm/issues/1370
#else // ^^^ Windows ^^^ vvv POSIX vvv

#ifndef MAP_NOCORE
#define MAP_NOCORE 0
#endif

#if defined(ARCHITECTURE_arm64) && !defined(__APPLE__)

static void* ChooseVirtualBase(size_t virtual_size) {
    constexpr uintptr_t Map39BitSize = (1ULL << 39);
    constexpr uintptr_t Map36BitSize = (1ULL << 36);
    const auto reserve = [virtual_size](void* hint) {
        return mmap(hint, virtual_size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_NOCORE, -1, 0);
    };

    // We want to ensure we are allocating at an address aligned to the L2 block size.
    // For Qualcomm devices, we must also allocate memory above 36 bits.
    constexpr size_t lower = Map36BitSize / HugePageSize;
    const size_t upper =
        virtual_size < Map39BitSize ? (Map39BitSize - virtual_size) / HugePageSize : 0;
    if (upper <= lower) {
        return reserve(nullptr);
    }

    std::mt19937_64 rng;
    const size_t range = upper - lower;

    // Try up to 64 times to allocate memory at random addresses in the range.
    for (int i = 0; i < 64; i++) {
        // Calculate a possible location.
        uintptr_t hint_address = ((rng() % range) + lower) * HugePageSize;

        // Try to map.
        // Note: we may be able to take advantage of MAP_FIXED_NOREPLACE here.
        void* map_pointer = reserve(reinterpret_cast<void*>(hint_address));

        // If we successfully mapped, we're done.
        if (reinterpret_cast<uintptr_t>(map_pointer) == hint_address) {
            return map_pointer;
        }

        // Unmap if necessary, and try again.
        if (map_pointer != MAP_FAILED) {
            munmap(map_pointer, virtual_size);
        }
    }

    return reserve(nullptr);
}

#else

static void* ChooseVirtualBase(size_t virtual_size) {
#if defined(__FreeBSD__) || defined(__DragonFly__) || defined(__OpenBSD__) || defined(__sun__) || defined(__HAIKU__) || defined(__managarm__) || defined(__AIX__)
    void* virtual_base = mmap(nullptr, virtual_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_ALIGNED_SUPER | MAP_NOCORE, -1, 0);
    if (virtual_base != MAP_FAILED)
        return virtual_base;
#endif
    return mmap(nullptr, virtual_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_NOCORE, -1, 0);
}

#endif

#if defined(__sun__) || defined(__HAIKU__) || defined(__NetBSD__) || defined(__DragonFly__)
/// Most Unices don't have a portable shm_open (AIX, OpenBSD, NetBSD, Solaris 11, OpenIndiana)
/// Portable implementation of shm_open(SHM_ANON, ...) - roughly equivalent but without
/// OS support - may fail sporadically, beware!
static int shm_open_anon(int flags, mode_t mode) {
    char name[16] = "/shm-";
    char *const limit = name + sizeof(name) - 1;
    *limit = '\0';
    char *start = name + strlen(name);
    for (int tries = 0; tries < 4; tries++) {
        struct timespec tv;
        clock_gettime(CLOCK_REALTIME, &tv);
        unsigned long r = (unsigned long)tv.tv_sec + (unsigned long)tv.tv_nsec;
        for (char *fill = start; fill < limit; r /= 8)
            *fill++ = '0' + (r % 8);
        int fd = shm_open(name, flags, mode);
        if (fd != -1) {
            if (shm_unlink(name) == -1) {
                int tmp = errno;
                close(fd);
                errno = tmp;
                return -1;
            }
            return fd;
        }
        if (errno != EEXIST)
            break;
    }
    return -1;
}
#elif defined(__OpenBSD__)
/// Except OpenBSD which explicitly uses shm_mkstemp instead (as a more secure alternative)
static int shm_open_anon(int flags, mode_t mode) {
    char name[16] = "/shm-XXXXXXXXXX";
    int fd;
    if ((fd = shm_mkstemp(name)) == -1)
        return -1;
    if (shm_unlink(name) == -1) {
        int tmp = errno;
        close(fd);
        errno = tmp;
        return -1;
    }
    return fd;
}
#endif

class HostMemory::Impl {
public:
    explicit Impl(size_t backing_size_, size_t virtual_size_)
        : backing_size{backing_size_}
        , virtual_size{virtual_size_}
    {}

#ifdef __linux__
    bool PunchHole(size_t offset, size_t length) {
        return fd >= 0 &&
               fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                         static_cast<off_t>(length)) == 0;
    }
#endif

    bool Init() {
        const long page_size = sysconf(_SC_PAGESIZE);
        if (allocation_test_control) {
            ++allocation_test_control->fastmem_attempts;
            if (allocation_test_control->fail_fastmem) {
                return false;
            }
        }
        if (page_size < static_cast<long>(PageAlignment) ||
            page_size % static_cast<long>(PageAlignment) != 0) {
            LOG_WARNING(Common_Memory, "Host page size {:#x} does not support fastmem", page_size);
            return false;
        }
        host_page_size = static_cast<size_t>(page_size);
        // Backing memory initialization
#if defined(__sun__) || defined(__HAIKU__) || defined(__NetBSD__) || defined(__DragonFly__)
        fd = shm_open_anon(O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
#elif defined(__OpenBSD__)
        fd = shm_open_anon(O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
#elif defined(__FreeBSD__)
        fd = shm_open(SHM_ANON, O_RDWR, 0600);
#elif defined(__APPLE__)
        char shm_name[32];
        std::snprintf(shm_name, sizeof(shm_name), "/eden_mem_%d", int(getpid()));
        fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            shm_unlink(shm_name);
        } else {
            char template_path[] = "/tmp/eden_mem_XXXXXX";
            fd = mkstemp(template_path);
            if (fd >= 0) {
                unlink(template_path);
            }
        }
#elif defined(__managarm__)
        // macOS doesn't have memfd_create, use anonymous temporary file
        char template_path[] = "/tmp/eden_mem_XXXXXX";
        fd = mkstemp(template_path);
        if (fd >= 0) {
            unlink(template_path);
        }
#else
        fd = memfd_create("HostMemory", 0);
#endif
        bool use_anon = false;
#ifdef HAS_NCE
        if (fd < 0) {
#else
        if (fd <= 0) {
#endif
            LOG_WARNING(Common_Memory, "memfd_create: {}", strerror(errno));
            use_anon = true;
        }
        if (!use_anon) {
            // Defined to extend the file with zeros
            int ret = ftruncate(fd, backing_size);
            if (ret != 0) {
                LOG_WARNING(Common_Memory, "ftruncate: {} (likely out-of-emory)", strerror(errno));
                use_anon = true;
            }
        }
        if (use_anon) {
#ifdef HAS_NCE
            return false;
#else
            LOG_WARNING(Common_Memory, "Using private mappings instead of shared ones");
            backing_base = static_cast<u8*>(mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_NOCORE, -1, 0));
            if (fd > 0) {
                fd = -1;
                close(fd);
            }
#endif
        } else {
            backing_base = static_cast<u8*>(mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NOCORE, fd, 0));
        }
        if (backing_base == MAP_FAILED) {
            LOG_CRITICAL(HW_Memory, "mmap failed: {}", strerror(errno));
            return false;
        }

        // Virtual memory initialization
        virtual_base = static_cast<u8*>(ChooseVirtualBase(virtual_size));
        if (virtual_base == MAP_FAILED) {
            LOG_CRITICAL(HW_Memory, "mmap failed: {}", strerror(errno));
            return false;
        }
#if defined(__linux__)
        madvise(virtual_base, virtual_size, MADV_HUGEPAGE);
#endif
        free_manager.SetAddressSpace(virtual_base, virtual_size);

        if (host_page_size != PageAlignment) {
            if (fd < 0 || virtual_size % host_page_size != 0) {
                LOG_WARNING(Common_Memory, "Can't emulate {:#x} byte pages with host page size {:#x}",
                            PageAlignment, host_page_size);
                return false;
            }
            page_states_size = (virtual_size / PageAlignment) * sizeof(u32);
            void* const states = mmap(nullptr, page_states_size, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (states == MAP_FAILED) {
                LOG_CRITICAL(HW_Memory, "mmap failed: {}", strerror(errno));
                return false;
            }
            page_states = static_cast<u32*>(states);
            LOG_INFO(Common_Memory, "Fastmem maps {:#x} byte host pages whose guest pages are contiguous",
                     host_page_size);
        }
        return true;
    }

    ~Impl() {
        Release();
    }

    void* Allocate(size_t size) {
        if (allocation_test_control) {
            ++allocation_test_control->fallback_attempts;
            if (allocation_test_control->fail_fallback) {
                return nullptr;
            }
        }
        auto* ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        if (ptr == MAP_FAILED) {
            LOG_CRITICAL(HW_Memory, "Failed to allocate fallback buffer with size {:#x}, {}", size, strerror(errno));
            return nullptr;
        }
        return ptr;
    }

    void Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms) {
        if (page_states) {
            if (length == 0) {
                return;
            }
            std::scoped_lock lk{page_states_mutex};
            const size_t first = StateIndex(virtual_offset);
            const u32 state = PageMapped | PermissionBits(perms);
            for (size_t i = 0; i < length / PageAlignment; ++i) {
                const u32 host_page = static_cast<u32>(host_offset / PageAlignment + i);
                page_states[first + i] = state | (host_page << PageOffsetShift);
            }
            UpdateHostPages(virtual_offset, length, true);
            return;
        }

        // We are removing a placeholder.
        free_manager.AllocateBlock(virtual_base + virtual_offset, length);

        // Deduce mapping protection flags.
        int prot_flags = PROT_NONE;
        if (True(perms & MemoryPermission::Read))
            prot_flags |= PROT_READ;
        if (True(perms & MemoryPermission::Write))
            prot_flags |= PROT_WRITE;
#ifdef ARCHITECTURE_arm64
        if (True(perms & MemoryPermission::Execute))
            prot_flags |= PROT_EXEC;
#endif
        int flags = (fd >= 0 ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED;
        void* ret = mmap(virtual_base + virtual_offset, length, prot_flags, flags, fd, host_offset);
        ASSERT_MSG(ret != MAP_FAILED, "mmap: {} {}", strerror(errno), fd);
    }

    void Unmap(size_t virtual_offset, size_t length) {
        // The method name is wrong. We're still talking about the virtual range.
        // We don't want to unmap, we want to reserve this memory.

        if (page_states) {
            if (length == 0) {
                return;
            }
            std::scoped_lock lk{page_states_mutex};
            std::fill_n(page_states + StateIndex(virtual_offset), length / PageAlignment, 0u);
            UpdateHostPages(virtual_offset, length, true);
            return;
        }

        // Merge with any adjacent placeholder mappings.
        auto [merged_pointer, merged_size] =
            free_manager.FreeBlock(virtual_base + virtual_offset, length);

        void* ret = mmap(merged_pointer, merged_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        ASSERT_MSG(ret != MAP_FAILED, "mmap: {}", strerror(errno));
    }

    void Protect(size_t virtual_offset, size_t length, bool read, bool write, bool execute) {
        if (page_states) {
            if (length == 0) {
                return;
            }
            const u32 bits = (read ? PageRead : 0u) | (write ? PageWrite : 0u) |
                             (execute ? PageExecute : 0u);
            std::scoped_lock lk{page_states_mutex};
            u32* const states = page_states + StateIndex(virtual_offset);
            for (size_t i = 0; i < length / PageAlignment; ++i) {
                states[i] = (states[i] & ~PagePermissionMask) | bits;
            }
            UpdateHostPages(virtual_offset, length, false);
            return;
        }

        int flags = PROT_NONE;
        if (read) {
            flags |= PROT_READ;
        }
        if (write) {
            flags |= PROT_WRITE;
        }
#ifdef HAS_NCE
        if (execute) {
            flags |= PROT_EXEC;
        }
#endif
        int ret = mprotect(virtual_base + virtual_offset, length, flags);
        ASSERT_MSG(ret == 0, "mprotect failed: {}", strerror(errno));
    }

#ifdef HAS_NCE
    bool PrepareDirectMapping(size_t offset, size_t length) {
        if (fd < 0 || host_page_size != PageAlignment) {
            return false;
        }
        auto* const test = mmap(nullptr, PageAlignment, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
        if (test == MAP_FAILED) {
            return false;
        }
        munmap(test, PageAlignment);
        return mprotect(virtual_base + offset, length, PROT_NONE) == 0;
    }
#endif

    const size_t backing_size; ///< Size of the backing memory in bytes
    const size_t virtual_size; ///< Size of the virtual address placeholder in bytes

    u8* backing_base{reinterpret_cast<u8*>(MAP_FAILED)};
    u8* virtual_base{reinterpret_cast<u8*>(MAP_FAILED)};

private:
    /// Release all resources in the object
    void Release() {
        if (page_states != nullptr) {
            munmap(page_states, page_states_size);
        }

        if (virtual_base != MAP_FAILED) {
            int ret = munmap(virtual_base, virtual_size);
            ASSERT_MSG(ret == 0, "munmap failed: {}", strerror(errno));
        }

        if (backing_base != MAP_FAILED) {
            int ret = munmap(backing_base, backing_size);
            ASSERT_MSG(ret == 0, "munmap failed: {}", strerror(errno));
        }

        if (fd != -1) {
            int ret = close(fd);
            ASSERT_MSG(ret == 0, "close failed: {}", strerror(errno));
        }
    }

    static constexpr u32 PageRead = 1u << 0;
    static constexpr u32 PageWrite = 1u << 1;
    static constexpr u32 PageExecute = 1u << 2;
    static constexpr u32 PagePermissionMask = PageRead | PageWrite | PageExecute;
    static constexpr u32 PageMapped = 1u << 3;
    static constexpr u32 PageOffsetShift = 4;

    static u32 PermissionBits(MemoryPermission perms) {
        return (True(perms & MemoryPermission::Read) ? PageRead : 0u) |
               (True(perms & MemoryPermission::Write) ? PageWrite : 0u) |
               (True(perms & MemoryPermission::Execute) ? PageExecute : 0u);
    }

    static int ProtectionFlags(u32 bits) {
        int prot = PROT_NONE;
        if ((bits & PageRead) != 0) {
            prot |= PROT_READ;
        }
        if ((bits & PageWrite) != 0) {
            prot |= PROT_WRITE;
        }
#ifdef HAS_NCE
        if ((bits & PageExecute) != 0) {
            prot |= PROT_EXEC;
        }
#endif
        return prot;
    }

    struct HostPage {
        bool mapped;
        size_t host_offset;
        int prot;
    };

    size_t StateIndex(size_t virtual_offset) const {
        return virtual_offset / PageAlignment;
    }

    HostPage ResolveHostPage(size_t virtual_offset) const {
        const u32* const states = page_states + StateIndex(virtual_offset);
        const u32 first = states[0];
        const size_t host_offset = size_t(first >> PageOffsetShift) * PageAlignment;
        if ((first & PageMapped) == 0 || host_offset % host_page_size != 0) {
            return {};
        }
        u32 permissions = first & PagePermissionMask;
        for (size_t i = 1; i < host_page_size / PageAlignment; ++i) {
            const u32 state = states[i];
            if ((state & PageMapped) == 0 || (state >> PageOffsetShift) != (first >> PageOffsetShift) + i) {
                return {};
            }
            permissions &= state;
        }
        return {true, host_offset, ProtectionFlags(permissions)};
    }

    void UpdateHostPages(size_t virtual_offset, size_t length, bool remap) {
        const size_t begin = AlignDown(virtual_offset, host_page_size);
        const size_t end = AlignUp(virtual_offset + length, host_page_size);
        const auto apply = [&](size_t run_begin, size_t run_end, const HostPage& page) {
            u8* const address = virtual_base + run_begin;
            const size_t size = run_end - run_begin;
            if (!page.mapped) {
                if (remap) {
                    void* ret = mmap(address, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
                    ASSERT_MSG(ret != MAP_FAILED, "mmap: {}", strerror(errno));
                }
            } else if (remap) {
                void* ret = mmap(address, size, page.prot, MAP_SHARED | MAP_FIXED, fd, off_t(page.host_offset));
                ASSERT_MSG(ret != MAP_FAILED, "mmap: {}", strerror(errno));
            } else {
                int ret = mprotect(address, size, page.prot);
                ASSERT_MSG(ret == 0, "mprotect failed: {}", strerror(errno));
            }
        };
        size_t run_begin = begin;
        HostPage run = ResolveHostPage(begin);
        for (size_t offset = begin + host_page_size; offset < end; offset += host_page_size) {
            const HostPage page = ResolveHostPage(offset);
            const bool continues = page.mapped == run.mapped &&
                                   (!page.mapped || (page.prot == run.prot &&
                                                     page.host_offset == run.host_offset + (offset - run_begin)));
            if (!continues) {
                apply(run_begin, offset, run);
                run_begin = offset;
                run = page;
            }
        }
        apply(run_begin, end, run);
    }

    int fd{-1}; // memfd file descriptor, -1 is the error value of memfd_create
    FreeRegionManager free_manager{};
    size_t host_page_size{PageAlignment};
    u32* page_states{};
    size_t page_states_size{};
    std::mutex page_states_mutex;
};

#endif // ^^^ POSIX ^^^

HostMemory::HostMemory(size_t backing_size_, size_t virtual_size_)
    : backing_size(allocation_test_control ? allocation_test_control->backing_size : backing_size_)
    , virtual_size(allocation_test_control ? allocation_test_control->virtual_size : virtual_size_)
    , num_granules(Common::DivCeil(backing_size, size_t{1} << GranuleShift))
{
    granules = std::make_unique<std::atomic<u8>[]>(num_granules);
#if defined(__PROSPERO__)
    void* reserved = nullptr;
    if (!allocation_test_control || !allocation_test_control->fail_fallback) {
        reserved = Ps5ReserveBackedOnTouch(backing_size + (Ps5FastmemWanted() ? Ps5ArenaBytes : 0));
        backing_base = static_cast<u8*>(reserved);
    }
    std::fprintf(stderr, "PS5 guest memory: %zu MiB reserved at %p, backed as it is touched (no fastmem)\n",
                 backing_size >> 20, static_cast<void*>(backing_base));
    fallback_buffer = true;
    virtual_base = static_cast<u8*>(Ps5WindowCreate(backing_base, backing_size, Ps5ArenaBytes, virtual_size));
#elif defined(__OPENORBIS__) || defined(__managarm__)
    LOG_WARNING(HW_Memory, "Platform doesn't support fastmem");
    if (allocation_test_control) {
        ++allocation_test_control->fallback_attempts;
    }
    if (!allocation_test_control || !allocation_test_control->fail_fallback) {
        backing_base = static_cast<u8*>(mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (backing_base == MAP_FAILED) {
            backing_base = nullptr;
        }
    }
    fallback_buffer = true;
    virtual_base = nullptr;
#else
    // Try to allocate a fastmem arena.
    impl = std::make_unique<HostMemory::Impl>(AlignUp(backing_size, PageAlignment), AlignUp(virtual_size, PageAlignment) + HugePageSize);
    if (impl->Init()) {
        backing_base = impl->backing_base;
        virtual_base = impl->virtual_base;
        if (virtual_base) {
            // Ensure the virtual base is aligned to the L2 block size.
            virtual_base = reinterpret_cast<u8*>(Common::AlignUp(uintptr_t(virtual_base), HugePageSize));
            virtual_base_offset = virtual_base - impl->virtual_base;
        }
    } else {
        LOG_WARNING(HW_Memory, "Platform can support fastmem, but can't create it");
        fallback_buffer = true;
        backing_base = static_cast<u8*>(impl->Allocate(backing_size));
        virtual_base = nullptr;
        impl.reset();
    }
#endif
}

HostMemory::~HostMemory() {
#ifdef _WIN32
    if (fallback_buffer && backing_base) {
        VirtualFree(backing_base, 0, MEM_RELEASE);
    }
#elif defined(__PROSPERO__)
    if (virtual_base) {
        Ps5WindowDestroy(virtual_base);
    }
    if (fallback_buffer && backing_base) {
        Ps5ReleaseBackedOnTouch(backing_base, backing_size + (Ps5FastmemWanted() ? Ps5ArenaBytes : 0));
    }
#else
    if (fallback_buffer && backing_base) {
        munmap(backing_base, backing_size);
    }
#endif
}

HostMemory::HostMemory(HostMemory&& other) noexcept {
    Swap(other);
}

HostMemory& HostMemory::operator=(HostMemory&& other) noexcept {
    HostMemory replacement{std::move(other)};
    Swap(replacement);
    return *this;
}

void HostMemory::Swap(HostMemory& other) noexcept {
    std::swap(backing_size, other.backing_size);
    std::swap(virtual_size, other.virtual_size);
#if !(defined(__OPENORBIS__) || defined(__managarm__) || defined(__PROSPERO__))
    std::swap(impl, other.impl);
#endif
    std::swap(backing_base, other.backing_base);
    std::swap(virtual_base, other.virtual_base);
    std::swap(virtual_base_offset, other.virtual_base_offset);
#ifdef HAS_NCE
    std::swap(direct_mapped, other.direct_mapped);
#endif
    std::swap(granules, other.granules);
    std::swap(num_granules, other.num_granules);
    std::swap(fallback_buffer, other.fallback_buffer);
}

namespace {
std::atomic<u64> g_mapped_bytes{};
} // namespace

void HostMemory::Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms, bool separate_heap) {
#if defined(__PROSPERO__)
    if (Ps5Window* const window = virtual_base ? Ps5WindowAt(virtual_base) : nullptr; window && length != 0) {
        Ps5WindowMap(*window, virtual_offset, host_offset, length, True(perms & MemoryPermission::Read),
                     True(perms & MemoryPermission::Write));
    }
#endif
#if !(defined(__OPENORBIS__) || defined(__managarm__) || defined(__PROSPERO__))
#ifdef HAS_NCE
    if (!NormalizeVirtualOffset(virtual_offset, length)) {
        UNREACHABLE_MSG("Native map outside the fastmem arena");
    }
#endif
    ASSERT(virtual_offset % PageAlignment == 0);
    ASSERT(host_offset % PageAlignment == 0);
    ASSERT(length % PageAlignment == 0);
    ASSERT(virtual_offset + length <= virtual_size);
    ASSERT(host_offset + length <= backing_size);
    if (length == 0 || !virtual_base || !impl) {
        return;
    }
    g_mapped_bytes.fetch_add(length, std::memory_order_relaxed);
    impl->Map(virtual_offset + virtual_base_offset, host_offset, length, perms);
#endif
}

void HostMemory::Unmap(size_t virtual_offset, size_t length, bool separate_heap) {
#if defined(__PROSPERO__)
    if (Ps5Window* const window = virtual_base ? Ps5WindowAt(virtual_base) : nullptr; window && length != 0) {
        Ps5WindowUnmap(*window, virtual_offset, length);
    }
#endif
#if !(defined(__OPENORBIS__) || defined(__managarm__) || defined(__PROSPERO__))
#ifdef HAS_NCE
    if (!NormalizeVirtualOffset(virtual_offset, length)) {
        UNREACHABLE_MSG("Native unmap outside the fastmem arena");
    }
#endif
    ASSERT(virtual_offset % PageAlignment == 0);
    ASSERT(length % PageAlignment == 0);
    ASSERT(virtual_offset + length <= virtual_size);
    if (length == 0 || !virtual_base || !impl) {
        return;
    }
    g_mapped_bytes.fetch_add(length, std::memory_order_relaxed);
    impl->Unmap(virtual_offset + virtual_base_offset, length);
#endif
}

void HostMemory::Protect(size_t virtual_offset, size_t length, MemoryPermission perm) {
#if defined(__PROSPERO__)
    if (Ps5Window* const window = virtual_base ? Ps5WindowAt(virtual_base) : nullptr; window && length != 0) {
        Ps5WindowProtect(*window, virtual_offset, length, True(perm & MemoryPermission::Read),
                         True(perm & MemoryPermission::Write));
    }
#endif
#if !(defined(__OPENORBIS__) || defined(__managarm__) || defined(__PROSPERO__))
#ifdef HAS_NCE
    if (!NormalizeVirtualOffset(virtual_offset, length)) {
        UNREACHABLE_MSG("Native protection change outside the fastmem arena");
    }
#endif
    ASSERT(virtual_offset % PageAlignment == 0);
    ASSERT(length % PageAlignment == 0);
    ASSERT(virtual_offset + length <= virtual_size);
    if (length == 0 || !virtual_base || !impl) {
        return;
    }
    const bool read = True(perm & MemoryPermission::Read);
    const bool write = True(perm & MemoryPermission::Write);
    const bool execute = True(perm & MemoryPermission::Execute);
    g_mapped_bytes.fetch_add(length, std::memory_order_relaxed);
    impl->Protect(virtual_offset + virtual_base_offset, length, read, write, execute);
#endif
}

void HostMemory::HintCold(size_t physical_offset, size_t length,
                          std::optional<size_t> virtual_offset) const {
    if (length == 0 || backing_base == nullptr) {
        return;
    }
    const auto hint = [length](u8* address) {
#ifdef _WIN32
        // Unlocking pages that are not locked takes them out of the working set.
        VirtualUnlock(address, length);
#elif defined(__linux__) && defined(MADV_COLD)
        // MADV_COLD only deactivates the pages, like VirtualUnlock. MADV_PAGEOUT writes them to
        // swap right away while holding the mmap lock, which stalled every guest core for 3-15 s.
        madvise(address, length, MADV_COLD);
#else
        static_cast<void>(address);
#endif
    };
    hint(backing_base + physical_offset);
    if (virtual_offset && virtual_base != nullptr &&
#ifdef HAS_NCE
        NormalizeVirtualOffset(*virtual_offset, length) &&
#endif
        *virtual_offset + length <= virtual_size) {
        hint(virtual_base + *virtual_offset);
    }
}

namespace {
std::atomic<u64> g_zero_filled_bytes{};

[[maybe_unused]] bool IsZeroPage(const u8* page) {
    // Stops at the first non-zero line. Read whole, the ~6 GB of resident guest pages took
    // 1.35-1.47 s a pass, and most pages hold data in their first bytes.
    const auto* words = reinterpret_cast<const u64*>(page);
    constexpr size_t LineWords = 8; // 64 bytes
    for (size_t i = 0; i < PageAlignment / sizeof(u64); i += LineWords) {
        u64 bits = 0;
        for (size_t j = 0; j < LineWords; ++j) {
            bits |= words[i + j];
        }
        if (bits != 0) {
            return false;
        }
    }
    return true;
}
} // namespace

u64 HostMemory::ZeroFilledBytes() noexcept {
    return g_zero_filled_bytes.load(std::memory_order_relaxed);
}

u64 HostMemory::MappedBytes() noexcept {
    return g_mapped_bytes.load(std::memory_order_relaxed);
}

#ifdef __PROSPERO__
// Packing costs a fault per touch of what it packs: only while the pool is short, which is as soon as a game is past
// its start. An area load takes GiBs in seconds, faster than two passes free them (T-44860's the forest: the pool went
// from 6 GiB free to none in 15 s once its textures were larger), so the packing has to be done before a load comes.
static constexpr size_t PS5_PACK_BELOW = size_t{10} << 30;

static size_t Ps5LargestFree() {
    int64_t start = 0;
    size_t largest = 0;
    sceKernelAvailableDirectMemorySize(0, sceKernelGetDirectMemorySize(), PS5_COMMIT_UNIT, &start, &largest);
    return largest;
}
#endif

bool HostMemory::MemoryShort() noexcept {
#ifdef __PROSPERO__
    return Ps5LargestFree() < PS5_PACK_BELOW;
#else
    return false;
#endif
}

std::pair<size_t, size_t> HostMemory::TrimZeroPages() const {
#ifdef _WIN32
    if (backing_base == nullptr) {
        return {0, 0};
    }
    std::vector<ULONG_PTR> entries(size_t{1} << 22);
    for (int attempt = 0;; ++attempt) {
        if (K32QueryWorkingSet(GetCurrentProcess(), entries.data(),
                               static_cast<DWORD>(entries.size() * sizeof(ULONG_PTR)))) {
            break;
        }
        if (GetLastError() != ERROR_BAD_LENGTH || attempt == 3) {
            return {0, 0};
        }
        entries.assign((std::max)(entries.size() * 2, size_t{entries[0]} + (size_t{1} << 18)), 0);
    }
    const size_t count = (std::min)(size_t{entries[0]}, entries.size() - 1);
    const auto backing_begin = reinterpret_cast<uintptr_t>(backing_base);
    const auto view_begin = reinterpret_cast<uintptr_t>(impl ? impl->virtual_base : nullptr);
    const size_t view_size = impl ? impl->virtual_size : 0;
    std::vector<uintptr_t> backing_pages;
    std::vector<uintptr_t> view_pages;
    for (size_t i = 1; i <= count; ++i) {
        const uintptr_t page = entries[i] & ~uintptr_t{PageAlignment - 1};
        if (page - backing_begin < backing_size) {
            backing_pages.push_back(page);
        } else if (view_begin != 0 && page - view_begin < view_size) {
            view_pages.push_back(page);
        }
    }
    std::sort(backing_pages.begin(), backing_pages.end());
    // Pages are only ever read through the backing, which stays mapped and writable: a view page
    // can be unmapped or protected by a guest thread meanwhile. Trimming keeps the contents, so a
    // write that lands after the check costs a soft fault and nothing else.
    std::vector<uintptr_t> trim;
    size_t zero_bytes = 0;
    for (const uintptr_t page : backing_pages) {
        if (IsZeroPage(reinterpret_cast<const u8*>(page))) {
            trim.push_back(page);
            zero_bytes += PageAlignment;
        }
    }
    // The views behind each run of resident view pages (2 MiB at most) are looked up under one
    // lock, released before the pages are read: guest map, unmap and protect calls wait for one
    // short lookup at most, and a pass over 5 GB takes the lock a few thousand times instead of
    // about a million.
    constexpr size_t MaxRunPages = 512;
    std::sort(view_pages.begin(), view_pages.end());
    std::vector<Impl::BackingRun> runs;
    for (size_t i = 0; i < view_pages.size();) {
        size_t j = i + 1;
        while (j < view_pages.size() && j - i < MaxRunPages &&
               view_pages[j] == view_pages[j - 1] + PageAlignment) {
            ++j;
        }
        runs.clear();
        impl->FindBackingRuns(view_pages[i] - view_begin,
                              view_pages[j - 1] + PageAlignment - view_pages[i], runs);
        i = j;
        for (const auto& run : runs) {
            for (size_t offset = 0; offset < run.length; offset += PageAlignment) {
                if (run.backing_offset + offset >= backing_size) {
                    break;
                }
                const uintptr_t page = view_begin + run.virtual_offset + offset;
                const uintptr_t backing_page = backing_begin + run.backing_offset + offset;
                if (IsZeroPage(reinterpret_cast<const u8*>(backing_page))) {
                    trim.push_back(page);
                    zero_bytes += PageAlignment;
                }
                // Reading it put the backing page in the working set: take it out again.
                if (!std::binary_search(backing_pages.begin(), backing_pages.end(),
                                        backing_page)) {
                    trim.push_back(backing_page);
                }
            }
        }
    }
    std::sort(trim.begin(), trim.end());
    trim.erase(std::unique(trim.begin(), trim.end()), trim.end());
    // A run can span two views, which VirtualUnlock refuses as a whole: then page by page.
    const auto unlock = [](uintptr_t begin, uintptr_t end) {
        if (VirtualUnlock(reinterpret_cast<void*>(begin), end - begin) ||
            GetLastError() == ERROR_NOT_LOCKED) {
            return;
        }
        for (uintptr_t page = begin; page < end; page += PageAlignment) {
            VirtualUnlock(reinterpret_cast<void*>(page), PageAlignment);
        }
    };
    constexpr size_t MaxUnlockPages = (size_t{1} << 20) / PageAlignment;
    for (size_t i = 0; i < trim.size();) {
        size_t j = i + 1;
        while (j < trim.size() && j - i < MaxUnlockPages &&
               trim[j] == trim[j - 1] + PageAlignment) {
            ++j;
        }
        unlock(trim[i], trim[j - 1] + PageAlignment);
        i = j;
    }
    return {(backing_pages.size() + view_pages.size()) * PageAlignment, zero_bytes};
#elif defined(__PROSPERO__)
    if (backing_base == nullptr) {
        return {0, 0};
    }
    // (experiments) EDEN_PS5_PASS_UNTIL=<seconds>: no pass after that long, to tell what the passes cost a scene.
    static const auto first_pass = std::chrono::steady_clock::now();
    static const char* const until = std::getenv("EDEN_PS5_PASS_UNTIL");
    if (until != nullptr && std::chrono::steady_clock::now() - first_pass > std::chrono::seconds{std::atoi(until)}) {
        return {0, 0};
    }
    g_ps5_pass_times = {};
    const u64 pass_begin = Ps5NowUs();
    // (with the moved ranges' pages past the DRAM, where there is a window)
    const auto result = Ps5TrimZeroUnits(reinterpret_cast<uintptr_t>(backing_base),
                                         backing_size + (virtual_base != nullptr ? Ps5ArenaBytes : 0), MemoryShort());
    const Ps5PassTimes times = g_ps5_pass_times;
    { // What the JITs' code caches hold of their reservations.
        u64 units = 0, reserved = 0;
        for (const Ps5GuestRange& range : g_ps5_guest_ranges) {
            const auto* const bits = range.committed.load(std::memory_order_acquire);
            if (range.base.load(std::memory_order_acquire) == 0 || !range.exec.load(std::memory_order_acquire) ||
                bits == nullptr) {
                continue;
            }
            const size_t size = range.size.load(std::memory_order_acquire);
            reserved += size;
            for (size_t word = 0; word < (size / PS5_COMMIT_UNIT + 63) / 64; ++word) {
                units += static_cast<u64>(std::popcount(bits[word].load(std::memory_order_relaxed)));
            }
        }
        LOG_INFO(HW_Memory, "PS5 JIT code caches: {} MiB backed of {} MiB reserved", units * PS5_COMMIT_UNIT >> 20,
                 reserved >> 20);
    }
    LOG_INFO(HW_Memory,
             "PS5 memory pass: {} ms for {} units: {} ms holding the lock (the longest hold {} us), {} ms waiting for "
             "it, {} ms packing, {} ms on the swap store, {} ms elsewhere",
             (Ps5NowUs() - pass_begin) / 1000, times.units, times.hold_us / 1000, times.hold_max_us,
             times.lock_wait_us / 1000, times.pack_us / 1000, times.swap_us / 1000,
             (Ps5NowUs() - pass_begin - (std::min)(Ps5NowUs() - pass_begin, times.hold_us + times.lock_wait_us +
                                                                              times.pack_us + times.swap_us)) / 1000);
    // Where the console's memory is: what the guest holds, what every touch-backed range holds, the largest free block.
    struct ps5_shm_stats stats{};
    ps5_shm_live(&stats);
    const size_t largest = Ps5LargestFree();
    const auto count = [](const std::atomic<u64>& counter) { return counter.load(std::memory_order_relaxed); };
    LOG_INFO(HW_Memory,
             "PS5 memory: guest {} MiB backed ({} MiB given back now), packed {} MiB in {} MiB (the store backs {} MiB; "
             "{} packs, {} unpacks, {} warms, {} refused, {} failed), swapped out {} MiB ({} MiB written, {} MiB "
             "found in the store, {} MiB read back), cold but not packable {} MiB, touch-backed ranges {} MiB, "
             "largest free direct block {} MiB",
             (result.first - result.second) >> 20, result.second >> 20, count(g_ps5_pack.units) * PS5_COMMIT_UNIT >> 20,
             count(g_ps5_pack.pages) * PS5_STORE_PAGE >> 20, count(g_ps5_pack.store_units) * PS5_COMMIT_UNIT >> 20,
             count(g_ps5_pack.packs), count(g_ps5_pack.unpacks), count(g_ps5_pack.warms), count(g_ps5_pack.refused),
             count(g_ps5_pack.failures), count(g_ps5_pack.swapped) * PS5_COMMIT_UNIT >> 20,
             count(g_ps5_pack.swap_writes) * PS5_COMMIT_UNIT >> 20, count(g_ps5_pack.swap_found) * PS5_COMMIT_UNIT >> 20,
             count(g_ps5_pack.swap_reads) * PS5_COMMIT_UNIT >> 20, count(g_ps5_pack.unpackable) * PS5_COMMIT_UNIT >> 20,
             (stats.committed_bytes + g_ps5_stock.committed.load(std::memory_order_relaxed)) >> 20, largest >> 20);
    LOG_INFO(HW_Memory, "PS5 unit stock: {} units made so far, {} taken by faults, {} faults found none",
             g_ps5_stock.made.load(std::memory_order_relaxed), g_ps5_stock.taken.load(std::memory_order_relaxed),
             g_ps5_stock.missed.load(std::memory_order_relaxed));
    LOG_INFO(HW_Memory,
             "PS5 guest memory faults since the last line: {} in {} ms ({} ms of it waiting for the lock), the "
             "longest {} us; with the lock: {} unpacked in {} ms, {} read back in {} ms, {} warmed in {} ms, {} new "
             "in {} ms; the GPU back thread's: {} in {} ms ({} unpacked {} ms, {} read back {} ms, {} warmed {} ms, {} "
             "new {} ms); ranges brought back ahead of a read: {} ({} units) of {} asked; new units: {} never backed, "
             "{} given back zero by a pass, {} cleared for the guest, {} outside the packed range",
             g_ps5_faults.exchange(0), g_ps5_fault_ns.exchange(0) / 1'000'000,
             g_ps5_fault_wait_ns.exchange(0) / 1'000'000, g_ps5_fault_longest_ns.exchange(0) / 1000,
             g_ps5_fault_kinds[0].exchange(0), g_ps5_fault_kind_ns[0].exchange(0) / 1'000'000,
             g_ps5_fault_kinds[1].exchange(0), g_ps5_fault_kind_ns[1].exchange(0) / 1'000'000,
             g_ps5_fault_kinds[2].exchange(0), g_ps5_fault_kind_ns[2].exchange(0) / 1'000'000,
             g_ps5_fault_kinds[3].exchange(0), g_ps5_fault_kind_ns[3].exchange(0) / 1'000'000,
             g_ps5_fault_thread_count.exchange(0), g_ps5_fault_thread_ns.exchange(0) / 1'000'000,
             g_ps5_fault_thread_kinds[0].exchange(0), g_ps5_fault_thread_kind_ns[0].exchange(0) / 1'000'000,
             g_ps5_fault_thread_kinds[1].exchange(0), g_ps5_fault_thread_kind_ns[1].exchange(0) / 1'000'000,
             g_ps5_fault_thread_kinds[2].exchange(0), g_ps5_fault_thread_kind_ns[2].exchange(0) / 1'000'000,
             g_ps5_fault_thread_kinds[3].exchange(0), g_ps5_fault_thread_kind_ns[3].exchange(0) / 1'000'000,
             g_ps5_warm_calls.exchange(0), g_ps5_warm_brought.exchange(0), g_ps5_warm_asked.exchange(0),
             g_ps5_fault_new_why[0].exchange(0), g_ps5_fault_new_why[1].exchange(0),
             g_ps5_fault_new_why[2].exchange(0), g_ps5_fault_new_why[3].exchange(0));
    for (Ps5GuestRange& range : g_ps5_guest_ranges) {
        if (const u64 units = range.new_units.exchange(0, std::memory_order_relaxed); units >= 2000) {
            const u64 rip = range.last_rip.load(std::memory_order_relaxed);
            LOG_INFO(HW_Memory,
                     "PS5 guest memory: {} new units in the range at {:#x} (+{} MiB{}{}); the last fault at {:#x}, "
                     "code at {:#x}, error bits {}",
                     units, range.base.load(), range.size.load() >> 20, range.exec.load() ? ", code" : "",
                     range.pack.load() != nullptr ? ", packed" : "", range.last_address.load(),
                     rip & ((u64{1} << 60) - 1), rip >> 60);
        }
    }
    return result;
#else
    return {0, 0};
#endif
}

void HostMemory::ClearBackingRegion(size_t physical_offset, size_t length, u32 fill_value) {
    if (length == 0) {
        return;
    }
    MarkUsed(physical_offset, length);
    if (fill_value != 0) {
        std::memset(backing_base + physical_offset, fill_value, length);
        MarkDirty(physical_offset, length);
        return;
    }
    // Fresh backing memory is zero and the host gives it no RAM until it's touched: clear only
    // the granules that may hold data (title 1's heap made the host commit every page of it).
    // A granule cleared in full is zero again.
#ifdef __linux__
    // Handing a whole granule back to the kernel frees its RAM; a memset would commit it.
    static const bool punch = [] {
        const char* value = std::getenv("EDEN_PUNCH_HOLE");
        return value == nullptr || value[0] != '0';
    }();
#endif
    const size_t end = physical_offset + length;
    for (size_t offset = physical_offset; offset < end;) {
        const size_t index = offset >> GranuleShift;
        const size_t granule_begin = index << GranuleShift;
        const size_t granule_end = granule_begin + (size_t{1} << GranuleShift);
        const size_t clear_end = (std::min)(granule_end, end);
        if ((granules[index].load(std::memory_order_acquire) & GranuleDirty) != 0) {
            const bool whole = offset == granule_begin && clear_end == granule_end;
            bool cleared = false;
#ifdef __linux__
            cleared = whole && punch && impl && impl->PunchHole(granule_begin, granule_end - granule_begin);
#elif defined(__PROSPERO__)
            // (a granule is one 64 KiB unit of the touch-backed range: given back, it reads zero when next touched)
            // (EDEN_PS5_CLEAR_GIVE_BACK=1, an experiment's control: every unit is given back, as before)
            static const bool give_back = [] {
                const char* const value = std::getenv("EDEN_PS5_CLEAR_GIVE_BACK");
                return value != nullptr && value[0] == '1';
            }();
            const auto unit = reinterpret_cast<uintptr_t>(backing_base + granule_begin);
            cleared = whole && (give_back || !Ps5UnitWarm(unit)) && Ps5DecommitUnit(unit);
#endif
            if (!cleared) {
                std::memset(backing_base + offset, 0, clear_end - offset);
                g_zero_filled_bytes.fetch_add(clear_end - offset, std::memory_order_relaxed);
            }
            if (whole) {
                granules[index].fetch_and(static_cast<u8>(~GranuleDirty), std::memory_order_release);
            }
        }
        offset = clear_end;
    }
}

void HostMemory::MarkUsed(size_t physical_offset, size_t length) {
    if (length == 0) {
        return;
    }
    const size_t last = (physical_offset + length - 1) >> GranuleShift;
    for (size_t index = physical_offset >> GranuleShift; index <= last; ++index) {
        if ((granules[index].load(std::memory_order_relaxed) & GranuleUsed) == 0) {
            granules[index].fetch_or(GranuleUsed, std::memory_order_release);
        }
    }
}

void HostMemory::MarkDirty(size_t physical_offset, size_t length) {
    if (length == 0) {
        return;
    }
    const size_t last = (physical_offset + length - 1) >> GranuleShift;
    for (size_t index = physical_offset >> GranuleShift; index <= last; ++index) {
        granules[index].fetch_or(GranuleDirty, std::memory_order_release);
    }
}

void HostMemory::ForgetContents() {
    for (size_t index = 0; index < num_granules; ++index) {
        if ((granules[index].load(std::memory_order_relaxed) & GranuleUsed) != 0) {
            granules[index].fetch_or(GranuleDirty, std::memory_order_release);
        }
    }
}

#ifdef HAS_NCE
bool HostMemory::EnableDirectMappedAddress() {
    constexpr size_t AddressSpaceStart = 1ULL << 36;
    constexpr size_t AddressSpaceEnd = 1ULL << 39;
    const auto base = reinterpret_cast<size_t>(virtual_base);
    if (!impl || base < AddressSpaceStart || base >= AddressSpaceEnd ||
        virtual_size > AddressSpaceEnd - base) {
        return false;
    }
    if (!direct_mapped) {
        direct_mapped = impl->PrepareDirectMapping(virtual_base_offset, virtual_size);
    }
    return direct_mapped;
}

bool HostMemory::NormalizeVirtualOffset(size_t& address, size_t length) const noexcept {
    if (!direct_mapped) {
        return true;
    }
    const auto base = reinterpret_cast<size_t>(virtual_base);
    if (address < base || length > virtual_size || address - base > virtual_size - length) {
        return false;
    }
    address -= base;
    return true;
}
#endif

void HostMemory::ResetVirtualMappings() {
    size_t address = 0;
#ifdef HAS_NCE
    if (direct_mapped) {
        address = reinterpret_cast<size_t>(virtual_base);
    }
#endif
    Unmap(address, virtual_size, false);
#ifdef HAS_NCE
    direct_mapped = false;
#endif
}

} // namespace Common
