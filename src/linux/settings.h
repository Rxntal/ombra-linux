// The Linux engine's settings: config.json with the Windows version's keys and meanings where both have
// them. Keys this build doesn't know are kept when it writes the file.
#pragma once

#include "ombra/json.h"

#include <string>
#include <vector>

namespace ombra::lin {

struct Settings {
    std::vector<std::string> monitors;              // capture.monitors: connector names (DP-1); empty: the main one
    std::string capture_backend = "auto";           // capture.backend: auto | wayland | portal
    int         framerate       = 60;               // capture.framerate
    std::string resolution      = "native";         // capture.resolution: native | 1440p | 1080p | 720p
    bool        cursor          = true;             // capture.capture_cursor
    std::string codec           = "av1";            // encode.video_codec: av1 | hevc | h264
    std::string adapter         = "auto";           // encode.adapter: auto | nvidia | amd | intel | cpu
    std::string quality         = "high";           // encode.quality_preset: low | medium | high | ultra | custom
    int         bitrate_kbps    = 40000;            // encode.bitrate_kbps, with quality "custom"
    int         keyframe_sec    = 2;                // encode.keyframe_sec
    bool        replay          = true;             // buffer.enabled
    double      buffer_seconds  = 60;               // buffer.seconds
    std::string buffer_storage  = "ram";            // buffer.storage: ram | file
    bool        desktop_audio   = true;             // audio.desktop
    bool        mic             = true;             // audio.mic
    std::string mic_device;                         // audio.mic_device: a PipeWire node name; empty: the default
    int         audio_kbps      = 192;              // audio.bitrate_kbps
    std::string output_root;                        // output.root
    bool        per_game_folders = true;            // output.per_game_folders
    bool        notifications   = true;             // notifications.enabled

    bool operator==(const Settings&) const = default;
};

// Out-of-range or mistyped values keep their default; `problems` says which.
Settings  ParseSettings(const JsonValue& root, std::vector<std::string>* problems = nullptr);
// `base` (the file as it was) with every setting written over it.
JsonValue WriteSettings(const Settings& s, JsonValue base);

Settings LoadSettings();  // a missing file is the defaults; a broken one too, kept as config.json.bad
bool     SaveSettings(const Settings& s);

// The bitrate for a picture of this size: the quality preset's, less for AV1 and HEVC, or the custom one.
int BitrateKbps(const Settings& s, int width, int height, int fps, const std::string& codec);

}  // namespace ombra::lin
