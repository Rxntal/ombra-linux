// The Linux engine's settings: config.json as the Windows version writes it (src/ombra/config.h reads and
// checks it, and the overlay draws it), and what the engine makes of it.
#pragma once

#include "ombra/config.h"
#include "ombra/json.h"

#include <string>
#include <vector>

namespace ombra::lin {

struct AudioSource {
    std::string id;
    bool        input = false;    // a microphone; else what the PC plays
    std::string device;           // a PipeWire node's name; empty: the default
    std::string mode = "all";     // all | all_except | game_only | only
    std::string target;           // the program of "only" and "all_except"
    std::string name;             // the track's, when it is alone in it
    std::string group;            // sources with one group share a track
    bool        enabled = true;
    double      gain_db = 0;

    bool operator==(const AudioSource&) const = default;
};

struct Settings {
    std::vector<std::string> monitors;              // capture.monitors: connector names (DP-1); "" is the main one; empty: that alone
    std::string capture_backend = "auto";           // capture.backend: auto | wayland | portal (Linux only)
    std::string mode            = "desktop";        // capture.mode: desktop | game
    std::string target          = "monitor";        // capture.target: monitor | game | window
    std::string target_window;                      // capture.target_window
    int         framerate       = 60;               // capture.framerate; 0: the monitor's
    std::string resolution      = "native";         // capture.resolution: native | 1440p | 1080p | 720p
    bool        cursor          = true;             // capture.capture_cursor
    std::string codec           = "av1";            // encode.video_codec: av1 | hevc | h264
    std::string adapter         = "auto";           // encode.adapter: auto | nvidia | amd | intel | cpu
    std::string quality         = "high";           // encode.quality_preset: low | medium | high | ultra | custom
    int         bitrate_kbps    = 40000;            // encode.bitrate_kbps, with quality "custom"
    int         max_bitrate_kbps = 0;               // encode.max_bitrate_kbps; 0: 1.25x the bitrate
    std::string rate_control    = "vbr";            // encode.rate_control: vbr | cbr | cqp
    int         cq              = 20;               // encode.cq, with "cqp"
    std::string preset          = "auto";           // encode.preset: auto | p1..p7
    int         keyframe_sec    = 2;                // encode.keyframe_sec
    bool        replay          = true;             // buffer.enabled (Linux only: kept across starts)
    double      buffer_seconds  = 60;               // buffer.seconds
    std::string buffer_storage  = "ram";            // buffer.storage: ram | file
    std::vector<AudioSource> audio;                 // audio.sources as audio.per_app_mode has it
    bool        full_mix        = false;            // audio.full_mix_track
    int         audio_kbps      = 192;              // audio.bitrate_kbps
    std::string output_root;                        // output.root
    std::string filename;                           // output.filename
    bool        per_game_folders = true;            // output.per_game_folders

    bool operator==(const Settings&) const = default;
};

// config.json: the shared settings, the list-valued ones, and Linux's own.
struct SettingsFile {
    Config       config;
    RawConfigMap raw;
    bool         replay  = true;
    std::string  backend = "auto";
};
SettingsFile LoadSettings();
bool         SaveReplay(bool on);
Settings     Derive(const SettingsFile& file);

// Rewrites what the first Linux version kept its own way: audio.desktop, audio.mic, audio.mic_device and
// notifications.enabled. True if `root` changed.
bool MigrateFirstVersion(JsonValue& root);

// The bitrate for a picture of this size: the quality preset's, less for AV1 and HEVC, or the custom one.
int BitrateKbps(const Settings& s, int width, int height, int fps, const std::string& codec);

}  // namespace ombra::lin
