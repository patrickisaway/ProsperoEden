// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>

namespace Common::ThreadCpu {

/// With EDEN_NX2_STUTTER_TRACE=1, the calling thread is timed under `name` (Common::SetCurrentThreadName calls it,
/// so every named host thread is). Otherwise nothing.
void RegisterCurrent(const char* name);

/// Appends the CPU time each timed thread used since the last call: the names over 0.5 ms, busiest first, as
/// `name:ms` (`namexN` for N threads of one name), then `total:ms`. Nothing where the host has no per-thread CPU
/// clocks. `out` nullptr: only starts the next frame.
void FrameText(std::string* out);

} // namespace Common::ThreadCpu
