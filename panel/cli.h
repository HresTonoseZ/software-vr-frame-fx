// FrameFX command-line API (see cli.cpp) and build information.
#pragma once

#include <string>

#include "framefx_shm.h"

#ifndef FRAMEFX_VERSION
#define FRAMEFX_VERSION "0.0.0"
#endif
#ifndef FRAMEFX_COMMIT
#define FRAMEFX_COMMIT ""
#endif
#ifndef FRAMEFX_REPO
#define FRAMEFX_REPO ""
#endif
constexpr const char* kFrameFxVersion = FRAMEFX_VERSION;
constexpr const char* kFrameFxCommit = FRAMEFX_COMMIT;  // source commit of this build (CI)
constexpr const char* kFrameFxRepo = FRAMEFX_REPO;      // owner/name on GitHub

// True if argv[1] is an API command rather than a window option.
bool is_cli_command(const char* arg);
// "Start with the headset" (see autostart.h).
bool set_autostart(bool on, std::string* err);
int run_cli(int argc, char** argv, framefx::Shm* shm, bool window_open);
