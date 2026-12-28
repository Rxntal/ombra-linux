// Where Ombra keeps its files on Linux, and small helpers the Linux sources share. The shared headers'
// functions (util.h, log.h, crash.h) that the shared sources call are implemented in platform.cpp.
#pragma once

#include <cstdint>
#include <string>

namespace ombra::lin {

// OMBRA_HOME set to a folder: everything lives in it, the socket included, so a test engine never
// meets the real one (as paths.h does on Windows).
struct Paths {
    std::string config_file;  // $XDG_CONFIG_HOME/ombra/config.json
    std::string state_dir;    // $XDG_STATE_HOME/ombra: the log, open recordings, the portal's token
    std::string cache_dir;    // $XDG_CACHE_HOME/ombra: thumbnails
    std::string socket;       // $XDG_RUNTIME_DIR/ombra.sock
    std::string videos_dir;   // the default output folder
};
const Paths& GetPaths();

constexpr int64_t kSecond = 1'000'000'000;  // the engine's clock (QpcNow) is CLOCK_MONOTONIC in ns
constexpr int64_t Seconds(double s) { return static_cast<int64_t>(s * 1e9); }

// The program `name` installed beside this one; empty if it isn't.
std::string SiblingProgram(const char* name);
std::string ExpandHome(const std::string& path);  // a leading ~ or $HOME
// The whole file, empty if it can't be read; and a write that replaces it in one step.
std::string ReadTextFile(const std::string& path);
bool        WriteTextFile(const std::string& path, const std::string& text);

void SleepUntil(int64_t when);  // QpcNow's clock

}  // namespace ombra::lin
