// SPDX-License-Identifier: GPL-3.0-or-later
#include "lichii_menu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <string_view>

#include <sys/stat.h>

#include <RmlUi/Core.h>

#include "common/settings.h"
#include "metadata_bridge.h"
#include "native_directory.h"
#include "ps5_config.h"
#include "storage_paths.h"

namespace {

struct SettingName {
    const char* setting;
    const char* name;
    const char* description;
};
struct ChoiceName {
    u32 enum_index;
    u32 value;
    const char* name;
};
#include "setting_names.inc"

// Where the games are: the earlier PS5_Lichii port's folder (read only) and this build's own.
constexpr const char* kGameRoots[] = {"/data/lichii/roms", "/data/lichii-new/roms"};
constexpr const char* kPlaceholderCover = "icons/lichii-cover.tga";

// The settings pages, as the desktop settings window groups them.
struct PageSpec {
    const char* title;
    std::vector<Settings::Category> categories;
};
const std::vector<PageSpec> kPages = {
    {"Graphics", {Settings::Category::Renderer}},
    {"Advanced graphics", {Settings::Category::RendererAdvanced, Settings::Category::RendererHacks}},
    {"CPU", {Settings::Category::Cpu, Settings::Category::Core}},
    {"System", {Settings::Category::System}},
    {"Audio", {Settings::Category::Audio, Settings::Category::SystemAudio}},
    {"Applets", {Settings::Category::LibraryApplet}},
};

// Settings that mean nothing on the console: another graphics API or GPU, desktop display modes, NVIDIA's and
// RDNA 4's upscalers, frame generation's desktop tuning, fastmem (no host MMU emulation here), the audio
// devices (the PS5 sink is the only one) and the CPU backend (Dynarmic is the only one).
const std::set<std::string_view> kNotOnConsole = {
    "renderer_backend", "vulkan_device", "fullscreen_mode", "hdr_mode", "hdr_swapchain", "hdr_reference_white",
    "hdr_peak_luminance", "game_dlss_network", "nvidia_dlss", "nvidia_dlss_quality", "nvidia_dlss_preset", "amd_fsr4",
    "enable_compute_pipelines", "renderer_force_max_clock", "frame_gen_flow_scale_auto", "frame_gen_flow_scale",
    "frame_gen_queue_target", "frame_gen_dump_flow", "cpuopt_unsafe_host_mmu", "sink_id", "audio_output_device_id", "audio_input_device_id",
    "cpu_backend",
};

std::string Escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\n': out += "<br/>"; break;
        default: out += c;
        }
    }
    return out;
}

std::string Trimmed(std::string name) {
    while (!name.empty() && (name.back() == ':' || name.back() == ' ')) {
        name.pop_back();
    }
    return name;
}

bool IsFile(const std::string& path, off_t* size = nullptr) {
    struct stat info{};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        return false;
    }
    if (size) {
        *size = info.st_size;
    }
    return true;
}

bool IsGameFile(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return name.ends_with(".nup") || name.ends_with(".nsp") || name.ends_with(".xci");
}

std::string Format(std::string name) {
    const auto dot = name.find_last_of('.');
    std::string format = dot == std::string::npos ? std::string{} : name.substr(dot + 1);
    std::transform(format.begin(), format.end(), format.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return format;
}

uint32_t HashPath(const std::string& path) {
    uint32_t hash = 2166136261u;
    for (const unsigned char c : path) {
        hash = (hash ^ c) * 16777619u;
    }
    return hash;
}

void SetInner(Rml::ElementDocument* document, const char* id, const std::string& rml) {
    if (auto* element = document->GetElementById(id)) {
        element->SetInnerRML(rml);
    }
}

void SetClass(Rml::ElementDocument* document, const char* id, const char* name, bool on) {
    if (auto* element = document->GetElementById(id)) {
        element->SetClass(name, on);
    }
}

std::string Hint(const char* icon, const char* text) {
    return std::string{"<span class=\"hint\"><img src=\"icons/"} + icon + "\" width=\"32\" height=\"32\"/>" +
           Escape(text) + "</span>";
}

} // namespace

LichiiMenu::LichiiMenu() = default;
LichiiMenu::~LichiiMenu() = default;

bool LichiiMenu::Initialize(Rml::ElementDocument* document, const std::string& launch_error) {
    document_ = document;
    if (!document_) {
        return false;
    }
    config_ = std::make_unique<Ps5Config>(); // (Lichii's config.ini: what the settings below show and change)
    message_ = launch_error.empty() ? std::string{} : "The game could not start: " + launch_error;
    LoadGames();
    BuildPages();
    ShowTab();
    return true;
}

void LichiiMenu::Shutdown() {
    SaveSettings();
    document_ = nullptr;
}

void LichiiMenu::LoadGames() {
    games_.clear();
    const std::string covers = Eden::CoversDir();
    (void)mkdir(Eden::kDataDir, 0777);
    (void)mkdir(covers.c_str(), 0777);
    std::vector<std::string> files;
    for (const char* root : kGameRoots) {
        std::error_code error;
        for (const auto& entry : Eden::ReadNativeDirectory(root, error)) {
            const std::string name = entry.path().filename().string();
            if (name == "." || name == "..") {
                continue;
            }
            const std::string path = std::string{root} + "/" + name;
            if (IsGameFile(name) && IsFile(path)) {
                files.push_back(path);
                continue;
            }
            // (a game in a folder of its own: roms/game/game.nup)
            std::error_code inner;
            for (const auto& child : Eden::ReadNativeDirectory(path, inner)) {
                const std::string file = path + "/" + child.path().filename().string();
                if (IsGameFile(file) && IsFile(file)) {
                    files.push_back(file);
                }
            }
        }
    }
    for (const auto& path : files) {
        Game game{.path = path};
        off_t bytes = 0;
        IsFile(path, &bytes);
        char size[32];
        std::snprintf(size, sizeof(size), bytes >= (off_t{1} << 30) ? "%.1f GB" : "%.0f MB",
                      bytes >= (off_t{1} << 30) ? double(bytes) / double(1u << 30) : double(bytes) / double(1u << 20));
        game.meta = Format(path) + "   /   " + size;
        // The name and icon, read from the game once and kept in covers/ (a .tga and its .title).
        char stem[16];
        std::snprintf(stem, sizeof(stem), "/%08x", HashPath(path));
        const std::string cover = covers + stem + ".tga";
        const std::string title_file = covers + stem + ".title";
        std::ifstream cached(title_file);
        if (!(cached && std::getline(cached, game.title))) {
            char title[513]{};
            const int found =
                eden_extract_game_metadata(path.c_str(), "/data/lichii/keys", cover.c_str(), title, sizeof(title));
            if (found & EDEN_METADATA_TITLE) {
                game.title = title;
            }
            std::ofstream(title_file) << game.title << '\n';
        }
        if (game.title.empty()) {
            const auto slash = path.find_last_of('/');
            const auto dot = path.find_last_of('.');
            game.title = path.substr(slash + 1, dot - slash - 1);
        }
        game.cover = IsFile(cover) ? cover : kPlaceholderCover;
        games_.push_back(std::move(game));
    }
    std::sort(games_.begin(), games_.end(), [](const Game& a, const Game& b) { return a.title < b.title; });
    // The game played last comes first in focus.
    std::ifstream last(std::string{Eden::kDataDir} + "/last-game.txt");
    std::string last_path;
    if (last && std::getline(last, last_path)) {
        for (std::size_t i = 0; i < games_.size(); ++i) {
            if (games_[i].path == last_path) {
                game_ = static_cast<int>(i);
            }
        }
    }
}

void LichiiMenu::BuildPages() {
    std::map<std::string_view, const SettingName*> names;
    for (const auto& name : kSettingNames) {
        names.emplace(name.setting, &name); // (the first, where the table names a setting twice)
    }
    pages_.clear();
    for (const auto& spec : kPages) {
        Page page{.title = spec.title};
        for (const auto category : spec.categories) {
            for (auto* setting : Settings::values.linkage.by_category[category]) {
                const std::string& label = setting->GetLabel();
                const auto named = names.find(label);
                if (named == names.end() || kNotOnConsole.contains(label) || !setting->Save()) {
                    continue;
                }
                Row row{.setting = setting, .name = Trimmed(named->second->name),
                        .description = named->second->description};
                if (setting->IsEnum()) {
                    for (const auto& choice : kChoiceNames) {
                        if (choice.enum_index == setting->EnumIndex()) {
                            row.choices.emplace_back(choice.value, choice.name);
                        }
                    }
                    if (label == "frame_gen_type") {
                        // Lossless Scaling's needs its Windows library and NVIDIA's its GPU: neither is the console's.
                        std::erase_if(row.choices, [](const auto& choice) {
                            return choice.first == static_cast<uint32_t>(Settings::FrameGenType::Lsfg) ||
                                   choice.first == static_cast<uint32_t>(Settings::FrameGenType::NvidiaDlssG);
                        });
                    }
                    if (row.choices.empty()) {
                        continue; // (an enum the desktop window lets fill itself in, such as VSync: not offered)
                    }
                } else if (setting->TypeId() != "bool" && !setting->Ranged()) {
                    continue; // (text, and numbers without a range: the desktop window's free fields)
                }
                page.rows.push_back(std::move(row));
            }
        }
        if (!page.rows.empty()) {
            pages_.push_back(std::move(page));
        }
    }
}

std::string LichiiMenu::ValueText(const Row& row) const {
    const auto* setting = row.setting;
    if (setting->TypeId() == "bool") {
        return setting->ToString() == "true" ? "On" : "Off";
    }
    if (setting->IsEnum()) {
        const auto value = static_cast<uint32_t>(std::stoul(setting->ToString()));
        for (const auto& [choice, name] : row.choices) {
            if (choice == value) {
                return name;
            }
        }
        return setting->Canonicalize();
    }
    std::string text = setting->ToString();
    if (setting->IsFloatingPoint()) {
        char rounded[32];
        std::snprintf(rounded, sizeof(rounded), "%.2f", std::stod(text));
        text = rounded;
    }
    if (setting->Specialization() & Settings::Specialization::Percentage) {
        text += "%";
    }
    return text;
}

void LichiiMenu::Change(Row& row, int direction) {
    auto* setting = row.setting;
    if (setting->TypeId() == "bool") {
        setting->LoadString(setting->ToString() == "true" ? "false" : "true");
    } else if (setting->IsEnum()) {
        const auto value = static_cast<uint32_t>(std::stoul(setting->ToString()));
        int index = 0;
        for (std::size_t i = 0; i < row.choices.size(); ++i) {
            if (row.choices[i].first == value) {
                index = static_cast<int>(i);
            }
        }
        const int count = static_cast<int>(row.choices.size());
        index = ((index + direction) % count + count) % count;
        setting->LoadString(std::to_string(row.choices[index].first));
    } else if (setting->GetLabel() == "frame_gen_target_rate") {
        // The rates a console display runs at, not every number up to 240: 0 fills by the multiplier instead.
        static constexpr std::array<long, 3> rates{0, 60, 120};
        const long value = std::stol(setting->ToString());
        std::size_t index = 0;
        for (std::size_t i = 0; i < rates.size(); ++i) {
            if (rates[i] <= value) {
                index = i;
            }
        }
        const auto count = static_cast<long>(rates.size());
        index = static_cast<std::size_t>(((static_cast<long>(index) + direction) % count + count) % count);
        setting->LoadString(std::to_string(rates[index]));
    } else {
        const double low = std::stod(setting->MinVal());
        const double high = std::stod(setting->MaxVal());
        const double value = std::stod(setting->ToString());
        double step = setting->IsFloatingPoint() ? (high - low) / 20.0 : 1.0;
        if (!setting->IsFloatingPoint()) {
            if (setting->Specialization() & Settings::Specialization::Percentage) {
                step = 5;
            } else if (high - low > 200) {
                step = std::max(1.0, std::round((high - low) / 100.0));
            }
        }
        const double next = std::clamp(value + direction * step, low, high);
        char text[48];
        if (setting->IsFloatingPoint()) {
            std::snprintf(text, sizeof(text), "%f", next);
        } else {
            std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(std::llround(next)));
        }
        setting->LoadString(text);
    }
    settings_changed_ = true;
}

void LichiiMenu::SaveSettings() {
    if (settings_changed_ && config_) {
        config_->SaveAllValues();
        settings_changed_ = false;
    }
}

void LichiiMenu::ShowTab() {
    SetClass(document_, "tab-games", "active", !settings_tab_);
    SetClass(document_, "tab-settings", "active", settings_tab_);
    SetClass(document_, "games-view", "hidden", settings_tab_);
    SetClass(document_, "settings-view", "hidden", !settings_tab_);
    if (settings_tab_) {
        ShowSettings();
    } else {
        ShowGames();
    }
    ShowHints();
}

void LichiiMenu::ShowGames() {
    SetClass(document_, "empty", "hidden", !games_.empty());
    SetInner(document_, "message", Escape(message_));
    if (games_.empty()) {
        SetInner(document_, "carousel-row", "");
        SetInner(document_, "game-title", "");
        SetInner(document_, "game-meta", "");
        return;
    }
    game_ = std::clamp(game_, 0, static_cast<int>(games_.size()) - 1);
    // The carousel: cards 300 px wide with 28 px between them from the left edge, five across; it scrolls once the
    // focus passes the fourth.
    constexpr int kCard = 300, kGap = 28, kLeft = 160;
    const int first = std::max(0, game_ - 3);
    std::string rml;
    for (int i = 0; i < static_cast<int>(games_.size()); ++i) {
        const int left = kLeft + (i - first) * (kCard + kGap);
        if (left < -kCard || left > 1920) {
            continue;
        }
        const auto& game = games_[i];
        rml += "<div class=\"card" + std::string{i == game_ ? " selected" : ""} + "\" style=\"left: " +
               std::to_string(left) + "px;\"><img class=\"cover\" src=\"" + Escape(game.cover) +
               "\" width=\"256\" height=\"256\"/><span class=\"card-title\">" + Escape(game.title) + "</span></div>";
    }
    SetInner(document_, "carousel-row", rml);
    SetInner(document_, "game-title", Escape(games_[game_].title));
    SetInner(document_, "game-meta", Escape(games_[game_].meta));
}

void LichiiMenu::ShowSettings() {
    std::string categories;
    for (int i = 0; i < static_cast<int>(pages_.size()); ++i) {
        std::string classes = "category";
        if (i == page_) {
            classes += in_rows_ ? " current" : " focused";
        }
        categories += "<div class=\"" + classes + "\">" + Escape(pages_[i].title) + "</div>";
    }
    SetInner(document_, "categories", categories);
    if (pages_.empty()) {
        SetInner(document_, "rows", "");
        SetInner(document_, "description", "");
        return;
    }
    auto& rows = pages_[page_].rows;
    row_ = std::clamp(row_, 0, static_cast<int>(rows.size()) - 1);
    // Eleven rows show at once; the list scrolls to keep the focused one in view.
    constexpr int kVisible = 11;
    const int first = std::clamp(row_ - kVisible / 2, 0, std::max(0, static_cast<int>(rows.size()) - kVisible));
    std::string rml;
    for (int i = first; i < std::min<int>(first + kVisible, static_cast<int>(rows.size())); ++i) {
        const bool focused = in_rows_ && i == row_;
        rml += "<div class=\"row" + std::string{focused ? " focused" : ""} + "\"><span class=\"row-name\">" +
               Escape(rows[i].name) + "</span><span class=\"row-value\">" +
               (focused ? "&lt;  " + Escape(ValueText(rows[i])) + "  &gt;" : Escape(ValueText(rows[i]))) +
               "</span></div>";
    }
    SetInner(document_, "rows", rml);
    SetInner(document_, "page-title", Escape(pages_[page_].title));
    std::string position = std::to_string(rows.size()) + " settings";
    if (in_rows_) {
        position = std::to_string(row_ + 1) + " / " + std::to_string(rows.size());
    }
    SetInner(document_, "page-position", position);
    const std::string description = in_rows_ ? rows[row_].description
                                             : "Lichii's settings, saved in config.ini. Changes apply to the next game.";
    SetInner(document_, "description", Escape(description));
}

void LichiiMenu::ShowHints() {
    std::string hints;
    if (!settings_tab_) {
        if (!games_.empty()) {
            hints += Hint("cross.tga", "Play");
        }
        hints += Hint("leftright-mono.tga", "Browse");
        hints += Hint("r1-mono.tga", "Settings");
    } else if (!in_rows_) {
        hints += Hint("cross.tga", "Open");
        hints += Hint("updown-mono.tga", "Choose");
        hints += Hint("l1-mono.tga", "Games");
    } else {
        hints += Hint("leftright-mono.tga", "Change");
        hints += Hint("square-mono.tga", "Default");
        hints += Hint("circle.tga", "Back");
    }
    SetInner(document_, "hints", hints);
}

void LichiiMenu::HandleInput(const radio_input_event_t& event) {
    if (!event.pressed || !document_) {
        return;
    }
    switch (event.key) {
    case RADIO_INPUT_L1:
    case RADIO_INPUT_R1:
        if (settings_tab_ == (event.key == RADIO_INPUT_R1)) {
            return;
        }
        settings_tab_ = event.key == RADIO_INPUT_R1;
        in_rows_ = false;
        SaveSettings();
        ShowTab();
        return;
    case RADIO_INPUT_OPTIONS:
        settings_tab_ = !settings_tab_;
        in_rows_ = false;
        SaveSettings();
        ShowTab();
        return;
    default:
        break;
    }
    if (!settings_tab_) {
        if (event.key == RADIO_INPUT_LEFT && game_ > 0) {
            --game_;
        } else if (event.key == RADIO_INPUT_RIGHT && game_ + 1 < static_cast<int>(games_.size())) {
            ++game_;
        } else if (event.key == RADIO_INPUT_CROSS && !games_.empty()) {
            selected_game_ = games_[game_].path;
            std::ofstream(std::string{Eden::kDataDir} + "/last-game.txt") << selected_game_ << '\n';
            SaveSettings();
            return;
        }
        ShowGames();
        return;
    }
    if (!in_rows_) {
        if (event.key == RADIO_INPUT_UP && page_ > 0) {
            --page_;
        } else if (event.key == RADIO_INPUT_DOWN && page_ + 1 < static_cast<int>(pages_.size())) {
            ++page_;
        } else if ((event.key == RADIO_INPUT_CROSS || event.key == RADIO_INPUT_RIGHT) && !pages_.empty()) {
            in_rows_ = true;
            row_ = 0;
        } else if (event.key == RADIO_INPUT_CIRCLE) {
            settings_tab_ = false;
            SaveSettings();
            ShowTab();
            return;
        }
    } else {
        auto& rows = pages_[page_].rows;
        if (event.key == RADIO_INPUT_UP && row_ > 0) {
            --row_;
        } else if (event.key == RADIO_INPUT_DOWN && row_ + 1 < static_cast<int>(rows.size())) {
            ++row_;
        } else if (event.key == RADIO_INPUT_LEFT) {
            Change(rows[row_], -1);
        } else if (event.key == RADIO_INPUT_RIGHT || event.key == RADIO_INPUT_CROSS) {
            Change(rows[row_], +1);
        } else if (event.key == RADIO_INPUT_SQUARE) {
            rows[row_].setting->LoadString(rows[row_].setting->DefaultToString());
            settings_changed_ = true;
        } else if (event.key == RADIO_INPUT_CIRCLE) {
            in_rows_ = false;
            SaveSettings();
        }
    }
    ShowSettings();
    ShowHints();
}

void LichiiMenu::Poll() {
    if (!document_) {
        return;
    }
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    const int minute = local.tm_hour * 60 + local.tm_min;
    if (minute != shown_minute_) {
        shown_minute_ = minute;
        char clock[8];
        std::snprintf(clock, sizeof(clock), "%02d:%02d", local.tm_hour, local.tm_min);
        SetInner(document_, "clock", clock);
    }
}

void LichiiGameCard(const std::string& path, std::string& title, std::string& cover) {
    char stem[16];
    std::snprintf(stem, sizeof(stem), "/%08x", HashPath(path));
    const std::string covers = Eden::CoversDir();
    std::ifstream cached(covers + stem + ".title");
    if (!(cached && std::getline(cached, title)) || title.empty()) {
        const auto slash = path.find_last_of('/');
        const auto dot = path.find_last_of('.');
        title = path.substr(slash + 1, dot == std::string::npos ? std::string::npos : dot - slash - 1);
    }
    cover = IsFile(covers + stem + ".tga") ? covers + stem + ".tga" : std::string{kPlaceholderCover};
}

