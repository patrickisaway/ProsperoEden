// PS5 Lichii - (diagnostics) the title heap by caller: what holds its memory.
//
// With /data/lichii-new/heap-profile.txt present at start, one allocation in every 256 KiB allocated is kept with the
// stack that made it (frame pointers) until it is freed; HeapProfileLog writes the stacks holding the most. Addresses
// are logged relative to HeapProfileLog's own, to symbolise against the linked ELF:
//   llvm-symbolizer -e build/ps5/bin/link/llvm-pie.elf <address of HeapProfileLog in the ELF + the offset>
// Nothing here allocates while the lock is held: the heap calls in from every malloc and free.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include "common/logging.h"
#include "ps5platform/heap.h"

struct SceKernelVirtualQueryInfo {
    void* start;
    void* end;
    int64_t offset;
    int32_t protection;
    int32_t memory_type;
    uint8_t flexible : 1, direct : 1, stack : 1, pooled : 1, committed : 1;
    char name[32];
};
extern "C" int32_t sceKernelVirtualQuery(const void* address, int flags, SceKernelVirtualQueryInfo* info, size_t size);

void HeapProfileLog();

namespace {
constexpr size_t Sample = size_t{256} << 10;
constexpr size_t Frames = 14;
constexpr size_t StackSlots = size_t{1} << 14, LiveSlots = size_t{1} << 19;

struct Stack {
    uintptr_t frames[Frames];
    uint64_t hash;
    uint64_t live_bytes, live_blocks;
};
struct Live {
    std::atomic<uintptr_t> pointer;
    uint32_t stack;
    uint32_t samples; // of Sample bytes each
};
Stack g_stacks[StackSlots];
Live g_live[LiveSlots];
std::mutex g_lock;
std::atomic<uint64_t> g_allocated{0};
uint64_t g_dropped = 0;

size_t LiveSlot(uintptr_t pointer) {
    return static_cast<size_t>((pointer >> 4) * 0x9E3779B97F4A7C15ull >> 45) & (LiveSlots - 1);
}

// Under the lock: the entry leaves, the ones after it close up (linear probing with no tombstones).
void RemoveLive(size_t slot) {
    Stack& stack = g_stacks[g_live[slot].stack];
    stack.live_bytes -= uint64_t{g_live[slot].samples} * Sample;
    --stack.live_blocks;
    size_t hole = slot;
    for (size_t next = (slot + 1) & (LiveSlots - 1);; next = (next + 1) & (LiveSlots - 1)) {
        const uintptr_t pointer = g_live[next].pointer.load(std::memory_order_relaxed);
        if (pointer == 0) {
            break;
        }
        const size_t home = LiveSlot(pointer);
        if (((next - home) & (LiveSlots - 1)) >= ((next - hole) & (LiveSlots - 1))) {
            g_live[hole].stack = g_live[next].stack;
            g_live[hole].samples = g_live[next].samples;
            g_live[hole].pointer.store(pointer, std::memory_order_relaxed);
            hole = next;
        }
    }
    g_live[hole].pointer.store(0, std::memory_order_relaxed);
}

void Freed(void* block) {
    const auto pointer = reinterpret_cast<uintptr_t>(block);
    // Without the lock first: nearly every block was never sampled.
    for (size_t slot = LiveSlot(pointer);; slot = (slot + 1) & (LiveSlots - 1)) {
        const uintptr_t held = g_live[slot].pointer.load(std::memory_order_relaxed);
        if (held == 0) {
            return;
        }
        if (held == pointer) {
            break;
        }
    }
    std::scoped_lock lock{g_lock};
    for (size_t slot = LiveSlot(pointer);; slot = (slot + 1) & (LiveSlots - 1)) {
        const uintptr_t held = g_live[slot].pointer.load(std::memory_order_relaxed);
        if (held == 0) {
            return;
        }
        if (held == pointer) {
            RemoveLive(slot);
            return;
        }
    }
}

__attribute__((noinline)) void Allocated(void* block, size_t bytes) {
    const uint64_t before = g_allocated.fetch_add(bytes, std::memory_order_relaxed);
    const uint64_t samples = (before + bytes) / Sample - before / Sample;
    if (samples == 0) {
        return;
    }
    // The callers, by frame pointer, inside the mapping this stack is in (a guest thread runs on a fiber's).
    uintptr_t frames[Frames] = {};
    auto* frame = static_cast<uintptr_t*>(__builtin_frame_address(0));
    SceKernelVirtualQueryInfo info{};
    if (sceKernelVirtualQuery(frame, 0, &info, sizeof(info)) == 0) {
        const auto low = reinterpret_cast<uintptr_t>(info.start), high = reinterpret_cast<uintptr_t>(info.end);
        for (size_t depth = 0; depth < Frames + 1; ++depth) {
            const auto at = reinterpret_cast<uintptr_t>(frame);
            if (at < low || at + 16 > high || (at & 7) != 0) {
                break;
            }
            if (depth > 0) { // (the first is the heap's wrap)
                frames[depth - 1] = frame[1];
            }
            auto* const next = reinterpret_cast<uintptr_t*>(frame[0]);
            if (next <= frame) {
                break;
            }
            frame = next;
        }
    }
    uint64_t hash = 0xcbf29ce484222325ull;
    for (const uintptr_t address : frames) {
        hash = (hash ^ address) * 0x100000001b3ull;
    }
    hash |= 1;
    const auto pointer = reinterpret_cast<uintptr_t>(block);
    std::scoped_lock lock{g_lock};
    size_t stack = static_cast<size_t>(hash >> 20) & (StackSlots - 1);
    for (size_t probes = 0; g_stacks[stack].hash != hash; ++probes) {
        if (g_stacks[stack].hash == 0) {
            g_stacks[stack].hash = hash;
            std::memcpy(g_stacks[stack].frames, frames, sizeof(frames));
            break;
        }
        if (probes == 256) {
            ++g_dropped;
            return;
        }
        stack = (stack + 1) & (StackSlots - 1);
    }
    size_t slot = LiveSlot(pointer);
    for (size_t probes = 0;; ++probes) {
        const uintptr_t held = g_live[slot].pointer.load(std::memory_order_relaxed);
        if (held == pointer) { // (its free was missed)
            RemoveLive(slot);
            slot = LiveSlot(pointer);
            probes = 0;
            continue;
        }
        if (held == 0) {
            break;
        }
        if (probes == 4096) {
            ++g_dropped;
            return;
        }
        slot = (slot + 1) & (LiveSlots - 1);
    }
    g_live[slot].stack = static_cast<uint32_t>(stack);
    g_live[slot].samples = static_cast<uint32_t>(std::min<uint64_t>(samples, UINT32_MAX));
    g_live[slot].pointer.store(pointer, std::memory_order_relaxed);
    g_stacks[stack].live_bytes += samples * Sample;
    ++g_stacks[stack].live_blocks;
}
} // namespace

void HeapProfileStart() {
    ps5_heap_trace(Allocated, Freed);
}

void HeapProfileLog() {
    constexpr size_t Top = 40;
    static Stack top[Top];
    size_t count = 0;
    uint64_t total = 0, dropped = 0;
    {
        std::scoped_lock lock{g_lock};
        dropped = g_dropped;
        for (const Stack& stack : g_stacks) {
            if (stack.live_bytes == 0) {
                continue;
            }
            total += stack.live_bytes;
            size_t at = Top - 1;
            if (count < Top) {
                at = count++;
            } else if (top[at].live_bytes >= stack.live_bytes) {
                continue;
            }
            top[at] = stack;
            for (; at > 0 && top[at - 1].live_bytes < top[at].live_bytes; --at) {
                std::swap(top[at - 1], top[at]);
            }
        }
    }
    struct ps5_heap_stats stats{};
    ps5_heap_stats(&stats);
    LOG_INFO(Frontend,
             "PS5 heap: {} MiB mapped (peak {}), {} MiB in blocks, {} arenas, {} libc fallbacks; profile: {} MiB live "
             "by sample, {} samples dropped, addresses relative to HeapProfileLog",
             stats.mapped_bytes >> 20, stats.peak_bytes >> 20, stats.in_use_bytes >> 20, stats.arenas,
             stats.libc_fallbacks, total >> 20, dropped);
    const auto anchor = reinterpret_cast<intptr_t>(&HeapProfileLog);
    for (size_t i = 0; i < count; ++i) {
        std::string line;
        for (const uintptr_t address : top[i].frames) {
            if (address != 0) {
                line += fmt::format(" {:+x}", static_cast<intptr_t>(address) - anchor);
            }
        }
        LOG_INFO(Frontend, "PS5 heap profile: {} MiB in {} blocks:{}", top[i].live_bytes >> 20, top[i].live_blocks,
                 line);
    }
}
