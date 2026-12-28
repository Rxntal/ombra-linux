#include "linux/engine.h"

#include "linux/desktop.h"
#include "linux/engine_session.h"
#include "linux/platform.h"
#include "linux/toast.h"
#include "ombra/log.h"
#include "ombra/mux.h"
#include "ombra/util.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <sys/statvfs.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace ombra::lin {
namespace {

constexpr double   kMaxAfter     = 120;             // seconds a clip may run on (protocol.h)
constexpr uint64_t kLowDiskBytes = 1ull << 30;      // a recording stops with this much left
constexpr const char* kDefaultGame = "Desktop";

JsonValue Str(const std::string& s) { return JsonValue::MakeStr(s); }
JsonValue Num(double v) { return JsonValue::MakeNum(v); }
JsonValue Bool(bool v) { return JsonValue::MakeBool(v); }
JsonValue OrNull(const std::string& s) { return s.empty() ? JsonValue{} : Str(s); }

JsonValue Ok() {
    JsonValue v = JsonValue::MakeObject();
    v.Set("ok", Bool(true));
    return v;
}
JsonValue Error(const char* code, const std::string& message) {
    JsonValue v = JsonValue::MakeObject();
    v.Set("ok", Bool(false));
    v.Set("error", Str(code));
    v.Set("message", Str(message));
    return v;
}

// A number of the request in [min, max]; `value` stays when it is absent. False: the wrong type or range.
bool ReadNumber(const JsonValue& req, const char* key, double min, double max, double& value) {
    const JsonValue* v = req.Find(key);
    if (!v) return true;
    if (v->type != JsonValue::Type::Number || !std::isfinite(v->num) || v->num < min || v->num > max) return false;
    value = v->num;
    return true;
}
std::string ReadString(const JsonValue& req, const char* key) {
    const JsonValue* v = req.Find(key);
    return v && v->type == JsonValue::Type::String ? v->str : std::string();
}

uint64_t FreeBytes(const std::string& path) {
    struct statvfs s{};
    if (::statvfs(fs::path(path).parent_path().c_str(), &s) != 0) return UINT64_MAX;
    return uint64_t{s.f_bavail} * s.f_frsize;
}

std::string OpenDir() { return GetPaths().state_dir + "/recordings"; }

}  // namespace

std::string CleanFileName(const std::string& name) {
    std::string out;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back(u < 0x20 || u == 0x7F || std::string("<>:\"/\\|?*").find(c) != std::string::npos ? '_' : c);
    }
    // 120 bytes, never half a character; no space or dot at the ends (a dot first would hide it).
    if (out.size() > 120) {
        size_t n = 120;
        while (n > 0 && (static_cast<unsigned char>(out[n]) & 0xC0) == 0x80) --n;
        out.resize(n);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    size_t first = 0;
    while (first < out.size() && (out[first] == ' ' || out[first] == '.')) ++first;
    return out.substr(first);
}

Engine::Engine(SettingsFile file, EventSink events)
    : events_(std::move(events)), file_(std::move(file)), settings_(Derive(file_)), markers_(Seconds(kMarkerTrailSeconds)) {
    recover_thread_ = std::thread([this] { Recover(); });
    gpu_thread_ = std::thread([this] {
        Log::SetThreadName("gpus");
        std::vector<Gpu> gpus = ListGpus();
        const std::vector<lin::Monitor> all = ListMonitors();
        const lin::Monitor*             m = MainMonitor(all);
        std::lock_guard<std::mutex>     lock(mutex_);
        gpus_ = std::move(gpus);
        gpus_ready_ = true;
        gpus_known_.notify_all();
        // The bitrate the preset stands for here, which the settings show.
        if (const int kbps = m ? PresetBitrateFor(file_.config, m->width, m->height, static_cast<int>(std::lround(m->hz)), GpuCaps()) : 0)
            file_.config.encode_bitrate_kbps = kbps;
    });
    games_.SetDecisions(ParseGamesList(file_.raw["games.list"]));
    games_.Rescan();
    LookAtWindows();
    UpdateSession();
    // A test engine leaves the desktop's keys alone.
    if (!std::getenv("OMBRA_HOME")) hotkeys_.Apply(file_.config);
    game_thread_ = std::thread([this] { WatchWindows(); });
}

Engine::~Engine() {
    stop_ = true;
    wake_.notify_all();
    game_thread_.join();
    recover_thread_.join();
    gpu_thread_.join();
    RecordStop(JsonValue::MakeObject());
    {
        std::unique_lock<std::mutex> lock(jobs_mutex_);
        jobs_done_.wait(lock, [this] { return jobs_ == 0; });
    }
    std::lock_guard<std::mutex> lock(mutex_);
    session_.reset();
}

void Engine::Toast(const std::string& event, double seconds, const std::string& game, int files) {
    Config config;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config = file_.config;
    }
    ShowToast(config, event, seconds, game, files);
}

int64_t Engine::OldestKept() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return QpcNow() - Seconds(settings_.buffer_seconds + settings_.keyframe_sec + 1);
}

// A running recording keeps the session it has: settings changed meanwhile apply once it ends.
void Engine::UpdateSession() {
    std::lock_guard<std::mutex> one(session_mutex_);
    std::shared_ptr<Session>    old, sound;
    Settings                    wanted;
    Window                      window;
    bool                        want = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        window = target_;
        if (session_ && (recording_ || settings_.target != "monitor") && (window.id || settings_.target == "game")) session_->Show(window);
        if (recording_) return;
        want = settings_.replay && (settings_.target == "window" ? target_.id != 0 : settings_.mode == "desktop" || game_open_);
        if (session_ && want) {
            // What only names files doesn't touch the capture, and sound is set up apart from the picture.
            Settings same = session_->settings;
            same.output_root      = settings_.output_root;
            same.filename         = settings_.filename;
            same.per_game_folders = settings_.per_game_folders;
            same.replay           = settings_.replay;
            same.mode             = settings_.mode;
            const auto shape = [](std::vector<AudioSource> list) {
                for (AudioSource& a : list) a.gain_db = 0;
                return list;
            };
            const bool new_sound = shape(same.audio) != shape(settings_.audio) || same.full_mix != settings_.full_mix || same.audio_kbps != settings_.audio_kbps;
            if (!new_sound && same.audio != settings_.audio)
                for (const AudioSource& a : settings_.audio) session_->Audio()->SetGain(a.id, a.gain_db);
            same.audio      = settings_.audio;
            same.full_mix   = settings_.full_mix;
            same.audio_kbps = settings_.audio_kbps;
            if (same == settings_) {
                session_->settings = settings_;
                if (!new_sound) return;
                sound = session_;
            }
        }
        if (!session_ && !want) return;
        wanted = settings_;
        if (!sound) {
            old = std::move(session_);
            session_.reset();
        }
    }
    if (sound) {
        sound->SetAudio(AudioCapture::Start(wanted));  // the footage held keeps the picture; its older sound goes
        return;
    }
    const bool had = old != nullptr;
    old.reset();  // outside the lock: joins its threads (a clip being written keeps it a little longer)
    if (want) {
        auto fresh = std::make_shared<Session>(wanted, window);
        std::lock_guard<std::mutex> lock(mutex_);
        session_ = std::move(fresh);
    }
    if (had != want) {
        JsonValue f = JsonValue::MakeObject();
        f.Set("buffering", Bool(want));
        events_("buffering", std::move(f));
    }
}

// Which game is in front or still open, and which window the settings want recorded.
void Engine::LookAtWindows() {
    const std::vector<Window> windows = ListWindows();
    std::string               front, open, target_app;
    Window                    game, wanted, before;
    std::string               mode;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        before     = target_;
        mode       = settings_.target;
        target_app = settings_.target_window;
    }
    const auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    for (const Window& w : windows) {
        GameVerdict       verdict = GameVerdict::Unknown;
        const std::string name = games_.NameOf(w, &verdict);
        if (!name.empty()) {
            if (w.focused) front = name;
            // In front first, then the one recorded so far.
            if (game.id == 0 || w.focused || (w.id == before.id && !game.focused)) {
                game = w;
                open = name;
            }
        }
        if (mode == "window" && !target_app.empty()) {
            const std::string want = lower(target_app);
            const bool exact = lower(w.Program()) == want || lower(w.app) == want;
            if (exact || lower(w.app).find(want) != std::string::npos || lower(w.title).find(want) != std::string::npos)
                if (wanted.id == 0 || w.id == before.id) wanted = w;
        }
    }
    if (mode == "game") wanted = game;
    std::string              was;
    std::shared_ptr<Session> session;
    bool                     changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        was      = game_;
        game_    = open;
        changed  = game_open_ != !open.empty() || target_.id != wanted.id;
        game_open_ = !open.empty();
        target_  = mode == "monitor" ? Window{} : wanted;
        session  = session_;
    }
    if (session) session->Audio()->SetGame({game.pid, game.app});
    if (changed && game_thread_.joinable()) UpdateSession();
    if (was == open) return;
    for (const bool start : {false, true}) {
        const std::string& name = start ? open : was;
        if (name.empty()) continue;
        JsonValue f = JsonValue::MakeObject();
        f.Set("game", Str(name));
        events_(start ? "game_start" : "game_end", std::move(f));
    }
}

void Engine::WatchWindows() {
    Log::SetThreadName("game");
    GameMarkers game_markers(markers_, QpcFrequency());
    std::string before;
    for (int round = 1; !stop_; ++round) {
        LookAtWindows();
        std::string now;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            now = game_;
        }
        if (now != before) game_markers.Update(now, QpcNow(), OldestKept());
        before = now;
        if (round % 5 == 0) hotkeys_.Check();
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, std::chrono::seconds(2), [this] { return stop_.load(); });
    }
}

// ---- requests -------------------------------------------------------------------------------------

JsonValue Engine::Handle(const std::string& type, const JsonValue& req, const std::string& app) {
    if (type == "status") return Status();
    if (type == "clip") return Clip(req, app);
    if (type == "marker") return AddMarker(req, app);
    if (type == "replay") return Replay(req);
    if (type == "record_start") return RecordStart(req, app);
    if (type == "record_stop") return RecordStop(req);
    if (type == "screenshot") return Screenshot();
    return Error("unknown_type", "unknown request \"" + type + "\"");
}

JsonValue Engine::Status() {
    std::lock_guard<std::mutex> lock(mutex_);
    JsonValue v = Ok();
    v.Set("replay", Bool(settings_.replay));
    v.Set("buffering", Bool(session_ && session_->Running()));
    v.Set("game", OrNull(game_));
    v.Set("buffer_seconds", Num(settings_.buffer_seconds));
    JsonValue recordings = JsonValue::MakeArray();
    if (recording_) {
        JsonValue r = JsonValue::MakeObject();
        r.Set("recording", Num(static_cast<double>(recording_->id)));
        r.Set("seconds", Num(std::max(0.0, static_cast<double>(QpcNow() - recording_->from) / 1e9)));
        recordings.arr.push_back(std::move(r));
    }
    v.Set("recordings", std::move(recordings));
    v.Set("recovered", recovered_);
    // Beyond the Windows version's answer: how each screen is doing.
    JsonValue screens = JsonValue::MakeArray();
    if (session_) {
        for (const auto& p : session_->pipelines) {
            const Pipeline::Status s = p->GetStatus();
            const auto             span = p->Frames().HeldSpan();
            JsonValue              o = JsonValue::MakeObject();
            o.Set("monitor", Str(p->Monitor()));
            o.Set("running", Bool(s.running));
            o.Set("problem", OrNull(s.problem));
            o.Set("encoder", OrNull(s.encoder));
            o.Set("width", Num(s.width));
            o.Set("height", Num(s.height));
            o.Set("fps", Num(p->Fps()));
            o.Set("bitrate_kbps", Num(s.bitrate_kbps));
            o.Set("held_seconds", Num(span ? static_cast<double>(span->newest_qpc - span->oldest_qpc) / 1e9 : 0));
            o.Set("held_mb", Num(static_cast<double>(p->Frames().LiveBytes()) / 1e6));
            o.Set("frames", Num(static_cast<double>(s.frames)));
            o.Set("repeated", Num(static_cast<double>(s.repeated)));
            o.Set("dropped", Num(static_cast<double>(s.dropped)));
            o.Set("encode_ms", Num(s.encode_ms));
            screens.arr.push_back(std::move(o));
        }
    }
    v.Set("screens", std::move(screens));
    JsonValue audio = JsonValue::MakeArray();
    if (session_)
        for (const auto audio_now = session_->Audio(); const auto& t : audio_now->Tracks()) audio.arr.push_back(Str(t->Format().name));
    v.Set("audio_tracks", std::move(audio));
    return v;
}

JsonValue Engine::Replay(const JsonValue& req) {
    const JsonValue* on = req.Find("replay");
    if (!on || on->type != JsonValue::Type::Bool) return Error("bad_request", "replay needs true or false");
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        changed = settings_.replay != on->b;
        settings_.replay = on->b;
        file_.replay = on->b;
        if (changed) SaveReplay(on->b);
    }
    if (changed) {
        UpdateSession();
        JsonValue f = JsonValue::MakeObject();
        f.Set("replay", Bool(on->b));
        events_("replay", std::move(f));
        Toast(on->b ? "buffer_on" : "buffer_off");
    }
    JsonValue v = Ok();
    v.Set("replay", Bool(on->b));
    v.Set("changed", Bool(changed));
    return v;
}

JsonValue Engine::AddMarker(const JsonValue& req, const std::string& app) {
    Marker marker;
    double at = 0, buffer = 0;
    std::shared_ptr<Session> session;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        buffer  = settings_.buffer_seconds;
        session = session_;
    }
    if (!ReadNumber(req, "at", -buffer, 0, at)) return Error("bad_request", "at is seconds from now, back to the buffer's length");
    const auto label = CleanMarkerLabel(ReadString(req, "label"));
    if (!label) return Error("bad_request", "a label is at most 64 characters");
    if (const std::string kind = ReadString(req, "kind"); !kind.empty()) {
        const auto type = ParseMarkerType(kind);
        if (!type) return Error("bad_request", "unknown marker kind \"" + kind + "\"");
        marker.type = *type;
    }
    const bool pressed = app == "Command line";  // the shortcut
    if (!session || !session->Running()) {
        if (pressed) Toast("bookmark_nothing");
        return Error("replay_off", "nothing is being recorded to mark");
    }
    marker.label     = *label;
    marker.owner     = app;
    marker.qpc       = QpcNow() + Seconds(at);
    const JsonValue* important = req.Find("important");
    marker.important = important && important->type == JsonValue::Type::Bool && important->b;
    if (markers_.Add(marker, kUserMarkerKey, OldestKept()) != MarkerTimeline::AddResult::kAdded)
    {
        if (pressed) Toast("bookmark_full");
        return Error("too_many_markers", "too many markers in the footage held");
    }
    if (pressed) Toast("bookmark_added");
    JsonValue v = Ok();
    v.Set("marker", Num(static_cast<double>(marker.id)));
    return v;
}

std::string Engine::NewPath(const Settings& s, const std::string& game, const std::string& monitor, const std::string& title, time_t at, const char* extension) {
    std::string name = CleanFileName(game);
    if (name.empty()) name = kDefaultGame;
    std::string dir = s.output_root;
    if (s.per_game_folders) dir += "/" + name;
    char day[16], hour[16];
    tm   local{};
    localtime_r(&at, &local);
    std::strftime(day, sizeof(day), "%Y-%m-%d", &local);
    std::strftime(hour, sizeof(hour), "%H-%M-%S", &local);
    std::string file = s.filename.empty() ? "{game} {date} {time}{monitor_suffix}" : s.filename;
    if (file.size() > 4 && file.compare(file.size() - 4, 4, ".mp4") == 0) file.resize(file.size() - 4);
    if (!monitor.empty() && file.find("{monitor_suffix}") == std::string::npos) file += "{monitor_suffix}";
    const std::string suffix_text = monitor.empty() ? "" : " - " + CleanFileName(monitor);
    for (const auto& [mark, value] : {std::pair<const char*, const std::string>{"{game}", name}, {"{date}", day}, {"{time}", hour}, {"{monitor_suffix}", suffix_text}})
        for (size_t p; (p = file.find(mark)) != std::string::npos;) file.replace(p, std::strlen(mark), value);
    file = CleanFileName(file);
    if (file.empty()) file = name;
    std::string stem = dir + "/" + file;
    if (const std::string t = CleanFileName(title); !t.empty()) stem += " - " + t;

    // Taken by creating it, so two clips at once never choose the same name.
    std::lock_guard<std::mutex> lock(path_mutex_);
    std::error_code             ec;
    fs::create_directories(dir, ec);
    for (int i = 0; i < 1000; ++i) {
        char suffix[8] = "";
        if (i) std::snprintf(suffix, sizeof(suffix), "_%03d", i);
        const std::string path = stem + suffix + extension;
        const int         fd   = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0) {
            ::close(fd);
            return path;
        }
        if (errno != EEXIST) break;
    }
    Log::Error("can't write to \u00AB%s\u00BB", dir.c_str());
    return {};
}

// ---- clips ----------------------------------------------------------------------------------------

JsonValue Engine::Clip(const JsonValue& req, const std::string& app) {
    const int64_t            pressed = QpcNow();
    std::shared_ptr<Session> session;
    std::string              game;
    double                   buffer = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!settings_.replay) return Error("replay_off", "Instant Replay is off");
        session = session_;
        game    = game_;
        buffer  = settings_.buffer_seconds;
    }
    double before = buffer, after = 0;
    if (!ReadNumber(req, "before", 0, 1e9, before)) return Error("bad_request", "before is seconds, 0 or more");
    if (!ReadNumber(req, "after", 0, 1e9, after)) return Error("bad_request", "after is seconds, 0 or more");
    before = std::min(before, buffer);
    after  = std::min(after, kMaxAfter);
    if (!session) return Error("busy", "the buffer is being set up: try again");
    if (!session->Running()) {
        const std::string why = session->pipelines.front()->GetStatus().problem;
        return Error("nothing_new", why.empty() ? "nothing has been recorded yet" : "nothing is being recorded: " + why);
    }
    const uint64_t   id   = next_clip_++;
    const JsonValue* wait = req.Find("wait");
    const std::string title = ReadString(req, "title");
    const int64_t    from = pressed - Seconds(before), until = pressed + Seconds(after);

    JsonValue v = Ok();
    v.Set("clip", Num(static_cast<double>(id)));
    v.Set("extended", Bool(false));
    if (!wait || wait->type != JsonValue::Type::Bool || !wait->b) {
        {
            std::lock_guard<std::mutex> lock(jobs_mutex_);
            ++jobs_;
        }
        std::thread([=, this] {
            Log::SetThreadName("clip");
            std::vector<FileResult> results;
            SaveClip(id, session, from, until, title, app, game, results);
            std::lock_guard<std::mutex> lock(jobs_mutex_);
            --jobs_;
            jobs_done_.notify_all();
        }).detach();
        return v;
    }
    std::vector<FileResult> results;
    SaveClip(id, session, from, until, title, app, game, results);
    JsonValue   monitors = JsonValue::MakeArray();
    std::string first;
    bool        failed = false;
    for (const FileResult& r : results) {
        const std::string path = r.paths.empty() ? "" : r.paths.front();
        if (first.empty()) first = path;
        failed |= r.reason == "failed";
        JsonValue o = JsonValue::MakeObject();
        o.Set("monitor", Str(r.monitor));
        o.Set("reason", Str(r.reason));
        o.Set("path", OrNull(path));
        o.Set("fell_back", Bool(false));
        o.Set("seconds", Num(r.seconds));
        monitors.arr.push_back(std::move(o));
    }
    if (failed) v = Error("failed", "a clip couldn't be written; see the log in " + GetPaths().state_dir);
    else if (first.empty()) v = Error("nothing_new", "there is no footage to save yet");
    v.Set("clip", Num(static_cast<double>(id)));
    v.Set("extended", Bool(false));
    v.Set("path", OrNull(first));
    v.Set("monitors", std::move(monitors));
    return v;
}

void Engine::SaveClip(uint64_t id, std::shared_ptr<Session> session, int64_t from, int64_t until, std::string title,
                      std::string app, std::string game, std::vector<FileResult>& results) {
    const time_t pressed = std::time(nullptr);
    results.resize(session->pipelines.size());
    std::vector<std::thread> threads;
    for (size_t i = 0; i < results.size(); ++i)
        threads.emplace_back([&, i] { results[i] = WriteClip(*session, *session->pipelines[i], from, until, title, app, game, pressed); });
    for (std::thread& t : threads) t.join();

    JsonValue paths = JsonValue::MakeArray();
    double    seconds = 0;
    bool      failed = false;
    for (const FileResult& r : results) {
        for (const std::string& p : r.paths) paths.arr.push_back(Str(p));
        seconds = std::max(seconds, r.seconds);
        failed |= r.reason == "failed";
    }
    if (!paths.arr.empty()) {
        Marker m;
        m.type  = MarkerType::kClipSaved;
        m.owner = kOmbraMarkerOwner;
        m.qpc   = until;
        markers_.Add(m, kOmbraMarkerKey, OldestKept());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_saved_ = paths.arr.front().str;
        }
        Toast("save_ok", seconds, game, static_cast<int>(paths.arr.size()));
        JsonValue f = JsonValue::MakeObject();
        f.Set("app", Str(app));
        f.Set("clip", Num(static_cast<double>(id)));
        f.Set("seconds", Num(seconds));
        f.Set("paths", std::move(paths));
        events_("clip_saved", std::move(f));
    }
    if (failed) Toast("save_failed");
    else if (seconds == 0) Toast("save_nothing_new");
}

Engine::FileResult Engine::WriteClip(Session& session, Pipeline& pipeline, int64_t from, int64_t until, const std::string& title,
                                     const std::string& app, const std::string& game, time_t pressed) {
    FileResult    result;
    result.monitor = pipeline.Monitor();
    // Held before the wait, so a clip that runs on for minutes doesn't lose its start.
    Ring&         ring = pipeline.Frames();
    RingPin       hold = ring.PinCovering(from, until);
    const int64_t give_up = until + 2 * kSecond;
    while (pipeline.Through() < until && QpcNow() < give_up) SleepUntil(QpcNow() + kSecond / 100);
    RingPin pin = ring.PinCovering(from, until);
    hold.Unpin();
    if (pin.empty()) return result;
    const auto params = pin.Params();
    const uint32_t fps = params && params->fps ? params->fps : static_cast<uint32_t>(pipeline.Fps());
    result.seconds = static_cast<double>(pin.back().index - pin.front().index + 1) / fps;
    if (!params || result.seconds < 1) {
        result.seconds = 0;
        return result;
    }

    const int64_t first = pin.front().qpc, end = pin.back().qpc + kSecond / fps;
    std::vector<MuxAudioTrack> tracks;
    const auto audio = session.Audio();
    for (const auto& source : audio->Tracks()) {
        const int64_t late = QpcNow() + kSecond;
        while (source->Through() < end && QpcNow() < late) SleepUntil(QpcNow() + kSecond / 100);
        RingPin       sound = source->Frames().Pin(first - kAudioLead, end);
        MuxAudioTrack track = source->Format();
        if (TakeAudio(sound, first, end, track)) tracks.push_back(std::move(track));
        else Log::Warn("clip: no %s sound for it", track.name.c_str());
    }

    FileClock clock(QpcFrequency(), fps);
    std::vector<MuxVideoSample> samples;
    samples.reserve(pin.size());
    for (const AuDescriptor& d : pin) {
        clock.Add(d.qpc, d.index);
        samples.push_back({d.is_keyframe, d.index});
    }
    const MuxMarkers markers = MarkersForFile(markers_.ForFile(first, end, {}), clock);

    Settings naming;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        naming = settings_;
    }
    const std::string path = NewPath(naming, game, session.pipelines.size() > 1 ? pipeline.Monitor() : "", title, pressed);
    result.reason = "failed";
    if (path.empty()) return result;
    const int64_t began = QpcNow();
    const bool ok = MuxWriteMp4(WideFromUtf8(path), params->codec_header, params->width, params->height, fps, samples,
                                [&](size_t i, std::vector<uint8_t>& bytes) {
                                    if (!pin.ReadInto(pin[i], bytes)) return false;
                                    pin.ReleaseThrough(pin[i]);
                                    return true;
                                },
                                tracks, params->codec, 1, {}, markers);
    if (!ok) {
        std::error_code ec;
        fs::remove(path, ec);
        Log::Error("clip: writing \u00AB%s\u00BB failed", path.c_str());
        return result;
    }
    result.reason = "saved";
    result.paths.push_back(path);
    Log::Info("clip: %.1f s for %s written in %.0f ms", result.seconds, app.c_str(), static_cast<double>(QpcNow() - began) / 1e6);
    return result;
}

JsonValue Engine::Screenshot() {
    std::shared_ptr<Session> session;
    Settings                 s;
    std::string              game;
    Window                   window;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        session = session_;
        s       = settings_;
        game    = game_;
        window  = target_;
    }
    std::vector<std::pair<std::string, std::shared_ptr<const Frame>>> shots;
    if (session)
        for (const auto& p : session->pipelines)
            if (auto frame = p->Newest()) shots.emplace_back(p->Monitor(), std::move(frame));
    if (shots.empty()) {
        const std::vector<lin::Monitor> all = ListMonitors();
        const lin::Monitor*             main = MainMonitor(all);
        auto frame = window.id ? TakeOne(MakeWaylandWindowSource(window.app, window.title, s.cursor)) : main ? TakeOne(MakeWaylandSource(main->name, s.cursor)) : nullptr;
        if (frame) shots.emplace_back("main", std::move(frame));
    }
    JsonValue paths = JsonValue::MakeArray();
    for (const auto& [monitor, frame] : shots) {
        const std::string path = NewPath(s, game, shots.size() > 1 ? monitor : "", "", std::time(nullptr), ".png");
        if (!path.empty() && WritePng(*frame, path, 0)) paths.arr.push_back(Str(path));
        else if (!path.empty()) ::unlink(path.c_str());
    }
    const bool saved = !paths.arr.empty();
    Toast(saved ? "shot_saved" : "shot_failed");
    JsonValue v = saved ? Ok() : Error("failed", "no picture came from the screen");
    v.Set("paths", std::move(paths));
    return v;
}

// ---- recordings -----------------------------------------------------------------------------------

JsonValue Engine::RecordStart(const JsonValue& req, const std::string& app) {
    double before = 0;
    if (!ReadNumber(req, "before", 0, 1e9, before)) return Error("bad_request", "before is seconds, 0 or more");
    auto r = std::make_shared<Recording>();
    {
        std::lock_guard<std::mutex> one(session_mutex_);
        const int64_t               now = QpcNow();
        Settings                    settings;
        Window                      window;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (recording_) {
                JsonValue v = Error("already_recording", "a recording is already running");
                v.Set("recording", Num(static_cast<double>(recording_->id)));
                return v;
            }
            settings   = settings_;
            window     = target_;
            r->session = session_;
            r->game    = game_;
        }
        if (!r->session) r->session = std::make_shared<Session>(settings, window);  // Instant Replay is off, or waits for a game
        r->id      = next_recording_++;
        r->app     = app;
        r->title   = ReadString(req, "title");
        r->from    = now - Seconds(std::min(before, settings.buffer_seconds));
        r->started = std::time(nullptr);
        r->results.resize(r->session->pipelines.size());
        std::lock_guard<std::mutex> lock(mutex_);
        session_   = r->session;
        recording_ = r;
    }
    r->running = static_cast<int>(r->results.size());
    for (size_t i = 0; i < r->results.size(); ++i) {
        r->threads.emplace_back([this, r = r.get(), i] {
            Log::SetThreadName("record");
            Record(*r, *r->session->pipelines[i], r->results[i]);
            --r->running;
        });
    }
    for (int i = 0; i < 1200 && r->open_files == 0 && r->running > 0; ++i) SleepUntil(QpcNow() + kSecond / 100);
    if (r->open_files == 0) {
        const std::string why = r->session->pipelines.front()->GetStatus().problem;
        RecordStop(JsonValue::MakeObject());
        return Error("nothing_new", why.empty() ? "no picture came to record" : "can't record: " + why);
    }
    JsonValue f = JsonValue::MakeObject();
    f.Set("app", Str(app));
    f.Set("recording", Num(static_cast<double>(r->id)));
    events_("recording_started", std::move(f));
    Toast("record_started");
    JsonValue v = Ok();
    v.Set("recording", Num(static_cast<double>(r->id)));
    return v;
}

JsonValue Engine::RecordStop(const JsonValue& req) {
    std::shared_ptr<Recording> r;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        r = recording_;
    }
    const JsonValue* id = req.Find("recording");
    if (!r || (id && (id->type != JsonValue::Type::Number || id->num != static_cast<double>(r->id))))
        return Error("not_recording", "that recording isn't running");
    std::lock_guard<std::mutex> stopping(r->stop_mutex);
    if (r->finished) return Error("not_recording", "that recording isn't running");
    r->until = QpcNow();
    for (std::thread& t : r->threads) t.join();
    r->finished = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        recording_.reset();
    }

    JsonValue   paths = JsonValue::MakeArray(), monitors = JsonValue::MakeArray();
    std::string end = "stopped";
    double      seconds = 0;
    for (const FileResult& f : r->results) {
        JsonValue own = JsonValue::MakeArray();
        for (const std::string& p : f.paths) {
            own.arr.push_back(Str(p));
            paths.arr.push_back(Str(p));
        }
        if (f.end != "stopped") end = f.end;
        seconds = std::max(seconds, f.seconds);
        JsonValue o = JsonValue::MakeObject();
        o.Set("monitor", Str(f.monitor));
        o.Set("reason", Str(f.reason));
        o.Set("end", Str(f.end));
        o.Set("paths", std::move(own));
        o.Set("fell_back", Bool(false));
        o.Set("seconds", Num(f.seconds));
        monitors.arr.push_back(std::move(o));
    }
    const bool saved = !paths.arr.empty();
    JsonValue  v = saved ? Ok() : Error(end == "write_failed" ? "failed" : "nothing_new", "nothing was recorded");
    v.Set("recording", Num(static_cast<double>(r->id)));
    v.Set("end", Str(end));
    v.Set("seconds", Num(seconds));
    v.Set("paths", paths);
    v.Set("monitors", std::move(monitors));
    if (saved) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_saved_ = paths.arr.front().str;
        }
        if (end == "stopped") Toast("record_saved", seconds, r->game, static_cast<int>(paths.arr.size()));
    }
    JsonValue f = JsonValue::MakeObject();
    f.Set("app", Str(r->app));
    f.Set("recording", Num(static_cast<double>(r->id)));
    f.Set("reason", Str(saved ? "saved" : "nothing_new"));
    f.Set("end", Str(end));
    f.Set("seconds", Num(seconds));
    f.Set("paths", std::move(paths));
    events_("recording_stopped", std::move(f));
    r->session.reset();
    r.reset();
    if (!stop_) {
        // With the replay off, this session was only the recording's.
        bool drop = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            drop = !settings_.replay;
        }
        UpdateSession();
        if (drop) Log::Info("recording: ended; Instant Replay is off, so capture stops");
    }
    return v;
}

// One monitor's files, a new one after each break (a new resolution, an encoder that had to restart).
void Engine::Record(Recording& r, Pipeline& pipeline, FileResult& result) {
    result.monitor = pipeline.Monitor();
    int64_t from = r.from;
    while (RecordPart(r, pipeline, from, from, result)) {}
    if (result.paths.empty()) result.end = result.end == "stopped" ? "no_footage" : result.end;
    else result.reason = "saved";
    if (result.end == "disk_low") Toast("record_disk_low");
    if (result.end == "write_failed") Toast("record_write_failed");
}

// False when the recording is over; else `next` is where the next part starts.
bool Engine::RecordPart(Recording& r, Pipeline& pipeline, int64_t from, int64_t& next, FileResult& result) {
    Ring&   ring = pipeline.Frames();
    RingPin pin;
    while ((pin = ring.PinCovering(from, r.until)).empty() || !pin.Params()) {
        if (QpcNow() > r.until) return false;
        SleepUntil(QpcNow() + kSecond / 50);
    }
    const auto     params = pin.Params();
    const uint32_t fps    = params->fps;
    const int64_t  first  = pin.front().qpc;

    struct Sound {
        RingPin                   pin;
        std::vector<AuDescriptor> fresh;  // read next
        AudioTrack*               source;
    };
    std::vector<Sound>         sounds;
    std::vector<MuxAudioTrack> formats;
    const auto audio = r.session->Audio();
    for (const auto& source : audio->Tracks()) {
        const int64_t late = QpcNow() + kSecond;
        while (source->Through() <= first && QpcNow() < late) SleepUntil(QpcNow() + kSecond / 100);
        Sound         s{source->Frames().Pin(first - kAudioLead, r.until), {}, source.get()};
        MuxAudioTrack format = source->Format();
        const int     at     = AudioStart(s.pin.Aus(), first, format.skip_samples);
        if (at < 0) continue;
        s.fresh.assign(s.pin.begin() + at, s.pin.end());
        sounds.push_back(std::move(s));
        formats.push_back(std::move(format));
    }

    const std::string path = NewPath(r.session->settings, r.game, r.session->pipelines.size() > 1 ? pipeline.Monitor() : "",
                                     r.title, r.started);
    // Named here while it is open, for Recover after a crash.
    const std::string note = OpenDir() + "/" + std::to_string(::getpid()) + "-" + std::to_string(QpcNow());
    Mp4FragmentedWriter writer;
    if (!path.empty()) WriteTextFile(note, path);
    if (path.empty() || !writer.Open(WideFromUtf8(path), params->codec_header, params->width, params->height, fps, params->codec,
                                     {}, formats)) {
        std::error_code ec;
        fs::remove(note, ec);
        if (!path.empty()) fs::remove(path, ec);
        result.end = "write_failed";
        return false;
    }
    ++r.open_files;
    const MarkerTimeline::Hold hold = markers_.HoldFrom(first);

    FileClock                 clock(QpcFrequency(), fps);
    std::vector<AuDescriptor> fresh = pin.Aus();
    std::vector<uint8_t>      bytes;
    int64_t                   last = first;
    uint64_t                  first_tick = pin.front().index, last_tick = first_tick;
    bool                      ok = true, more = false;
    TailState                 state = TailState::kOpen;
    int64_t                   next_disk_check = 0;

    const auto write_sound = [&](size_t i, int64_t end) {
        Sound& s = sounds[i];
        for (const AuDescriptor& d : s.fresh) {
            if (d.qpc >= end) break;
            MuxAudioFrame f;
            if (!s.pin.ReadInto(d, f.data)) return;
            writer.AddAudio(i, f);
            s.pin.ReleaseThrough(d);
        }
        s.fresh.clear();
    };
    while (true) {
        for (const AuDescriptor& d : fresh) {
            ok = pin.ReadInto(d, bytes) && writer.AddVideo({d.is_keyframe, d.index}, bytes);
            if (!ok) break;
            pin.ReleaseThrough(d);
            clock.Add(d.qpc, d.index);
            last      = d.qpc;
            last_tick = d.index;
        }
        if (!ok) {
            result.end = "write_failed";
            break;
        }
        if (state != TailState::kOpen) break;
        for (size_t i = 0; i < sounds.size(); ++i) {
            write_sound(i, r.until);
            sounds[i].pin.Follow(r.until, sounds[i].fresh);
        }
        const int64_t now = QpcNow();
        if (now > next_disk_check) {
            next_disk_check = now + 2 * kSecond;
            if (FreeBytes(path) < kLowDiskBytes) {
                result.end = "disk_low";
                break;
            }
        }
        // Past the end and nothing came to reach it: the screen is gone. What there is, is the recording.
        if (now > r.until && now - r.until > 2 * kSecond) break;
        SleepUntil(now + kSecond / 10);
        state = pin.Follow(r.until, fresh);
    }
    pin.Unpin();
    if (state == TailState::kSegmentEnded && ok) {
        next = last + 1;
        more = QpcNow() < r.until;
    }
    if (state == TailState::kBroken && result.end == "stopped") {
        // The disk fell too far behind: go on in a new file from now.
        Log::Warn("recording: writing fell behind, starting a new file");
        next = QpcNow();
        more = next < r.until;
    }

    const int64_t end = last + kSecond / fps;
    for (size_t i = 0; i < sounds.size(); ++i) {
        const int64_t late = QpcNow() + kSecond;
        while (sounds[i].source->Through() < end && QpcNow() < late) SleepUntil(QpcNow() + kSecond / 100);
        write_sound(i, end);
        sounds[i].pin.Follow(end, sounds[i].fresh);
        write_sound(i, end);
    }
    const bool finished = writer.Finish(1, MarkersForFile(markers_.ForFile(first, end, {}), clock));
    std::error_code ec;
    if (finished || !writer.HasFile()) fs::remove(note, ec);
    if (!finished) Log::Error("recording: finishing \u00AB%s\u00BB failed", path.c_str());
    if (writer.HasFile()) {
        result.paths.push_back(path);
        result.seconds += static_cast<double>(last_tick - first_tick + 1) / fps;
    }
    return more;
}

// Recordings a crash or a power cut left open: made into plain files, as the Windows version does at its start.
void Engine::Recover() {
    Log::SetThreadName("recover");
    std::error_code ec;
    std::vector<fs::path> notes;
    for (const auto& e : fs::directory_iterator(OpenDir(), ec)) notes.push_back(e.path());
    for (const fs::path& note : notes) {
        // This engine's own are being written now.
        if (note.filename().string().rfind(std::to_string(::getpid()) + "-", 0) == 0) continue;
        const std::string path = ReadTextFile(note.string());
        const auto        r    = Mp4FragmentedWriter::Recover(WideFromUtf8(path), {});
        Log::Info("recovery: \u00AB%s\u00BB: %s %s", path.c_str(), Mp4FragmentedWriter::RecoveryName(r.result), r.detail.c_str());
        using Recovery = Mp4FragmentedWriter::Recovery;
        if (r.result != Recovery::kInUse && r.result != Recovery::kFailed) fs::remove(note, ec);
        if (r.result != Recovery::kRecovered) continue;
        JsonValue paths = JsonValue::MakeArray();
        paths.arr.push_back(Str(path));
        JsonValue f = JsonValue::MakeObject();
        f.Set("recording", Num(static_cast<double>(next_recording_++)));
        f.Set("seconds", Num(static_cast<double>(r.video_ms) / 1000));
        f.Set("paths", std::move(paths));
        {
            std::lock_guard<std::mutex> lock(mutex_);
            recovered_.arr.push_back(f);
        }
        events_("recording_recovered", std::move(f));
        Toast("record_recovered");
    }
}

}  // namespace ombra::lin
