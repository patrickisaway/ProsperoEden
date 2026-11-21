// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstring>
#include <type_traits>
#include <vector>

#ifdef __PROSPERO__
#include "common/host_memory.h"
#elif defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace Common {

/// A large array that starts as zeros without making its memory resident: the pages are taken from the
/// system's zero pages (backed on first touch on the PS5), so only the parts written cost memory. For
/// sparse tables such as the GPU address space's page entry words, 64 MiB a space when zero-filled in a
/// vector (Fritchii 5e538dd7de). Falls back to a vector when the system cannot reserve the range.
template <typename T>
class ZeroPageArray {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    ZeroPageArray() = default;
    ZeroPageArray(const ZeroPageArray&) = delete;
    ZeroPageArray& operator=(const ZeroPageArray&) = delete;
    ~ZeroPageArray() {
        Release();
    }

    /// `count` zero elements; the earlier contents are dropped.
    void Allocate(std::size_t count) {
        Release();
        bytes = count * sizeof(T);
        if (bytes == 0) {
            return;
        }
#ifdef __PROSPERO__
        bytes = (bytes + 0xffff) & ~std::size_t{0xffff};
        data = static_cast<T*>(Common::Ps5ReserveBackedOnTouch(bytes));
#elif defined(_WIN32)
        data = static_cast<T*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
        void* const pages = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        data = pages == MAP_FAILED ? nullptr : static_cast<T*>(pages);
#endif
        if (data == nullptr) {
            fallback.assign(count, T{});
            data = fallback.data();
            bytes = 0;
        }
    }

    [[nodiscard]] T& operator[](std::size_t index) noexcept {
        return data[index];
    }
    [[nodiscard]] const T& operator[](std::size_t index) const noexcept {
        return data[index];
    }

private:
    void Release() {
        if (data != nullptr && bytes != 0) {
#ifdef __PROSPERO__
            Common::Ps5ReleaseBackedOnTouch(data, bytes);
#elif defined(_WIN32)
            VirtualFree(data, 0, MEM_RELEASE);
#else
            munmap(data, bytes);
#endif
        }
        fallback.clear();
        fallback.shrink_to_fit();
        data = nullptr;
        bytes = 0;
    }

    T* data = nullptr;
    std::size_t bytes = 0; ///< Of the reserved range; 0 when `fallback` holds the elements
    std::vector<T> fallback;
};

} // namespace Common
