// The Clips screen's preview: FFmpeg decodes on a thread of its own, a few frames ahead; Tick shows the one that
// is due. The clock is the system's; the sound is written ahead of it to PipeWire at the same rate.
#include "ombra-ui/clip_player.h"

#include "ombra/log.h"
#include "ombra/util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace ombra_ui {
namespace {

constexpr int    kRate        = 48000;
constexpr size_t kFramesAhead = 6;
constexpr double kSoundAhead  = 0.25;  // seconds

struct Picture { double at; int w, h; std::vector<uint8_t> bgra; };

}  // namespace

struct ClipPlayer::Worker {
    std::string path;
    std::thread thread;

    std::mutex              mutex;  // down to the sound
    std::condition_variable wake;
    bool                    stop = false, opened = false, failed = false, playing = false, seeking = false, ended = false, muted = false;
    std::string             error;
    double                  seek_to = 0, duration = 0, base = 0, rate = 1, volume = 1, loop_start = 0, loop_end = 0;
    int64_t                 since = 0;  // the clock is `base` at this time while playing
    int                     width = 0, height = 0, max_w = 0, max_h = 0;
    std::deque<Picture>     pictures;
    std::vector<bool>       track_on;
    uint64_t                seeks = 0;
    bool                    show_next = true;  // paused after a seek: the first picture shows without its time coming

    // Mixed samples for the sound's callback; `sound_at` is the clip time of the first.
    std::mutex         sound_mutex;
    std::deque<float>  sound;
    bool               sound_on = false;
    pw_thread_loop*    loop = nullptr;
    pw_stream*         stream = nullptr;

    // The thread's own.
    struct Track { int index; AVCodecContext* ctx; SwrContext* swr; std::vector<float> mix; double from; double rate; };
    AVFormatContext*   file = nullptr;
    AVCodecContext*    video = nullptr;
    int                video_index = -1;
    SwsContext*        sws = nullptr;
    std::vector<Track> tracks;
    double             drop_before = 0;  // after a seek: decoded only to get to it
    double             mixed_to = 0;     // the sound is mixed up to this clip time

    double Clock() const {  // with mutex
        if (!playing) return base;
        const double t = base + static_cast<double>(ombra::QpcNow() - since) / 1e9 * rate;
        return duration > 0 ? std::min(t, duration) : t;
    }
    void SetClock(double t) { base = t; since = ombra::QpcNow(); }

    ~Worker() {
        { std::lock_guard<std::mutex> lock(mutex); stop = true; }
        wake.notify_all();
        if (thread.joinable()) thread.join();
        if (loop) {
            pw_thread_loop_stop(loop);
            if (stream) pw_stream_destroy(stream);
            pw_thread_loop_destroy(loop);
        }
        for (Track& t : tracks) { avcodec_free_context(&t.ctx); swr_free(&t.swr); }
        sws_freeContext(sws);
        avcodec_free_context(&video);
        avformat_close_input(&file);
    }

    static AVCodecContext* Decoder(const AVStream* s) {
        const AVCodec* codec = avcodec_find_decoder(s->codecpar->codec_id);
        AVCodecContext* c = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!c) return nullptr;
        avcodec_parameters_to_context(c, s->codecpar);
        c->pkt_timebase = s->time_base;
        c->thread_count = 0;
        if (avcodec_open2(c, codec, nullptr) < 0) avcodec_free_context(&c);
        return c;
    }

    bool OpenFile() {
        if (avformat_open_input(&file, path.c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(file, nullptr) < 0) return false;
        for (unsigned i = 0; i < file->nb_streams; ++i) {
            AVStream* s = file->streams[i];
            if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !video) {
                video = Decoder(s);
                if (video) video_index = static_cast<int>(i);
            } else if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                if (AVCodecContext* c = Decoder(s)) tracks.push_back({static_cast<int>(i), c, nullptr, {}, 0, 0});
            }
        }
        return video != nullptr;
    }

    void OpenSound() {
        static const bool init = [] { pw_init(nullptr, nullptr); return true; }();
        (void)init;
        loop = pw_thread_loop_new("ombra-preview", nullptr);
        if (!loop) return;
        static const pw_stream_events events = [] {
            pw_stream_events e{};
            e.version = PW_VERSION_STREAM_EVENTS;
            e.process = [](void* self) { static_cast<Worker*>(self)->Play(); };
            return e;
        }();
        stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "Ombra preview",
                                      pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Movie",
                                                        PW_KEY_APP_NAME, "Ombra", PW_KEY_NODE_LATENCY, "1024/48000", nullptr),
                                      &events, this);
        if (!stream) return;
        uint8_t            buffer[1024];
        spa_pod_builder    b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        spa_audio_info_raw info{};
        info.format = SPA_AUDIO_FORMAT_F32, info.rate = kRate, info.channels = 2, info.position[0] = SPA_AUDIO_CHANNEL_FL, info.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod* params[] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
        pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
        pw_thread_loop_start(loop);
    }
    void Play() {  // PipeWire's thread
        pw_buffer* b = pw_stream_dequeue_buffer(stream);
        if (!b) return;
        spa_data& d = b->buffer->datas[0];
        auto*     out = static_cast<float*>(d.data);
        const uint32_t room = d.maxsize / (2 * sizeof(float)), n = b->requested ? std::min<uint32_t>(room, static_cast<uint32_t>(b->requested)) : std::min(room, 1024u);
        {
            std::lock_guard<std::mutex> lock(sound_mutex);
            const size_t have = sound_on ? std::min<size_t>(sound.size(), n * 2) : 0;
            std::copy_n(sound.begin(), have, out);
            sound.erase(sound.begin(), sound.begin() + static_cast<ptrdiff_t>(have));
            std::fill(out + have, out + n * 2, 0.0f);
        }
        d.chunk->offset = 0, d.chunk->stride = 2 * sizeof(float), d.chunk->size = n * 2 * sizeof(float);
        pw_stream_queue_buffer(stream, b);
    }

    // The sound is only dropped or begun again with the clock, so the two start together.
    void ResetSound(double from) {
        std::lock_guard<std::mutex> lock(sound_mutex);
        sound.clear();
        mixed_to = from;
        for (Track& t : tracks) t.mix.clear(), t.from = from;
    }

    void TakeSound(Track& t, const AVFrame* f, double at, double r) {
        if (!t.swr || t.rate != r) {
            swr_free(&t.swr);
            const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            // Faster is fewer samples, at a higher pitch.
            swr_alloc_set_opts2(&t.swr, &stereo, AV_SAMPLE_FMT_FLT, static_cast<int>(std::lround(kRate / r)), &f->ch_layout, static_cast<AVSampleFormat>(f->format), f->sample_rate, 0, nullptr);
            if (!t.swr || swr_init(t.swr) < 0) return;
            t.rate = r;
        }
        if (t.mix.empty()) t.from = at;
        const int room = swr_get_out_samples(t.swr, f->nb_samples);
        const size_t had = t.mix.size();
        t.mix.resize(had + static_cast<size_t>(room) * 2);
        auto*     out = reinterpret_cast<uint8_t*>(t.mix.data() + had);
        const int got = swr_convert(t.swr, &out, room, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
        t.mix.resize(had + static_cast<size_t>(std::max(got, 0)) * 2);
        if (t.from < drop_before) {  // before the seek's target
            const size_t cut = std::min(t.mix.size(), static_cast<size_t>((drop_before - t.from) * kRate / r) * 2);
            t.mix.erase(t.mix.begin(), t.mix.begin() + static_cast<ptrdiff_t>(cut));
            t.from += static_cast<double>(cut / 2) * r / kRate;
        }
    }
    // What every track has by now, mixed, goes to the callback.
    void MixSound(double r) {
        size_t n = SIZE_MAX;
        for (const Track& t : tracks) n = std::min(n, t.mix.size());
        if (tracks.empty() || n == 0 || n == SIZE_MAX) return;
        std::vector<float> all(n);
        float gain;
        {
            std::lock_guard<std::mutex> lock(mutex);
            gain = muted ? 0.0f : static_cast<float>(volume);
            for (size_t i = 0; i < tracks.size(); ++i) {
                if (track_on[i]) for (size_t k = 0; k < n; ++k) all[k] += tracks[i].mix[k];
            }
        }
        for (Track& t : tracks) t.mix.erase(t.mix.begin(), t.mix.begin() + static_cast<ptrdiff_t>(n)), t.from += static_cast<double>(n / 2) * r / kRate;
        for (float& v : all) v = std::clamp(v * gain, -1.0f, 1.0f);
        std::lock_guard<std::mutex> lock(sound_mutex);
        sound.insert(sound.end(), all.begin(), all.end());
        mixed_to += static_cast<double>(n / 2) * r / kRate;
    }

    Picture ToPicture(const AVFrame* f, double at) {
        int mw, mh;
        { std::lock_guard<std::mutex> lock(mutex); mw = max_w, mh = max_h; }
        double k = mw > 0 && mh > 0 ? std::min({1.0, static_cast<double>(mw) / f->width, static_cast<double>(mh) / f->height}) : std::min(1.0, 1280.0 / f->width);
        Picture p{at, std::max(2, static_cast<int>(f->width * k)), std::max(2, static_cast<int>(f->height * k)), {}};
        sws = sws_getCachedContext(sws, f->width, f->height, static_cast<AVPixelFormat>(f->format), p.w, p.h, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        const int* m = sws_getCoefficients(f->colorspace == AVCOL_SPC_SMPTE170M || f->colorspace == AVCOL_SPC_BT470BG ? SWS_CS_ITU601 : SWS_CS_ITU709);
        sws_setColorspaceDetails(sws, m, f->color_range == AVCOL_RANGE_JPEG, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
        p.bgra.resize(static_cast<size_t>(p.w) * static_cast<size_t>(p.h) * 4);
        uint8_t* to[4] = {p.bgra.data()};
        const int stride[4] = {p.w * 4};
        sws_scale(sws, f->data, f->linesize, 0, f->height, to, stride);
        return p;
    }

    void Run() {
        ombra::Log::SetThreadName("preview");
        const bool ok = OpenFile();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (ok) {
                duration = file->duration > 0 ? static_cast<double>(file->duration) / AV_TIME_BASE : 0;
                width = video->width, height = video->height;
                track_on.resize(tracks.size(), true);
                opened = true;
            } else {
                failed = true;
                error = "This file can't be played.";
            }
        }
        if (!ok) return;
        if (!tracks.empty()) OpenSound();
        AVPacket* packet = av_packet_alloc();
        AVFrame*  frame  = av_frame_alloc();
        const double tb = av_q2d(file->streams[video_index]->time_base);
        bool eof = false;
        while (true) {
            double r = 1;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait_for(lock, std::chrono::milliseconds(20), [&] {
                    if (stop || seeking) return true;
                    if (eof) return false;
                    bool room = pictures.size() < kFramesAhead;
                    if (!tracks.empty() && playing) {
                        std::lock_guard<std::mutex> s(sound_mutex);
                        room = room || (sound.size() / 2 < static_cast<size_t>(kSoundAhead * kRate) / 2 && pictures.size() < 60);
                    }
                    return room;
                });
                if (stop) break;
                r = rate;
                if (seeking) {
                    seeking = false;
                    const double to = seek_to;
                    pictures.clear();
                    lock.unlock();
                    av_seek_frame(file, video_index, static_cast<int64_t>(to / tb), AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(video);
                    for (Track& t : tracks) avcodec_flush_buffers(t.ctx), swr_free(&t.swr);
                    drop_before = to;
                    ResetSound(to);
                    eof = false;
                    continue;
                }
                if (eof || (pictures.size() >= kFramesAhead && (tracks.empty() || !playing || pictures.size() >= 60))) continue;
            }
            const int got = av_read_frame(file, packet);
            if (got < 0) {
                eof = true;
                avcodec_send_packet(video, nullptr);
            }
            if (got < 0 || packet->stream_index == video_index) {
                if (got >= 0) avcodec_send_packet(video, packet);
                AVFrame* last = nullptr;  // a seek past the last picture shows that one
                while (avcodec_receive_frame(video, frame) >= 0) {
                    const double at = static_cast<double>(frame->best_effort_timestamp) * tb;
                    const double length = frame->duration > 0 ? static_cast<double>(frame->duration) * tb : 1.0 / 60;
                    if (at + length <= drop_before + 1e-4) {
                        if (eof) { av_frame_free(&last); last = av_frame_clone(frame); }
                        continue;
                    }
                    av_frame_free(&last);
                    Picture p = ToPicture(frame, at);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (seeking) break;
                    pictures.push_back(std::move(p));
                }
                if (last) {
                    Picture p = ToPicture(last, drop_before);
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!seeking && pictures.empty()) pictures.push_back(std::move(p));
                }
                av_frame_free(&last);
            } else {
                for (Track& t : tracks) {
                    if (t.index != packet->stream_index) continue;
                    avcodec_send_packet(t.ctx, packet);
                    while (avcodec_receive_frame(t.ctx, frame) >= 0)
                        TakeSound(t, frame, static_cast<double>(frame->best_effort_timestamp) * av_q2d(file->streams[t.index]->time_base), r);
                }
                MixSound(r);
            }
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
        av_frame_free(&frame);
    }

    // With mutex.
    void SeekLocked(double to) {
        seek_to = std::clamp(to, 0.0, duration > 0 ? duration : 1e9);
        seeking = true;
        show_next = true;
        ended = false;
        ++seeks;
        pictures.clear();
        SetClock(seek_to);
        std::lock_guard<std::mutex> lock(sound_mutex);
        sound.clear();
        sound_on = false;  // again with the first picture
        wake.notify_all();
    }
};

ClipPlayer::ClipPlayer() = default;
ClipPlayer::~ClipPlayer() = default;

bool ClipPlayer::Init(ID3D11Device* device) { return initialized_ = device != nullptr; }

void ClipPlayer::Open(const std::wstring& path) {
    Close();
    state_ = State::Loading;
    worker_ = std::make_unique<Worker>();
    worker_->path   = ombra::NarrowUtf8(path);
    std::replace(worker_->path.begin(), worker_->path.end(), '\\', '/');
    worker_->muted  = muted_;
    worker_->volume = volume_;
    worker_->rate   = rate_;
    worker_->thread = std::thread([w = worker_.get()] { w->Run(); });
}
void ClipPlayer::Close() {
    worker_.reset();
    state_ = State::Empty;
    error_.clear();
    frame_.Reset();
}

#define OMBRA_WORKER(otherwise) if (!worker_) return otherwise; std::lock_guard<std::mutex> lock(worker_->mutex); Worker& w = *worker_
void ClipPlayer::Play() {
    OMBRA_WORKER();
    if (w.playing) return;
    if (w.ended || (w.duration > 0 && w.base >= w.duration - 0.02)) w.SeekLocked(w.loop_end > w.loop_start ? w.loop_start : 0);
    w.SetClock(w.base);
    w.playing = true;
    w.wake.notify_all();
    if (!w.show_next) { std::lock_guard<std::mutex> s(w.sound_mutex); w.sound_on = true; }
}
void ClipPlayer::Pause() {
    OMBRA_WORKER();
    if (!w.playing) return;
    w.SetClock(w.Clock());
    w.playing = false;
    std::lock_guard<std::mutex> s(w.sound_mutex);
    w.sound_on = false;
}
bool ClipPlayer::Playing() const { OMBRA_WORKER(false); return w.playing; }
void ClipPlayer::Seek(double seconds) { OMBRA_WORKER(); w.SeekLocked(seconds); }
double ClipPlayer::Position() const { OMBRA_WORKER(0); return w.Clock(); }
double ClipPlayer::Duration() const { OMBRA_WORKER(0); return w.duration; }
void ClipPlayer::SetMuted(bool muted) { muted_ = muted; OMBRA_WORKER(); w.muted = muted; }
void ClipPlayer::SetVolume(double volume) { volume_ = std::clamp(volume, 0.0, 1.0); OMBRA_WORKER(); w.volume = volume_; }
void ClipPlayer::SetRate(double rate) {
    rate_ = rate;
    OMBRA_WORKER();
    const double at = w.Clock();
    w.rate = rate;
    w.SeekLocked(at);  // the sound decoded ahead is at the old rate
}
size_t ClipPlayer::AudioTrackCount() const { OMBRA_WORKER(0); return w.track_on.size(); }
void ClipPlayer::SetAudioTrackEnabled(size_t index, bool enabled) {
    OMBRA_WORKER();
    if (index >= w.track_on.size()) w.track_on.resize(index + 1, true);
    w.track_on[index] = enabled;
}
void ClipPlayer::SetLoop(double start, double end) { OMBRA_WORKER(); w.loop_start = start; w.loop_end = end; }

bool ClipPlayer::Tick(UINT max_w, UINT max_h) {
    OMBRA_WORKER(false);
    if (state_ == State::Loading && (w.opened || w.failed)) {
        state_ = w.failed ? State::Failed : State::Ready;
        error_ = ombra::WideFromUtf8(w.error);
        video_w_ = static_cast<UINT>(w.width), video_h_ = static_cast<UINT>(w.height);
        w.max_w = static_cast<int>(max_w), w.max_h = static_cast<int>(max_h);
        return true;
    }
    if (state_ != State::Ready) return false;
    if (std::abs(w.max_w - static_cast<int>(max_w)) > 2 || std::abs(w.max_h - static_cast<int>(max_h)) > 2) {
        w.max_w = static_cast<int>(max_w), w.max_h = static_cast<int>(max_h);
        w.SeekLocked(w.Clock());  // the picture again, at its new size
        return true;
    }
    bool changed = false;
    if (w.playing) {
        const double t = w.Clock();
        if (w.loop_end > w.loop_start && t >= w.loop_end) {
            w.SeekLocked(w.loop_start);
            return true;
        }
        if (w.duration > 0 && t >= w.duration - 0.001) {
            w.SetClock(w.duration);
            w.playing = false;
            w.ended   = true;
            std::lock_guard<std::mutex> s(w.sound_mutex);
            w.sound_on = false;
            changed = true;
        }
    }
    if (w.seeking || w.pictures.empty()) return changed;
    std::optional<Picture> show;
    if (w.show_next) {  // the first after opening or a seek: the clock and the sound start with it
        show = std::move(w.pictures.front());
        w.pictures.pop_front();
        w.show_next = false;
        if (w.playing) {
            w.SetClock(w.base);
            std::lock_guard<std::mutex> s(w.sound_mutex);
            w.sound_on = true;
        }
    } else if (w.playing) {
        const double t = w.Clock();
        while (!w.pictures.empty() && w.pictures.front().at <= t) {
            show = std::move(w.pictures.front());
            w.pictures.pop_front();
        }
    }
    if (!show) return changed;
    w.wake.notify_all();
    if (!frame_ || frame_->desc.Width != static_cast<UINT>(show->w) || frame_->desc.Height != static_cast<UINT>(show->h)) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = static_cast<UINT>(show->w), d.Height = static_cast<UINT>(show->h);
        ID3D11Device device;
        frame_.Reset();
        if (FAILED(device.CreateTexture2D(&d, nullptr, &frame_))) return changed;
        ++frame_generation_;
    }
    cairo_surface_flush(frame_->surface);
    const size_t stride = static_cast<size_t>(cairo_image_surface_get_stride(frame_->surface));
    for (int y = 0; y < show->h; ++y)
        std::memcpy(cairo_image_surface_get_data(frame_->surface) + static_cast<size_t>(y) * stride, show->bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(show->w) * 4, static_cast<size_t>(show->w) * 4);
    cairo_surface_mark_dirty(frame_->surface);
    return true;
}
#undef OMBRA_WORKER

bool ClipPlayer::HasDecoder(const GUID& subtype) {
    return avcodec_find_decoder(subtype == MFVideoFormat_AV1 ? AV_CODEC_ID_AV1 : AV_CODEC_ID_HEVC) != nullptr;
}

}  // namespace ombra_ui
