// Screen capture through xdg-desktop-portal's ScreenCast, for desktops without ext-image-copy-capture (GNOME,
// KDE). The portal shows its own picker the first time and gives a token that restores the choice.
#include "linux/frame.h"

#include "linux/platform.h"
#include "ombra/log.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <pipewire/pipewire.h>
#include <spa/debug/types.h>
#include <spa/param/video/format-utils.h>

#include <atomic>
#include <cstring>
#include <unistd.h>

namespace ombra::lin {
namespace {

constexpr const char* kBus    = "org.freedesktop.portal.Desktop";
constexpr const char* kPath   = "/org/freedesktop/portal/desktop";
constexpr const char* kCast   = "org.freedesktop.portal.ScreenCast";
constexpr int         kPickTimeoutS = 180;  // the user is looking at a dialog

std::string TokenPath() { return GetPaths().state_dir + "/portal-token"; }

// One portal call: the method returns at once and the answer comes as a signal on a request object whose path
// is known beforehand, so it is listened for before calling.
class Portal {
public:
    Portal() : context_(g_main_context_new()) {
        g_main_context_push_thread_default(context_);
        GError* e = nullptr;
        bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &e);
        if (e) Fail(e);
        if (!bus_) return;
        sender_ = g_dbus_connection_get_unique_name(bus_) + 1;
        for (char& c : sender_)
            if (c == '.') c = '_';
    }
    ~Portal() {
        if (bus_) g_object_unref(bus_);
        g_main_context_pop_thread_default(context_);
        g_main_context_unref(context_);
    }
    Portal(const Portal&) = delete;
    Portal& operator=(const Portal&) = delete;

    // `args` is the call's tuple up to its options; `options` an a{sv} builder this adds the token to.
    // The results dictionary, or null with Error() set.
    GVariant* Call(const char* method, std::vector<GVariant*> args, GVariantBuilder* options) {
        const std::string token = "ombra" + std::to_string(::getpid()) + "_" + std::to_string(++count_);
        const std::string path  = "/org/freedesktop/portal/desktop/request/" + sender_ + "/" + token;
        g_variant_builder_add(options, "{sv}", "handle_token", g_variant_new_string(token.c_str()));
        args.push_back(g_variant_builder_end(options));

        struct Reply { bool done = false; uint32_t code = 2; GVariant* results = nullptr; } reply;
        const guint sub = g_dbus_connection_signal_subscribe(
            bus_, kBus, "org.freedesktop.portal.Request", "Response", path.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* p, gpointer user) {
                auto* r = static_cast<Reply*>(user);
                if (r->done) return;
                g_variant_get(p, "(u@a{sv})", &r->code, &r->results);
                r->done = true;
            },
            &reply, nullptr);
        GError*   e = nullptr;
        GVariant* handle = g_dbus_connection_call_sync(bus_, kBus, kPath, kCast, method,
                                                       g_variant_new_tuple(args.data(), args.size()), nullptr,
                                                       G_DBUS_CALL_FLAGS_NONE, 10000, nullptr, &e);
        if (handle) {
            g_variant_unref(handle);
            const gint64 deadline = g_get_monotonic_time() + gint64{kPickTimeoutS} * G_USEC_PER_SEC;
            GSource*     tick = g_timeout_source_new(200);
            g_source_set_callback(tick, [](gpointer) -> gboolean { return G_SOURCE_CONTINUE; }, nullptr, nullptr);
            g_source_attach(tick, context_);
            while (!reply.done && g_get_monotonic_time() < deadline) g_main_context_iteration(context_, TRUE);
            g_source_destroy(tick);
            g_source_unref(tick);
        } else {
            Fail(e);
        }
        g_dbus_connection_signal_unsubscribe(bus_, sub);
        while (g_main_context_iteration(context_, FALSE)) {}
        if (!handle) return nullptr;
        if (!reply.done) error_ = "nobody answered the screen picker";
        else if (reply.code == 1) error_ = "the screen picker was cancelled";
        else if (reply.code != 0) error_ = "the desktop refused the screen share";
        else return reply.results;
        if (reply.results) g_variant_unref(reply.results);
        return nullptr;
    }

    void Fail(GError* e) {
        error_ = e ? e->message : "unknown error";
        g_clear_error(&e);
    }
    GDBusConnection*   Bus() const { return bus_; }
    const std::string& Error() const { return error_; }

private:
    GMainContext*    context_;
    GDBusConnection* bus_ = nullptr;
    std::string      sender_, error_;
    int              count_ = 0;
};

// A frame of our own: PipeWire takes its buffer back as soon as it is copied.
struct OwnedFrame : Frame {
    std::vector<uint8_t> bytes;
};

class PortalSource final : public FrameSource {
public:
    PortalSource(bool cursor, int fps) : cursor_(cursor), fps_(fps) {}
    ~PortalSource() override { Stop(); }

    bool Start(std::string* error) override {
        std::string why;
        if (Negotiate(why) && Connect(why)) return true;
        if (error) *error = why;
        Stop();
        return false;
    }

    void Stop() override {
        if (loop_) {
            pw_thread_loop_lock(loop_);
            if (stream_) pw_stream_destroy(stream_);
            if (core_) pw_core_disconnect(core_);
            pw_thread_loop_unlock(loop_);
            pw_thread_loop_stop(loop_);
            if (context_) pw_context_destroy(context_);
            pw_thread_loop_destroy(loop_);
        }
        loop_ = nullptr;
        stream_ = nullptr;
        core_ = nullptr;
        context_ = nullptr;
        if (bus_) {
            if (!session_.empty())
                g_dbus_connection_call_sync(bus_, kBus, session_.c_str(), "org.freedesktop.portal.Session", "Close", nullptr,
                                            nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
            g_object_unref(bus_);
        }
        bus_ = nullptr;
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

    void        Request() override {}
    bool        Dead() const override { return dead_; }
    std::string Name() const override { return "screen"; }

private:
    bool Negotiate(std::string& why) {
        Portal p;
        const auto fail = [&] {
            why = p.Error();
            return false;
        };
        if (!p.Bus()) return fail();
        bus_ = G_DBUS_CONNECTION(g_object_ref(p.Bus()));

        GVariantBuilder o;
        g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&o, "{sv}", "session_handle_token", g_variant_new_string("ombra"));
        GVariant* r = p.Call("CreateSession", {}, &o);
        if (!r) return fail();
        const char* session = nullptr;
        if (g_variant_lookup(r, "session_handle", "&s", &session)) session_ = session;
        g_variant_unref(r);
        if (session_.empty()) {
            why = "the portal gave no session";
            return false;
        }

        g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&o, "{sv}", "types", g_variant_new_uint32(1 | 2));  // a monitor or a window
        g_variant_builder_add(&o, "{sv}", "multiple", g_variant_new_boolean(FALSE));
        g_variant_builder_add(&o, "{sv}", "cursor_mode", g_variant_new_uint32(cursor_ ? 2 : 1));  // embedded or hidden
        g_variant_builder_add(&o, "{sv}", "persist_mode", g_variant_new_uint32(2));  // until revoked
        const std::string token = ReadTextFile(TokenPath());
        if (!token.empty()) g_variant_builder_add(&o, "{sv}", "restore_token", g_variant_new_string(token.c_str()));
        r = p.Call("SelectSources", {g_variant_new_object_path(session_.c_str())}, &o);
        if (!r) return fail();
        g_variant_unref(r);

        g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
        r = p.Call("Start", {g_variant_new_object_path(session_.c_str()), g_variant_new_string("")}, &o);
        if (!r) return fail();
        const char* fresh = nullptr;
        // A token works once: the next start needs the new one.
        if (g_variant_lookup(r, "restore_token", "&s", &fresh)) WriteTextFile(TokenPath(), fresh);
        GVariant* streams = g_variant_lookup_value(r, "streams", G_VARIANT_TYPE("a(ua{sv})"));
        if (streams && g_variant_n_children(streams) > 0) g_variant_get_child(streams, 0, "(u@a{sv})", &node_, nullptr);
        if (streams) g_variant_unref(streams);
        g_variant_unref(r);
        if (node_ == 0) {
            why = "the portal shared no screen";
            return false;
        }

        g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
        GError*      e = nullptr;
        GUnixFDList* fds = nullptr;
        r = g_dbus_connection_call_with_unix_fd_list_sync(
            bus_, kBus, kPath, kCast, "OpenPipeWireRemote", g_variant_new("(oa{sv})", session_.c_str(), &o), G_VARIANT_TYPE("(h)"),
            G_DBUS_CALL_FLAGS_NONE, 10000, nullptr, &fds, nullptr, &e);
        if (!r) {
            p.Fail(e);
            return fail();
        }
        gint32 index = 0;
        g_variant_get(r, "(h)", &index);
        fd_ = g_unix_fd_list_get(fds, index, nullptr);
        g_variant_unref(r);
        g_object_unref(fds);
        return fd_ >= 0;
    }

    bool Connect(std::string& why) {
        why = "can't open the shared screen";
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("ombra-screen", nullptr);
        if (!loop_ || pw_thread_loop_start(loop_) < 0) return false;
        pw_thread_loop_lock(loop_);
        const bool ok = ConnectLocked();
        pw_thread_loop_unlock(loop_);
        return ok;
    }

    bool ConnectLocked() {
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (!context_) return false;
        core_ = pw_context_connect_fd(context_, fd_, nullptr, 0);
        fd_   = -1;  // the context's now
        if (!core_) return false;
        stream_ = pw_stream_new(core_, "ombra-screen",
                                pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                  PW_KEY_MEDIA_ROLE, "Screen", nullptr));
        if (!stream_) return false;
        static const pw_stream_events events = [] {
            pw_stream_events e{};
            e.version       = PW_VERSION_STREAM_EVENTS;
            e.process       = [](void* self) { static_cast<PortalSource*>(self)->OnProcess(); };
            e.param_changed = [](void* self, uint32_t id, const spa_pod* param) {
                static_cast<PortalSource*>(self)->OnFormat(id, param);
            };
            e.state_changed = [](void* self, pw_stream_state old, pw_stream_state state, const char* error) {
                const bool ended = state == PW_STREAM_STATE_ERROR || (state == PW_STREAM_STATE_UNCONNECTED && old != state);
                if (!ended) return;
                Log::Warn("capture: the shared screen ended%s%s", error ? ": " : "", error ? error : "");
                static_cast<PortalSource*>(self)->dead_ = true;
            };
            return e;
        }();
        pw_stream_add_listener(stream_, &listener_, &events, this);

        uint8_t         buffer[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        const spa_rectangle size{1920, 1080}, smallest{1, 1}, largest{16384, 16384};
        const spa_fraction  any{0, 1}, wanted{static_cast<uint32_t>(fps_), 1}, slowest{0, 1}, fastest{1000, 1};
        const auto* format = static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA,
                                                            SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&size, &smallest, &largest),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&any),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&wanted, &slowest, &fastest)));
        return pw_stream_connect(stream_, PW_DIRECTION_INPUT, node_,
                                 static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                 &format, 1) >= 0;
    }

    void OnFormat(uint32_t id, const spa_pod* param) {
        if (id != SPA_PARAM_Format || !param) return;
        if (spa_format_video_raw_parse(param, &format_) < 0) return;
        uint8_t         buffer[512];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        const spa_pod*  params[] = {static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))))};
        pw_stream_update_params(stream_, params, 1);
    }

    void OnProcess() {
        pw_buffer* newest = nullptr;
        while (pw_buffer* b = pw_stream_dequeue_buffer(stream_)) {
            if (newest) pw_stream_queue_buffer(stream_, newest);
            newest = b;
        }
        if (!newest) return;
        const spa_data& d = newest->buffer->datas[0];
        const bool corrupt = d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED;
        // Every one, asked for or not: the one skipped could be the last before the screen goes still. The
        // stream's maxFramerate keeps them near the recording's rate.
        if (d.data && d.chunk->size > 0 && !corrupt) Copy(d);
        pw_stream_queue_buffer(stream_, newest);
    }

    void Copy(const spa_data& d) {
        const int    width = static_cast<int>(format_.size.width), height = static_cast<int>(format_.size.height);
        const int    stride = d.chunk->stride > 0 ? d.chunk->stride : width * 4;
        const size_t size   = static_cast<size_t>(stride) * static_cast<size_t>(height);
        if (width <= 0 || height <= 0 || stride < width * 4 || size_t{d.chunk->offset} + size > d.maxsize) return;
        std::shared_ptr<OwnedFrame>* slot = nullptr;
        for (auto& f : frames_)
            if (!f || f.use_count() == 1) slot = &f;
        if (!slot) return;
        if (!*slot) *slot = std::make_shared<OwnedFrame>();
        OwnedFrame& f = **slot;
        f.bytes.resize(size);
        std::memcpy(f.bytes.data(), static_cast<const uint8_t*>(d.data) + d.chunk->offset, size);
        f.data   = f.bytes.data();
        f.width  = width;
        f.height = height;
        f.stride = stride;
        f.format = format_.format == SPA_VIDEO_FORMAT_RGBx || format_.format == SPA_VIDEO_FORMAT_RGBA ? PixelFormat::kRgbx
                                                                                                    : PixelFormat::kBgrx;
        f.seq = ++seq_;
        Publish(*slot);
    }

    const bool       cursor_;
    const int        fps_;
    GDBusConnection* bus_ = nullptr;
    std::string      session_;
    uint32_t         node_ = 0;
    int              fd_ = -1;

    pw_thread_loop*    loop_ = nullptr;
    pw_context*        context_ = nullptr;
    pw_core*           core_ = nullptr;
    pw_stream*         stream_ = nullptr;
    spa_hook           listener_{};
    spa_video_info_raw format_{};

    std::shared_ptr<OwnedFrame> frames_[4];
    uint64_t                    seq_ = 0;
    std::atomic<bool>           dead_{false};
};

}  // namespace

std::unique_ptr<FrameSource> MakePortalSource(bool cursor, int fps) { return std::make_unique<PortalSource>(cursor, fps); }

}  // namespace ombra::lin
