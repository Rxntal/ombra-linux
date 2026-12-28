// The Linux engine: the screens and sounds being buffered, and the clips and recordings made of them.
#pragma once

#include "linux/audio.h"
#include "linux/pipeline.h"
#include "linux/settings.h"
#include "ombra/json.h"
#include "ombra/marker.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ombra::lin {

class Engine {
public:
    // Events for subscribers (protocol.h's subscribe), from any thread.
    using EventSink = std::function<void(const std::string& event, JsonValue fields)>;
    Engine(Settings settings, EventSink events);
    ~Engine();  // finishes a running recording

    // One request of protocol.h's public API: `req` in, the answer without its id. `app` is who asks. Blocks
    // while a clip or recording it waits for is written.
    JsonValue Handle(const std::string& type, const JsonValue& req, const std::string& app);

    struct Session;  // what is captured with one set of settings (engine.cpp)

private:
    struct Recording;
    struct FileResult;

    JsonValue Status();
    JsonValue Clip(const JsonValue& req, const std::string& app);
    JsonValue AddMarker(const JsonValue& req, const std::string& app);
    JsonValue Replay(const JsonValue& req);
    JsonValue RecordStart(const JsonValue& req, const std::string& app);
    JsonValue RecordStop(const JsonValue& req);
    JsonValue SetConfig(const JsonValue& req);

    void       SaveClip(uint64_t id, std::shared_ptr<Session> session, int64_t from, int64_t until, std::string title,
                        std::string app, std::string game, std::vector<FileResult>& results);
    FileResult WriteClip(Session& session, Pipeline& pipeline, int64_t from, int64_t until, const std::string& title,
                         const std::string& app, const std::string& game, time_t pressed);
    void       Record(Recording& r, Pipeline& pipeline, FileResult& result);
    bool       RecordPart(Recording& r, Pipeline& pipeline, int64_t from, int64_t& next, FileResult& result);
    std::string NewPath(const Settings& s, const std::string& game, const std::string& monitor, const std::string& title, time_t at);

    void UpdateSession();  // builds or drops the session for the settings, the switch and a recording
    void WatchGame();
    void Recover();
    void Toast(const std::string& title, const std::string& body, bool problem = false);
    int64_t OldestKept() const;

    const EventSink events_;

    mutable std::mutex         mutex_;  // everything below it
    Settings                   settings_;
    std::shared_ptr<Session>   session_;
    std::shared_ptr<Recording> recording_;
    std::string                game_;
    JsonValue                  recovered_ = JsonValue::MakeArray();

    std::mutex            session_mutex_;  // one UpdateSession at a time; taken before mutex_
    std::mutex            path_mutex_;
    MarkerTimeline        markers_;
    std::atomic<uint64_t> next_clip_{1}, next_recording_{1};

    std::mutex               jobs_mutex_;
    std::condition_variable  jobs_done_;
    int                      jobs_ = 0;  // clips being written that nobody waits for

    std::atomic<bool>       stop_{false};
    std::condition_variable wake_;
    std::thread             game_thread_;
    std::thread             recover_thread_;
};

// A file name's part with what file systems or a Windows PC would refuse replaced by '_'.
std::string CleanFileName(const std::string& name);

}  // namespace ombra::lin
