// What the overlay (src/ombra-ui) asks of its engine: protocol.h's internal surface, answered in the words of
// the Windows engine (src/ombra/engine_pipe.cpp).
#include "linux/engine.h"

#include "linux/engine_session.h"
#include "linux/platform.h"
#include "ombra/hud_layout.h"
#include "ombra/log.h"
#include "ombra/paths.h"
#include "ombra/util.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace ombra::lin {
namespace {

using Type = JsonValue::Type;

JsonValue Str(const std::string& s) { return JsonValue::MakeStr(s); }
JsonValue Num(double v) { return JsonValue::MakeNum(v); }
JsonValue Bool(bool v) { return JsonValue::MakeBool(v); }
JsonValue OrNull(const std::string& s) { return s.empty() ? JsonValue{} : Str(s); }
JsonValue Result(bool ok, const std::string& error = {}) {
    JsonValue v = JsonValue::MakeObject();
    v.Set("ok", Bool(ok));
    if (!error.empty()) v.Set("error", Str(error));
    return v;
}

// A "Name:  123 kB" line of a /proc file, in MB.
double ProcMb(const char* file, const char* name) {
    std::istringstream in(ReadTextFile(file));
    for (std::string line; std::getline(in, line);)
        if (line.rfind(name, 0) == 0) return std::strtod(line.c_str() + std::string(name).size() + 1, nullptr) / 1024.0;
    return 0;
}

// The patch of a set_config or preview_config, dotted keys and nested sections alike, as dotted keys.
std::map<std::string, JsonValue> Flat(const JsonValue& patch) {
    const std::vector<std::string>   raw = RawConfigKeys();
    std::map<std::string, JsonValue> out;
    for (const auto& [key, value] : patch.obj) {
        const bool section = value.type == Type::Object && key.find('.') == std::string::npos && !std::count(raw.begin(), raw.end(), key);
        if (!section) out[key] = value;
        else for (const auto& [inner, v] : value.obj) out[key + "." + inner] = v;
    }
    return out;
}

bool Autostart(bool on) {
    // The unit the package installs; a copy built and run in place has none.
    return std::system(on ? "systemctl --user enable ombra.service >/dev/null 2>&1" : "systemctl --user disable ombra.service >/dev/null 2>&1") == 0;
}

}  // namespace

std::vector<RecordingGpuCaps> Engine::GpuCaps() const {
    std::vector<RecordingGpuCaps> out;
    for (const Gpu& g : gpus_) {
        RecordingGpuCaps c;
        c.vendor         = g.vendor;
        c.av1            = g.av1;
        c.hevc           = g.hevc;
        c.drives_display = g.drives_display;
        out.push_back(c);
    }
    RecordingGpuCaps cpu;
    cpu.vendor = "cpu";
    out.push_back(cpu);
    return out;
}

int Engine::MainHz() const {
    const std::vector<Monitor> all = ListMonitors();
    const Monitor*             m = MainMonitor(all);
    return m ? static_cast<int>(std::lround(m->hz)) : 60;
}

JsonValue Engine::HandleOverlay(const std::string& type, const JsonValue& req) {
    const auto flag = [&](const char* key) {
        const JsonValue* v = req.Find(key);
        return v && v->type == Type::Bool && v->b;
    };
    // The overlay doesn't wait for these; their events tell it.
    const auto later = [this](std::function<void()> work) {
        {
            std::lock_guard<std::mutex> lock(jobs_mutex_);
            ++jobs_;
        }
        std::thread([this, work = std::move(work)] {
            work();
            std::lock_guard<std::mutex> lock(jobs_mutex_);
            --jobs_;
            jobs_done_.notify_all();
        }).detach();
        return Result(true);
    };

    if (type == "get_status") return OverlayStatus();
    if (type == "get_schema") return SerializeSettingsSchema();
    if (type == "get_config") {
        std::lock_guard<std::mutex> lock(mutex_);
        JsonValue flat = SerializeConfigFlat(file_.config);
        for (const auto& [key, value] : file_.raw)
            if (value.type != Type::Null) flat.Set(key, value);
        JsonValue v = JsonValue::MakeObject();
        v.Set("config", std::move(flat));
        return v;
    }
    if (type == "set_config") return SetConfig(req);
    if (type == "preview_config") return PreviewSettings(req);
    if (type == "set_armed") {
        JsonValue ask = JsonValue::MakeObject();
        ask.Set("replay", Bool(flag("armed")));
        JsonValue v = Replay(ask);
        v.Set("armed", Bool(flag("armed")));
        return v;
    }
    if (type == "save_now") {
        JsonValue ask = JsonValue::MakeObject();
        ask.Set("wait", Bool(true));
        JsonValue        v = Clip(ask, "Ombra");
        const JsonValue* path = v.Find("path");
        const bool       saved = path && path->type == Type::String;
        v.Set("saved", Bool(saved));
        v.Set("reason", Str(saved ? "saved" : "nothing_new"));
        if (saved) v.Set("error", JsonValue{});
        return v;
    }
    if (type == "screenshot") return Screenshot();
    if (type == "my_record_start") return later([this, req] { RecordStart(req, "Ombra"); });
    if (type == "my_record_stop") return later([this] { RecordStop(JsonValue::MakeObject()); });
    if (type == "stop_app_recording") return later([this, req] { RecordStop(req); });
    if (type == "take_previews") {
        TakePreviews();
        return Result(true);
    }
    if (type == "capture_monitor_thumbnail") return Preview(req, false);
    if (type == "capture_window_thumbnail") return Preview(req, true);
    if (type == "list_windows") return OverlayWindows();
    if (type == "list_games") return OverlayGames(req);
    if (type == "list_monitors") {
        const std::vector<Monitor> all = ListMonitors();
        JsonValue v = Result(true), list = JsonValue::MakeArray();
        for (const Monitor& m : all) {
            JsonValue o = JsonValue::MakeObject();
            o.Set("device", Str(m.name));
            o.Set("label", Str(!m.model.empty() ? m.model : m.description.empty() ? m.name : m.description));
            o.Set("left", Num(m.x));
            o.Set("top", Num(m.y));
            o.Set("width", Num(m.width));
            o.Set("height", Num(m.height));
            o.Set("primary", Bool(&m == MainMonitor(all)));
            list.arr.push_back(std::move(o));
        }
        v.Set("monitors", std::move(list));
        return v;
    }
    if (type == "list_processes") {
        JsonValue                v = Result(true), list = JsonValue::MakeArray();
        std::vector<std::string> seen;
        const auto add = [&](const std::string& name, const std::string& path, const std::string& title) {
            if (name.empty() || std::count(seen.begin(), seen.end(), name)) return;
            seen.push_back(name);
            JsonValue o = JsonValue::MakeObject();
            o.Set("name", Str(name));
            o.Set("path", Str(path));
            o.Set("display_name", Str(title.empty() ? name : title));
            list.arr.push_back(std::move(o));
        };
        for (const AudioApp& a : ListAudioApps()) add(a.name, "", a.title);
        for (const Window& w : ListWindows()) {
            const std::string path = w.Program();
            add(path.substr(path.rfind('/') + 1), path, w.app);
        }
        v.Set("processes", std::move(list));
        return v;
    }
    if (type == "list_audio_sessions") {
        JsonValue v = Result(true), list = JsonValue::MakeArray();
        for (const AudioApp& a : ListAudioApps()) {
            JsonValue o = JsonValue::MakeObject();
            o.Set("pid", Num(a.pid));
            o.Set("name", Str(a.name));
            o.Set("path", Str(""));
            o.Set("display_name", Str(a.title));
            list.arr.push_back(std::move(o));
        }
        v.Set("sessions", std::move(list));
        return v;
    }
    if (type == "list_audio_devices") {
        JsonValue v = Result(true), list = JsonValue::MakeArray();
        for (const AudioDevice& d : ListAudioDevices()) {
            JsonValue o = JsonValue::MakeObject();
            o.Set("id", Str(d.id));
            o.Set("name", Str(d.name));
            o.Set("is_default", Bool(d.is_default));
            o.Set("input", Bool(d.input));
            list.arr.push_back(std::move(o));
        }
        v.Set("devices", std::move(list));
        return v;
    }
    if (type == "audio_status") {
        JsonValue                                        v = Result(true), list = JsonValue::MakeArray();
        std::vector<std::pair<std::string, std::string>> states;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (session_) states = session_->Audio()->States();
            else for (const AudioSource& a : settings_.audio) states.emplace_back(a.id, a.enabled ? "paused" : "off");
        }
        for (const auto& [id, state] : states) {
            JsonValue o = JsonValue::MakeObject();
            o.Set("id", Str(id));
            o.Set("state", Str(state));
            list.arr.push_back(std::move(o));
        }
        v.Set("sources", std::move(list));
        return v;
    }
    if (type == "hotkeys_suspend") {
        hotkeys_.Suspend(flag("suspend"));
        return Result(true);
    }
    if (type == "check_folder") {
        const JsonValue* root = req.Find("root");
        if (!root || root->type != Type::String) return Result(false, "expected {\"root\":string}");
        std::string dir = NarrowUtf8(ResolveOutputRoot(root->str));
        std::replace(dir.begin(), dir.end(), '\\', '/');
        dir = ExpandHome(dir);
        // The nearest folder that is there decides: Ombra makes the rest when it saves.
        fs::path        at = dir;
        std::error_code ec;
        while (!fs::exists(at, ec) && at.has_parent_path() && at != at.parent_path()) at = at.parent_path();
        const bool writable = !dir.empty() && dir[0] == '/' && fs::is_directory(at, ec) && ::access(at.c_str(), W_OK) == 0;
        JsonValue  v = Result(true);
        v.Set("writable", Bool(writable));
        if (!writable) {
            struct statvfs s{};
            v.Set("reason", Str(::statvfs(at.c_str(), &s) == 0 && (s.f_flag & ST_RDONLY) ? "read_only" : "blocked"));
            v.Set("instead", Str(GetPaths().videos_dir));
        }
        return v;
    }
    if (type == "update_status") {
        JsonValue v = Result(true);
        v.Set("state", Str("off"));
        v.Set("current", Str(OMBRA_LINUX_VERSION));
        for (const char* key : {"latest", "page_url", "error", "install_kind"}) v.Set(key, Str(""));
        v.Set("last_check_unix", Num(0));
        v.Set("notes", JsonValue::MakeArray());
        v.Set("notes_more", Bool(false));
        return v;
    }
    // Add-ons are Windows programs: there are none here, and nothing to install.
    if (type == "addon_list" || type == "addon_clip_actions") {
        JsonValue v = Result(true);
        v.Set("addons", JsonValue::MakeArray());
        return v;
    }
    if (type == "addon_runs") {
        JsonValue v = Result(true);
        v.Set("runs", JsonValue::MakeArray());
        v.Set("ended", Num(0));
        return v;
    }
    if (type == "addon_catalog") {
        JsonValue v = Result(true);
        v.Set("addons", JsonValue::MakeArray());
        v.Set("sources", JsonValue::MakeArray());
        return v;
    }
    if (type == "addon_panels") {
        JsonValue v = Result(true);
        v.Set("panels", JsonValue::MakeArray());
        return v;
    }
    if (type == "upload_soon" || type == "panels_hold") return Result(true);
    if (type == "notify") return Result(true);
    return Result(false, "Ombra for Linux doesn't have this yet (" + type + ")");
}

JsonValue Engine::OverlayStatus() {
    {
        // Which graphics cards record is asked once, when the overlay opens: wait for the answer.
        std::unique_lock<std::mutex> lock(mutex_);
        gpus_known_.wait_for(lock, std::chrono::seconds(4), [this] { return gpus_ready_; });
    }
    const std::vector<Binding> keys = hotkeys_.Bindings();
    const bool                 suspended = hotkeys_.Suspended();
    std::lock_guard<std::mutex> lock(mutex_);
    JsonValue v = JsonValue::MakeObject();
    v.Set("enabled", Bool(settings_.replay));
    v.Set("armed", Bool(session_ && session_->Running() && settings_.replay));
    v.Set("mode", Str(settings_.mode));
    v.Set("target", Str(settings_.target));
    v.Set("current_game", OrNull(game_));
    v.Set("exclusive_fullscreen", JsonValue{});
    v.Set("buffer_seconds", Num(settings_.buffer_seconds));

    JsonValue mine{}, apps = JsonValue::MakeArray();
    if (recording_) {
        JsonValue r = JsonValue::MakeObject();
        r.Set("recording", Num(static_cast<double>(recording_->id)));
        r.Set("seconds", Num(std::max(0.0, static_cast<double>(QpcNow() - recording_->from) / 1e9)));
        if (recording_->app == "Ombra" || recording_->app == "Command line") {
            double         kbps = 0;
            struct statvfs disk{};
            for (const auto& p : recording_->session->pipelines) kbps += p->GetStatus().bitrate_kbps;
            const bool known = kbps > 0 && ::statvfs(settings_.output_root.c_str(), &disk) == 0;
            r.Set("seconds_left", known ? Num(std::floor(static_cast<double>(disk.f_bavail) * static_cast<double>(disk.f_frsize) / (kbps * 125))) : JsonValue{});
            mine = std::move(r);
        } else {
            r.Set("app", Str(recording_->app));
            r.Set("exe", JsonValue{});
            apps.arr.push_back(std::move(r));
        }
    }
    v.Set("my_recording", std::move(mine));
    v.Set("app_recordings", std::move(apps));
    v.Set("panels", JsonValue{});
    v.Set("last_save_path", OrNull(last_saved_));

    v.Set("rss_ws_mb", Num(ProcMb("/proc/self/status", "VmRSS")));
    v.Set("rss_private_mb", Num(ProcMb("/proc/self/status", "RssAnon")));
    const double total = ProcMb("/proc/meminfo", "MemTotal"), free = ProcMb("/proc/meminfo", "MemAvailable");
    v.Set("sys_mem_total_mb", Num(total));
    v.Set("sys_mem_load_pct", Num(total > 0 ? std::round((total - free) / total * 100) : 0));

    // The rings of the Windows version's size: what the memory card's forecast (preview_config) counts with.
    const RingSizing sizing = ComputeRingSizing(file_.config, settings_.buffer_seconds);
    double           live = 0, fill = 0, video = 0, sound = 0, tracks = 0;
    JsonValue        pipelines = JsonValue::MakeArray(), conditions = JsonValue::MakeArray(), down = JsonValue::MakeObject();
    size_t           failed = 0, first_failed = 0;
    if (session_) {
        for (const auto& p : session_->pipelines) {
            const Pipeline::Status s = p->GetStatus();
            const auto             span = p->Frames().HeldSpan();
            const double held = span ? static_cast<double>(span->newest_qpc - span->oldest_qpc) / 1e9 : 0;
            const double pct = std::min(100.0, held / settings_.buffer_seconds * 100);
            const double bytes = static_cast<double>(p->Frames().LiveBytes());
            if (&p == &session_->pipelines.front()) {
                live = bytes;
                fill = pct;
                v.Set("fps", Num(p->Fps()));
                if (!s.encoder.empty()) {
                    const std::string codec = s.encoder == "libx264" ? "h264" : s.encoder.substr(0, s.encoder.find('_'));
                    v.Set("encoder_codec", Str(codec));
                    v.Set("encoder_backend", Str(s.encoder == "libx264" ? "x264" : s.encoder.substr(s.encoder.find('_') + 1)));
                    v.Set("encoder_preset", Str(settings_.preset == "auto" ? "p4" : settings_.preset));
                    v.Set("encoder_preset_auto", Bool(settings_.preset == "auto"));
                }
            }
            video += static_cast<double>(p->Frames().CommittedBytes());
            JsonValue o = JsonValue::MakeObject();
            o.Set("device", Str(p->Monitor()));
            o.Set("suffix", Str(""));
            o.Set("armed", Bool(s.running));
            o.Set("buffer_fill_pct", Num(pct));
            o.Set("buffer_live_bytes", Num(bytes));
            pipelines.arr.push_back(std::move(o));
            if (!s.running && !s.problem.empty() && failed++ == 0) first_failed = pipelines.arr.size();
        }
        const auto audio = session_->Audio();
        for (const auto& t : audio->Tracks()) sound += static_cast<double>(t->Frames().CommittedBytes());
        tracks = static_cast<double>(audio->Tracks().size());
    }
    if (failed) {
        down.Set("down", Num(static_cast<double>(failed)));
        down.Set("total", Num(static_cast<double>(pipelines.arr.size())));
        down.Set("number", Num(static_cast<double>(first_failed)));
        JsonValue c = JsonValue::MakeObject();
        c.Set("kind", Str("recording_down"));
        c.Set("severity", Str("danger"));
        c.Set("cause", Str("capture"));
        c.Set("displays", down);
        conditions.arr.push_back(std::move(c));
    }
    v.Set("buffer_fill_pct", Num(fill));
    v.Set("buffer_live_bytes", Num(live));
    v.Set("conditions", std::move(conditions));
    v.Set("pipelines", std::move(pipelines));

    JsonValue gpus = JsonValue::MakeArray();
    const auto add = [&](const std::string& vendor, const std::string& backend, const std::string& name, bool hevc, bool av1, bool display) {
        JsonValue o = JsonValue::MakeObject();
        o.Set("vendor", Str(vendor));
        o.Set("backend", Str(backend));
        o.Set("name", Str(name));
        o.Set("hevc", Bool(hevc));
        o.Set("av1", Bool(av1));
        o.Set("av1_align_w", Num(1));
        o.Set("av1_align_h", Num(1));
        o.Set("drives_display", Bool(display));
        gpus.arr.push_back(std::move(o));
    };
    std::string owner;
    for (const Gpu& g : gpus_) {
        add(g.vendor, g.backend, g.name, g.hevc, g.av1, g.drives_display);
        if (g.drives_display && owner.empty()) owner = g.name;
    }
    add("cpu", "x264", "CPU (x264)", false, false, false);
    v.Set("recording_gpus", std::move(gpus));
    v.Set("gpu_topology", Str("single"));
    v.Set("gpu_display_owner", OrNull(owner));
    v.Set("encoder_adapter", OrNull(owner));

    JsonValue list = JsonValue::MakeArray(), hotkeys = JsonValue::MakeObject();
    for (const Binding& b : keys) {
        if (b.spec.empty()) continue;
        JsonValue o = JsonValue::MakeObject();
        o.Set("key", Str(b.key));
        o.Set("spec", Str(b.spec));
        o.Set("ok", Bool(b.ok));
        o.Set("backend", b.ok ? Str("register_hotkey") : JsonValue{});
        list.arr.push_back(std::move(o));
    }
    hotkeys.Set("policy", Str(file_.config.hotkeys_backend));
    hotkeys.Set("suspended", Bool(suspended));
    hotkeys.Set("bindings", std::move(list));
    if (!keys.empty()) v.Set("hotkeys", std::move(hotkeys));

    JsonValue memory = JsonValue::MakeObject();
    memory.Set("video_pipelines", Num(session_ ? static_cast<double>(session_->pipelines.size()) : 0));
    memory.Set("video_capacity_bytes", Num(static_cast<double>(sizing.video_capacity)));
    memory.Set("video_overshoot_bytes", Num(static_cast<double>(sizing.video_overshoot)));
    memory.Set("audio_sources", Num(tracks));
    memory.Set("audio_capacity_bytes", Num(static_cast<double>(sizing.audio_capacity)));
    memory.Set("audio_overshoot_bytes", Num(static_cast<double>(sizing.audio_overshoot)));
    memory.Set("file_backed", Bool(settings_.buffer_storage == "file"));
    memory.Set("video_committed_bytes", Num(settings_.buffer_storage == "file" ? 0 : video));
    memory.Set("audio_committed_bytes", Num(sound));
    v.Set("memory", std::move(memory));
    return v;
}

JsonValue Engine::PreviewSettings(const JsonValue& req) {
    const JsonValue* patch = req.Find("config");
    if (!patch || patch->type != Type::Object) return Result(false, "missing or malformed \"config\" object");
    const std::vector<Monitor> all = ListMonitors();
    const Monitor*             m = MainMonitor(all);
    const int                  width = m ? m->width : 1920, height = m ? m->height : 1080;
    ConfigPreview              p;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        p = PreviewConfig(file_.config, *patch, width, height, m ? static_cast<int>(std::lround(m->hz)) : 60, GpuCaps());
    }
    JsonValue v = Result(true);
    v.Set("apply_tier", Str(ApplyTierStr(p.apply_tier)));
    v.Set("ring_bytes", Num(static_cast<double>(p.ring_bytes)));
    v.Set("video_ring_total_bytes", Num(static_cast<double>(p.sizing.VideoBytes())));
    v.Set("audio_ring_total_bytes", Num(static_cast<double>(p.sizing.AudioBytes())));
    v.Set("mb_per_minute", Num(p.mb_per_min));
    v.Set("bitrate_kbps", Num(static_cast<double>(p.bitrate_kbps)));
    v.Set("fps", Num(p.fps));
    v.Set("display_fps", Num(p.display_fps));
    v.Set("source_width", Num(width));
    v.Set("source_height", Num(height));
    JsonValue derived = JsonValue::MakeObject(), warnings = JsonValue::MakeArray();
    for (const auto& [key, value] : p.derived) derived.Set(key, value);
    for (const std::string& w : p.warnings) warnings.arr.push_back(Str(w));
    v.Set("derived", std::move(derived));
    v.Set("warnings", std::move(warnings));
    return v;
}

JsonValue Engine::SetConfig(const JsonValue& req) {
    const JsonValue* patch = req.Find("config");
    if (!patch || patch->type != Type::Object) return Result(false, "missing or malformed \"config\" object");
    std::map<std::string, JsonValue> flat = Flat(*patch);
    // The shared interface joins paths as Windows does.
    for (const char* key : {"output.root", "buffer.file_path"})
        if (const auto it = flat.find(key); it != flat.end()) std::replace(it->second.str.begin(), it->second.str.end(), '\\', '/');
    if (flat.erase("engine.autotune")) return Result(false, "there is no encoder benchmark on Linux yet");

    const std::vector<Monitor> all = ListMonitors();
    const Monitor*             m = MainMonitor(all);
    RawConfigMap               raw_values;
    std::vector<ConfigIssue>   rejected;
    ConfigPatchResult          applied;
    ConfigPreview              preview;
    std::shared_ptr<Session>   before;
    Config                     old, now;
    bool                       written = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        before = session_;
        old    = file_.config;
        preview = PreviewConfig(file_.config, *patch, m ? m->width : 1920, m ? m->height : 1080, m ? static_cast<int>(std::lround(m->hz)) : 60, GpuCaps());
        for (const std::string& key : RawConfigKeys()) {
            const auto it = flat.find(key);
            if (it == flat.end()) continue;
            std::string why;
            if (key == "addons") rejected.push_back({key, "there are no add-ons on Linux yet"});
            else if (!ValidateRawConfigValue(key, it->second, why)) rejected.push_back({key, why});
            else raw_values[key] = it->second;
            flat.erase(it);
        }
        JsonValue plain = JsonValue::MakeObject();
        for (auto& [key, value] : flat) plain.Set(key, value);
        Config next = file_.config;
        applied = ApplyConfigPatch(next, plain);
        rejected.insert(rejected.end(), applied.rejected.begin(), applied.rejected.end());
        if (const int kbps = PresetBitrateFor(next, m ? m->width : 1920, m ? m->height : 1080, m ? static_cast<int>(std::lround(m->hz)) : 60, GpuCaps()))
            next.encode_bitrate_kbps = kbps;
        if (!applied.accepted.empty()) written = SaveConfig(next);
        if (written && !raw_values.empty()) written = SaveRawConfigValues(raw_values);
        if (written) {
            file_.config = next;
            for (const auto& [key, value] : raw_values) {
                file_.raw[key] = value;
                applied.accepted.push_back(key);
            }
            settings_ = Derive(file_);
        }
        now = file_.config;
    }
    JsonValue v = Result(written && !applied.accepted.empty());
    if (!written) v.Set("error", Str("config.json could not be updated (write failed) -- setting not saved"));
    else if (applied.accepted.empty()) v.Set("error", Str("no valid keys to apply"));
    if (written && !applied.accepted.empty()) {
        const auto changed = [&](const char* start) {
            return std::any_of(applied.accepted.begin(), applied.accepted.end(), [&](const std::string& k) { return k.rfind(start, 0) == 0; });
        };
        if (raw_values.count("games.list")) games_.SetDecisions(ParseGamesList(raw_values["games.list"]));
        if (changed("games.") || changed("capture.")) LookAtWindows();
        UpdateSession();
        if ((changed("hotkeys.") || changed("record.")) && !Instance().isolated) hotkeys_.Apply(now);
        if (now.engine_autostart != old.engine_autostart && !Instance().isolated && !Autostart(now.engine_autostart))
            Log::Warn("autostart: systemd has no ombra.service for this user");
        std::string keys;
        for (const std::string& k : applied.accepted) keys += " " + k;
        Log::Info("settings:%s", keys.c_str());
    }
    bool dropped = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        dropped = before && before != session_;
    }
    JsonValue accepted = JsonValue::MakeArray(), refused = JsonValue::MakeArray();
    for (const std::string& k : applied.accepted) accepted.arr.push_back(Str(k));
    for (const ConfigIssue& i : rejected) {
        JsonValue o = JsonValue::MakeObject();
        o.Set("key", Str(i.key));
        o.Set("reason", Str(i.message));
        refused.arr.push_back(std::move(o));
    }
    v.Set("tier", Str(ApplyTierStr(preview.apply_tier)));
    v.Set("buffer_dropped", Bool(dropped));
    v.Set("accepted", std::move(accepted));
    v.Set("rejected", std::move(refused));
    return v;
}

JsonValue Engine::OverlayWindows() {
    JsonValue v = Result(true), list = JsonValue::MakeArray();
    for (const Window& w : ListWindows()) {
        const std::string path = w.Program();
        GameVerdict       verdict = GameVerdict::Unknown;
        const std::string game = games_.NameOf(w, &verdict);
        JsonValue o = JsonValue::MakeObject();
        o.Set("title", Str(w.title));
        o.Set("process", Str(path.empty() ? w.app : path.substr(path.rfind('/') + 1)));
        o.Set("image_path", Str(path));
        o.Set("minimized", Bool(false));
        o.Set("foreground", Bool(w.focused));
        o.Set("covers_monitor", Bool(w.fullscreen));
        o.Set("area", Num(static_cast<double>(w.width) * w.height));
        o.Set("is_game", Bool(!game.empty()));
        o.Set("not_game", Bool(verdict == GameVerdict::NotGame));
        o.Set("hwnd", Num(static_cast<double>(w.id)));
        list.arr.push_back(std::move(o));
    }
    v.Set("windows", std::move(list));
    return v;
}

JsonValue Engine::OverlayGames(const JsonValue& req) {
    if (const JsonValue* again = req.Find("rescan"); again && again->b) games_.Rescan();
    JsonValue v = Result(true), list = JsonValue::MakeArray(), seen = JsonValue::MakeArray();
    const std::vector<GameEntry> games = games_.List();
    for (const GameEntry& g : games) {
        JsonValue o = JsonValue::MakeObject();
        o.Set("name", Str(NarrowUtf8(g.name)));
        o.Set("path", Str(NarrowUtf8(g.path)));
        o.Set("source", Str(GameSourceName(g.source)));
        o.Set("game", Bool(g.is_game));
        o.Set("detected", Bool(g.detected));
        if (!g.icon.empty()) o.Set("icon", Str(NarrowUtf8(g.icon)));
        list.arr.push_back(std::move(o));
    }
    std::vector<std::string> once;
    for (const Window& w : ListWindows()) {
        const std::string path = w.Program();
        if (!w.fullscreen || path.empty() || std::count(once.begin(), once.end(), path) || ClassifyImage(games, WideFromUtf8(path)) != GameVerdict::Unknown) continue;
        once.push_back(path);
        JsonValue o = JsonValue::MakeObject();
        o.Set("name", Str(w.app.empty() ? path.substr(path.rfind('/') + 1) : w.app));
        o.Set("path", Str(path));
        o.Set("last_seen", Num(static_cast<double>(std::time(nullptr))));
        seen.arr.push_back(std::move(o));
    }
    v.Set("games", std::move(list));
    v.Set("seen", std::move(seen));
    return v;
}

// ---- previews -------------------------------------------------------------------------------------

void Engine::TakePreviews() {
    std::map<std::string, std::shared_ptr<const Frame>> shots;
    std::vector<std::thread>                            threads;
    const std::vector<Monitor>                          all = ListMonitors();
    for (const Monitor& m : all) shots[m.name];
    for (const Monitor& m : all) threads.emplace_back([&shot = shots[m.name], name = m.name] { shot = TakeOne(MakeWaylandSource(name, false)); });
    for (std::thread& t : threads) t.join();
    std::lock_guard<std::mutex> lock(previews_mutex_);
    previews_ = std::move(shots);
}

JsonValue Engine::Preview(const JsonValue& req, bool window) {
    std::shared_ptr<const Frame> frame;
    std::wstring                 path;
    if (window) {
        const JsonValue* id = req.Find("hwnd");
        if (!id || id->type != Type::Number) return Result(false, "missing hwnd");
        path = WindowThumbPath(static_cast<uint64_t>(id->num));
        for (const Window& w : ListWindows())
            if (w.id == static_cast<uint64_t>(id->num)) frame = TakeOne(MakeWaylandWindowSource(w.app, w.title, false));
    } else {
        const JsonValue* device = req.Find("device");
        if (!device || device->type != Type::String) return Result(false, "missing device");
        path = MonitorThumbPath(device->str);
        {
            std::lock_guard<std::mutex> lock(previews_mutex_);
            if (const auto it = previews_.find(device->str); it != previews_.end()) frame = it->second;
        }
        if (!frame) frame = TakeOne(MakeWaylandSource(device->str, false));
    }
    if (!frame) return Result(false, "no picture came");
    const std::string file = NarrowUtf8(path);
    std::error_code   ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    if (!WritePng(*frame, file, window ? 320 : 960)) return Result(false, "the preview couldn't be written");
    JsonValue v = Result(true);
    v.Set("path", Str(file));
    return v;
}

}  // namespace ombra::lin
