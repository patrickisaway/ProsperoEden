// PS5 Lichii - the console menu: Lichii's games as its desktop frontend's carousel, and Lichii's own settings.
//
// Drawn by RmlUi (ui/lichii.rml, ui/lichii.rcss in the Lichii Dark theme's colours) through ProsperoEden's console
// plumbing (frontend.cpp: SDL2, the render and file interfaces, the bitmap fonts; radio_input: the pad). The settings
// are Lichii's (Settings::values), named and offered as the desktop settings window names and offers them
// (setting_names.inc, generated from src/qt_common/config/shared_translation.cpp), and saved to Lichii's config.ini.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "radio_input.h"

namespace Rml {
class ElementDocument;
}
namespace Settings {
class BasicSetting;
}
class Ps5Config;

class LichiiMenu final {
public:
    LichiiMenu();
    ~LichiiMenu();
    bool Initialize(Rml::ElementDocument* document, const std::string& launch_error = {});
    void HandleInput(const radio_input_event_t& event);
    void Poll();
    void Shutdown();
    const std::string& SelectedGame() const {
        return selected_game_;
    }

    struct Game {
        std::string path;  // the file
        std::string title; // the game's name, or the file's
        std::string cover; // a TGA of its icon, or Lichii's placeholder
        std::string meta;  // format and size
    };
    struct Row {
        Settings::BasicSetting* setting = nullptr;
        std::string name;
        std::string description;
        std::vector<std::pair<uint32_t, std::string>> choices; // an enum's, in the desktop window's order
    };

private:
    void LoadGames();
    void BuildPages();
    void ShowTab();
    void ShowGames();
    void ShowSettings();
    void ShowHints();
    void Change(Row& row, int direction);
    std::string ValueText(const Row& row) const;
    void SaveSettings();

    Rml::ElementDocument* document_ = nullptr;
    std::unique_ptr<Ps5Config> config_;
    std::vector<Game> games_;
    int game_ = 0;
    bool settings_tab_ = false;
    struct Page {
        std::string title;
        std::vector<Row> rows;
    };
    std::vector<Page> pages_;
    int page_ = 0;
    int row_ = 0;
    bool in_rows_ = false;
    bool settings_changed_ = false;
    std::string message_;
    std::string selected_game_;
    int shown_minute_ = -1;
};

// The name and cover the menu keeps for a game file (covers/), for the loading screen; the file's name and Lichii's
// placeholder when it has none.
void LichiiGameCard(const std::string& path, std::string& title, std::string& cover);

