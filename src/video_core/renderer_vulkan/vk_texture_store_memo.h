// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "common/common_types.h"
#include "common/logging.h"

namespace Vulkan {

/// The texture store's key of an ASTC image by the content hashes of the 64 KiB guest units it lies in (PS5: the
/// swap store keeps them, so a swapped-out unit's hash costs no read). An image whose units hash as before has the
/// same bytes, so the store key found from them last time holds: its scan, and the read of its units back from the
/// SSD, are skipped. Kept between launches in one file of (units key, store key) pairs, written when it closes.
class TextureStoreMemo {
public:
    explicit TextureStoreMemo(std::filesystem::path path_) : path{std::move(path_)} {
        if (std::FILE* const file = std::fopen(path.string().c_str(), "rb")) {
            u64 pair[2];
            while (std::fread(pair, sizeof(pair), 1, file) == 1) {
                keys.emplace(pair[0], pair[1]);
            }
            std::fclose(file);
        }
        loaded = keys.size();
    }

    ~TextureStoreMemo() {
        if (keys.size() == loaded) {
            return;
        }
        const std::filesystem::path temporary = path.string() + ".new";
        std::FILE* const file = std::fopen(temporary.string().c_str(), "wb");
        if (file == nullptr) {
            return;
        }
        bool written = true;
        for (const auto& [units, key] : keys) {
            const u64 pair[2] = {units, key};
            written = written && std::fwrite(pair, sizeof(pair), 1, file) == 1;
        }
        written = std::fclose(file) == 0 && written;
        std::error_code error;
        if (written) {
            std::filesystem::rename(temporary, path, error);
            LOG_INFO(Render_Vulkan, "Texture store memo: {} images by their guest units ({} new) in {}", keys.size(),
                     keys.size() - loaded, path.string());
        } else {
            std::filesystem::remove(temporary, error);
        }
    }

    TextureStoreMemo(const TextureStoreMemo&) = delete;
    TextureStoreMemo& operator=(const TextureStoreMemo&) = delete;

    /// The store key remembered for these units, 0 when none.
    u64 Find(u64 units) const {
        std::scoped_lock lock{mutex};
        const auto it = keys.find(units);
        return it != keys.end() ? it->second : 0;
    }

    void Remember(u64 units, u64 key) {
        std::scoped_lock lock{mutex};
        keys.insert_or_assign(units, key);
    }

    size_t Size() const {
        std::scoped_lock lock{mutex};
        return keys.size();
    }

private:
    std::filesystem::path path;
    mutable std::mutex mutex;
    std::unordered_map<u64, u64> keys;
    size_t loaded = 0;
};

} // namespace Vulkan
