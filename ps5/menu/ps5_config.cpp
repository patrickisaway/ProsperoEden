// SPDX-License-Identifier: GPL-3.0-or-later
#include "ps5_config.h"

#include <fmt/format.h>
#include <sys/stat.h>

#include "common/settings.h"

namespace {
// Lichii's writer keeps a config's permissions, owner-only when it cannot keep the group (the console's case): the
// files stay readable and writable over FTP, as everything the title makes.
void Shareable(const std::string& path) {
    chmod(path.c_str(), 0666);
}
} // namespace

Ps5Config::Ps5Config(u64 title_id) : Config(title_id == 0 ? ConfigType::GlobalConfig : ConfigType::PerGameConfig) {
    Initialize(title_id == 0 ? std::string{"config"} : GameFileName(title_id));
    Shareable(GetConfigFilePath());
}

std::string Ps5Config::GameFileName(u64 title_id) {
    return fmt::format("{:016X}", title_id);
}

void Ps5Config::ReloadAllValues() {
    Reload();
}

void Ps5Config::SaveAllValues() {
    SaveValues();
    Shareable(GetConfigFilePath());
}

std::vector<Settings::BasicSetting*>& Ps5Config::FindRelevantList(Settings::Category category) {
    return Settings::values.linkage.by_category[category];
}
