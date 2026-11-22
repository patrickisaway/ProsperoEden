// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <optional>
#include <utility>
#include "common/common_funcs.h"
#include "common/common_types.h"

namespace Common {

#ifdef __PROSPERO__
// A range reserved where the console maps memory, backed 64 KiB at a time as it is first touched (read or written;
// a fresh unit reads zero), for guest memory and the large sparse tables. nullptr when nothing can be reserved.
void* Ps5ReserveBackedOnTouch(size_t size);
void Ps5ReleaseBackedOnTouch(void* base, size_t size);
/// A JIT's code cache within 2 GiB above `anchor`, backed (read, write, execute) as code is written; nullptr when no
/// place is free. Given back with Ps5ReleaseBackedOnTouch. (Also ps5_code_reserve_on_touch, for dynarmic.)
void* Ps5ReserveCodeOnTouch(size_t size, uintptr_t anchor);
/// The fastmem window's size as address bits: guest addresses past it go through the page table.
inline constexpr unsigned Ps5WindowBits = 38;
bool Ps5DecommitUnit(uintptr_t unit);
/// (the chain trace) The time this thread spent in guest memory faults since the last call, in ns.
u64 Ps5TakeFaultNs();
/// Bytes of the packed range backed by its own units (Ps5Back), which the platform library's count leaves out.
u64 Ps5OwnUnitBytes();
/// Memory about to be read whole: the packed and swapped-out units among these addresses (one in each unit is
/// enough) are brought back by several threads at once.
void Ps5WarmUnits(const uintptr_t* addresses, size_t count);
/// (diagnostics) The calling thread is the GPU thread that makes textures: its guest memory faults are logged apart.
void Ps5MarkFaultThread();
/// The session ends: the learned prefetch's record of what the faults brought back is saved for the next one.
void Ps5PrefetchSessionEnd();
/// (diagnostics) Time spent in guest memory faults so far, in ns: by every thread, and by the marked one.
std::pair<u64, u64> Ps5FaultTimes();
/// (diagnostics) Appends what the guest memory layer did since the last call, for the stutter trace's frame line:
/// faults by kind (count x ms), their lock waits, the marked thread's, the longest; the packing pass's lock holds,
/// waits, packing and swap time; units packed, unpacked, warmed, swapped out and in, and brought back by the warm
/// helpers. `out` nullptr: only starts the next frame.
void Ps5MemoryFrameText(std::string* out);
/// (diagnostics) What the calling thread reads guest memory for, so that the marked thread's faults can be told
/// apart by site in the frame text. Ps5FaultSiteScope sets it for a scope.
/// The content hash of a 64 KiB unit's bytes (as the swap store keys them).
u64 Ps5UnitHash(const void* unit);
/// For each unit (64 KiB aligned addresses), its content hash while it is in the swap store (no read: the store
/// keeps it), else 0. Whatever touches a unit takes it out of the store first, so the hash is its bytes as they are.
void Ps5SwappedUnitHashes(const uintptr_t* units, size_t count, u64* hashes);
enum class Ps5FaultSite : u8 { Other, TextureScan, TextureUpload, BufferUpload, Count };
Ps5FaultSite Ps5SetFaultSite(Ps5FaultSite site);
class Ps5FaultSiteScope {
public:
    explicit Ps5FaultSiteScope(Ps5FaultSite site) : previous{Ps5SetFaultSite(site)} {}
    ~Ps5FaultSiteScope() {
        Ps5SetFaultSite(previous);
    }
    Ps5FaultSiteScope(const Ps5FaultSiteScope&) = delete;
    Ps5FaultSiteScope& operator=(const Ps5FaultSiteScope&) = delete;

private:
    Ps5FaultSite previous;
};
// The zero trim, and packing of units untouched for a pass when pack_cold (the pool is short).
std::pair<size_t, size_t> Ps5TrimZeroUnits(uintptr_t base, size_t size, bool pack_cold);
#endif

enum class MemoryPermission : u32 {
    Read = 1 << 0,
    Write = 1 << 1,
    ReadWrite = Read | Write,
    Execute = 1 << 2,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryPermission)

/**
 * A low level linear memory buffer, which supports multiple mappings
 * Its purpose is to rebuild a given sparse memory layout, including mirrors.
 */
class HostMemory {
public:
    explicit HostMemory(size_t backing_size_, size_t virtual_size_);
    ~HostMemory();

    /**
     * Copy constructors. They shall return a copy of the buffer without the mappings.
     * TODO: Implement them with COW if needed.
     */
    HostMemory(const HostMemory& other) = delete;
    HostMemory& operator=(const HostMemory& other) = delete;

    /**
     * Move constructors. They will move the buffer and the mappings to the new object.
     */
    HostMemory(HostMemory&& other) noexcept;
    HostMemory& operator=(HostMemory&& other) noexcept;

#ifdef __PROSPERO__
    /// (the fastmem window) A guest 4 KiB page whose memory does not line up with the console's 16 KiB pages at
    /// its address can be moved: every guest page of one 16 KiB of guest addresses gets its place in one console
    /// page past the DRAM, whichever mapping it belongs to. The backing offset to map the page at, or 0 for none.
    /// A page all of whose parts were unmapped reads zero when it is next taken.
    static constexpr size_t Ps5ArenaBytes = size_t{4} << 30;
    size_t Ps5ArenaMapPart(u64 guest_address);
    void Ps5ArenaUnmapPart(u64 guest_address);
    /// (the fastmem window) The guest pages of [virtual_offset, +length) are shown no more, until they are
    /// unmapped: for pages whose access the page table's marks decide (the GPU's caching, read traps).
    void Ps5WindowExcludeRange(size_t virtual_offset, size_t length);
    /// The 64 KiB units wholly inside [offset, offset + length) are given back: they read zero until written.
    void Ps5GiveBack(size_t offset, size_t length);
    /// Copies between backing offsets, leaving out 64 KiB units of the source that hold nothing.
    void Ps5ArenaCopy(size_t to_offset, size_t from_offset, size_t length);
#endif

    void Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms,
             bool separate_heap);

    void Unmap(size_t virtual_offset, size_t length, bool separate_heap);

    void Protect(size_t virtual_offset, size_t length, MemoryPermission perms);

#ifdef HAS_NCE
    [[nodiscard]] bool EnableDirectMappedAddress();
    [[nodiscard]] bool IsDirectMapped() const noexcept {
        return direct_mapped;
    }
#endif
    void ResetVirtualMappings();

    /// Clears guest memory being handed out. Memory still zero since it was created (or since its
    /// last full clear) is skipped: clearing it only made the host give every page real memory.
    void ClearBackingRegion(size_t physical_offset, size_t length, u32 fill_value);

    /// Memory written once and read again rarely: its pages leave the working set (backing and,
    /// when given, its view at virtual_offset), so the OS compresses or pages them out first when
    /// it needs RAM. The contents stay; using the pages brings them back.
    void HintCold(size_t physical_offset, size_t length,
                  std::optional<size_t> virtual_offset) const;
    /// Windows: resident pages of guest memory (backing and its views) that hold only zeros leave
    /// the working set, like HintCold. Returns {resident bytes looked at, bytes trimmed}.
    std::pair<size_t, size_t> TrimZeroPages() const;

    /// Bytes ClearBackingRegion has filled with zeros (memset) since start.
    static u64 ZeroFilledBytes() noexcept;

    /// Bytes Map, Unmap and Protect have covered since start.
    static u64 MappedBytes() noexcept;

    /// PS5: the console's pool is short enough that TrimZeroPages packs cold guest memory. False elsewhere.
    static bool MemoryShort() noexcept;

    /// Pages the kernel hands out (cleared or not).
    void MarkUsed(size_t physical_offset, size_t length);

    /// Pages given back to the kernel: their contents are no longer known to be zero.
    void MarkDirty(size_t physical_offset, size_t length);

    /// A new kernel on this memory: everything a previous one used may hold data.
    void ForgetContents();

    [[nodiscard]] u8* BackingBasePointer() noexcept {
        return backing_base;
    }
    [[nodiscard]] const u8* BackingBasePointer() const noexcept {
        return backing_base;
    }

    [[nodiscard]] size_t BackingSize() const noexcept {
        return backing_size;
    }

    [[nodiscard]] u8* VirtualBasePointer() noexcept {
        return virtual_base;
    }
    [[nodiscard]] const u8* VirtualBasePointer() const noexcept {
        return virtual_base;
    }

    [[nodiscard]] size_t VirtualSize() const noexcept {
        return virtual_size;
    }

    bool IsInVirtualRange(void* address) const noexcept {
        return address >= virtual_base && address < virtual_base + virtual_size;
    }

private:
    void Swap(HostMemory& other) noexcept;

#ifdef HAS_NCE
    [[nodiscard]] bool NormalizeVirtualOffset(size_t& address, size_t length) const noexcept;
    bool direct_mapped{};
#endif

    friend class HostMemoryTestAccess;
    struct AllocationTestControl {
        size_t backing_size;
        size_t virtual_size;
        bool fail_fastmem;
        bool fail_fallback;
        size_t fastmem_attempts{};
        size_t fallback_attempts{};
    };
    static thread_local AllocationTestControl* allocation_test_control;

    size_t backing_size{};
    size_t virtual_size{};

#if !(defined(__OPENORBIS__) || defined(__managarm__) || defined(__PROSPERO__))
    // Low level handler for the platform dependent memory routines
    class Impl;
    std::unique_ptr<Impl> impl;
#endif
    u8* backing_base{};
    u8* virtual_base{};
    size_t virtual_base_offset{};

    static constexpr size_t GranuleShift = 16; ///< 64 KiB of backing per state byte
    static constexpr u8 GranuleUsed = 1 << 0;   ///< Handed out at least once
    static constexpr u8 GranuleDirty = 1 << 1;  ///< May hold non-zero data
    std::unique_ptr<std::atomic<u8>[]> granules;
    size_t num_granules{};
    // Windows requires it for kernels whom lack proper support for some functions!
    bool fallback_buffer{false};
};

} // namespace Common
