// PS5 Lichii - (diagnostics) where the guest cores' and GPU threads' host time goes: a sampling profile.
//
// debug-env.txt: EDEN_PS5_CPU_SAMPLE=<start s>,<seconds>. In that window a sampler thread signals each registered
// thread (Common::DkbCpuTrace's roles) every millisecond; the handler records where it was (its instruction pointer
// and up to four callers by frame pointer) and the samples go to /data/lichii-new/cpu-samples.bin:
//   header  u64 magic "PS5SAMP1", u64 address of CpuSampleStart (to place the ELF)
//   sample  u64 role, u64 rip, u64 callers[4]
// Symbolise with ps5/tools/cpu-samples.py. Code outside the ELF is the JIT's, or a system library's.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include <pthread.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

#include "common/dkb_cpu_trace.h"
#include "common/logging.h"

void CpuSampleStart();

namespace {
constexpr size_t Roles = Common::DkbCpuTrace::RoleCount, Ring = 256, Callers = 4;
struct Sample {
    uint64_t role, rip, callers[Callers];
};
// One writer (the role's thread, in the handler) and one reader (the sampler) a ring.
Sample g_ring[Roles][Ring];
std::atomic<uint32_t> g_written[Roles];
pthread_t g_threads[Roles];
std::atomic<uint32_t> g_live{0}; // a bit a role whose g_threads entry is valid

void OnSample(int, siginfo_t*, void* context) {
    const pthread_t self = pthread_self();
    const uint32_t live = g_live.load(std::memory_order_acquire);
    for (size_t role = 0; role < Roles; ++role) {
        if ((live >> role & 1) == 0 || !pthread_equal(g_threads[role], self)) {
            continue;
        }
        const auto* const uc = static_cast<const ucontext_t*>(context);
        const uint32_t at = g_written[role].load(std::memory_order_relaxed);
        Sample& sample = g_ring[role][at % Ring];
        sample.role = role;
        sample.rip = static_cast<uint64_t>(uc->uc_mcontext.mc_rip);
        // The callers, while the frame pointer stays in the stack just above where the thread was (JIT code keeps
        // other things in rbp).
        const auto rsp = static_cast<uintptr_t>(uc->uc_mcontext.mc_rsp);
        auto frame = static_cast<uintptr_t>(uc->uc_mcontext.mc_rbp);
        for (size_t depth = 0; depth < Callers; ++depth) {
            sample.callers[depth] = 0;
            if (frame < rsp || frame >= rsp + (uintptr_t{256} << 10) || (frame & 7) != 0) {
                frame = 0;
                continue;
            }
            const auto* const words = reinterpret_cast<const uintptr_t*>(frame);
            sample.callers[depth] = words[1];
            frame = words[0] > frame ? words[0] : 0;
        }
        g_written[role].store(at + 1, std::memory_order_release);
        return;
    }
}

void Run(int start, int seconds) {
    std::this_thread::sleep_for(std::chrono::seconds{start});
    FILE* const file = std::fopen("/data/lichii-new/cpu-samples.bin", "wb");
    if (file == nullptr) {
        return;
    }
    const uint64_t header[2] = {0x31504d4153355350ull, reinterpret_cast<uint64_t>(&CpuSampleStart)};
    std::fwrite(header, sizeof(header), 1, file);
    struct sigaction action{};
    action.sa_sigaction = OnSample;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGUSR2, &action, nullptr);
    uint32_t read[Roles] = {};
    uint64_t total = 0, lost = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds{seconds};
    while (std::chrono::steady_clock::now() < end) {
        uint32_t live = 0;
        for (size_t role = 0; role < Roles; ++role) {
            pthread_t thread;
            if (Common::DkbCpuTrace::ThreadOf(role, thread)) {
                g_threads[role] = thread;
                live |= 1u << role;
            }
        }
        g_live.store(live, std::memory_order_release);
        for (size_t role = 0; role < Roles; ++role) {
            if (live >> role & 1) {
                pthread_kill(g_threads[role], SIGUSR2);
            }
            const uint32_t written = g_written[role].load(std::memory_order_acquire);
            if (written - read[role] > Ring) {
                lost += written - read[role] - Ring;
                read[role] = written - Ring;
            }
            for (; read[role] != written; ++read[role], ++total) {
                std::fwrite(&g_ring[role][read[role] % Ring], sizeof(Sample), 1, file);
            }
        }
        usleep(1000);
    }
    g_live.store(0, std::memory_order_release);
    std::fclose(file);
    LOG_INFO(Frontend, "PS5 CPU samples: {} written to cpu-samples.bin, {} lost", total, lost);
}
} // namespace

void CpuSampleStart() {
    const char* const window = std::getenv("EDEN_PS5_CPU_SAMPLE");
    int start = 0, seconds = 0;
    if (window == nullptr || std::sscanf(window, "%d,%d", &start, &seconds) != 2 || seconds <= 0) {
        return;
    }
    std::thread{Run, start, seconds}.detach();
}
