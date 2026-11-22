// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <fmt/format.h>
#include "common/cpu_features.h"
#include "common/host_memory.h"
#include "common/logging.h"
#include "core/hardware_properties.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/nx2_thread_stats.h"

namespace Kernel::Nx2ThreadStats {

namespace {

constexpr u64 ReportSeconds = 10;
constexpr size_t ReportThreads = 8;

// A thread's totals: guest counter ticks, except the counts and HeldNs.
enum ThreadField : size_t {
    OnCore,
    Jit,
    Poll,
    TightPoll,
    HintSpin,
    Memory,
    MemoryCalls,
    ReadBack,
    ReadBacks,
    Svcs,
    Ready,
    HeldNs,
    Holds,
    Presents,
    WaitTicks,
    WaitCounts = WaitTicks + Waits,
    ThreadFields = WaitCounts + Waits,
};

// A core's totals, written only by the host thread that runs the core.
enum CoreField : size_t {
    CoreJit,
    CorePoll,
    CoreHintSpin,
    Reads,
    PollReads,
    BlockLookups,
    BlocksCompiled,
    CacheClears,
    FastmemFaults,
    FastmemRecompiles,
    ExitCounts,
    HintCounts = ExitCounts + Exits,
    CoreFields = HintCounts + Hints,
};

template <size_t N>
using Totals = std::array<std::atomic<u64>, N>;
template <size_t N>
using Snapshot = std::array<u64, N>;

constexpr std::array<const char*, Waits> WaitNames{
    "IPC", "sync objects", "address", "condvar", "lock", "sleep", "other",
};

} // Anonymous namespace

struct Counters {
    u64 thread_id{};
    std::string process;
    u64 affinity{};
    std::atomic<s32> priority{};
    std::atomic<s64> ready_since{}; ///< 0 unless runnable and off its core
    std::atomic<s64> wait_since{};  ///< 0 unless waiting
    std::atomic<u8> wait_kind{};
    std::atomic<u32> svc{}; ///< The thread's last SVC: what it waits in
    /// The GPU-cached address the thread's longest poll read, how often and how wide.
    std::atomic<u64> hot_read{};
    std::atomic<u64> hot_read_votes{};
    std::atomic<u64> hot_read_size{};
    Totals<ThreadFields> totals{};
};

namespace {

struct Entry {
    std::unique_ptr<Counters> counters;
    Snapshot<ThreadFields> previous{};
    Snapshot<ThreadFields> frame_previous{}; ///< (the stutter trace's frames)
};

std::mutex g_registry_mutex;
std::vector<Entry> g_registry;

std::array<Totals<CoreFields>, Core::Hardware::NUM_CPU_CORES> g_cores{};
// PresentClientBuffer calls; unlike Core::g_nx2_present_count, a new session doesn't reset it.
std::atomic<u64> g_presents{};
// The time between presents, in 1 ms steps up to a second (the last step takes the rest): the report gives the
// window's median and lows, which the present count alone hides.
constexpr size_t FrameSteps = 1001;
std::atomic<u32> g_frame_ms[FrameSteps];
std::atomic<s64> g_last_present_us{};

// The report's state, under g_report_mutex.
std::mutex g_report_mutex;
std::atomic<u64> g_next_report{};
u64 g_window_ticks{};
s64 g_window_ns{};
u64 g_window_presents{};
std::array<Snapshot<CoreFields>, Core::Hardware::NUM_CPU_CORES> g_cores_previous{};
std::array<Snapshot<CoreFields>, Core::Hardware::NUM_CPU_CORES> g_cores_frame_previous{};

// EDEN_NX2_CHAIN_TRACE=<file>: every switch, state change with the thread that caused it, JIT run and present goes
// to a ring, written to the file once EDEN_NX2_CHAIN_TRACE_AT seconds (default 150) after the first present.
// tools/nx2/chain_trace.py follows each frame back from its present through the wake-ups.
enum class Chain : u8 { Switch = 1, State, Present, Run, Fault };
struct ChainEvent {
    u64 ticks;
    u32 a;
    u32 b;
    u32 c;
    u8 kind;
    u8 core;
    u16 extra;
};
static_assert(sizeof(ChainEvent) == 24);
constexpr u64 ChainEvents = u64{1} << 21;
std::atomic<ChainEvent*> g_chain{};
std::atomic<u64> g_chain_next{};
std::atomic<u64> g_chain_write_at{};

u32 ChainId(KThread* thread) {
    return thread != nullptr && !thread->IsDummyThread() && thread->GetOwnerProcess() != nullptr
               ? static_cast<u32>(thread->GetThreadId())
               : 0;
}

void ChainAdd(Chain kind, u32 a, u32 b, u32 c, size_t core, u16 extra) {
    ChainEvent* const ring = g_chain.load(std::memory_order_acquire);
    if (ring == nullptr) {
        return;
    }
    ring[g_chain_next.fetch_add(1, std::memory_order_relaxed) % ChainEvents] = {
        static_cast<u64>(Common::g_wall_clock.GetCNTPCT()), a, b, c, static_cast<u8>(kind), static_cast<u8>(core), extra};
}

void ChainPresent(u32 thread) {
    // (read here: a frontend may set the environment after static initialization)
    static const char* const g_chain_path = std::getenv("EDEN_NX2_CHAIN_TRACE");
    if (g_chain_path == nullptr || g_chain_path[0] == 0) {
        return;
    }
    const u64 now = static_cast<u64>(Common::g_wall_clock.GetCNTPCT());
    u64 at = g_chain_write_at.load(std::memory_order_relaxed);
    if (at == 0) {
        const char* const seconds = std::getenv("EDEN_NX2_CHAIN_TRACE_AT");
        const u64 wait = seconds != nullptr ? std::strtoull(seconds, nullptr, 10) : 150;
        if (g_chain_write_at.compare_exchange_strong(at, now + wait * Common::g_wall_clock.GetGuestCNTFRQ())) {
            g_chain.store(new ChainEvent[ChainEvents]{}, std::memory_order_release);
        }
    } else if (at != ~u64{0} && now >= at && g_chain_write_at.compare_exchange_strong(at, ~u64{0})) {
        // A writer may still be in the ring: it is never freed.
        ChainEvent* const ring = g_chain.exchange(nullptr, std::memory_order_acq_rel);
        const u64 next = g_chain_next.load(std::memory_order_relaxed);
        if (std::FILE* const file = std::fopen(g_chain_path, "wb")) {
            const u64 header[4]{0x4e49414843u, Common::g_wall_clock.GetGuestCNTFRQ(), next, ChainEvents};
            std::fwrite(header, sizeof(header), 1, file);
            std::fwrite(ring, sizeof(ChainEvent), ChainEvents, file);
            std::fclose(file);
            LOG_INFO(Kernel, "Chain trace: {} events so far, the last {} written to {}", next,
                     std::min(next, ChainEvents), g_chain_path);
        }
        return;
    }
    ChainAdd(Chain::Present, thread, 0, 0, 0, 0);
}

// For totals only one thread writes at a time: no locked instruction.
void Add(std::atomic<u64>& total, u64 amount) {
    total.store(total.load(std::memory_order_relaxed) + amount, std::memory_order_relaxed);
}

void AddShared(std::atomic<u64>& total, u64 amount) {
    total.fetch_add(amount, std::memory_order_relaxed);
}

template <size_t N>
Snapshot<N> Delta(const Totals<N>& totals, Snapshot<N>& previous) {
    Snapshot<N> delta;
    for (size_t i = 0; i < N; ++i) {
        const u64 current = totals[i].load(std::memory_order_relaxed);
        delta[i] = current - previous[i];
        previous[i] = current;
    }
    return delta;
}

s64 SteadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// The thread's counters, made on first use; nullptr for idle and host (dummy) threads.
Counters* Get(KThread* thread) {
    if (thread == nullptr || thread->IsDummyThread() || thread->GetOwnerProcess() == nullptr) {
        return nullptr;
    }
    auto& slot = thread->Nx2Stats();
    if (Counters* counters = slot.load(std::memory_order_acquire)) {
        return counters;
    }
    auto made = std::make_unique<Counters>();
    made->thread_id = thread->GetThreadId();
    made->process = thread->GetOwnerProcess()->GetName();
    made->affinity = thread->GetAffinityMask().GetAffinityMask();
    made->priority = thread->GetPriority();
    Counters* expected = nullptr;
    if (!slot.compare_exchange_strong(expected, made.get(), std::memory_order_acq_rel)) {
        return expected;
    }
    std::scoped_lock lk{g_registry_mutex};
    return g_registry.emplace_back(Entry{std::move(made)}).counters.get();
}

void Report(u64 now) {
    const s64 now_ns = SteadyNs();
    const u64 presents = g_presents.load(std::memory_order_relaxed) - g_window_presents;
    const double frames = static_cast<double>(std::max<u64>(presents, 1));
    const double seconds = static_cast<double>(now_ns - g_window_ns) / 1e9;
    const double ns_per_tick = static_cast<double>(now_ns - g_window_ns) /
                               static_cast<double>(std::max<u64>(now - g_window_ticks, 1));
    const auto ms = [&](u64 ticks) {
        return static_cast<double>(ticks) * ns_per_tick / 1e6 / frames;
    };
    const auto ms_ns = [&](u64 ns) { return static_cast<double>(ns) / 1e6 / frames; };
    const auto per_frame = [&](u64 count) { return static_cast<double>(count) / frames; };
    const auto per_second = [&](u64 count) {
        return static_cast<u64>(static_cast<double>(count) / seconds);
    };

    struct Row {
        Counters* counters;
        Snapshot<ThreadFields> delta;
    };
    std::vector<Row> rows;
    {
        std::scoped_lock lk{g_registry_mutex};
        for (auto& entry : g_registry) {
            const auto delta = Delta(entry.counters->totals, entry.previous);
            if (delta[OnCore] != 0 || delta[Jit] != 0) {
                rows.push_back({entry.counters.get(), delta});
            }
        }
    }
    std::sort(rows.begin(), rows.end(),
              [](const Row& a, const Row& b) { return a.delta[OnCore] > b.delta[OnCore]; });

    LOG_INFO(Kernel, "Guest threads over {:.1f} s, {} presents, {} threads ran; ms per frame:",
             seconds, presents, rows.size());
    {
        u32 counts[FrameSteps];
        u64 total = 0;
        for (size_t ms = 0; ms < FrameSteps; ++ms) {
            counts[ms] = g_frame_ms[ms].exchange(0, std::memory_order_relaxed);
            total += counts[ms];
        }
        const auto at = [&](double share) {
            u64 seen = 0;
            for (size_t ms = 0; ms < FrameSteps; ++ms) {
                seen += counts[ms];
                if (static_cast<double>(seen) >= share * static_cast<double>(total)) {
                    return ms;
                }
            }
            return FrameSteps - 1;
        };
        u64 over50 = 0, over100 = 0;
        size_t worst = 0;
        for (size_t ms = 0; ms < FrameSteps; ++ms) {
            over50 += ms > 50 ? counts[ms] : 0;
            over100 += ms > 100 ? counts[ms] : 0;
            worst = counts[ms] != 0 ? ms : worst;
        }
        if (total != 0) {
            LOG_INFO(Kernel,
                     "Frame times over {:.1f} s: {} frames, median {} ms, 90% under {} ms, 99% under {} ms, worst {} ms; "
                     "{} over 50 ms, {} over 100 ms",
                     seconds, total, at(0.5), at(0.9), at(0.99), worst, over50, over100);
        }
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& d = rows[i].delta;
        if (i >= ReportThreads && d[Presents] == 0) {
            continue;
        }
        const Counters& c = *rows[i].counters;
        const u64 accounted = d[Poll] + d[HintSpin] + d[Memory];
        const u64 game = d[Jit] > accounted ? d[Jit] - accounted : 0;
        const u64 outside = d[OnCore] > d[Jit] ? d[OnCore] - d[Jit] : 0;
        u64 waited = 0;
        for (size_t kind = 0; kind < Waits; ++kind) {
            waited += d[WaitTicks + kind];
        }
        std::string waits = fmt::format("{} {:.2f} in {:.1f} with replies held {:.2f} in {:.1f}",
                                        WaitNames[0], ms(d[WaitTicks]), per_frame(d[WaitCounts]),
                                        ms_ns(d[HeldNs]), per_frame(d[Holds]));
        for (size_t kind = 1; kind < Waits; ++kind) {
            waits += fmt::format(", {} {:.2f} in {:.1f}", WaitNames[kind],
                                 ms(d[WaitTicks + kind]), per_frame(d[WaitCounts + kind]));
        }
        const std::string presenter =
            d[Presents] != 0 ? fmt::format(" (presents {:.2f} a frame)", per_frame(d[Presents]))
                             : std::string{};
        LOG_INFO(Kernel,
                 "  t{}{} {} prio {} mask {:#x}: on core {:.2f} (JIT {:.2f}: game code {:.2f}, "
                 "counter polling {:.2f} of it {:.2f} tight, hint spin {:.2f}, cached memory {:.2f} "
                 "in {:.1f} calls with read-back {:.2f} in {:.1f}; outside the JIT {:.2f} with "
                 "{:.1f} SVCs), ready {:.2f}, waiting {:.2f} ({})",
                 c.thread_id, presenter, c.process, c.priority.load(std::memory_order_relaxed),
                 c.affinity, ms(d[OnCore]), ms(d[Jit]), ms(game), ms(d[Poll]), ms(d[TightPoll]),
                 ms(d[HintSpin]), ms(d[Memory]), per_frame(d[MemoryCalls]), ms(d[ReadBack]),
                 per_frame(d[ReadBacks]), ms(outside), per_frame(d[Svcs]), ms(d[Ready]),
                 ms(waited), waits);
        if (const u64 votes = rows[i].counters->hot_read_votes.exchange(
                0, std::memory_order_relaxed);
            votes >= 64) {
            LOG_INFO(Kernel,
                     "    t{} polled GPU-cached memory: {} more reads of {} bytes at {:#x} than of "
                     "any other address between two SVCs",
                     c.thread_id, votes, c.hot_read_size.load(std::memory_order_relaxed),
                     c.hot_read.load(std::memory_order_relaxed));
        }
    }

    for (size_t core = 0; core < g_cores.size(); ++core) {
        const auto d = Delta(g_cores[core], g_cores_previous[core]);
        u64 exits = 0;
        for (size_t exit = 0; exit < Exits; ++exit) {
            exits += d[ExitCounts + exit];
        }
        if (exits == 0) {
            continue;
        }
        const auto exits_by = [&](Exit exit) {
            return per_second(d[ExitCounts + static_cast<size_t>(exit)]);
        };
        LOG_INFO(Kernel,
                 "Guest core {} over {:.1f} s: JIT {:.2f} ms/frame (counter polling {:.2f}, hint "
                 "spin {:.2f}); JIT exits/s {} (SVC {}, interrupt {}, cache invalidation {}, other "
                 "{}); {} C++ block lookups/s, {} blocks compiled/s, {} full code cache clears; {} "
                 "counter reads/s ({} within 1.7 us of the last); hints/s WFI {}, WFE {}, SEV {}, "
                 "SEVL {}, YIELD {}",
                 core, seconds, ms(d[CoreJit]), ms(d[CorePoll]), ms(d[CoreHintSpin]),
                 per_second(exits), exits_by(Exit::Svc), exits_by(Exit::Interrupt),
                 exits_by(Exit::CacheInvalidation), exits_by(Exit::Other),
                 per_second(d[BlockLookups]), per_second(d[BlocksCompiled]), d[CacheClears],
                 per_second(d[Reads]), per_second(d[PollReads]), per_second(d[HintCounts]),
                 per_second(d[HintCounts + 1]), per_second(d[HintCounts + 2]),
                 per_second(d[HintCounts + 3]), per_second(d[HintCounts + 4]));
#if defined(ARCHITECTURE_x86_64)
        LOG_INFO(Kernel, "Guest core {} x64 fastmem over {:.1f} s: {} handled faults, {} invalidation requests",
                 core, seconds, d[FastmemFaults], d[FastmemRecompiles]);
#endif
    }
}

void MaybeReport(u64 now) {
    std::unique_lock lk{g_report_mutex, std::try_to_lock};
    if (!lk.owns_lock() || now < g_next_report.load(std::memory_order_relaxed)) {
        return;
    }
    if (g_next_report.load(std::memory_order_relaxed) != 0) {
        Report(now);
    }
    g_window_ticks = now;
    g_window_ns = SteadyNs();
    g_window_presents = g_presents.load(std::memory_order_relaxed);
    g_next_report.store(now + ReportSeconds * Common::g_wall_clock.GetGuestCNTFRQ(),
                        std::memory_order_relaxed);
}

} // Anonymous namespace

void EndRun(KThread* thread, size_t core, u64 start, u64 end, Exit exit, u32 svc,
            u64 block_lookups, u64 blocks_compiled, u64 cache_clears, u64 fastmem_faults,
            u64 fastmem_recompiles) {
    const RunTally& run = t_run;
    const u64 ticks = end - start;
#ifdef __PROSPERO__
    // (the console's guest memory faults on this host thread since its last run ended: in the JIT, mostly)
    if (const u64 ns = Common::Ps5TakeFaultNs(); ns != 0 && g_chain.load(std::memory_order_relaxed) != nullptr) {
        ChainAdd(Chain::Fault, ChainId(thread), 0,
                 static_cast<u32>(ns * Common::g_wall_clock.GetGuestCNTFRQ() / 1'000'000'000), core, 0);
    }
#endif
    ChainAdd(Chain::Run, ChainId(thread), static_cast<u32>(run.memory_ticks), static_cast<u32>(ticks), core,
             exit == Exit::Svc ? static_cast<u16>(svc) : static_cast<u16>(0x100 + static_cast<u32>(exit)));
    if (core < g_cores.size()) {
        auto& c = g_cores[core];
        Add(c[CoreJit], ticks);
        Add(c[CorePoll], run.poll_ticks);
        Add(c[CoreHintSpin], run.hint_ticks);
        Add(c[Reads], run.reads);
        Add(c[PollReads], run.poll_reads);
        Add(c[ExitCounts + static_cast<size_t>(exit)], 1);
        for (size_t hint = 0; hint < Hints; ++hint) {
            Add(c[HintCounts + hint], run.hints[hint]);
        }
        c[BlockLookups].store(block_lookups, std::memory_order_relaxed);
        c[BlocksCompiled].store(blocks_compiled, std::memory_order_relaxed);
        c[CacheClears].store(cache_clears, std::memory_order_relaxed);
        c[FastmemFaults].store(fastmem_faults, std::memory_order_relaxed);
        c[FastmemRecompiles].store(fastmem_recompiles, std::memory_order_relaxed);
    }
    // Only the core that runs a thread writes these.
    if (Counters* counters = Get(thread)) {
        auto& t = counters->totals;
        Add(t[Jit], ticks);
        Add(t[Poll], run.poll_ticks);
        Add(t[TightPoll], run.tight_poll_ticks);
        Add(t[HintSpin], run.hint_ticks);
        Add(t[Memory], run.memory_ticks);
        Add(t[MemoryCalls], run.memory_calls);
        Add(t[ReadBack], run.read_back_ticks);
        Add(t[ReadBacks], run.read_backs);
        if (run.hot_read_votes > counters->hot_read_votes.load(std::memory_order_relaxed)) {
            counters->hot_read.store(run.hot_read, std::memory_order_relaxed);
            counters->hot_read_size.store(run.hot_read_size, std::memory_order_relaxed);
            counters->hot_read_votes.store(run.hot_read_votes, std::memory_order_relaxed);
        }
        if (exit == Exit::Svc) {
            Add(t[Svcs], 1);
            counters->svc.store(svc, std::memory_order_relaxed);
        }
    }
    if (end >= g_next_report.load(std::memory_order_relaxed)) {
        MaybeReport(end);
    }
}

void OnSwitch(KThread* from, KThread* to, s64 now, s64 from_ticks) {
    ChainAdd(Chain::Switch, ChainId(from), ChainId(to), 0, static_cast<size_t>(to->GetCurrentCore()),
             from->GetState() == ThreadState::Runnable);
    if (Counters* c = Get(from)) {
        if (from_ticks > 0) {
            AddShared(c->totals[OnCore], static_cast<u64>(from_ticks));
        }
        if (from->GetState() == ThreadState::Runnable) {
            // Preempted or yielded: ready again from now.
            c->ready_since.store(now, std::memory_order_relaxed);
        }
    }
    if (Counters* c = Get(to)) {
        if (const s64 since = c->ready_since.exchange(0, std::memory_order_relaxed);
            since != 0 && now > since) {
            AddShared(c->totals[Ready], static_cast<u64>(now - since));
        }
        c->priority.store(to->GetPriority(), std::memory_order_relaxed);
    }
}

void OnStateChanged(KThread* thread, KThread* waker, s64 now, bool was_waiting, bool now_runnable,
                    bool now_waiting) {
    Counters* const c = Get(thread);
    if (c == nullptr) {
        return;
    }
    ChainAdd(Chain::State, ChainId(thread), ChainId(waker), c->svc.load(std::memory_order_relaxed), 0,
             static_cast<u16>(was_waiting | now_runnable << 1 | now_waiting << 2));
    if (const s64 since = c->wait_since.exchange(0, std::memory_order_relaxed);
        was_waiting && since != 0) {
        const size_t kind = c->wait_kind.load(std::memory_order_relaxed);
        if (now > since) {
            AddShared(c->totals[WaitTicks + kind], static_cast<u64>(now - since));
        }
        AddShared(c->totals[WaitCounts + kind], 1);
    }
    c->ready_since.store(now_runnable ? now : 0, std::memory_order_relaxed);
    if (now_waiting) {
        c->wait_kind.store(static_cast<u8>(WaitOf(c->svc.load(std::memory_order_relaxed))),
                           std::memory_order_relaxed);
        c->wait_since.store(now, std::memory_order_relaxed);
    }
}

void FrameText(std::string* out) {
    if (!g_enabled) {
        return;
    }
    const double ms_per_tick = 1e3 / static_cast<double>(std::max<u64>(Common::g_wall_clock.GetGuestCNTFRQ(), 1));
    const auto ms = [&](u64 ticks) { return static_cast<double>(ticks) * ms_per_tick; };
    struct Row {
        const Counters* counters;
        Snapshot<ThreadFields> delta;
    };
    std::vector<Row> rows;
    {
        std::scoped_lock lk{g_registry_mutex};
        for (auto& entry : g_registry) {
            const auto delta = Delta(entry.counters->totals, entry.frame_previous);
            if (out == nullptr) {
                continue;
            }
            u64 waited = 0;
            for (size_t kind = 0; kind < Waits; ++kind) {
                waited += delta[WaitTicks + kind];
            }
            if (delta[OnCore] != 0 || delta[Jit] != 0 || delta[Ready] != 0 || waited != 0) {
                rows.push_back({entry.counters.get(), delta});
            }
        }
    }
    std::array<Snapshot<CoreFields>, Core::Hardware::NUM_CPU_CORES> cores;
    for (size_t core = 0; core < g_cores.size(); ++core) {
        cores[core] = Delta(g_cores[core], g_cores_frame_previous[core]);
    }
    if (out == nullptr) {
        return;
    }
    // The busiest threads on a core, then any that presented or waited 2 ms or more for a core. A thread's time on a
    // core lands when it leaves the core, its JIT time when the JIT returns, and a wait when it ends.
    const auto busy = [](const Row& row) { return std::max(row.delta[OnCore], row.delta[Jit]); };
    std::sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) { return busy(a) > busy(b); });
    std::string threads;
    size_t shown = 0;
    for (size_t i = 0; i < rows.size() && shown < 10; ++i) {
        const auto& d = rows[i].delta;
        if (i >= 6 && d[Presents] == 0 && ms(d[Ready]) < 2.0) {
            continue;
        }
        ++shown;
        const u64 accounted = d[Poll] + d[HintSpin] + d[Memory];
        const u64 game = d[Jit] > accounted ? d[Jit] - accounted : 0;
        const u64 outside = d[OnCore] > d[Jit] ? d[OnCore] - d[Jit] : 0;
        std::string waits;
        for (size_t kind = 0; kind < Waits; ++kind) {
            if (d[WaitCounts + kind] != 0 || d[WaitTicks + kind] != 0) {
                waits += fmt::format("{}{}:{:.1f}x{}", waits.empty() ? "" : ",", WaitNames[kind],
                                     ms(d[WaitTicks + kind]), d[WaitCounts + kind]);
            }
        }
        if (d[Holds] != 0) {
            waits += fmt::format("{}replies held:{:.1f}x{}", waits.empty() ? "" : ",",
                                 static_cast<double>(d[HeldNs]) / 1e6, d[Holds]);
        }
        threads += fmt::format(
            "{}t{}{} p{}: core {:.1f} (game {:.1f}, poll {:.1f}, spin {:.1f}, cached memory {:.1f} read-back {:.1f}x{}, "
            "kernel {:.1f} in {} SVCs) ready {:.1f} waits {}",
            threads.empty() ? "" : " | ", rows[i].counters->thread_id, d[Presents] != 0 ? " presents" : "",
            rows[i].counters->priority.load(std::memory_order_relaxed), ms(d[OnCore]), ms(game), ms(d[Poll]),
            ms(d[HintSpin]), ms(d[Memory]), ms(d[ReadBack]), d[ReadBacks], ms(outside), d[Svcs], ms(d[Ready]),
            waits.empty() ? "none" : waits);
    }
    std::string core_text;
    for (size_t core = 0; core < cores.size(); ++core) {
        const auto& d = cores[core];
        u64 exits = 0;
        for (size_t exit = 0; exit < Exits; ++exit) {
            exits += d[ExitCounts + exit];
        }
        if (exits == 0 && d[CoreJit] == 0) {
            continue;
        }
        core_text += fmt::format("{}c{}: jit {:.1f} (poll {:.1f}, spin {:.1f}) exits {} (svc {}, irq {}, inval {}, "
                                 "other {}) lookups {} compiled {} clears {}",
                                 core_text.empty() ? "" : " | ", core, ms(d[CoreJit]), ms(d[CorePoll]),
                                 ms(d[CoreHintSpin]), exits, d[ExitCounts], d[ExitCounts + 1], d[ExitCounts + 2],
                                 d[ExitCounts + 3], d[BlockLookups], d[BlocksCompiled], d[CacheClears]);
    }
    *out += fmt::format("threads={} of {} || cores={}", threads.empty() ? "none" : threads, rows.size(),
                        core_text.empty() ? "none" : core_text);
}

void OnPresent(KThread* client) {
    const s64 now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    if (const s64 last = g_last_present_us.exchange(now_us, std::memory_order_relaxed); last != 0) {
        const s64 ms = std::clamp<s64>((now_us - last) / 1000, 0, static_cast<s64>(FrameSteps) - 1);
        g_frame_ms[ms].fetch_add(1, std::memory_order_relaxed);
    }
    g_presents.fetch_add(1, std::memory_order_relaxed);
    ChainPresent(ChainId(client));
    if (Counters* c = Get(client)) {
        AddShared(c->totals[Presents], 1);
    }
}

void AddHold(KThread* client, s64 ns) {
    if (Counters* c = Get(client); c != nullptr && ns > 0) {
        AddShared(c->totals[HeldNs], static_cast<u64>(ns));
        AddShared(c->totals[Holds], 1);
    }
}

} // namespace Kernel::Nx2ThreadStats
