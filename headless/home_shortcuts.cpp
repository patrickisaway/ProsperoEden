// SPDX-License-Identifier: GPL-3.0-or-later
// Home screen shortcuts (home_shortcuts.h).
//
// ShadowMountPlus's API follows PS5 RetroArch's Game Forwarder (src/ps5_forwarders.cpp, by Mihawk),
// which follows ShadowMountPlus's docs/api.md (1.7): every call a POST of one JSON object, every
// answer a JSON object whose "status" is 0 on success, else an errno with "error" and, when busy,
// "error_reason". Removing a manual source does not uninstall its title, and uninstalling keeps the
// source, which a later scan installs again: a shortcut leaves the list before it is uninstalled.
#include "home_shortcuts.h"

#include "forwarder/forwarder.h"
#include "remote/http.h"
#include "storage_paths.h"
#include "pe/gfx/image.hpp"

#include <miniz.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern "C" {
int sceNetSocket(const char* name, int domain, int type, int protocol);
int sceNetSocketClose(int socket);
int sceNetConnect(int socket, const void* address, std::uint32_t address_length);
int sceNetSend(int socket, const void* data, std::size_t length, int flags);
int sceNetSetsockopt(int socket, int level, int option, const void* value, std::uint32_t size);
}

namespace Eden::Shortcuts {
namespace {

using Json = nlohmann::json;

constexpr const char* kHomebrew = "/data/homebrew";
constexpr const char* kShadowMount = "http://127.0.0.1:10101";
constexpr const char* kSelfId = "PPSA99008";
constexpr int kIconSize = 512;

// ---- files ------------------------------------------------------------------------------------

// What is at a path: 0 nothing, 1 a file, 2 a folder. lstat is not used: on the console, in
// ProsperoEden's process, it answered that no shortcut folder existed while /data/homebrew listed
// them, so no shortcut was ever found (none refreshed, removed or recognised in the Library). stat
// answers as the rest of the app relies on; open and opendir decide when even it does not.
int Kind(const std::string& path, dev_t* device = nullptr) {
    struct stat info {};
    if (stat(path.c_str(), &info) == 0) {
        if (device) *device = info.st_dev;
        return S_ISDIR(info.st_mode) ? 2 : 1;
    }
    if (DIR* dir = opendir(path.c_str())) {
        closedir(dir);
        return 2;
    }
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}
bool Exists(const std::string& path) { return Kind(path) != 0; }

std::string ReadFile(const std::string& path, std::size_t limit) {
    std::string out;
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return out;
    char buffer[16384];
    ssize_t got;
    while (out.size() < limit && (got = read(fd, buffer, sizeof buffer)) > 0)
        out.append(buffer, static_cast<std::size_t>(got));
    close(fd);
    return out;
}

// Whole, or not at all: written beside, then renamed over.
bool WriteFile(const std::string& path, const void* data, std::size_t size) {
    const std::string temporary = path + ".part";
    const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd < 0) return false;
    std::size_t done = 0;
    while (done < size) {
        const ssize_t wrote = write(fd, static_cast<const char*>(data) + done, size - done);
        if (wrote <= 0) break;
        done += static_cast<std::size_t>(wrote);
    }
    const bool ok = close(fd) == 0 && done == size && rename(temporary.c_str(), path.c_str()) == 0;
    if (!ok) unlink(temporary.c_str());
    return ok;
}
bool WriteFile(const std::string& path, const std::string& data) {
    return WriteFile(path, data.data(), data.size());
}

bool CopyFile(const std::string& from, const std::string& to) {
    const std::string data = ReadFile(from, 64u << 20);
    return !data.empty() && WriteFile(to, data);
}

// A shortcut's folder and what is in it; no other file system is entered.
void RemoveTree(const std::string& path) {
    dev_t top = 0;
    if (Kind(path, &top) != 2) return;
    std::vector<std::string> names;
    if (DIR* dir = opendir(path.c_str())) {
        while (const dirent* entry = readdir(dir))
            if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0)
                names.emplace_back(entry->d_name);
        closedir(dir);
    }
    for (const auto& name : names) {
        const std::string child = path + '/' + name;
        dev_t device = 0;
        const int kind = Kind(child, &device);
        if (kind == 1)
            unlink(child.c_str());
        else if (kind == 2 && (device == top || device == 0 || top == 0))
            RemoveTree(child);
    }
    rmdir(path.c_str());
}

// ---- ids --------------------------------------------------------------------------------------

std::string IdOf(int number) {
    char id[FORWARDER_ID_SIZE];
    std::snprintf(id, sizeof id, "PPSA%05d", number);
    return id;
}
std::string FolderOf(const std::string& id) { return std::string{kHomebrew} + '/' + id; }

bool InRange(const std::string& id) {
    if (!forwarder_valid_id(id.c_str(), id.size()) || id.compare(0, 4, "PPSA") != 0) return false;
    const int number = std::atoi(id.c_str() + 4);
    return number >= FORWARDER_FIRST_NUMBER && number <= FORWARDER_LAST_NUMBER;
}
// A folder of the range holding shortcut.json: made here.
bool IsShortcut(const std::string& id) {
    return InRange(id) && Exists(FolderOf(id) + "/shortcut.json");
}

// ---- ShadowMountPlus --------------------------------------------------------------------------

int Collect(void* user, const void* data, std::size_t size) {
    auto* out = static_cast<std::string*>(user);
    if (out->size() + size > (16u << 20)) return 0;
    out->append(static_cast<const char*>(data), size);
    return 1;
}

// One call: its answer, or a discarded value when none came (why says what happened).
Json Call(const char* route, const std::string& body, std::string* why = nullptr) {
    const std::string url = std::string{kShadowMount} + route;
    std::string reply;
    remote_http_request request{};
    request.url = url.c_str();
    request.timeout_ms = 20000; // the game list reads app.db
    request.method = "POST";
    request.body = body.data();
    request.body_size = body.size();
    request.content_type = "application/json";
    request.sink = Collect;
    request.user = &reply;
    remote_http_result result{};
    const bool arrived = remote_http_run(&request, &result) == 0;
    Json answer = arrived ? Json::parse(reply, nullptr, false) : Json(Json::value_t::discarded);
    if (why != nullptr) {
        if (!arrived)
            *why = result.error[0] != '\0' ? result.error : "no connection";
        else if (!answer.is_object())
            *why = "the answer (" + std::to_string(reply.size()) + " bytes, HTTP " +
                   std::to_string(result.status) + ") is not JSON";
        else
            why->clear();
    }
    return answer;
}

// A field of an answer as text, or fallback when it is missing or not text.
std::string Text(const Json& object, const char* key, const std::string& fallback = {}) {
    if (!object.is_object()) return fallback;
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : fallback;
}

bool Succeeded(const Json& answer) {
    return answer.is_object() && answer.contains("status") && answer["status"].is_number_integer() &&
           answer["status"].get<long long>() == 0;
}

std::string Failure(const Json& answer) {
    if (!answer.is_object()) return "no answer";
    const std::string error = Text(answer, "error", "error");
    const std::string reason = Text(answer, "error_reason");
    return reason.empty() ? error : error + " (" + reason + ")";
}

std::string PathBody(const std::string& id) {
    return Json{{"path", FolderOf(id)}}.dump();
}

struct Known {
    bool answers = false;
    std::string why;
    std::set<std::string> titles;    // every title ShadowMountPlus knows
    std::set<std::string> installed; // of those, the installed ones
};

Known AskKnown() {
    Known out;
    const Json version = Call("/api/v1/version", "{}", &out.why);
    if (!Succeeded(version)) {
        if (out.why.empty()) out.why = Failure(version);
        return out;
    }
    const Json games = Call("/api/v1/games", R"({"include_size":false})", &out.why);
    if (!Succeeded(games) || !games.contains("games") || !games["games"].is_array()) {
        out.why = "ShadowMountPlus " + Text(version, "shadowmount_version") +
                  " did not list its games: " + (out.why.empty() ? Failure(games) : out.why);
        return out;
    }
    out.answers = true;
    out.why.clear();
    for (const Json& game : games["games"]) {
        const std::string id = Text(game, "title_id");
        if (id.empty()) continue;
        out.titles.insert(id);
        const auto installed = game.find("installed");
        if (installed != game.end() && installed->is_boolean() && installed->get<bool>()) out.installed.insert(id);
    }
    return out;
}

// ---- what a shortcut holds -------------------------------------------------------------------

// The shortcut's param.json: ProsperoEden's own, with this shortcut's id and name. ProsperoEden
// runs inside the shortcut's app (forwarder/tile.c), so the shortcut asks the system for what
// ProsperoEden asks: its memory (kernel.flexibleMemorySize), the large direct memory pool and
// 120 Hz output (attribute3) and its download data. The values of 1.005 stand in when its own
// param.json cannot be read.
std::string ParamJson(const std::string& id, const std::string& name) {
    const std::string number = id.substr(4);
    Json own = Json::parse(ReadFile(AppFile("sce_sys/param.json"), 65536), nullptr, false);
    if (!own.is_object()) own = Json::object();
    const auto copied = [&](const char* key, Json fallback) {
        const auto found = own.find(key);
        // A parsed number is unsigned where the fallback is signed: numbers match numbers.
        const bool same = found != own.end() &&
                          (fallback.is_number_integer() ? found->is_number_integer() : found->type() == fallback.type());
        return same ? *found : fallback;
    };
    Json kernel = copied("kernel", Json{{"flexibleMemorySize", 335544320}});
    if (!kernel.contains("flexibleMemorySize") || !kernel["flexibleMemorySize"].is_number_integer())
        kernel["flexibleMemorySize"] = 335544320;
    Json param = {
        {"ageLevel", {{"default", 0}}},
        {"applicationCategoryType", 0},
        {"applicationDrmType", "free"},
        {"attribute", copied("attribute", 0)},
        {"attribute2", copied("attribute2", 0)},
        {"attribute3", copied("attribute3", 4456512)},
        {"conceptId", number},
        {"contentBadgeType", 1},
        {"contentId", "UP9000-" + id + "_00-PESHORTCUT0" + number},
        {"contentVersion", copied("contentVersion", "01.000.000")},
        {"downloadDataSize", copied("downloadDataSize", 256)},
        {"gameIntent", {{"permittedIntents", Json::array({{{"intentType", "launchActivity"}}})}}},
        {"kernel", kernel},
        {"localizedParameters", {{"defaultLanguage", "en-US"}, {"en-US", {{"titleName", name}}}}},
        {"masterVersion", "01.00"},
        {"pubtools", {{"creationDate", "2026-11-30 00:00:00"}, {"loudnessSnd0", "-28.00"}, {"toolVersion", "2.00"}}},
        {"requiredSystemSoftwareVersion", "0x0000000000000000"},
        {"sdkVersion", "0x0000000000000000"},
        {"titleId", id},
        {"versionFileUri", ""},
    };
    return param.dump(2) + "\n";
}

// forward.txt: one argument a line, as forwarder/launch.c reads it.
std::string ForwardText(const std::string& rom) {
    return "--rom\n" + rom + "\n--exit-after-game\n";
}

// The cover as a 512x512 PNG: its middle square, scaled. Empty when it cannot be read.
std::string IconFromCover(const std::string& cover) {
    pe::gfx::Image image;
    if (cover.empty() || !pe::gfx::load_image(cover, &image) || image.empty()) return {};
    const int side = std::min(image.width, image.height);
    const float x0 = static_cast<float>(image.width - side) * 0.5f;
    const float y0 = static_cast<float>(image.height - side) * 0.5f;
    const float step = static_cast<float>(side) / kIconSize;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kIconSize) * kIconSize * 3);
    const auto at = [&](int x, int y, int channel) {
        x = std::clamp(x, 0, image.width - 1);
        y = std::clamp(y, 0, image.height - 1);
        return static_cast<float>(image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4 + channel]);
    };
    for (int y = 0; y < kIconSize; ++y)
        for (int x = 0; x < kIconSize; ++x) {
            // Bilinear, at the middle of the pixel; transparency is drawn over black.
            const float sx = x0 + (static_cast<float>(x) + 0.5f) * step - 0.5f;
            const float sy = y0 + (static_cast<float>(y) + 0.5f) * step - 0.5f;
            const int ix = static_cast<int>(sx < 0.0f ? sx - 1.0f : sx);
            const int iy = static_cast<int>(sy < 0.0f ? sy - 1.0f : sy);
            const float fx = sx - static_cast<float>(ix), fy = sy - static_cast<float>(iy);
            const auto sample = [&](int channel) {
                const float top = at(ix, iy, channel) * (1.0f - fx) + at(ix + 1, iy, channel) * fx;
                const float bottom = at(ix, iy + 1, channel) * (1.0f - fx) + at(ix + 1, iy + 1, channel) * fx;
                return top * (1.0f - fy) + bottom * fy;
            };
            const float alpha = sample(3) / 255.0f;
            for (int channel = 0; channel < 3; ++channel)
                pixels[(static_cast<std::size_t>(y) * kIconSize + x) * 3 + channel] =
                    static_cast<std::uint8_t>(std::clamp(sample(channel) * alpha + 0.5f, 0.0f, 255.0f));
        }
    std::size_t length = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(pixels.data(), kIconSize, kIconSize, 3, &length,
                                                           MZ_DEFAULT_LEVEL, MZ_FALSE);
    if (png == nullptr) return {};
    std::string out(static_cast<const char*>(png), length);
    mz_free(png);
    return out;
}

// ---- the cleaner ------------------------------------------------------------------------------

struct NetAddress {
    std::uint8_t length;
    std::uint8_t family;
    std::uint16_t port;
    std::uint32_t address;
    std::uint16_t virtual_port;
    std::uint8_t zero[6];
};

std::atomic<bool> cleaner_sent{false};

// The package's launch payload with ProsperoEden's own id in its slot, sent to the loader: it
// waits for ProsperoEden to close, then finishes every removal that waits (forwarder/launch.c).
// Once a process: one cleaner finishes every marker it finds.
bool SendCleaner() {
    if (cleaner_sent.exchange(true)) return true;
    std::string payload = ReadFile(AppFile("forwarder/launch.elf"), 8u << 20);
    const std::string marker = FORWARDER_SLOT_MARKER;
    const std::size_t slot = payload.find(marker);
    if (payload.empty() || slot == std::string::npos || payload.find(marker, slot + 1) != std::string::npos) {
        cleaner_sent = false;
        return false;
    }
    std::fill_n(payload.begin() + static_cast<std::ptrdiff_t>(slot), marker.size(), '\0');
    std::copy_n(kSelfId, std::strlen(kSelfId), payload.begin() + static_cast<std::ptrdiff_t>(slot));
    constexpr std::uint16_t port = 9021;
    const NetAddress loader{sizeof(NetAddress), 2, static_cast<std::uint16_t>((port << 8) | (port >> 8)),
                            0x0100007f, 0, {0}};
    const int socket = sceNetSocket("prosperoeden_shortcuts", 2, 1, 6);
    bool sent = false;
    if (socket >= 0) {
        const int timeout_us = 5000000;
        for (const int option : {0x1105, 0x1106, 0x1109})
            (void)sceNetSetsockopt(socket, 0xffff, option, &timeout_us, sizeof(timeout_us));
        if (sceNetConnect(socket, &loader, sizeof(loader)) >= 0) {
            std::size_t done = 0;
            while (done < payload.size()) {
                const int moved = sceNetSend(socket, payload.data() + done, payload.size() - done, 0);
                if (moved <= 0) break;
                done += static_cast<std::size_t>(moved);
            }
            sent = done == payload.size();
        }
        (void)sceNetSocketClose(socket);
    }
    if (!sent) cleaner_sent = false;
    std::fprintf(stderr, "[shortcuts] cleaner payload %s\n", sent ? "sent to the loader" : "could not be sent");
    return sent;
}

} // namespace

std::string Find(const std::string& rom) {
    if (rom.empty() || !FilesystemAccess()) return {};
    for (int number = FORWARDER_FIRST_NUMBER; number <= FORWARDER_LAST_NUMBER; ++number) {
        const std::string id = IdOf(number);
        // One waiting for its removal counts too: making it again takes the removal back instead of
        // putting a second tile for the game on the home screen.
        if (!IsShortcut(id)) continue;
        const Json about = Json::parse(ReadFile(FolderOf(id) + "/shortcut.json", 65536), nullptr, false);
        if (Text(about, "rom") == rom) return id;
    }
    return {};
}

Result Create(const std::string& name, const std::string& rom, const std::string& cover) {
    Result result;
    if (!FilesystemAccess()) {
        result.outcome = Outcome::no_access;
        return result;
    }
    const std::string forwarder = AppFile("forwarder");
    if (!FileExists(forwarder + "/eboot.bin") || !FileExists(forwarder + "/launch.elf")) {
        result.outcome = Outcome::no_package;
        result.detail = forwarder + " is incomplete";
        return result;
    }
    if (const std::string existing = Find(rom); !existing.empty()) {
        result.id = existing;
        const std::string marker = FolderOf(existing) + "/remove.pending";
        if (Exists(marker) && unlink(marker.c_str()) != 0) {
            result.outcome = Outcome::write_failed;
            result.detail = marker + ": " + std::strerror(errno);
        }
        std::fprintf(stderr, "[shortcuts] create for %s: %s already there\n", rom.c_str(), existing.c_str());
        return result;
    }
    const Known known = AskKnown();
    if (!known.answers) {
        result.outcome = Outcome::no_shadowmount;
        result.detail = known.why;
        return result;
    }
    // An id no folder has and ShadowMountPlus knows nowhere.
    for (int number = FORWARDER_FIRST_NUMBER; number <= FORWARDER_LAST_NUMBER && result.id.empty(); ++number) {
        const std::string candidate = IdOf(number);
        if (!Exists(FolderOf(candidate)) && !known.titles.count(candidate)) result.id = candidate;
    }
    if (result.id.empty()) {
        result.outcome = Outcome::no_ids;
        return result;
    }
    // One line, at most 128 bytes, as the home screen shows a name.
    std::string title;
    for (const unsigned char ch : name)
        if (ch >= 32 && ch != 127) title += static_cast<char>(ch);
    if (title.size() > 128) {
        title.resize(128);
        while (!title.empty() && (static_cast<unsigned char>(title.back()) & 0xC0) == 0x80) title.pop_back();
        if (!title.empty() && static_cast<unsigned char>(title.back()) >= 0xC0) title.pop_back();
    }
    if (title.empty()) title = "ProsperoEden";

    const std::string folder = FolderOf(result.id);
    const std::string icon = IconFromCover(cover);
    // shortcut.json last: a folder without it is no shortcut.
    bool made = mkdir(folder.c_str(), 0777) == 0 && mkdir((folder + "/sce_sys").c_str(), 0777) == 0 &&
                mkdir((folder + "/sce_module").c_str(), 0777) == 0 &&
                CopyFile(forwarder + "/eboot.bin", folder + "/eboot.bin") &&
                CopyFile(forwarder + "/launch.elf", folder + "/launch.elf") &&
                CopyFile(AppFile("sce_module/libc.prx"), folder + "/sce_module/libc.prx") &&
                (icon.empty() ? CopyFile(AppFile("sce_sys/icon0.png"), folder + "/sce_sys/icon0.png")
                              : WriteFile(folder + "/sce_sys/icon0.png", icon)) &&
                WriteFile(folder + "/sce_sys/param.json", ParamJson(result.id, title)) &&
                WriteFile(folder + "/forward.txt", ForwardText(rom)) &&
                WriteFile(folder + "/shortcut.json", Json{{"rom", rom}, {"name", title}}.dump(2) + "\n");
    if (!made) {
        result.outcome = Outcome::write_failed;
        result.detail = folder + ": " + std::strerror(errno);
    } else {
        const Json added = Call("/api/v1/manual/add", PathBody(result.id), &result.detail);
        made = Succeeded(added);
        if (!made) {
            result.outcome = added.is_object() ? Outcome::refused : Outcome::no_shadowmount;
            if (added.is_object()) result.detail = Failure(added);
        }
    }
    if (!made) {
        RemoveTree(folder);
        result.id.clear();
    }
    std::fprintf(stderr, "[shortcuts] create %s for %s: %d %s\n", result.id.c_str(), rom.c_str(),
                 static_cast<int>(result.outcome), result.detail.c_str());
    return result;
}

Result Remove(const std::string& id) {
    Result result;
    result.id = id;
    if (!FilesystemAccess()) {
        result.outcome = Outcome::no_access;
        return result;
    }
    if (!IsShortcut(id)) {
        result.outcome = Outcome::not_found;
        return result;
    }
    const Known known = AskKnown();
    if (!known.answers) {
        result.outcome = Outcome::no_shadowmount;
        result.detail = known.why;
        return result;
    }
    // Out of the list first, or a scan installs it again.
    if (known.titles.count(id)) {
        const Json removed = Call("/api/v1/manual/remove", PathBody(id), &result.detail);
        if (!Succeeded(removed)) {
            result.outcome = removed.is_object() ? Outcome::refused : Outcome::no_shadowmount;
            if (removed.is_object()) result.detail = Failure(removed);
            return result;
        }
    }
    // Not installed yet (it is installed once ProsperoEden closes): nothing on the home screen.
    if (!known.installed.count(id)) {
        RemoveTree(FolderOf(id));
        return result;
    }
    // Refused while a game runs, and ProsperoEden is one: once it has closed.
    if (!WriteFile(FolderOf(id) + "/remove.pending", std::string{})) {
        result.outcome = Outcome::write_failed;
        result.detail = FolderOf(id) + "/remove.pending: " + std::strerror(errno);
        return result;
    }
    result.outcome = Outcome::pending;
    if (!SendCleaner()) result.detail = "the cleaner could not be sent; it is sent again at the next start";
    std::fprintf(stderr, "[shortcuts] remove %s: pending %s\n", id.c_str(), result.detail.c_str());
    return result;
}

void RefreshShortcuts() {
    if (!FilesystemAccess()) return;
    const std::string forwarder = AppFile("forwarder");
    const std::string app = ReadFile(forwarder + "/eboot.bin", 8u << 20);
    const std::string payload = ReadFile(forwarder + "/launch.elf", 8u << 20);
    if (app.empty() || payload.empty()) {
        std::fprintf(stderr, "[shortcuts] refresh: %s is incomplete\n", forwarder.c_str());
        return;
    }
    // Every folder of the range that one of ours made: shortcut.json, or else the forward.txt it
    // starts from. One waiting for its removal too, since a removal ShadowMountPlus kept undoing can
    // wait a long time, and its app is the one that runs until then. Each folder says in the log
    // what it holds, so a shortcut left out can be told from one that is not there.
    int seen = 0, shortcuts = 0, updated = 0, failed = 0;
    for (int number = FORWARDER_FIRST_NUMBER; number <= FORWARDER_LAST_NUMBER; ++number) {
        const std::string id = IdOf(number);
        const std::string folder = FolderOf(id);
        if (!Exists(folder)) continue;
        ++seen;
        const bool about_file = Exists(folder + "/shortcut.json"), forward = Exists(folder + "/forward.txt");
        const bool pending = Exists(folder + "/remove.pending");
        std::fprintf(stderr, "[shortcuts] refresh %s: shortcut.json %s, forward.txt %s, remove.pending %s\n", id.c_str(),
                     about_file ? "yes" : "no", forward ? "yes" : "no", pending ? "yes" : "no");
        if (!about_file && !forward) continue;
        ++shortcuts;
        const Json about = Json::parse(ReadFile(folder + "/shortcut.json", 65536), nullptr, false);
        std::string name = Text(about, "name");
        if (name.empty()) {
            // The name the home screen shows, from the shortcut's own param.json.
            const Json param = Json::parse(ReadFile(folder + "/sce_sys/param.json", 65536), nullptr, false);
            if (param.is_object() && param.contains("localizedParameters") && param["localizedParameters"].is_object())
                name = Text(param["localizedParameters"].value("en-US", Json::object()), "titleName");
        }
        // Each file only when it differs: a shortcut made by an earlier version gets this one's app
        // (which runs ProsperoEden inside the shortcut) and its param.json.
        int changed = 0;
        const auto update = [&](const std::string& path, const std::string& wanted) {
            if (ReadFile(path, 8u << 20) == wanted) return true;
            if (!WriteFile(path, wanted)) {
                std::fprintf(stderr, "[shortcuts] refresh %s: %s not written: %s\n", id.c_str(), path.c_str(),
                             std::strerror(errno));
                return false;
            }
            ++changed;
            return true;
        };
        const bool ok = update(folder + "/eboot.bin", app) && update(folder + "/launch.elf", payload) &&
                        (name.empty() || update(folder + "/sce_sys/param.json", ParamJson(id, name)));
        if (changed) ++updated;
        if (!ok) ++failed;
        std::fprintf(stderr, "[shortcuts] refresh %s: %d files updated%s\n", id.c_str(), changed,
                     ok ? "" : ", one could not be written");
    }
    if (seen == 0) {
        // None seen: whether this process can read /data/homebrew at all.
        DIR* dir = opendir(kHomebrew);
        const int error = dir ? 0 : errno;
        int entries = 0;
        if (dir) {
            while (const dirent* entry = readdir(dir))
                if (std::strncmp(entry->d_name, "PPSA998", 7) == 0) ++entries;
            closedir(dir);
        }
        std::fprintf(stderr, "[shortcuts] refresh: %s %s (errno %d), %d PPSA998xx entries listed\n", kHomebrew,
                     dir ? "opened" : "not opened", error, entries);
        // Listed but not found: what each way of looking answers for the first one.
        if (DIR* again = opendir(kHomebrew)) {
            while (const dirent* entry = readdir(again)) {
                if (std::strncmp(entry->d_name, "PPSA998", 7) != 0) continue;
                const std::string path = std::string{kHomebrew} + "/" + entry->d_name;
                struct stat info {};
                const int by_stat = stat(path.c_str(), &info) == 0 ? 0 : errno;
                const int by_lstat = lstat(path.c_str(), &info) == 0 ? 0 : errno;
                DIR* inside = opendir(path.c_str());
                const int by_opendir = inside ? 0 : errno;
                if (inside) closedir(inside);
                std::fprintf(stderr, "[shortcuts] refresh: %s listed; stat errno %d, lstat errno %d, opendir errno %d\n",
                             entry->d_name, by_stat, by_lstat, by_opendir);
                break;
            }
            closedir(again);
        }
    }
    std::fprintf(stderr, "[shortcuts] refresh: %d folders, %d shortcuts, %d updated, %d failed\n", seen, shortcuts,
                 updated, failed);
}

void ResumePendingRemovals() {
    if (!FilesystemAccess() || cleaner_sent) return;
    for (int number = FORWARDER_FIRST_NUMBER; number <= FORWARDER_LAST_NUMBER; ++number)
        if (Exists(FolderOf(IdOf(number)) + "/remove.pending")) {
            SendCleaner();
            return;
        }
}

} // namespace Eden::Shortcuts
