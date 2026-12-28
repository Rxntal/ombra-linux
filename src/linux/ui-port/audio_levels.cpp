// The Audio page's meters: a PipeWire stream listening to each source shown, and its loudest sample since the
// last read (audio_levels.h).
#include "ombra-ui/audio_levels.h"

#include "ombra/log.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <atomic>
#include <cmath>

namespace ombra_ui {
namespace {

class PipeWireReader final : public LevelReader {
public:
    PipeWireReader() {
        static const bool init = [] { pw_init(nullptr, nullptr); return true; }();
        (void)init;
        loop_ = pw_thread_loop_new("ombra-levels", nullptr);
        if (loop_) pw_thread_loop_start(loop_);
    }
    ~PipeWireReader() override {
        if (!loop_) return;
        pw_thread_loop_lock(loop_);
        listeners_.clear();
        pw_thread_loop_unlock(loop_);
        pw_thread_loop_stop(loop_);
        pw_thread_loop_destroy(loop_);
    }

    void Read(const std::vector<LevelTarget>& targets, std::vector<float>* peaks) override {
        peaks->assign(targets.size(), 0.0f);
        if (!loop_) return;
        std::map<std::string, std::unique_ptr<Listener>> kept;
        pw_thread_loop_lock(loop_);
        for (size_t i = 0; i < targets.size(); ++i) {
            const LevelTarget& t   = targets[i];
            const std::string  key = std::string(t.input ? "i" : "o") + t.device + "\n" + t.app;
            auto&              l   = kept[key];
            if (!l) {
                if (const auto it = listeners_.find(key); it != listeners_.end()) l = std::move(it->second);
                else l = std::make_unique<Listener>(loop_, t);
            }
            if (l->shown != reads_) l->last = l->peak.exchange(0.0f), l->shown = reads_;
            (*peaks)[i] = l->last;
        }
        ++reads_;
        listeners_ = std::move(kept);  // the others stop here
        pw_thread_loop_unlock(loop_);
    }

private:
    struct Listener {
        pw_stream*         stream = nullptr;
        std::atomic<float> peak{0.0f};
        float              last = 0;
        uint64_t           shown = UINT64_MAX;
        Listener(pw_thread_loop* loop, const LevelTarget& t) {
            pw_properties* p = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "DSP", PW_KEY_APP_NAME, "Ombra",
                                                 PW_KEY_NODE_NAME, "ombra-level", PW_KEY_NODE_PASSIVE, "true", PW_KEY_STREAM_MONITOR, "true", nullptr);
            if (!t.input && t.app.empty()) pw_properties_set(p, PW_KEY_STREAM_CAPTURE_SINK, "true");
            if (!t.app.empty()) pw_properties_set(p, PW_KEY_TARGET_OBJECT, t.app.c_str());
            else if (!t.device.empty() && t.device != "default") pw_properties_set(p, PW_KEY_TARGET_OBJECT, t.device.c_str());
            static const pw_stream_events events = [] {
                pw_stream_events e{};
                e.version = PW_VERSION_STREAM_EVENTS;
                e.process = [](void* self) { static_cast<Listener*>(self)->Take(); };
                return e;
            }();
            stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "Ombra level", p, &events, this);
            if (!stream) return;
            uint8_t            buffer[1024];
            spa_pod_builder    b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
            spa_audio_info_raw info{};
            info.format = SPA_AUDIO_FORMAT_F32;
            const spa_pod* params[] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
            pw_stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                              static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_DONT_RECONNECT), params, 1);
        }
        ~Listener() { if (stream) pw_stream_destroy(stream); }
        void Take() {
            pw_buffer* b = pw_stream_dequeue_buffer(stream);
            if (!b) return;
            const spa_data& d = b->buffer->datas[0];
            if (d.data) {
                float        top = 0;
                const auto*  s   = reinterpret_cast<const float*>(static_cast<const char*>(d.data) + d.chunk->offset);
                for (size_t i = 0; i < d.chunk->size / sizeof(float); ++i) top = std::max(top, std::fabs(s[i]));
                for (float was = peak.load(); top > was && !peak.compare_exchange_weak(was, top);) {}
            }
            pw_stream_queue_buffer(stream, b);
        }
    };
    pw_thread_loop*                                  loop_ = nullptr;
    std::map<std::string, std::unique_ptr<Listener>> listeners_;
    uint64_t                                         reads_ = 0;
};

LevelReaderFactory g_factory;

}  // namespace

void SetLevelReaderFactory(LevelReaderFactory factory) { g_factory = std::move(factory); }
std::unique_ptr<LevelReader> MakeLevelReader() { return g_factory ? g_factory() : std::make_unique<FixedLevelReader>(std::map<std::string, float>{}); }
std::unique_ptr<LevelReader> MakeWasapiLevelReader() { return std::make_unique<PipeWireReader>(); }  // the name is the Windows one's
float PeakToDb(float linear) { return linear > 0.0f ? 20.0f * std::log10(linear) : -INFINITY; }

}  // namespace ombra_ui
