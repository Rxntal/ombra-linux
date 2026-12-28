// What the engine runs: a session of captures with one set of settings, and a recording from it.
#pragma once

#include "linux/engine.h"
#include "linux/frame.h"
#include "ombra/config.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ombra::lin {

// Which picture a session records: the monitors, or one window. Changed as windows open and close.
struct Picture {
    std::mutex mutex;
    Window     window;  // id 0: the monitors
};

struct Engine::Session {
    Settings                               settings;  // with Engine::mutex_
    std::shared_ptr<Picture>               picture = std::make_shared<Picture>();
    std::vector<std::unique_ptr<Pipeline>> pipelines;

    Session(const Settings& s, const Window& window) : settings(s) {
        audio_ = AudioCapture::Start(s);  // first, so its sound reaches back to the first picture
        picture->window = window;
        const bool wayland = s.capture_backend == "wayland" || (s.capture_backend == "auto" && WaylandCaptureSupported());
        const std::vector<lin::Monitor> all = ListMonitors();
        const auto with_rate = [&](const std::string& monitor) {
            Settings own = s;
            const lin::Monitor* m = MainMonitor(all);
            for (const lin::Monitor& each : all) if (each.name == monitor) m = &each;
            own.framerate = ResolveFramerate(s.framerate, m ? static_cast<int>(std::lround(m->hz)) : 60);
            return own;
        };
        if (!wayland) {
            const Settings own = with_rate("");
            pipelines.push_back(std::make_unique<Pipeline>("screen", own, [own](std::string* error) {
                auto source = MakePortalSource(own.cursor, own.framerate);
                return source->Start(error) ? std::move(source) : nullptr;
            }));
            return;
        }
        std::vector<std::string> names = s.target == "monitor" ? s.monitors : std::vector<std::string>{window.monitor};
        if (names.empty()) names.push_back("");
        for (const std::string& name : names) {
            // An empty name is looked up at each start: the main monitor may come and go.
            pipelines.push_back(std::make_unique<Pipeline>(name.empty() ? "main" : name, with_rate(name), [s, name, picture = picture](std::string* error) {
                Window window;
                {
                    std::lock_guard<std::mutex> lock(picture->mutex);
                    window = picture->window;
                }
                std::unique_ptr<FrameSource> source;
                if (window.id) {
                    source = MakeWaylandWindowSource(window.app, window.title, s.cursor);
                } else {
                    std::string monitor = name;
                    const std::vector<lin::Monitor> now = ListMonitors();
                    if (std::none_of(now.begin(), now.end(), [&](const lin::Monitor& m) { return m.name == monitor; }) && (monitor.empty() || s.target != "monitor"))
                        if (const lin::Monitor* m = MainMonitor(now)) monitor = m->name;
                    source = MakeWaylandSource(monitor, s.cursor);
                }
                return source->Start(error) ? std::move(source) : nullptr;
            }));
        }
    }
    bool Running() const {
        return std::any_of(pipelines.begin(), pipelines.end(), [](const auto& p) { return p->GetStatus().running; });
    }
    void Show(const Window& window) {
        {
            std::lock_guard<std::mutex> lock(picture->mutex);
            if (picture->window.id == window.id) return;
            picture->window = window;
        }
        for (auto& p : pipelines) p->Restart();
    }
    std::shared_ptr<AudioCapture> Audio() const {
        std::lock_guard<std::mutex> lock(audio_mutex_);
        return audio_;
    }
    void SetAudio(std::shared_ptr<AudioCapture> audio) {
        std::lock_guard<std::mutex> lock(audio_mutex_);
        audio_.swap(audio);
    }

private:
    mutable std::mutex            audio_mutex_;
    std::shared_ptr<AudioCapture> audio_;
};

struct Engine::FileResult {
    std::string              monitor;
    std::string              reason = "nothing_new";  // saved | nothing_new | failed
    std::string              end = "stopped";         // a recording's: stopped | disk_low | write_failed | no_footage
    std::vector<std::string> paths;
    double                   seconds = 0;
};

struct Engine::Recording {
    uint64_t                 id = 0;
    std::shared_ptr<Session> session;
    std::string              app, title, game;
    int64_t                  from = 0;       // the first footage wanted
    time_t                   started = 0;
    std::atomic<int64_t>     until{INT64_MAX};  // set by the stop
    std::atomic<int>         open_files{0};
    std::vector<FileResult>  results;
    std::vector<std::thread> threads;
    std::atomic<int>         running{0};
    std::mutex               stop_mutex;     // two stops at once: the second waits for the first
    bool                     finished = false;
};

}  // namespace ombra::lin
