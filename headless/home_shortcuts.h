// SPDX-License-Identifier: GPL-3.0-or-later
// Home screen shortcuts: a tile of its own on the PS5's home screen that starts one game in
// ProsperoEden, as if the game were a PS5 title (docs/FORWARDER.md).
//
// A shortcut is a title of its own, /data/homebrew/<id>, with an id from the range kept for them
// (PPSA99800 to PPSA99899, headless/forwarder/forwarder.h), the game's name and cover, the app and
// payload in headless/forwarder (copied from the package's forwarder/), and the arguments that
// payload gives ProsperoEden (forward.txt: --rom, --exit-after-game, headless/forwarded_launch.h).
// shortcut.json beside them says which game it starts; a folder without one is never listed,
// changed or removed here.
//
// ShadowMountPlus (1.7 or later, its API on 127.0.0.1:10101) puts a shortcut on the home screen:
// the folder goes into its manual list, and it installs the title once no game runs, that is once
// ProsperoEden is closed. Removing one asks it to uninstall the title, which it refuses while a
// game runs: the removal is then marked in the shortcut's folder (remove.pending), and the
// payload, sent with ProsperoEden's own id, finishes it once ProsperoEden has closed.
#pragma once

#include <string>

namespace Eden::Shortcuts {

enum class Outcome {
    done,
    pending,        // removal: finished once ProsperoEden is closed
    no_access,      // no filesystem access, so /data/homebrew cannot be written
    no_shadowmount, // ShadowMountPlus does not answer, or is too old
    refused,        // ShadowMountPlus answered with an error (detail says it)
    no_package,     // the package has no forwarder/ (an older or partial install)
    no_ids,         // every id of the range is taken
    write_failed,   // the folder could not be written (detail says why)
    not_found,      // no such shortcut
};

struct Result {
    Outcome outcome = Outcome::done;
    std::string id;     // the shortcut's title id
    std::string detail; // English, technical: for the log, and after the translated message
};

// The shortcut that starts this game (rom as forward.txt has it: a path in roms/), or "" when it
// has none. Reads folders only: it does not ask ShadowMountPlus.
std::string Find(const std::string& rom);

// A shortcut for the game: name on the home screen, rom as the Library knows it (a path inside
// roms/), cover the image the Library shows for it (empty or unreadable: the app's icon).
Result Create(const std::string& name, const std::string& rom, const std::string& cover);

// Removes the shortcut with that id.
Result Remove(const std::string& id);

// Sends the cleaner payload once, if a removal waits for ProsperoEden to close (a marker left by an
// earlier session). Cheap when there is none; called when the launcher opens.
// Brings every shortcut's app, payload and param.json up to this version's (an update changes
// how a shortcut starts). Only from the launcher: never while a shortcut runs ProsperoEden.
void RefreshShortcuts();
void ResumePendingRemovals();

} // namespace Eden::Shortcuts
