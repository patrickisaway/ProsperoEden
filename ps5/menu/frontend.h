#pragma once

#include <string>

std::string SelectLichiiGame(const std::string& launch_error = {});

#include <cstdint>
#include <span>

// The loading screen between the menu and the game's first frame (ui/loading.rml), drawn off screen: Draw returns the
// 1920x1080 BGRA picture for the game's renderer to show, or nothing.
bool LoadingScreenBegin(const std::string& title, const std::string& cover);
std::span<const uint8_t> LoadingScreenDraw(const std::string& status, float progress, const std::string& count);
void LoadingScreenEnd();

