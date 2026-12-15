#pragma once

#include <string>
#include "../multiplayer.h"

std::string SelectProsperoEdenGame(Eden::Multiplayer::RoomClient& rooms, const std::string& launch_error = {});
// Before a game that starts without the launcher (a home screen shortcut): the chosen theme's
// loading screen, and the shortcuts brought up to this version's when ProsperoEden runs as itself.
void PrepareForwardedStart();
