// PS5 Lichii - (diagnostics) what a fastmem window needs from the console (docs/ps5/critical-path.md): a
// reservation as large as the guest's address space, and a backed 64 KiB unit mapped a second time at another
// address. /data/lichii-new/fastmem-probe.txt runs it at launch and the title exits.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <signal.h>
#include <ucontext.h>

#include <ps5platform/kernel.h>
#include <ps5platform/shm.h>

#include "platform.h"

extern "C" int32_t sceKernelVirtualQuery(const void* address, int flags, void* info, size_t info_size);
void Ps5FastMemSelfCheck(); // (fast_mem.cpp)

namespace {
constexpr size_t kUnit = 0x10000, kPage = 0x4000;

// The direct memory behind an address: the query's third word (start, end, offset), checked against the range it reports.
bool DirectOffset(const void* address, int64_t& offset) {
    uint64_t info[16]{};
    const int32_t result = sceKernelVirtualQuery(address, 0, info, 0x48);
    say("probe: query %p -> %#x: %#llx %#llx %#llx %#llx %#llx", address, static_cast<unsigned>(result),
        static_cast<unsigned long long>(info[0]), static_cast<unsigned long long>(info[1]),
        static_cast<unsigned long long>(info[2]), static_cast<unsigned long long>(info[3]),
        static_cast<unsigned long long>(info[4]));
    const auto at = reinterpret_cast<uint64_t>(address);
    if (result != 0 || at < info[0] || at >= info[1]) {
        return false;
    }
    offset = static_cast<int64_t>(info[2] + (at - info[0]));
    return true;
}
int g_signal = 0, g_fix = 0;
unsigned long g_err = 0;
unsigned char* g_address = nullptr;
unsigned char* g_fix_at = nullptr;
ps5_shm g_fix_object{};

void ProbeFault(int signal, siginfo_t* info, void* context) {
    g_signal = signal;
    g_address = static_cast<unsigned char*>(info->si_addr);
    g_err = static_cast<unsigned long>(static_cast<const ucontext_t*>(context)->uc_mcontext.mc_err);
    if (g_fix == 1) {
        void* view = nullptr;
        ps5_shm_map(&g_fix_object, 0, kUnit, g_fix_at, PS5_SHM_READ | PS5_SHM_WRITE, PS5_SHM_FIXED, &view);
    } else if (g_fix == 2) {
        sceKernelMprotect(g_fix_at, kUnit, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE);
    }
    g_fix = 0;
}
} // namespace

void FastmemProbe() {
    // 1. The window: 2^39 bytes, then smaller.
    void* window = nullptr;
    size_t window_bytes = 0;
    for (const size_t bits : {39, 38, 37, 36}) {
        const int result = ps5_vrange_reserve(size_t{1} << bits, reinterpret_cast<void*>(0x100'0000'0000), 0x200000,
                                              &window);
        say("probe: reserve 2^%zu -> %#x at %p", bits, static_cast<unsigned>(result), window);
        if (result == 0) {
            window_bytes = size_t{1} << bits;
            break;
        }
    }
    // 2. A backed unit, and a second view of it.
    void* range = nullptr;
    if (ps5_vrange_reserve(4 * kUnit, nullptr, kUnit, &range) != 0 ||
        ps5_vrange_commit(range, 2 * kUnit, PS5_SHM_READ | PS5_SHM_WRITE) != 0) {
        say("probe: no backed unit");
        return;
    }
    auto* const unit = static_cast<unsigned char*>(range);
    std::memset(unit, 0x5a, 2 * kUnit);
    int64_t direct = 0;
    if (!DirectOffset(unit, direct) || window == nullptr) {
        say("probe: no direct offset or no window");
        return;
    }
    int64_t second = 0;
    DirectOffset(unit + kUnit, second);
    auto* const far = static_cast<unsigned char*>(window) + window_bytes - 64 * kUnit;
    const ps5_shm object{direct, kUnit};
    void* view = nullptr;
    int result = ps5_shm_map(&object, 0, kUnit, far, PS5_SHM_READ | PS5_SHM_WRITE, PS5_SHM_FIXED, &view);
    say("probe: second view of the unit at %p -> %#x", static_cast<void*>(far), static_cast<unsigned>(result));
    if (result != 0) {
        return;
    }
    const bool reads = far[0] == 0x5a && far[kUnit - 1] == 0x5a;
    far[100] = 0x11;
    unit[200] = 0x22;
    say("probe: the view reads the unit: %d; a write through the view shows: %d; a write to the unit shows: %d",
        reads, unit[100] == 0x11, far[200] == 0x22);
    // One 16 KiB page of the unit at a page of the window that is not a multiple of 64 KiB.
    void* page_view = nullptr;
    result = ps5_shm_map(&object, kPage, kPage, far + 4 * kUnit + 3 * kPage, PS5_SHM_READ, PS5_SHM_FIXED, &page_view);
    unit[kPage + 7] = 0x33;
    say("probe: one 16 KiB page of it at an odd page -> %#x, reads %d", static_cast<unsigned>(result),
        result == 0 && far[4 * kUnit + 3 * kPage + 7] == 0x33);
    // The view's protection alone: no access, then back.
    const int none = sceKernelMprotect(far, kUnit, 0);
    const int back = sceKernelMprotect(far, kUnit, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE);
    say("probe: the view's protection changes alone: %#x %#x, the unit still reads %d", static_cast<unsigned>(none),
        static_cast<unsigned>(back), unit[100] == 0x11);
    // What a view costs to make and remove.
    const auto begin = std::chrono::steady_clock::now();
    int failures = 0;
    for (int i = 0; i < 2000; ++i) {
        void* at = nullptr;
        failures += ps5_shm_map(&object, 0, kUnit, far + 8 * kUnit, PS5_SHM_READ | PS5_SHM_WRITE, PS5_SHM_FIXED, &at) != 0;
        failures += ps5_shm_unmap(far + 8 * kUnit, kUnit, PS5_SHM_KEEP_RESERVED) != 0;
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
    say("probe: 2000 views made and removed: %.1f us each, %d failures", us / 2000, failures);
    // Which signal each kind of fault raises, and whether it says read or write.
    {
        g_fix_object = object;
        struct sigaction action{}, old_segv{}, old_bus{};
        action.sa_sigaction = ProbeFault;
        action.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigaction(SIGSEGV, &action, &old_segv);
        sigaction(SIGBUS, &action, &old_bus);
        auto* const spot = far + 16 * kUnit;
        g_fix = 1; // a reserved page: the handler maps a view
        g_fix_at = spot;
        volatile unsigned char sink = spot[5];
        say("probe: read of a reserved page: signal %d, err %#lx, address ok %d", g_signal, g_err, g_address == spot + 5);
        sceKernelMprotect(spot, kUnit, 0);
        g_fix = 2; // a view with no access: the handler gives it back
        sink = spot[6];
        say("probe: read of a no-access view: signal %d, err %#lx", g_signal, g_err);
        sceKernelMprotect(spot, kUnit, 0);
        g_fix = 2;
        spot[7] = 1;
        say("probe: write to a no-access view: signal %d, err %#lx", g_signal, g_err);
        sceKernelMprotect(spot, kUnit, PS5_KERNEL_PROT_CPU_READ);
        g_fix = 2;
        spot[8] = 1;
        say("probe: write to a read-only view: signal %d, err %#lx", g_signal, g_err);
        (void)sink;
        ps5_shm_unmap(spot, kUnit, PS5_SHM_KEEP_RESERVED);
        sigaction(SIGSEGV, &old_segv, nullptr);
        sigaction(SIGBUS, &old_bus, nullptr);
    }
    // Removed, the view's place is reserved again and the unit is as it was.
    result = ps5_shm_unmap(far, kUnit, PS5_SHM_KEEP_RESERVED);
    say("probe: view removed -> %#x, the unit still reads %d", static_cast<unsigned>(result),
        unit[100] == 0x11 && unit[200] == 0x22);
    say("probe: done (window %zu GiB)", window_bytes >> 30);
    Ps5FastMemSelfCheck();
}
