// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/thread_cpu.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <fmt/format.h>

#include "common/thread_cpu_clock.h"

namespace Common::ThreadCpu {
namespace {

struct Timed {
    std::string name;
    std::thread::id id;
    std::unique_ptr<ThreadCpuClock> clock;
    u64 last_ns;
};

std::mutex g_mutex;
std::vector<Timed> g_threads;

bool Enabled() {
    // Read at first use: debug-env.txt is applied in main, after static initialisers.
    static const bool enabled = [] {
        const char* const value = std::getenv("EDEN_NX2_STUTTER_TRACE");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

} // Anonymous namespace

void RegisterCurrent(const char* name) {
    if (!Enabled()) {
        return;
    }
    auto clock = std::make_unique<ThreadCpuClock>();
    const std::optional<u64> now = clock->Read();
    if (!now) {
        return;
    }
    const std::thread::id id = std::this_thread::get_id();
    std::scoped_lock lock{g_mutex};
    // A thread that names itself again keeps one entry.
    for (Timed& timed : g_threads) {
        if (timed.id == id) {
            timed.name = name;
            return;
        }
    }
    g_threads.push_back({name, id, std::move(clock), *now});
}

void FrameText(std::string* out) {
    if (!Enabled()) {
        return;
    }
    // Threads of one name (a worker pool) add up: the name, then xN when there are several.
    struct Row {
        const std::string* name;
        double ms;
        int threads;
    };
    std::vector<Row> rows;
    double total = 0.0;
    std::scoped_lock lock{g_mutex};
    std::erase_if(g_threads, [&](Timed& timed) {
        const std::optional<u64> now = timed.clock->Read();
        if (!now) {
            return true; // (exited: its clock is gone)
        }
        const double ms = static_cast<double>(*now - (std::min)(*now, timed.last_ns)) / 1e6;
        timed.last_ns = *now;
        total += ms;
        if (out != nullptr && ms > 0.0) {
            const auto it = std::find_if(rows.begin(), rows.end(),
                                         [&](const Row& row) { return *row.name == timed.name; });
            if (it != rows.end()) {
                it->ms += ms;
                ++it->threads;
            } else {
                rows.push_back({&timed.name, ms, 1});
            }
        }
        return false;
    });
    if (out == nullptr || g_threads.empty()) {
        return;
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ms > b.ms; });
    for (const Row& row : rows) {
        if (row.ms < 0.5) {
            break;
        }
        *out += fmt::format("{}{}{}:{:.1f}", out->empty() ? "" : ",", *row.name,
                            row.threads > 1 ? fmt::format("x{}", row.threads) : std::string{}, row.ms);
    }
    *out += fmt::format("{}total:{:.1f}", out->empty() ? "" : ",", total);
}

} // namespace Common::ThreadCpu
