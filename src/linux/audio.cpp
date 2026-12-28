#include "linux/audio.h"

#include "linux/platform.h"
#include "ombra/log.h"
#include "ombra/util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace ombra::lin {
namespace {

constexpr int64_t SamplesNs(int64_t samples) {
    return samples / kSampleRate * kSecond + samples % kSampleRate * kSecond / kSampleRate;
}
constexpr int64_t NsSamples(int64_t ns) {
    return ns / kSecond * kSampleRate + ns % kSecond * kSampleRate / kSecond;
}

class Track final : public AudioTrack {
public:
    Track(std::string name, bool desktop, std::string device) : name_(std::move(name)), desktop_(desktop), device_(std::move(device)) {}

    ~Track() override {
        if (worker_.joinable()) {
            { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; }
            wake_.notify_all();
            worker_.join();
        }
        av_packet_free(&packet_);
        av_frame_free(&frame_);
        avcodec_free_context(&ctx_);
    }

    // With the PipeWire loop locked.
    bool Open(pw_core* core, const Settings& s) {
        if (!OpenEncoder(s.audio_kbps)) return false;
        const size_t per_second = static_cast<size_t>(s.audio_kbps) * 1000 / 8 + 2048;
        const double seconds = s.buffer_seconds + s.keyframe_sec + 5;
        ring_.Init(static_cast<size_t>(per_second * seconds * 1.5), per_second * 60);
        ring_.SetMaxAge(Seconds(seconds));
        epoch_ = QpcNow();

        pw_properties* props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Production",
            PW_KEY_APP_NAME, "Ombra", PW_KEY_NODE_NAME, desktop_ ? "ombra-desktop" : "ombra-mic",
            PW_KEY_NODE_LATENCY, "1024/48000", nullptr);
        // Follows the default output as the user changes it.
        if (desktop_) pw_properties_set(props, PW_KEY_STREAM_CAPTURE_SINK, "true");
        if (!device_.empty()) pw_properties_set(props, PW_KEY_TARGET_OBJECT, device_.c_str());
        stream_ = pw_stream_new(core, name_.c_str(), props);
        if (!stream_) return false;
        static const pw_stream_events events = [] {
            pw_stream_events e{};
            e.version       = PW_VERSION_STREAM_EVENTS;
            e.process       = [](void* self) { static_cast<Track*>(self)->OnProcess(); };
            e.state_changed = [](void* self, pw_stream_state, pw_stream_state state, const char* error) {
                if (state == PW_STREAM_STATE_ERROR)
                    Log::Warn("audio: %s: %s", static_cast<Track*>(self)->name_.c_str(), error ? error : "stream error");
            };
            return e;
        }();
        pw_stream_add_listener(stream_, &listener_, &events, this);

        uint8_t         buffer[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        spa_audio_info_raw info{};
        info.format      = SPA_AUDIO_FORMAT_F32;
        info.rate        = kSampleRate;
        info.channels    = 2;
        info.position[0] = SPA_AUDIO_CHANNEL_FL;
        info.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod* params[] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
        if (pw_stream_connect(stream_, PW_DIRECTION_INPUT, PW_ID_ANY,
                              static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1) < 0)
            return false;
        worker_ = std::thread([this] { Work(); });
        return true;
    }

    // With the PipeWire loop locked, before the destructor.
    void Close() {
        if (stream_) pw_stream_destroy(stream_);
        stream_ = nullptr;
    }

    Ring&         Frames() override { return ring_; }
    int64_t       Through() const override { return through_; }
    MuxAudioTrack Format() const override {
        MuxAudioTrack t;
        t.name        = name_;
        t.sample_rate = kSampleRate;
        t.bitrate_bps = static_cast<uint32_t>(ctx_->bit_rate);
        t.asc.assign(ctx_->extradata, ctx_->extradata + ctx_->extradata_size);
        return t;
    }

private:
    // Sound that arrives this far off its place on the clock is moved to it: a source that stopped and came
    // back, or whose clock drifted. Less is only scheduling.
    static constexpr int64_t kResync = kSampleRate * 60 / 1000;
    // A source that sends nothing (nothing is playing) is silence, written up to this far behind now.
    static constexpr int64_t kIdleLag = kSampleRate * 200 / 1000;

    bool OpenEncoder(int kbps) {
        const AVCodec* c = avcodec_find_encoder(AV_CODEC_ID_AAC);
        if (!c) return false;
        ctx_ = avcodec_alloc_context3(c);
        ctx_->sample_fmt  = AV_SAMPLE_FMT_FLTP;
        ctx_->sample_rate = kSampleRate;
        ctx_->bit_rate    = int64_t{kbps} * 1000;
        ctx_->time_base   = {1, kSampleRate};
        ctx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        av_channel_layout_default(&ctx_->ch_layout, 2);
        if (avcodec_open2(ctx_, c, nullptr) < 0 || ctx_->frame_size != kFrameSamples) return false;
        frame_  = av_frame_alloc();
        packet_ = av_packet_alloc();
        return true;
    }

    // PipeWire's thread.
    void OnProcess() {
        pw_buffer* pb = pw_stream_dequeue_buffer(stream_);
        if (!pb) return;
        const spa_data& d = pb->buffer->datas[0];
        if (d.data && d.chunk) {
            const size_t offset = std::min<size_t>(d.chunk->offset, d.maxsize);
            const size_t bytes  = std::min<size_t>(d.chunk->size, d.maxsize - offset);
            const size_t n      = bytes / (2 * sizeof(float));
            const auto*  samples = reinterpret_cast<const float*>(static_cast<const uint8_t*>(d.data) + offset);
            if (n > 0) {
                std::lock_guard<std::mutex> lock(mutex_);
                const int64_t place = NsSamples(QpcNow() - epoch_) - static_cast<int64_t>(n);
                size_t skip = 0;
                if (place > written_ + kResync) Silence(place - written_);
                else if (place < written_ - kResync) skip = std::min(n, static_cast<size_t>(written_ - place));
                pending_.insert(pending_.end(), samples + skip * 2, samples + n * 2);
                written_ += static_cast<int64_t>(n - skip);
            }
        }
        pw_stream_queue_buffer(stream_, pb);
        wake_.notify_one();
    }

    void Silence(int64_t samples) {
        pending_.insert(pending_.end(), static_cast<size_t>(samples) * 2, 0.0f);
        written_ += samples;
    }

    void Work() {
        Log::SetThreadName("audio");
        std::vector<float> batch;
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_) {
            wake_.wait_for(lock, std::chrono::milliseconds(50));
            const int64_t now = NsSamples(QpcNow() - epoch_);
            if (now - written_ > kIdleLag + kSampleRate / 20) Silence(now - kIdleLag - written_);
            const size_t whole = pending_.size() / (2 * kFrameSamples) * (2 * kFrameSamples);
            if (whole == 0) continue;
            batch.assign(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(whole));
            pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(whole));
            lock.unlock();
            for (size_t i = 0; i < whole; i += 2 * kFrameSamples) EncodeFrame(batch.data() + i);
            lock.lock();
        }
    }

    void EncodeFrame(const float* interleaved) {
        av_frame_unref(frame_);
        frame_->format      = AV_SAMPLE_FMT_FLTP;
        frame_->nb_samples  = kFrameSamples;
        frame_->sample_rate = kSampleRate;
        av_channel_layout_copy(&frame_->ch_layout, &ctx_->ch_layout);
        if (av_frame_get_buffer(frame_, 0) < 0) return;
        auto* l = reinterpret_cast<float*>(frame_->data[0]);
        auto* r = reinterpret_cast<float*>(frame_->data[1]);
        for (int i = 0; i < kFrameSamples; ++i) {
            l[i] = interleaved[2 * i];
            r[i] = interleaved[2 * i + 1];
        }
        frame_->pts = encoded_;
        encoded_ += kFrameSamples;
        if (avcodec_send_frame(ctx_, frame_) < 0) return;
        while (avcodec_receive_packet(ctx_, packet_) == 0) {
            // The encoder's pts already counts its own delay: the first packet is before sample 0.
            const int64_t qpc = epoch_ + SamplesNs(packet_->pts);
            ring_.Append(packet_->data, static_cast<size_t>(packet_->size), qpc, index_++, true);
            through_ = qpc + SamplesNs(kFrameSamples);
            av_packet_unref(packet_);
        }
    }

    const std::string name_;
    const bool        desktop_;
    const std::string device_;
    Ring              ring_;
    std::atomic<int64_t> through_{0};
    int64_t           epoch_ = 0;

    pw_stream* stream_ = nullptr;
    spa_hook   listener_{};

    std::mutex              mutex_;
    std::condition_variable wake_;
    std::vector<float>      pending_;      // not yet encoded, interleaved
    int64_t                 written_ = 0;  // samples since epoch_, pending ones included
    bool                    stop_ = false;
    std::thread             worker_;

    // The worker's.
    AVCodecContext* ctx_ = nullptr;
    AVFrame*        frame_ = nullptr;
    AVPacket*       packet_ = nullptr;
    int64_t         encoded_ = 0;
    uint64_t        index_ = 0;
};

class Capture final : public AudioCapture {
public:
    ~Capture() override {
        if (loop_) {
            pw_thread_loop_lock(loop_);
            for (auto& t : tracks_) static_cast<Track*>(t.get())->Close();
            if (core_) pw_core_disconnect(core_);
            pw_thread_loop_unlock(loop_);
            pw_thread_loop_stop(loop_);
            if (context_) pw_context_destroy(context_);
            pw_thread_loop_destroy(loop_);
        }
    }

    bool Open(const Settings& s) {
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("ombra-audio", nullptr);
        if (!loop_ || pw_thread_loop_start(loop_) < 0) return false;
        pw_thread_loop_lock(loop_);
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        core_    = context_ ? pw_context_connect(context_, nullptr, 0) : nullptr;
        const auto add = [&](const char* name, bool desktop, const std::string& device) {
            auto t = std::make_unique<Track>(name, desktop, device);
            if (t->Open(core_, s)) {
                tracks_.push_back(std::move(t));
            } else {
                t->Close();
                Log::Warn("audio: can't record %s", name);
            }
        };
        if (core_ && s.desktop_audio) add("Desktop", true, "");
        if (core_ && s.mic) add("Mic", false, s.mic_device);
        pw_thread_loop_unlock(loop_);
        return core_ != nullptr;
    }

    const std::vector<std::unique_ptr<AudioTrack>>& Tracks() const override { return tracks_; }

private:
    pw_thread_loop* loop_ = nullptr;
    pw_context*     context_ = nullptr;
    pw_core*        core_ = nullptr;
    std::vector<std::unique_ptr<AudioTrack>> tracks_;
};

}  // namespace

std::unique_ptr<AudioCapture> AudioCapture::Start(const Settings& settings) {
    auto c = std::make_unique<Capture>();
    if (!c->Open(settings)) Log::Error("audio: can't reach PipeWire; clips will have no sound");
    return c;
}

int AudioStart(const std::vector<AuDescriptor>& aus, int64_t from, uint32_t& skip_samples) {
    int at = -1;
    for (size_t i = 0; i < aus.size() && aus[i].qpc <= from; ++i) at = static_cast<int>(i);
    if (at < 0) return -1;
    if (at > 0) --at;
    skip_samples = static_cast<uint32_t>(NsSamples(from - aus[static_cast<size_t>(at)].qpc));
    return at;
}

bool TakeAudio(RingPin& pin, int64_t from, int64_t until, MuxAudioTrack& track) {
    const int at = AudioStart(pin.Aus(), from, track.skip_samples);
    if (at < 0) return false;
    for (size_t i = static_cast<size_t>(at); i < pin.size() && pin[i].qpc < until; ++i) {
        MuxAudioFrame f;
        if (!pin.ReadInto(pin[i], f.data)) return false;
        track.frames.push_back(std::move(f));
    }
    return !track.frames.empty();
}

}  // namespace ombra::lin
