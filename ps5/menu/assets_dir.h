// The game files folder: keys/, firmware/ and roms/ of the earlier PS5_Lichii port (/data/lichii), read only.
// (ProsperoEden lets the player choose it and keeps the choice in its own settings file; this build has no settings
// of its own beside Lichii's, so the folder is fixed.)
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>

#include "storage_paths.h"

namespace Eden {
inline const std::string& AssetsDir() {
    static const std::string directory{kDefaultAssetsDir};
    return directory;
}
inline std::string AssetsPath(std::string_view child) { return AssetsDir() + "/" + std::string(child); }
} // namespace Eden
