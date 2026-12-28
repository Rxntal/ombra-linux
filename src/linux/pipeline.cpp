#include "linux/pipeline.h"

#include "linux/platform.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <algorithm>
#include <chrono>
#include <unistd.h>

namespace ombra::lin {

Pipeline::Pipeline(std::string monitor, Settings settings, MakeSource make)
    : monitor_(std::move(monitor)), settings_(std::move(settings)), make_(std::move(make)) {
    thread_ = std::thread([this] { Run(); });
}

Pipeline::~Pipeline() {
    stop_ = true;
    wake_.notify_all();
    thread_.join();
}

Pipeline::Status Pipeline::GetStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void Pipeline::SetProblem(const std::string& why) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!why.empty() && status_.problem != why) Log::Warn("%s: %s", monitor_.c_str(), why.c_str());
    status_.problem = why;
    status_.running = false;
}

bool Pipeline::Wait(int64_t ns) {
    std::unique_lock<std::mutex> lock(mutex_);
    return !wake_.wait_for(lock, std::chrono::nanoseconds(ns), [this] { return stop_.load(); });
}

void Pipeline::Run() {
    Log::SetThreadName("pacer");
    int64_t backoff = kSecond / 4;
    while (!stop_) {
        backoff = RunGeneration() ? kSecond / 4 : std::min(backoff * 2, 10 * kSecond);
        if (!Wait(backoff)) break;
    }
}

bool Pipeline::RunGeneration() {
    std::string                  error;
    restart_ = false;
    std::unique_ptr<FrameSource> source = make_(&error);
    if (!source) {
        SetProblem(error);
        return false;
    }
    std::shared_ptr<const Frame> frame;
    for (int i = 0; !(frame = source->Latest()); ++i) {
        if (source->Dead() || i == 500) {
            SetProblem("the screen sent no picture");
            return false;
        }
        if (!Wait(kSecond / 100)) return true;
    }
    const std::unique_ptr<Encoder> encoder = Encoder::Open(settings_, frame->width, frame->height, &error);
    if (!encoder) {
        SetProblem("no video encoder works: " + error);
        return false;
    }
    const int width = frame->width, height = frame->height;

    // The encoder may run at one and a half times its rate; a ring sized for that holds the whole length.
    const double seconds  = settings_.buffer_seconds + settings_.keyframe_sec + 1;
    const size_t capacity = static_cast<size_t>(encoder->BitrateKbps() * 1000.0 / 8 * 1.5 * seconds);
    auto params = std::make_shared<SegmentParams>();
    params->codec_header = encoder->Header();
    params->codec        = encoder->Codec();
    params->width        = static_cast<uint32_t>(encoder->Width());
    params->height       = static_cast<uint32_t>(encoder->Height());
    params->fps          = static_cast<uint32_t>(settings_.framerate);
    if (first_segment_) {
        const size_t headroom = std::max<size_t>(capacity / 4, 64u << 20);
        if (settings_.buffer_storage == "file") {
            const std::string path = GetPaths().cache_dir + "/ring-" + monitor_ + ".dat";
            ring_.Init(capacity, headroom, WideFromUtf8(path));
            // The ring keeps it open. Without a name it goes when the ring does, after a crash too.
            ::unlink(path.c_str());
        } else {
            ring_.Init(capacity, headroom);
        }
        ring_.SetMaxAge(Seconds(seconds));
        ring_.SetBaseSegmentParams(params);
    } else {
        ring_.Barrier(QpcNow(), params, BarrierKind::kInterruption);
    }
    first_segment_ = false;
    Log::Info("%s: recording %dx%d at %d fps with %s, %d kbps, as %dx%d", monitor_.c_str(), width, height,
              settings_.framerate, encoder->Name().c_str(), encoder->BitrateKbps(), encoder->Width(), encoder->Height());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running      = true;
        status_.problem.clear();
        status_.encoder      = encoder->Name();
        status_.width        = encoder->Width();
        status_.height       = encoder->Height();
        status_.bitrate_kbps = encoder->BitrateKbps();
    }

    const int64_t  start = QpcNow();
    const int64_t  fps   = settings_.framerate;
    const auto     when  = [&](uint64_t tick) {
        const auto t = static_cast<int64_t>(tick);
        return start + t / fps * kSecond + t % fps * kSecond / fps;
    };
    const uint64_t base = tick_base_;
    uint64_t       tick = 0, last_seq = 0;
    std::string    ended;
    while (!stop_) {
        SleepUntil(when(tick));
        const int64_t now = QpcNow();
        frame = source->Latest();
        source->Request();
        if (source->Dead()) ended = "the screen's capture stopped";
        else if (frame->width != width || frame->height != height) ended = "the picture changed size";
        else if (restart_) ended = "another window is recorded now";
        if (!ended.empty()) break;
        const bool repeated = frame->seq == last_seq;
        last_seq = frame->seq;
        const bool ok = encoder->Encode(*frame, tick, [&](const uint8_t* data, size_t size, uint64_t t, bool key) {
            ring_.Append(data, size, when(t), base + t, key, repeated);
            through_ = when(t + 1);
        });
        if (!ok) {
            ended = "the video encoder failed";
            break;
        }
        const int64_t done = QpcNow();
        uint64_t      next = tick + 1;
        while (when(next + 1) <= done) ++next;  // behind: the last picture stays up through the gap
        {
            std::lock_guard<std::mutex> lock(mutex_);
            newest_ = frame;
            ++status_.frames;
            status_.repeated += repeated;
            status_.dropped += next - tick - 1;
            const double ms = static_cast<double>(done - now) / 1e6;
            status_.encode_ms += (ms - status_.encode_ms) * (status_.frames < 30 ? 0.3 : 0.02);
        }
        tick = next;
        tick_base_ = base + tick;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        newest_.reset();
    }
    if (!stop_) SetProblem(ended);
    return tick > static_cast<uint64_t>(fps);
}

}  // namespace ombra::lin
