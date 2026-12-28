#include "linux/audio.h"

#include "linux/platform.h"
#include "ombra/json.h"
#include "ombra/log.h"
#include "ombra/util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}
#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace ombra::lin {
namespace {

constexpr int64_t SamplesNs(int64_t samples) {
    return samples / kSampleRate * kSecond + samples % kSampleRate * kSecond / kSampleRate;
}
constexpr int64_t NsSamples(int64_t ns) {
    return ns / kSecond * kSampleRate + ns % kSecond * kSampleRate / kSecond;
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// A node of the PipeWire graph that Ombra may listen to or list.
struct Node {
    uint32_t    id = 0;
    std::string serial, media_class, name, title, app, binary;
    int         pid = 0;
    // The program: its file's name, except for Windows programs, which all run in Wine's.
    std::string Program() const {
        const std::string b = Lower(binary);
        return b.empty() || b.find("wine") != std::string::npos ? app : binary;
    }
    bool PlaysSound() const { return media_class == "Stream/Output/Audio"; }
};

// The connection to PipeWire and its nodes, watched. Everything here is with the loop locked.
class Graph {
public:
    ~Graph() {
        if (!loop_) return;
        pw_thread_loop_lock(loop_);
        for (auto& n : nodes_) pw_proxy_destroy(n->proxy);
        nodes_.clear();
        if (metadata_) pw_proxy_destroy(metadata_);
        if (registry_) pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
        if (core) pw_core_disconnect(core);
        pw_thread_loop_unlock(loop_);
        pw_thread_loop_stop(loop_);
        if (context_) pw_context_destroy(context_);
        pw_thread_loop_destroy(loop_);
    }

    bool Open(std::function<void()> changed) {
        changed_ = std::move(changed);
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("ombra-audio", nullptr);
        if (!loop_ || pw_thread_loop_start(loop_) < 0) return false;
        Lock lock(*this);
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        core     = context_ ? pw_context_connect(context_, nullptr, 0) : nullptr;
        if (!core) return false;
        static const pw_core_events core_events = [] {
            pw_core_events e{};
            e.version = PW_VERSION_CORE_EVENTS;
            e.done    = [](void* self, uint32_t, int seq) {
                auto* g = static_cast<Graph*>(self);
                g->done_ = seq;
                pw_thread_loop_signal(g->loop_, false);
            };
            return e;
        }();
        pw_core_add_listener(core, &core_hook_, &core_events, this);
        registry_ = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
        static const pw_registry_events registry_events = [] {
            pw_registry_events e{};
            e.version       = PW_VERSION_REGISTRY_EVENTS;
            e.global        = [](void* self, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
                static_cast<Graph*>(self)->OnGlobal(id, type, props);
            };
            e.global_remove = [](void* self, uint32_t id) { static_cast<Graph*>(self)->OnGone(id); };
            return e;
        }();
        pw_registry_add_listener(registry_, &registry_hook_, &registry_events, this);
        Settle();  // the globals, then what they say of themselves
        Settle();
        return true;
    }

    struct Lock {
        explicit Lock(Graph& g) : loop(g.loop_) { pw_thread_loop_lock(loop); }
        ~Lock() { pw_thread_loop_unlock(loop); }
        pw_thread_loop* loop;
    };

    std::vector<Node> Nodes() const {
        std::vector<Node> out;
        for (const auto& n : nodes_) out.push_back(n->node);
        return out;
    }
    std::string default_sink, default_source;
    pw_core*    core = nullptr;

private:
    struct Bound {
        Graph*    graph = nullptr;
        pw_proxy* proxy = nullptr;
        spa_hook  hook{};
        Node      node;
    };

    void Settle() {
        const int seq = pw_core_sync(core, PW_ID_CORE, 0);
        for (int i = 0; i < 4 && done_ != seq; ++i) pw_thread_loop_timed_wait(loop_, 1);
    }

    static std::string Get(const spa_dict* props, const char* key) {
        const char* v = props ? spa_dict_lookup(props, key) : nullptr;
        return v ? v : "";
    }

    void OnGlobal(uint32_t id, const char* type, const spa_dict* props) {
        if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
            const std::string media = Get(props, PW_KEY_MEDIA_CLASS);
            if (media != "Stream/Output/Audio" && media.rfind("Audio/S", 0) != 0) return;
            auto b = std::make_unique<Bound>();
            b->graph   = this;
            b->node.id = id;
            b->proxy   = static_cast<pw_proxy*>(pw_registry_bind(registry_, id, type, PW_VERSION_NODE, 0));
            if (!b->proxy) return;
            static const pw_node_events events = [] {
                pw_node_events e{};
                e.version = PW_VERSION_NODE_EVENTS;
                e.info    = [](void* self, const pw_node_info* info) {
                    auto* n = static_cast<Bound*>(self);
                    if (!(info->change_mask & PW_NODE_CHANGE_MASK_PROPS) || !info->props) return;
                    Node& o       = n->node;
                    o.serial      = Get(info->props, PW_KEY_OBJECT_SERIAL);
                    o.media_class = Get(info->props, PW_KEY_MEDIA_CLASS);
                    o.name        = Get(info->props, PW_KEY_NODE_NAME);
                    o.title       = Get(info->props, PW_KEY_NODE_DESCRIPTION);
                    o.app         = Get(info->props, PW_KEY_APP_NAME);
                    o.binary      = Get(info->props, PW_KEY_APP_PROCESS_BINARY);
                    o.pid         = std::atoi(Get(info->props, PW_KEY_APP_PROCESS_ID).c_str());
                    if (n->graph->changed_) n->graph->changed_();
                };
                return e;
            }();
            pw_node_add_listener(reinterpret_cast<pw_node*>(b->proxy), &b->hook, &events, b.get());
            nodes_.push_back(std::move(b));
        } else if (std::strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0 && Get(props, "metadata.name") == "default" && !metadata_) {
            metadata_ = static_cast<pw_proxy*>(pw_registry_bind(registry_, id, type, PW_VERSION_METADATA, 0));
            static const pw_metadata_events events = [] {
                pw_metadata_events e{};
                e.version  = PW_VERSION_METADATA_EVENTS;
                e.property = [](void* self, uint32_t, const char* key, const char*, const char* value) {
                    auto*       g = static_cast<Graph*>(self);
                    std::string name;
                    try {
                        if (const JsonValue v = value ? ParseJson(value) : JsonValue{}; v.Find("name")) name = v.Find("name")->str;
                    } catch (const std::string&) {
                    }
                    if (key && std::strcmp(key, "default.audio.sink") == 0) g->default_sink = name;
                    if (key && std::strcmp(key, "default.audio.source") == 0) g->default_source = name;
                    return 0;
                };
                return e;
            }();
            pw_metadata_add_listener(reinterpret_cast<pw_metadata*>(metadata_), &metadata_hook_, &events, this);
        }
    }

    void OnGone(uint32_t id) {
        for (auto it = nodes_.begin(); it != nodes_.end(); ++it) {
            if ((*it)->node.id != id) continue;
            pw_proxy_destroy((*it)->proxy);
            nodes_.erase(it);
            if (changed_) changed_();
            return;
        }
    }

    std::function<void()> changed_;
    pw_thread_loop* loop_ = nullptr;
    pw_context*     context_ = nullptr;
    pw_registry*    registry_ = nullptr;
    pw_proxy*       metadata_ = nullptr;
    spa_hook        core_hook_{}, registry_hook_{}, metadata_hook_{};
    int             done_ = -1;
    std::vector<std::unique_ptr<Bound>> nodes_;
};

// One source in one track: its settings, and what is heard of it.
struct Member {
    AudioSource          spec;
    std::atomic<float>   gain{1.0f};
    std::atomic<int64_t> audible{0};  // when it was last heard
    std::atomic<int>     streams{0};
    bool Dynamic() const { return !spec.input && spec.mode != "all"; }
};

class Track final : public AudioTrack {
public:
    Track(std::string name, std::vector<std::shared_ptr<Member>> members) : name_(std::move(name)), members_(std::move(members)) {}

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
        ring_.Init(static_cast<size_t>(static_cast<double>(per_second) * seconds * 1.5), per_second * 60);
        ring_.SetMaxAge(Seconds(seconds));
        epoch_ = QpcNow();
        core_  = core;
        bool any = false;
        for (const auto& m : members_) any |= m->Dynamic() || Listen(m, {});
        worker_ = std::thread([this] { Work(); });
        return any;
    }

    // With the loop locked: the streams of the programs a source is about, as they come and go.
    void Follow(const std::vector<Node>& nodes, const GameProcess& game) {
        for (const auto& m : members_) {
            if (!m->Dynamic()) continue;
            const std::string target = Lower(m->spec.target);
            const auto        is = [&](const Node& n) {
                if (m->spec.mode == "game_only") {
                    if (game.app.empty()) return false;
                    return (game.pid > 0 && n.pid == game.pid) || Lower(n.Program()) == Lower(game.app);
                }
                const bool same = Lower(n.Program()) == target || Lower(n.app) == target;
                return m->spec.mode == "only" ? same : !same;  // all_except
            };
            std::vector<std::string> wanted;
            for (const Node& n : nodes)
                if (n.PlaysSound() && n.pid != ::getpid() && is(n)) wanted.push_back(n.serial);
            for (auto it = streams_.begin(); it != streams_.end();) {
                Stream& st = **it;
                if (st.member != m || std::count(wanted.begin(), wanted.end(), st.node)) { ++it; continue; }
                pw_stream_destroy(st.stream);
                std::lock_guard<std::mutex> lock(mutex_);
                it = streams_.erase(it);
                --m->streams;
            }
            for (const std::string& serial : wanted)
                if (std::none_of(streams_.begin(), streams_.end(), [&](const auto& st) { return st->member == m && st->node == serial; }))
                    Listen(m, serial);
        }
    }

    // With the PipeWire loop locked, before the destructor.
    void Close() {
        for (auto& st : streams_) pw_stream_destroy(st->stream);
        std::lock_guard<std::mutex> lock(mutex_);
        streams_.clear();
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

    struct Stream {
        Track*                  track = nullptr;
        std::shared_ptr<Member> member;
        std::string             node;  // the program's stream it listens to; empty: a device
        pw_stream*              stream = nullptr;
        spa_hook                hook{};
        std::vector<float>      pending;      // interleaved, not yet mixed
        int64_t                 start = 0;    // the first pending sample's place since epoch_
        int64_t                 End() const { return start + static_cast<int64_t>(pending.size() / 2); }
    };

    bool Listen(const std::shared_ptr<Member>& m, const std::string& node) {
        pw_properties* props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Production",
            PW_KEY_APP_NAME, "Ombra", PW_KEY_NODE_NAME, m->spec.input ? "ombra-mic" : node.empty() ? "ombra-desktop" : "ombra-app",
            PW_KEY_NODE_LATENCY, "1024/48000", nullptr);
        if (!node.empty()) {
            pw_properties_set(props, PW_KEY_TARGET_OBJECT, node.c_str());
            // It ends with the program; nothing else takes its place.
            pw_properties_set(props, PW_KEY_NODE_DONT_RECONNECT, "true");
            pw_properties_set(props, "node.dont-fallback", "true");
            pw_properties_set(props, "state.restore-target", "false");
        } else {
            // Without a device it follows the default one as the user changes it.
            if (!m->spec.input) pw_properties_set(props, PW_KEY_STREAM_CAPTURE_SINK, "true");
            if (!m->spec.device.empty()) pw_properties_set(props, PW_KEY_TARGET_OBJECT, m->spec.device.c_str());
        }
        auto st = std::make_unique<Stream>();
        st->track  = this;
        st->member = m;
        st->node   = node;
        st->stream = pw_stream_new(core_, name_.c_str(), props);
        if (!st->stream) return false;
        static const pw_stream_events events = [] {
            pw_stream_events e{};
            e.version       = PW_VERSION_STREAM_EVENTS;
            e.process       = [](void* self) { static_cast<Stream*>(self)->track->OnProcess(*static_cast<Stream*>(self)); };
            e.state_changed = [](void* self, pw_stream_state, pw_stream_state state, const char* error) {
                if (state == PW_STREAM_STATE_ERROR)
                    Log::Warn("audio: %s: %s", static_cast<Stream*>(self)->member->spec.name.c_str(), error ? error : "stream error");
            };
            return e;
        }();
        pw_stream_add_listener(st->stream, &st->hook, &events, st.get());

        uint8_t         buffer[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        spa_audio_info_raw info{};
        info.format      = SPA_AUDIO_FORMAT_F32;
        info.rate        = kSampleRate;
        info.channels    = 2;
        info.position[0] = SPA_AUDIO_CHANNEL_FL;
        info.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod* params[] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
        if (pw_stream_connect(st->stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                              static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1) < 0) {
            pw_stream_destroy(st->stream);
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        streams_.push_back(std::move(st));
        ++m->streams;
        return true;
    }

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
    void OnProcess(Stream& st) {
        pw_buffer* pb = pw_stream_dequeue_buffer(st.stream);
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
                // What comes before the mix's place is too late for it.
                const int64_t end = std::max(st.End(), mixed_);
                size_t        skip = 0;
                if (st.pending.empty()) st.start = end;
                if (place > end + kResync) {
                    if (st.pending.empty()) st.start = place;
                    else st.pending.insert(st.pending.end(), static_cast<size_t>(place - end) * 2, 0.0f);
                } else if (place < end - kResync) {
                    skip = std::min(n, static_cast<size_t>(end - place));
                }
                st.pending.insert(st.pending.end(), samples + skip * 2, samples + n * 2);
            }
        }
        pw_stream_queue_buffer(st.stream, pb);
        wake_.notify_one();
    }

    void Work() {
        Log::SetThreadName("audio");
        std::vector<float> batch;
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_) {
            wake_.wait_for(lock, std::chrono::milliseconds(50));
            const int64_t now = NsSamples(QpcNow() - epoch_);
            // As far as every stream has delivered; one that is quiet doesn't hold the others back.
            int64_t end = streams_.empty() ? now - kIdleLag : now;
            for (const auto& st : streams_) {
                const int64_t have = std::max(st->End(), mixed_);
                end = std::min(end, now - have > kIdleLag + kSampleRate / 20 ? now - kIdleLag : have);
            }
            const int64_t frames = std::max<int64_t>(0, end - mixed_) / kFrameSamples;
            if (frames == 0) continue;
            const int64_t n = frames * kFrameSamples;
            batch.assign(static_cast<size_t>(n) * 2, 0.0f);
            for (auto& st : streams_) Mix(*st, n, batch);
            mixed_ += n;
            lock.unlock();
            for (int64_t i = 0; i < frames; ++i) EncodeFrame(batch.data() + i * 2 * kFrameSamples);
            lock.lock();
        }
    }

    // `st`'s part of the `n` samples from mixed_, added to `batch`; what it had of them is dropped.
    void Mix(Stream& st, int64_t n, std::vector<float>& batch) {
        const int64_t from = std::max(mixed_, st.start), until = std::min(mixed_ + n, st.End());
        // Shared among the sources, so that two loud ones at once don't clip.
        const float gain = st.member->gain / static_cast<float>(members_.size());
        float       peak = 0;
        for (int64_t i = from; i < until; ++i) {
            for (int64_t c = 0; c < 2; ++c) {
                const float v = st.pending[static_cast<size_t>((i - st.start) * 2 + c)];
                peak = std::max(peak, std::abs(v));
                batch[static_cast<size_t>((i - mixed_) * 2 + c)] += v * gain;
            }
        }
        // A microphone always hears a little of the room.
        if (peak > (st.member->spec.input ? 0.0125f : 0.001f)) st.member->audible = QpcNow();
        const int64_t used = std::clamp<int64_t>(mixed_ + n - st.start, 0, st.End() - st.start);
        st.pending.erase(st.pending.begin(), st.pending.begin() + static_cast<std::ptrdiff_t>(used * 2));
        st.start += used;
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
            l[i] = std::clamp(interleaved[2 * i], -1.0f, 1.0f);
            r[i] = std::clamp(interleaved[2 * i + 1], -1.0f, 1.0f);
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

    const std::string                          name_;
    const std::vector<std::shared_ptr<Member>> members_;
    Ring                 ring_;
    std::atomic<int64_t> through_{0};
    int64_t              epoch_ = 0;
    pw_core*             core_ = nullptr;

    std::mutex              mutex_;    // streams_ (changed with the loop locked too) and what is pending in them
    std::condition_variable wake_;
    std::vector<std::unique_ptr<Stream>> streams_;
    int64_t                 mixed_ = 0;  // samples since epoch_ given to the encoder
    bool                    stop_ = false;
    std::thread             worker_;

    // The worker's.
    AVCodecContext* ctx_ = nullptr;
    AVFrame*        frame_ = nullptr;
    AVPacket*       packet_ = nullptr;
    int64_t         encoded_ = 0;
    uint64_t        index_ = 0;
};

float Gain(double db) { return static_cast<float>(std::pow(10.0, std::clamp(db, -60.0, 24.0) / 20.0)); }

class Capture final : public AudioCapture {
public:
    ~Capture() override {
        if (!graph_.core) return;
        Graph::Lock lock(graph_);
        open_ = false;
        for (auto& t : tracks_) static_cast<Track*>(t.get())->Close();
    }

    bool Open(const Settings& s) {
        // One connection for all; it calls back as programs start and stop playing.
        if (!graph_.Open([this] { Follow(); })) return false;
        Graph::Lock lock(graph_);
        std::vector<std::string> groups;
        for (const AudioSource& a : s.audio) {
            auto m = std::make_shared<Member>();
            m->spec = a;
            m->gain = Gain(a.gain_db);
            members_.push_back(m);
            if (a.enabled && !std::count(groups.begin(), groups.end(), a.group)) groups.push_back(a.group);
        }
        const auto add = [&](const std::string& name, std::vector<std::shared_ptr<Member>> members) {
            auto t = std::make_unique<Track>(name, std::move(members));
            if (t->Open(graph_.core, s)) {
                tracks_.push_back(std::move(t));
            } else {
                t->Close();
                Log::Warn("audio: can't record %s", name.c_str());
            }
        };
        std::vector<std::shared_ptr<Member>> all;
        for (const std::string& group : groups) {
            std::vector<std::shared_ptr<Member>> in;
            std::string                          name;
            for (const auto& m : members_) {
                if (!m->spec.enabled || m->spec.group != group) continue;
                in.push_back(m);
                name += (name.empty() ? "" : " + ") + m->spec.name;
            }
            all.insert(all.end(), in.begin(), in.end());
            add(name, std::move(in));
        }
        if (s.full_mix && groups.size() > 1) add("Full Mix", std::move(all));
        open_ = true;
        Follow();
        return true;
    }

    const std::vector<std::unique_ptr<AudioTrack>>& Tracks() const override { return tracks_; }

    void SetGame(const GameProcess& game) override {
        if (!graph_.core) return;
        Graph::Lock lock(graph_);
        if (game_ == game) return;
        game_ = game;
        Follow();
    }
    void SetGain(const std::string& source, double gain_db) override {
        for (const auto& m : members_)
            if (m->spec.id == source) m->gain = Gain(gain_db);
    }
    std::vector<std::pair<std::string, std::string>> States() const override {
        Graph::Lock lock(graph_);
        std::vector<std::pair<std::string, std::string>> out;
        for (const auto& m : members_) {
            const bool heard = m->audible && QpcNow() - m->audible < Seconds(2.5);
            out.emplace_back(m->spec.id, !m->spec.enabled ? "off"
                             : m->spec.mode == "game_only" && game_.app.empty() ? "no_game"
                             : m->spec.mode == "only" && m->streams == 0 ? "waiting"
                             : heard ? "live" : "quiet");
        }
        return out;
    }

private:
    // With the loop locked.
    void Follow() {
        if (!open_) return;
        const std::vector<Node> nodes = graph_.Nodes();
        for (auto& t : tracks_) static_cast<Track*>(t.get())->Follow(nodes, game_);
    }

    mutable Graph                            graph_;
    bool                                     open_ = false;
    GameProcess                              game_;
    std::vector<std::shared_ptr<Member>>     members_;
    std::vector<std::unique_ptr<AudioTrack>> tracks_;
};

}  // namespace

std::unique_ptr<AudioCapture> AudioCapture::Start(const Settings& settings) {
    auto c = std::make_unique<Capture>();
    if (!c->Open(settings)) Log::Error("audio: can't reach PipeWire; clips will have no sound");
    return c;
}

std::vector<AudioDevice> ListAudioDevices() {
    Graph                    g;
    std::vector<AudioDevice> out;
    if (!g.Open({})) return out;
    Graph::Lock lock(g);
    for (const bool input : {false, true})
        for (const Node& n : g.Nodes()) {
            const bool is = input ? n.media_class.rfind("Audio/Source", 0) == 0 : n.media_class == "Audio/Sink";
            if (is) out.push_back({n.name, n.title.empty() ? n.name : n.title, input, n.name == (input ? g.default_source : g.default_sink)});
        }
    return out;
}

std::vector<AudioApp> ListAudioApps() {
    Graph                 g;
    std::vector<AudioApp> out;
    if (!g.Open({})) return out;
    Graph::Lock lock(g);
    for (const Node& n : g.Nodes()) {
        const std::string name = n.Program();
        // Without either it is a part of the sound system, an equalizer say.
        if (!n.PlaysSound() || name.empty() || (n.app.empty() && n.pid == 0) || std::any_of(out.begin(), out.end(), [&](const AudioApp& a) { return a.name == name; })) continue;
        out.push_back({n.pid, name, n.app});
    }
    return out;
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
    if (pin.empty()) return false;
    int at = AudioStart(pin.Aus(), from, track.skip_samples);
    if (at < 0) {
        // The sound began after the picture (its settings changed meanwhile): silence up to there. A stereo
        // AAC-LC frame of nothing.
        static const std::vector<uint8_t> kSilent = {0x21, 0x00, 0x49, 0x90, 0x02, 0x19, 0x00, 0x23, 0x80};
        const int64_t late   = NsSamples(pin.front().qpc - from);
        const int64_t frames = (late + kFrameSamples - 1) / kFrameSamples;
        if (pin.front().qpc >= until) return false;
        track.skip_samples = static_cast<uint32_t>(frames * kFrameSamples - late);
        track.frames.resize(static_cast<size_t>(frames), MuxAudioFrame{kSilent});
        at = 0;
    }
    for (size_t i = static_cast<size_t>(at); i < pin.size() && pin[i].qpc < until; ++i) {
        MuxAudioFrame f;
        if (!pin.ReadInto(pin[i], f.data)) return false;
        track.frames.push_back(std::move(f));
    }
    return !track.frames.empty();
}

}  // namespace ombra::lin
