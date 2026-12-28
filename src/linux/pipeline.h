// One recorded screen: its capture, its encoder and the ring its frames go into, kept alive through faults.
#pragma once

#include "linux/encoder.h"
#include "linux/frame.h"
#include "linux/settings.h"
#include "ombra/ring.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace ombra::lin {

class Pipeline {
public:
    // `make` builds the capture; called again whenever it has to be rebuilt.
    using MakeSource = std::function<std::unique_ptr<FrameSource>(std::string* error)>;
    Pipeline(std::string monitor, Settings settings, MakeSource make);
    ~Pipeline();

    void Restart() { restart_ = true; }  // take the picture anew: `make` has another source now
    std::shared_ptr<const Frame> Newest() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return newest_;
    }

    struct Status {
        bool        running = false;  // frames are being encoded
        std::string problem;          // why not
        std::string encoder;
        int         width = 0, height = 0, bitrate_kbps = 0;
        uint64_t    frames = 0;       // encoded
        uint64_t    repeated = 0;     // of them, ones with nothing new on the screen
        uint64_t    dropped = 0;      // ticks missed because encoding fell behind
        double      encode_ms = 0;    // average time to convert and encode one, lately
    };
    Status             GetStatus() const;
    const std::string& Monitor() const { return monitor_; }
    int                Fps() const { return settings_.framerate; }
    Ring&              Frames() { return ring_; }
    int64_t            Through() const { return through_; }  // frames up to this time are in the ring

private:
    void Run();
    bool RunGeneration();  // until a fault; false when it never encoded a frame
    void SetProblem(const std::string& why);
    bool Wait(int64_t ns);  // false when stopping

    const std::string monitor_;
    const Settings    settings_;
    const MakeSource  make_;
    Ring              ring_;
    std::atomic<int64_t> through_{0};
    uint64_t          tick_base_ = 0;
    bool              first_segment_ = true;

    mutable std::mutex      mutex_;
    std::condition_variable wake_;
    Status                  status_;
    std::shared_ptr<const Frame> newest_;
    std::atomic<bool>       stop_{false}, restart_{false};
    std::thread             thread_;
};

}  // namespace ombra::lin
