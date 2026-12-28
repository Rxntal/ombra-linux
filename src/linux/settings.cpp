#include "linux/settings.h"

#include "linux/platform.h"
#include "ombra/log.h"
#include "ombra/util.h"
#include "ombra/video_codec.h"

#include <algorithm>
#include <sstream>

namespace ombra::lin {
namespace {

using Type = JsonValue::Type;

const JsonValue* FindPath(const JsonValue& root, const std::string& section, const std::string& key) {
    const JsonValue* s = root.Find(section);
    return s ? s->Find(key) : nullptr;
}

void SetPath(JsonValue& root, const std::string& section, const std::string& key, JsonValue value) {
    const JsonValue* old = root.Find(section);
    JsonValue        s = old && old->type == Type::Object ? *old : JsonValue::MakeObject();
    s.Set(key, std::move(value));
    root.Set(section, std::move(s));
}

void Drop(JsonValue& root, const std::string& section, const std::string& key) {
    for (auto& [name, value] : root.obj)
        if (name == section) std::erase_if(value.obj, [&](const auto& kv) { return kv.first == key; });
}

JsonValue ReadRoot() {
    try {
        if (const std::string text = ReadTextFile(GetPaths().config_file); !text.empty())
            if (JsonValue root = ParseJson(text); root.type == Type::Object) return root;
    } catch (const std::string&) {
    }
    return JsonValue::MakeObject();
}

bool WriteRoot(const JsonValue& root) {
    std::ostringstream out;
    WriteJson(out, root);
    out << "\n";
    return WriteTextFile(GetPaths().config_file, out.str());
}

JsonValue Source(const char* id, const char* kind, const std::string& device) {
    JsonValue s = JsonValue::MakeObject();
    s.Set("id", JsonValue::MakeStr(id));
    s.Set("kind", JsonValue::MakeStr(kind));
    s.Set("device", JsonValue::MakeStr(device.empty() ? "default" : device));
    if (std::string(kind) == "output_loopback") s.Set("mode", JsonValue::MakeStr("all"));
    return s;
}

}  // namespace

bool MigrateFirstVersion(JsonValue& root) {
    bool             changed = false;
    const JsonValue* desktop = FindPath(root, "audio", "desktop");
    const JsonValue* mic     = FindPath(root, "audio", "mic");
    if (desktop || mic) {
        if (!FindPath(root, "audio", "sources")) {
            const JsonValue* device = FindPath(root, "audio", "mic_device");
            JsonValue        list = JsonValue::MakeArray();
            JsonValue        d = Source("desktop", "output_loopback", ""), m = Source("mic", "input", device ? device->str : "");
            d.Set("enabled", JsonValue::MakeBool(!desktop || desktop->b));
            m.Set("enabled", JsonValue::MakeBool(!mic || mic->b));
            list.arr = {std::move(d), std::move(m)};
            SetPath(root, "audio", "sources", std::move(list));
        }
        for (const char* key : {"desktop", "mic", "mic_device"}) Drop(root, "audio", key);
        changed = true;
    }
    if (const JsonValue* on = FindPath(root, "notifications", "enabled")) {
        if (on->type == Type::Bool) SetPath(root, "ui", "toast_enabled", JsonValue::MakeBool(on->b));
        std::erase_if(root.obj, [](const auto& kv) { return kv.first == "notifications"; });
        changed = true;
    }
    // config.cpp takes a file without a record shortcut for an old Windows one and gives its key to the buffer.
    if (!root.obj.empty() && !FindPath(root, "hotkeys", "toggle_record") && !FindPath(root, "hotkeys", "toggle_buffer")) {
        SetPath(root, "hotkeys", "toggle_record", JsonValue::MakeStr("Alt+F9"));
        changed = true;
    }
    return changed;
}

SettingsFile LoadSettings() {
    JsonValue root = ReadRoot();
    if (MigrateFirstVersion(root) && WriteRoot(root)) {
        // Its user has chosen already: no first-run setup (SetupCompletedPath, compat/paths.cpp).
        const std::string& file = GetPaths().config_file;
        WriteTextFile(file.substr(0, file.rfind('/')) + "/setup_completed", "");
    }

    SettingsFile     file;
    ConfigLoadResult loaded = LoadConfig();
    file.config = std::move(loaded.config);
    file.raw    = std::move(loaded.raw);
    for (const ConfigIssue& i : loaded.issues) {
        if (i.key == "buffer.enabled" || i.key == "capture.backend") continue;  // read below
        Log::Warn("config: %s%s%s", i.key.c_str(), i.key.empty() ? "" : ": ", i.message.c_str());
    }
    if (const JsonValue* on = FindPath(root, "buffer", "enabled"); on && on->type == Type::Bool) file.replay = on->b;
    if (const JsonValue* b = FindPath(root, "capture", "backend"); b && (b->str == "wayland" || b->str == "portal")) file.backend = b->str;
    return file;
}

bool SaveReplay(bool on) {
    JsonValue root = ReadRoot();
    SetPath(root, "buffer", "enabled", JsonValue::MakeBool(on));
    return WriteRoot(root);
}

Settings Derive(const SettingsFile& file) {
    const Config& c = file.config;
    Settings      s;
    const auto raw = [&](const char* key) {
        const auto it = file.raw.find(key);
        return it == file.raw.end() ? JsonValue{} : it->second;
    };
    for (const MonitorSpec& m : ResolveCaptureMonitors(raw("capture.monitors")))
        s.monitors.push_back(m.device == "primary" ? "" : m.device);
    s.capture_backend  = file.backend;
    s.mode             = c.capture_mode;
    s.target           = c.capture_target;
    s.target_window    = c.capture_target_window;
    s.framerate        = static_cast<int>(c.capture_framerate);
    s.resolution       = c.capture_resolution;
    s.cursor           = c.capture_capture_cursor;
    s.codec            = c.encode_video_codec;
    s.adapter          = c.encode_adapter;
    s.quality          = c.encode_quality_preset;
    if (s.quality == "custom") s.bitrate_kbps = static_cast<int>(c.encode_bitrate_kbps);
    s.max_bitrate_kbps = static_cast<int>(c.encode_max_bitrate_kbps);
    s.rate_control     = c.encode_rate_control;
    if (s.rate_control == "cqp") s.cq = static_cast<int>(c.encode_cq);
    s.preset           = c.encode_preset;
    s.keyframe_sec     = static_cast<int>(c.encode_keyframe_sec);
    s.replay           = file.replay;
    s.buffer_seconds   = c.buffer_seconds;
    s.buffer_storage   = c.buffer_storage;
    for (const AudioSourceSpec& a : SelectActiveAudioSources(ResolveAudioSources(raw("audio.sources")), c.audio_per_app_mode)) {
        const bool input = a.kind == "input";
        s.audio.push_back({a.id, input, a.device == "default" ? "" : a.device, input ? "all" : a.mode, a.target,
                           AudioTrackName(a), a.group_id, a.enabled, a.gain_db});
    }
    s.full_mix         = c.audio_full_mix_track;
    s.audio_kbps       = static_cast<int>(c.audio_bitrate_kbps);
    s.output_root      = NarrowUtf8(ResolveOutputRoot(c.output_root));
    std::replace(s.output_root.begin(), s.output_root.end(), '\\', '/');
    s.output_root      = ExpandHome(s.output_root);
    if (s.output_root.empty() || s.output_root[0] != '/') s.output_root = GetPaths().videos_dir;
    s.filename         = c.output_filename;
    s.per_game_folders = c.output_per_game_folders;
    return s;
}

int BitrateKbps(const Settings& s, int width, int height, int fps, const std::string& codec) {
    if (s.quality == "custom") return s.bitrate_kbps;
    return std::clamp(QualityPresetToBitrate(s.quality, width, height, fps, ParseVideoCodec(codec)), 500, 200000);
}

}  // namespace ombra::lin
