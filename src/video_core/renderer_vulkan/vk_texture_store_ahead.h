// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#ifndef _WIN32
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/common_types.h"
#include "common/logging.h"
#include "common/thread.h"

namespace Vulkan {

/// Reads the texture store's files ahead of their first draw (TextureCacheRuntime::UploadStoredAstc).
/// A file is read where the image is first drawn, at about 1.2 GB/s on the PS5 however many threads
/// read: an area's 20-70 new images held one frame for 175-420 ms. The guest gives no warning (a
/// texture's descriptor is written the frame before), so the order the files were loaded in last
/// session is the forecast: each load queues the ones that followed it then, read by one thread
/// into a bounded cache. A load takes its file from there if it is ready, else reads it itself
/// as before. The image is the same either way.
class TextureStoreReadAhead {
public:
    TextureStoreReadAhead(const std::unordered_map<u64, std::string>& files_,
                          std::filesystem::path order_file_)
        : files{files_}, order_file{std::move(order_file_)} {
        if (std::ifstream in{order_file, std::ios::binary}) {
            in.seekg(0, std::ios::end);
            last_order.resize(static_cast<size_t>(in.tellg()) / sizeof(u64));
            in.seekg(0);
            in.read(reinterpret_cast<char*>(last_order.data()),
                    static_cast<std::streamsize>(last_order.size() * sizeof(u64)));
        }
        for (size_t at = last_order.size(); at-- > 0;) {
            last_position[last_order[at]] = at; // (the first time it was loaded)
        }
        LOG_INFO(Render_Vulkan, "Texture store read-ahead: {} loads in last session's order",
                 last_order.size());
        reader = std::jthread{[this](std::stop_token stop) { Read(stop); }};
    }

    ~TextureStoreReadAhead() {
        reader.request_stop();
        wake.notify_all();
        reader.join();
        Write(order);
    }

    /// The file's bytes if they were read ahead, else empty.
    std::vector<u8> Take(u64 key) {
        std::unique_lock lock{mutex};
        const auto it = entries.find(key);
        if (it == entries.end()) {
            ++read_by_loads;
            return {};
        }
        if (!it->second.ready) {
            // Queued or being read: the load reads it now and the reader's copy is dropped. Never a
            // wait for the reader, which held a frame for 1.9 s when the cores were all busy.
            (it->second.reading ? waited : read_by_loads)++;
            entries.erase(it);
            return {};
        }
        ++taken;
        std::vector<u8> bytes = std::move(it->second.bytes);
        held -= bytes.size();
        entries.erase(it);
        return bytes;
    }

    /// While one lives, a load reads a file itself and the reader waits between its pieces.
    class ForegroundRead {
    public:
        explicit ForegroundRead(TextureStoreReadAhead& ahead_) : ahead{ahead_} {
            ahead.foreground.fetch_add(1, std::memory_order_acq_rel);
        }
        ~ForegroundRead() {
            if (ahead.foreground.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                ahead.foreground.notify_all();
            }
        }
        ForegroundRead(const ForegroundRead&) = delete;
        ForegroundRead& operator=(const ForegroundRead&) = delete;

    private:
        TextureStoreReadAhead& ahead;
    };

    /// A taken file's bytes, once copied: freed by the reader (giving a large block back can take long).
    void Recycle(std::vector<u8>&& bytes) {
        {
            std::scoped_lock lock{mutex};
            recycled.push_back(std::move(bytes));
        }
        wake.notify_one();
    }

    /// `key` was just loaded: noted for the next session, and what followed it last time is queued.
    void Loaded(u64 key) {
        std::scoped_lock lock{mutex};
        order.push_back(key);
        // Along last session's order while this one follows it, else from where the key was then.
        if (cursor + 1 < last_order.size() && last_order[cursor + 1] == key) {
            ++cursor;
        } else if (const auto it = last_position.find(key); it != last_position.end()) {
            cursor = it->second;
        } else {
            return;
        }
        const size_t end = (std::min)(cursor + 1 + Window, last_order.size());
        for (size_t at = cursor + 1; at < end; ++at) {
            const u64 next = last_order[at];
            if (next != key && files.contains(next) && entries.try_emplace(next).second) {
                queue.push_back(next);
            }
        }
        wake.notify_one();
        if (order.size() % 512 == 0) {
            LOG_INFO(Render_Vulkan,
                     "Texture store read-ahead: {} loads took a file read ahead, {} came while theirs "
                     "was being read, {} read their own; {} files read ahead, {} dropped unused; {} MiB held",
                     taken, waited, read_by_loads, read_ahead, dropped, held >> 20);
            // (Saved only when the session ends: a write and rename on the console's /data stops every other file
            // operation for ~2 s, and the next store file the GPU thread opened waited that long.)
        }
    }

private:
    struct Entry {
        std::vector<u8> bytes;
        bool reading{}; ///< The reader has it open
        bool ready{};
    };
    std::vector<std::vector<u8>> recycled; ///< Taken files' bytes for the reader to free
    static constexpr size_t Window = 8;              ///< Files queued after each load (24 read five times what was used)
    std::atomic<u32> foreground{};                   ///< Loads reading a file themselves (ForegroundRead)
    static constexpr u64 Budget = u64{192} << 20; ///< Bytes read ahead and not yet taken
    static constexpr u64 LargestFile = u64{8} << 20; ///< Larger files are left to their loads

    void Read(std::stop_token stop) {
        Common::SetCurrentThreadName("TextureStoreAhead");
        std::unique_lock lock{mutex};
        while (!stop.stop_requested()) {
            wake.wait(lock, [&] {
                return stop.stop_requested() || !queue.empty() || !recycled.empty();
            });
            if (stop.stop_requested()) {
                break;
            }
            if (!recycled.empty()) {
                std::vector<std::vector<u8>> freed = std::move(recycled);
                recycled.clear();
                lock.unlock();
                freed.clear();
                lock.lock();
                continue;
            }
            const u64 key = queue.front();
            queue.pop_front();
            const auto queued = entries.find(key);
            if (queued == entries.end() || queued->second.reading || queued->second.ready) {
                continue; // (a load read it itself meanwhile)
            }
            queued->second.reading = true;
            const std::string& path = files.at(key);
            lock.unlock();
            std::vector<u8> bytes;
            if (const int descriptor = ::open(path.c_str(), O_RDONLY); descriptor >= 0) {
                struct stat status {};
                // (not the large arrays: allocating hundreds of MiB here held the GPU thread's own small allocations
                // for 1.7-2.1 s; those load themselves, as before)
                if (::fstat(descriptor, &status) == 0 && status.st_size > 0 &&
                    static_cast<u64>(status.st_size) <= LargestFile) {
                    bytes.resize(static_cast<size_t>(status.st_size));
                    size_t done = 0;
                    while (done < bytes.size()) {
                        // In 1 MiB pieces, none while a load reads a file itself.
                        for (u32 busy = foreground.load(std::memory_order_acquire); busy != 0;
                             busy = foreground.load(std::memory_order_acquire)) {
                            foreground.wait(busy, std::memory_order_acquire);
                        }
                        const ssize_t got =
                            ::pread(descriptor, bytes.data() + done,
                                    (std::min)(bytes.size() - done, size_t{1} << 20),
                                    static_cast<off_t>(done));
                        if (got <= 0) {
                            bytes.clear(); // (the load reads it itself and reports the failure)
                            break;
                        }
                        done += static_cast<size_t>(got);
                    }
                }
                ::close(descriptor);
            }
            lock.lock();
            ++read_ahead;
            const auto read = entries.find(key);
            if (read == entries.end()) {
                continue; // (a load came for it meanwhile and read it itself)
            }
            held += bytes.size();
            Entry& entry = read->second;
            entry.bytes = std::move(bytes);
            entry.ready = true;
            unused.push_back(key);
            // The oldest ones no load came for make room (an image still alive, another route). Freed after the
            // lock is let go: giving a large block back can take long, and a load waits for this lock.
            std::vector<std::vector<u8>> freed;
            while (held > Budget && unused.size() > 1) {
                const u64 old = unused.front();
                unused.pop_front();
                if (const auto it = entries.find(old); it != entries.end() && it->second.ready) {
                    held -= it->second.bytes.size();
                    freed.push_back(std::move(it->second.bytes));
                    entries.erase(it);
                    ++dropped;
                }
            }
            if (!freed.empty()) {
                lock.unlock();
                freed.clear();
                lock.lock();
            }
            // (keys taken since are skipped above; the list stays short)
            while (unused.size() > 4096) {
                unused.pop_front();
            }
        }
    }

    // shortcut: the last session's order replaces the one before it, upgrade to merging them if one
    // route through an area keeps forgetting another's.
    void Write(const std::vector<u64>& keys) const {
        if (keys.size() < 256) {
            return; // (a short session keeps the last long one's forecast)
        }
        const auto partial = order_file.string() + ".new";
        {
            std::ofstream out{partial, std::ios::binary | std::ios::trunc};
            out.write(reinterpret_cast<const char*>(keys.data()),
                      static_cast<std::streamsize>(keys.size() * sizeof(u64)));
            if (!out) {
                return;
            }
        }
        std::error_code error;
        std::filesystem::rename(partial, order_file, error);
    }

    const std::unordered_map<u64, std::string>& files;
    const std::filesystem::path order_file;
    std::vector<u64> last_order;
    std::unordered_map<u64, size_t> last_position;

    std::mutex mutex;
    std::condition_variable wake;
    std::unordered_map<u64, Entry> entries; ///< Queued, being read (not ready) or read
    std::deque<u64> queue, unused;
    std::vector<u64> order;
    size_t cursor{~size_t{0} - 1};
    u64 held{}, taken{}, waited{}, read_by_loads{}, read_ahead{}, dropped{};
    std::jthread reader; ///< Last: it starts with everything above in place
};

} // namespace Vulkan
#endif
