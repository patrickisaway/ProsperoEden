// PS5 Lichii - Lichii's own settings file on the console: frontend_common's Config, as the desktop and command-line
// frontends use it. The global file is <config>/config.ini and a game's own is <config>/custom/<title ID>.ini (the
// desktop frontend's names, so the files mean the same on both). The console has no input mapping, paths, shortcuts
// or window layout to keep: the DualSense reaches the guest through the virtual gamepad (pad.cpp).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "frontend_common/config.h"

class Ps5Config final : public Config {
public:
    // The global settings; or, with a title ID, that game's (read over the global ones, as the desktop frontend does).
    explicit Ps5Config(u64 title_id = 0);
    ~Ps5Config() override = default;

    void ReloadAllValues() override;
    void SaveAllValues() override;

    static std::string GameFileName(u64 title_id);

protected:
    void ReadHidbusValues() override {}
    void ReadDebugControlValues() override {}
    void ReadPathValues() override {}
    void ReadShortcutValues() override {}
    void ReadUIValues() override {}
    void ReadUIGamelistValues() override {}
    void ReadUILayoutValues() override {}
    void ReadMultiplayerValues() override {}

    void SaveHidbusValues() override {}
    void SaveDebugControlValues() override {}
    void SavePathValues() override {}
    void SaveShortcutValues() override {}
    void SaveUIValues() override {}
    void SaveUIGamelistValues() override {}
    void SaveUILayoutValues() override {}
    void SaveMultiplayerValues() override {}

    std::vector<Settings::BasicSetting*>& FindRelevantList(Settings::Category category) override;
};
