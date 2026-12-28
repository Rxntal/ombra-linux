#include "linux/settings.h"

#include "linux/platform.h"
#include "ombra/log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <sstream>

namespace ombra::lin {
namespace {

using Type = JsonValue::Type;

const JsonValue* FindPath(const JsonValue& root, const std::string& key) {
    const size_t     dot = key.find('.');
    const JsonValue* section = root.Find(key.substr(0, dot));
    return section ? section->Find(key.substr(dot + 1)) : nullptr;
}

void SetPath(JsonValue& root, const std::string& key, JsonValue value) {
    const size_t      dot  = key.find('.');
    const std::string name = key.substr(0, dot);
    const JsonValue*  old  = root.Find(name);
    JsonValue section = old && old->type == Type::Object ? *old : JsonValue::MakeObject();
    section.Set(key.substr(dot + 1), std::move(value));
    root.Set(name, std::move(section));
}

struct Reader {
    const JsonValue&          root;
    std::vector<std::string>* problems;

    const JsonValue* Get(const char* key, Type type) const {
        const JsonValue* v = FindPath(root, key);
        if (!v || v->type == type) return v;
        Bad(key, std::string("needs a ") + JsonTypeName(type));
        return nullptr;
    }
    void Bad(const char* key, const std::string& why) const {
        if (problems) problems->push_back(std::string(key) + " " + why);
    }
    void Bool(const char* key, bool& out) const {
        if (const JsonValue* v = Get(key, Type::Bool)) out = v->b;
    }
    void Str(const char* key, std::string& out) const {
        if (const JsonValue* v = Get(key, Type::String)) out = v->str;
    }
    void Enum(const char* key, std::string& out, std::initializer_list<const char*> allowed) const {
        const JsonValue* v = Get(key, Type::String);
        if (!v) return;
        if (std::find(allowed.begin(), allowed.end(), v->str) == allowed.end()) Bad(key, "has the unknown value \"" + v->str + "\"");
        else out = v->str;
    }
    template <class T>
    void Num(const char* key, T& out, double min, double max) const {
        const JsonValue* v = Get(key, Type::Number);
        if (!v) return;
        if (!(v->num >= min && v->num <= max)) Bad(key, "is out of range");
        else out = static_cast<T>(v->num);
    }
};

}  // namespace

Settings ParseSettings(const JsonValue& root, std::vector<std::string>* problems) {
    Settings s;
    s.output_root = GetPaths().videos_dir;
    const Reader r{root, problems};
    if (const JsonValue* v = r.Get("capture.monitors", Type::Array))
        for (const JsonValue& m : v->arr)
            if (m.type == Type::String && !m.str.empty()) s.monitors.push_back(m.str);
    r.Enum("capture.backend", s.capture_backend, {"auto", "wayland", "portal"});
    r.Num("capture.framerate", s.framerate, 10, 240);
    r.Enum("capture.resolution", s.resolution, {"native", "1440p", "1080p", "720p"});
    r.Bool("capture.capture_cursor", s.cursor);
    r.Enum("encode.video_codec", s.codec, {"av1", "hevc", "h264"});
    r.Enum("encode.adapter", s.adapter, {"auto", "nvidia", "amd", "intel", "cpu"});
    r.Enum("encode.quality_preset", s.quality, {"low", "medium", "high", "ultra", "custom"});
    r.Num("encode.bitrate_kbps", s.bitrate_kbps, 500, 200000);
    r.Num("encode.keyframe_sec", s.keyframe_sec, 1, 10);
    r.Bool("buffer.enabled", s.replay);
    r.Num("buffer.seconds", s.buffer_seconds, 5, 1800);
    r.Enum("buffer.storage", s.buffer_storage, {"ram", "file"});
    r.Bool("audio.desktop", s.desktop_audio);
    r.Bool("audio.mic", s.mic);
    r.Str("audio.mic_device", s.mic_device);
    r.Num("audio.bitrate_kbps", s.audio_kbps, 32, 512);
    r.Str("output.root", s.output_root);
    s.output_root = ExpandHome(s.output_root);
    if (s.output_root.empty() || s.output_root[0] != '/') {
        r.Bad("output.root", "must be a full path");
        s.output_root = GetPaths().videos_dir;
    }
    r.Bool("output.per_game_folders", s.per_game_folders);
    r.Bool("notifications.enabled", s.notifications);
    return s;
}

JsonValue WriteSettings(const Settings& s, JsonValue base) {
    if (base.type != Type::Object) base = JsonValue::MakeObject();
    JsonValue monitors = JsonValue::MakeArray();
    for (const std::string& m : s.monitors) monitors.arr.push_back(JsonValue::MakeStr(m));
    SetPath(base, "capture.monitors", std::move(monitors));
    SetPath(base, "capture.backend", JsonValue::MakeStr(s.capture_backend));
    SetPath(base, "capture.framerate", JsonValue::MakeNum(s.framerate));
    SetPath(base, "capture.resolution", JsonValue::MakeStr(s.resolution));
    SetPath(base, "capture.capture_cursor", JsonValue::MakeBool(s.cursor));
    SetPath(base, "encode.video_codec", JsonValue::MakeStr(s.codec));
    SetPath(base, "encode.adapter", JsonValue::MakeStr(s.adapter));
    SetPath(base, "encode.quality_preset", JsonValue::MakeStr(s.quality));
    SetPath(base, "encode.bitrate_kbps", JsonValue::MakeNum(s.bitrate_kbps));
    SetPath(base, "encode.keyframe_sec", JsonValue::MakeNum(s.keyframe_sec));
    SetPath(base, "buffer.enabled", JsonValue::MakeBool(s.replay));
    SetPath(base, "buffer.seconds", JsonValue::MakeNum(s.buffer_seconds));
    SetPath(base, "buffer.storage", JsonValue::MakeStr(s.buffer_storage));
    SetPath(base, "audio.desktop", JsonValue::MakeBool(s.desktop_audio));
    SetPath(base, "audio.mic", JsonValue::MakeBool(s.mic));
    SetPath(base, "audio.mic_device", JsonValue::MakeStr(s.mic_device));
    SetPath(base, "audio.bitrate_kbps", JsonValue::MakeNum(s.audio_kbps));
    SetPath(base, "output.root", JsonValue::MakeStr(s.output_root));
    SetPath(base, "output.per_game_folders", JsonValue::MakeBool(s.per_game_folders));
    SetPath(base, "notifications.enabled", JsonValue::MakeBool(s.notifications));
    return base;
}

Settings LoadSettings() {
    const std::string& path = GetPaths().config_file;
    const std::string  text = ReadTextFile(path);
    if (text.empty()) return ParseSettings(JsonValue::MakeObject());
    try {
        std::vector<std::string> problems;
        const Settings s = ParseSettings(ParseJson(text), &problems);
        for (const std::string& p : problems) Log::Warn("config: %s; using the default", p.c_str());
        return s;
    } catch (const std::string& error) {
        Log::Error("config: can't read it (%s); using the defaults, the file is kept as config.json.bad", error.c_str());
        WriteTextFile(path + ".bad", text);
        return ParseSettings(JsonValue::MakeObject());
    }
}

bool SaveSettings(const Settings& s) {
    JsonValue base = JsonValue::MakeObject();
    try {
        if (const std::string text = ReadTextFile(GetPaths().config_file); !text.empty()) base = ParseJson(text);
    } catch (const std::string&) {
    }
    std::ostringstream out;
    WriteJson(out, WriteSettings(s, std::move(base)));
    out << "\n";
    const bool ok = WriteTextFile(GetPaths().config_file, out.str());
    if (!ok) Log::Error("config: can't write \u00AB%s\u00BB", GetPaths().config_file.c_str());
    return ok;
}

int BitrateKbps(const Settings& s, int width, int height, int fps, const std::string& codec) {
    if (s.quality == "custom") return s.bitrate_kbps;
    // Bits per pixel for H.264 at 60 fps. Frames closer together differ less, so the rate grows slower than fps.
    const double bpp  = s.quality == "low" ? 0.06 : s.quality == "medium" ? 0.10 : s.quality == "ultra" ? 0.24 : 0.16;
    const double rate = 60.0 * std::pow(fps / 60.0, 0.7);
    const double scale = codec == "av1" ? 0.6 : codec == "hevc" ? 0.7 : 1.0;
    const int    kbps = static_cast<int>(bpp * width * height * rate * scale / 1000.0);
    return std::clamp((kbps + 250) / 500 * 500, 1500, 200000);
}

}  // namespace ombra::lin
