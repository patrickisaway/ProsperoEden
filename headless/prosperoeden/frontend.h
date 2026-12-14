#pragma once

#include <string>
#include "../multiplayer.h"

std::string SelectProsperoEdenGame(Eden::Multiplayer::RoomClient& rooms, const std::string& launch_error = {});
// The chosen theme's loading screen for a game that starts without the launcher (a shortcut).
void PrepareForwardedLoadingScene();
