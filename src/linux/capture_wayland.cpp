// Screen capture over ext-image-copy-capture-v1, into shared memory. The compositor writes straight into
// the buffer the encoder reads, so a frame is copied once on this side of it.
#include "linux/frame.h"

#include "linux/platform.h"
#include "ombra/log.h"

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include <wayland-client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

namespace ombra::lin {
namespace {

struct Output {
    wl_output* output = nullptr;
    uint32_t   id = 0;
    Monitor    info;
};

struct Toplevel {
    ext_foreign_toplevel_handle_v1* handle = nullptr;
    std::string                     app, title;
    bool                            closed = false;
};

// One connection to the compositor and the globals capture needs.
struct Connection {
    wl_display*  display = nullptr;
    wl_registry* registry = nullptr;
    wl_shm*      shm = nullptr;
    ext_output_image_capture_source_manager_v1* sources = nullptr;
    ext_image_copy_capture_manager_v1*          copies = nullptr;
    std::vector<std::unique_ptr<Output>>        outputs;
    bool                                        output_gone = false;
    ext_foreign_toplevel_image_capture_source_manager_v1* window_sources = nullptr;
    ext_foreign_toplevel_list_v1*                         window_list = nullptr;
    std::vector<std::unique_ptr<Toplevel>>                windows;
    wl_output*                                  watched = nullptr;

    ~Connection() {
        for (auto& w : windows) ext_foreign_toplevel_handle_v1_destroy(w->handle);
        if (window_list) ext_foreign_toplevel_list_v1_destroy(window_list);
        if (window_sources) ext_foreign_toplevel_image_capture_source_manager_v1_destroy(window_sources);
        if (copies) ext_image_copy_capture_manager_v1_destroy(copies);
        if (sources) ext_output_image_capture_source_manager_v1_destroy(sources);
        for (auto& o : outputs) wl_output_destroy(o->output);
        if (shm) wl_shm_destroy(shm);
        if (registry) wl_registry_destroy(registry);
        if (display) wl_display_disconnect(display);
    }

    bool Open() {
        display = wl_display_connect(nullptr);
        if (!display) return false;
        registry = wl_display_get_registry(display);
        static const wl_registry_listener listener = {
            [](void* self, wl_registry* r, uint32_t id, const char* interface, uint32_t version) {
                static_cast<Connection*>(self)->OnGlobal(r, id, interface, version);
            },
            [](void* self, wl_registry*, uint32_t id) {
                auto* c = static_cast<Connection*>(self);
                for (auto& o : c->outputs)
                    if (o->id == id && o->output == c->watched) c->output_gone = true;
            }};
        wl_registry_add_listener(registry, &listener, this);
        // Once for the globals, once for what each output says about itself.
        return wl_display_roundtrip(display) >= 0 && wl_display_roundtrip(display) >= 0;
    }

    // The windows, for a source of one: asked for only then, as each comes with events of its own.
    void ListWindows() {
        if (!list_id || !window_sources) return;
        window_list = static_cast<ext_foreign_toplevel_list_v1*>(wl_registry_bind(registry, list_id, &ext_foreign_toplevel_list_v1_interface, 1));
        static const ext_foreign_toplevel_list_v1_listener listener = {
            [](void* self, ext_foreign_toplevel_list_v1*, ext_foreign_toplevel_handle_v1* handle) {
                auto* c = static_cast<Connection*>(self);
                auto  w = std::make_unique<Toplevel>();
                w->handle = handle;
                static const ext_foreign_toplevel_handle_v1_listener events = {
                    [](void* w, auto*) { static_cast<Toplevel*>(w)->closed = true; },
                    [](void*, auto*) {},
                    [](void* w, auto*, const char* title) { static_cast<Toplevel*>(w)->title = title; },
                    [](void* w, auto*, const char* app) { static_cast<Toplevel*>(w)->app = app; },
                    [](void*, auto*, const char*) {}};
                ext_foreign_toplevel_handle_v1_add_listener(handle, &events, w.get());
                c->windows.push_back(std::move(w));
            },
            [](void*, ext_foreign_toplevel_list_v1*) {}};
        ext_foreign_toplevel_list_v1_add_listener(window_list, &listener, this);
        wl_display_roundtrip(display);
        wl_display_roundtrip(display);
    }
    uint32_t list_id = 0;

    void OnGlobal(wl_registry* r, uint32_t id, const char* interface, uint32_t version) {
        const std::string name = interface;
        if (name == wl_shm_interface.name) {
            shm = static_cast<wl_shm*>(wl_registry_bind(r, id, &wl_shm_interface, 1));
        } else if (name == ext_output_image_capture_source_manager_v1_interface.name) {
            sources = static_cast<ext_output_image_capture_source_manager_v1*>(
                wl_registry_bind(r, id, &ext_output_image_capture_source_manager_v1_interface, 1));
        } else if (name == ext_image_copy_capture_manager_v1_interface.name) {
            copies = static_cast<ext_image_copy_capture_manager_v1*>(
                wl_registry_bind(r, id, &ext_image_copy_capture_manager_v1_interface, 1));
        } else if (name == ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) {
            window_sources = static_cast<ext_foreign_toplevel_image_capture_source_manager_v1*>(
                wl_registry_bind(r, id, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1));
        } else if (name == ext_foreign_toplevel_list_v1_interface.name) {
            list_id = id;
        } else if (name == wl_output_interface.name && version >= 4) {
            auto o = std::make_unique<Output>();
            o->id     = id;
            o->output = static_cast<wl_output*>(wl_registry_bind(r, id, &wl_output_interface, 4));
            static const wl_output_listener listener = {
                [](void* self, wl_output*, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char*, const char* model, int32_t) {
                    static_cast<Output*>(self)->info.model = model ? model : "";
                    static_cast<Output*>(self)->info.x = x;
                    static_cast<Output*>(self)->info.y = y;
                },
                [](void* self, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t mhz) {
                    if (!(flags & WL_OUTPUT_MODE_CURRENT)) return;
                    auto& m = static_cast<Output*>(self)->info;
                    m.width = w;
                    m.height = h;
                    m.hz = mhz / 1000.0;
                },
                [](void*, wl_output*) {},
                [](void*, wl_output*, int32_t) {},
                [](void* self, wl_output*, const char* text) { static_cast<Output*>(self)->info.name = text; },
                [](void* self, wl_output*, const char* text) { static_cast<Output*>(self)->info.description = text; }};
            wl_output_add_listener(o->output, &listener, o.get());
            outputs.push_back(std::move(o));
        }
    }
};

// The shm formats read here, best first.
bool FromShm(uint32_t shm, PixelFormat& out) {
    switch (shm) {
        case WL_SHM_FORMAT_XRGB8888: case WL_SHM_FORMAT_ARGB8888: out = PixelFormat::kBgrx; return true;
        case WL_SHM_FORMAT_XBGR8888: case WL_SHM_FORMAT_ABGR8888: out = PixelFormat::kRgbx; return true;
        case WL_SHM_FORMAT_XBGR2101010: case WL_SHM_FORMAT_ABGR2101010: out = PixelFormat::kXbgr2101010; return true;
        case WL_SHM_FORMAT_XRGB2101010: case WL_SHM_FORMAT_ARGB2101010: out = PixelFormat::kXrgb2101010; return true;
        default: return false;
    }
}

// Memory the compositor writes and the encoder reads. The mapping outlives the source while a frame is held.
struct ShmFrame : Frame {
    void*      memory = MAP_FAILED;
    size_t     size   = 0;
    ~ShmFrame() {
        if (memory != MAP_FAILED) ::munmap(memory, size);
    }
};
struct Buffer {
    std::shared_ptr<ShmFrame> frame;
    wl_buffer*                buffer = nullptr;
};

class WaylandSource final : public FrameSource {
public:
    WaylandSource(std::string monitor, bool cursor) : monitor_(std::move(monitor)), cursor_(cursor) {}
    WaylandSource(std::string app, std::string title, bool cursor)
        : monitor_(app), cursor_(cursor), window_(true), app_(std::move(app)), title_(std::move(title)) {}
    ~WaylandSource() override { Stop(); }

    bool Start(std::string* error) override {
        const auto fail = [&](const std::string& why) {
            if (error) *error = why;
            return false;
        };
        if (!c_.Open()) return fail("no Wayland session");
        if (!c_.shm || !c_.sources || !c_.copies) return fail("this desktop doesn't offer ext-image-copy-capture");
        if (window_) {
            c_.ListWindows();
            // By its title too: a program may have several.
            const Toplevel* found = nullptr;
            for (auto& w : c_.windows)
                if (w->app == app_ && !w->closed && (!found || (w->title == title_ && found->title != title_))) found = w.get();
            if (!c_.window_sources) return fail("this desktop doesn't offer a window's picture alone");
            if (!found) return fail("the window of " + app_ + " isn't open");
            source_ = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(c_.window_sources, found->handle);
        } else {
            for (auto& o : c_.outputs)
                if (o->info.name == monitor_) c_.watched = o->output;
            if (!c_.watched) return fail("monitor " + monitor_ + " isn't connected");
            source_ = ext_output_image_capture_source_manager_v1_create_source(c_.sources, c_.watched);
        }
        session_ = ext_image_copy_capture_manager_v1_create_session(
            c_.copies, source_, cursor_ ? EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS : 0);
        static const ext_image_copy_capture_session_v1_listener listener = {
            [](void* self, auto*, uint32_t w, uint32_t h) {
                auto* s = static_cast<WaylandSource*>(self);
                s->want_width_ = static_cast<int>(w);
                s->want_height_ = static_cast<int>(h);
            },
            [](void* self, auto*, uint32_t format) { static_cast<WaylandSource*>(self)->formats_.push_back(format); },
            [](void*, auto*, wl_array*) {},
            [](void*, auto*, uint32_t, wl_array*) {},
            [](void* self, auto*) { static_cast<WaylandSource*>(self)->OnConstraints(); },
            [](void* self, auto*) { static_cast<WaylandSource*>(self)->dead_ = true; }};
        ext_image_copy_capture_session_v1_add_listener(session_, &listener, this);
        if (wl_display_roundtrip(c_.display) < 0 || dead_) return fail("the compositor refused the capture");
        if (!ready_) wl_display_roundtrip(c_.display);
        if (!ready_) return fail("the compositor offered no format Ombra reads");

        wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        requested_ = true;
        thread_ = std::thread([this] { Run(); });
        return true;
    }

    void Stop() override {
        if (thread_.joinable()) {
            stop_ = true;
            Wake();
            thread_.join();
        }
        if (frame_) ext_image_copy_capture_frame_v1_destroy(frame_);
        frame_ = nullptr;
        for (Buffer& b : buffers_) Free(b);
        if (session_) ext_image_copy_capture_session_v1_destroy(session_);
        session_ = nullptr;
        if (source_) ext_image_capture_source_v1_destroy(source_);
        source_ = nullptr;
        if (wake_ >= 0) ::close(wake_);
        wake_ = -1;
    }

    void Request() override {
        if (!requested_.exchange(true)) Wake();
    }
    bool        Dead() const override { return dead_; }
    std::string Name() const override { return monitor_; }

private:
    void Wake() const {
        const uint64_t one = 1;
        [[maybe_unused]] const ssize_t n = ::write(wake_, &one, sizeof(one));
    }

    void OnConstraints() {
        for (const uint32_t f : formats_) {
            PixelFormat p;
            if (!FromShm(f, p)) continue;
            shm_format_ = f;
            format_     = p;
            ready_      = want_width_ > 0 && want_height_ > 0;
            if (p == PixelFormat::kBgrx) break;
        }
        formats_.clear();
    }

    static void Free(Buffer& b) {
        if (b.buffer) wl_buffer_destroy(b.buffer);
        b.buffer = nullptr;
        b.frame.reset();
    }

    bool Allocate(Buffer& b) {
        Free(b);
        const int    stride = want_width_ * 4;
        const size_t size   = static_cast<size_t>(stride) * static_cast<size_t>(want_height_);
        const int    fd     = ::memfd_create("ombra-frame", MFD_CLOEXEC);
        if (fd < 0) return false;
        auto f = std::make_shared<ShmFrame>();
        if (::ftruncate(fd, static_cast<off_t>(size)) == 0)
            f->memory = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (f->memory == MAP_FAILED) {
            ::close(fd);
            return false;
        }
        f->size   = size;
        f->data   = static_cast<const uint8_t*>(f->memory);
        f->width  = want_width_;
        f->height = want_height_;
        f->stride = stride;
        f->format = format_;
        wl_shm_pool* pool = wl_shm_create_pool(c_.shm, fd, static_cast<int32_t>(size));
        b.buffer = wl_shm_pool_create_buffer(pool, 0, want_width_, want_height_, stride, shm_format_);
        wl_shm_pool_destroy(pool);
        ::close(fd);
        b.frame = std::move(f);
        return true;
    }

    // A buffer nobody reads: only this array holds its frame.
    Buffer* FreeBuffer() {
        for (Buffer& b : buffers_) {
            if (b.frame && b.frame.use_count() > 1) continue;
            const bool fits = b.frame && b.frame->width == want_width_ && b.frame->height == want_height_ && b.frame->format == format_;
            if (!fits && !Allocate(b)) return nullptr;
            return &b;
        }
        return nullptr;
    }

    void Capture() {
        Buffer* b = FreeBuffer();
        if (!b) return;
        requested_ = false;
        filling_   = b;
        frame_     = ext_image_copy_capture_session_v1_create_frame(session_);
        static const ext_image_copy_capture_frame_v1_listener listener = {
            [](void*, auto*, uint32_t transform) {
                static std::atomic<bool> warned{false};
                if (transform != WL_OUTPUT_TRANSFORM_NORMAL && !warned.exchange(true))
                    Log::Warn("capture: this monitor is rotated; the recording shows it as the panel does");
            },
            [](void*, auto*, int32_t, int32_t, int32_t, int32_t) {},
            [](void*, auto*, uint32_t, uint32_t, uint32_t) {},
            [](void* self, auto*) { static_cast<WaylandSource*>(self)->OnReady(); },
            [](void* self, auto*, uint32_t reason) { static_cast<WaylandSource*>(self)->OnFailed(reason); }};
        ext_image_copy_capture_frame_v1_add_listener(frame_, &listener, this);
        ext_image_copy_capture_frame_v1_attach_buffer(frame_, b->buffer);
        ext_image_copy_capture_frame_v1_damage_buffer(frame_, 0, 0, b->frame->width, b->frame->height);
        ext_image_copy_capture_frame_v1_capture(frame_);
    }

    void EndFrame() {
        ext_image_copy_capture_frame_v1_destroy(frame_);
        frame_   = nullptr;
        filling_ = nullptr;
    }

    void OnReady() {
        filling_->frame->seq = ++seq_;
        failures_ = 0;
        Publish(filling_->frame);
        EndFrame();
    }

    void OnFailed(uint32_t reason) {
        EndFrame();
        requested_ = true;
        // buffer_constraints: the monitor changed mode, and the new size came just before. Anything else
        // that keeps happening is a session to rebuild.
        if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED || ++failures_ > 30) dead_ = true;
        else if (reason != EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) retry_ = true;
    }

    void Run() {
        Log::SetThreadName("capture");
        pollfd fds[2] = {{wl_display_get_fd(c_.display), POLLIN, 0}, {wake_, POLLIN, 0}};
        while (!stop_ && !dead_) {
            if (requested_ && !frame_ && !retry_) Capture();
            while (wl_display_prepare_read(c_.display) != 0) wl_display_dispatch_pending(c_.display);
            wl_display_flush(c_.display);
            const int n = ::poll(fds, 2, retry_ ? 20 : 250);
            if (n < 0 && errno != EINTR) dead_ = true;
            if (n > 0 && (fds[0].revents & POLLIN)) {
                if (wl_display_read_events(c_.display) < 0) dead_ = true;
            } else {
                wl_display_cancel_read(c_.display);
            }
            if (fds[0].revents & (POLLERR | POLLHUP)) dead_ = true;
            if (fds[1].revents & POLLIN) {
                uint64_t drained;
                [[maybe_unused]] const ssize_t got = ::read(wake_, &drained, sizeof(drained));
            }
            retry_ = false;
            if (wl_display_dispatch_pending(c_.display) < 0 || c_.output_gone) dead_ = true;
        }
    }

    const std::string monitor_;  // a window's: its program
    const bool        cursor_;
    const bool        window_ = false;
    const std::string app_, title_;
    Connection        c_;
    ext_image_capture_source_v1*       source_ = nullptr;
    ext_image_copy_capture_session_v1* session_ = nullptr;
    ext_image_copy_capture_frame_v1*   frame_ = nullptr;

    // The compositor's constraints for the next buffer.
    std::vector<uint32_t> formats_;
    int                   want_width_ = 0, want_height_ = 0;
    uint32_t              shm_format_ = 0;
    PixelFormat           format_ = PixelFormat::kBgrx;
    bool                  ready_ = false;

    // One being read, one newest, one being written, and one spare.
    std::array<Buffer, 4> buffers_;
    Buffer*               filling_ = nullptr;
    uint64_t              seq_ = 0;
    int                   failures_ = 0;
    bool                  retry_ = false;

    int               wake_ = -1;
    std::atomic<bool> requested_{false}, stop_{false}, dead_{false};
    std::thread       thread_;
};

}  // namespace

std::vector<Monitor> ListMonitors() {
    Connection           c;
    std::vector<Monitor> out;
    if (!c.Open()) return out;
    for (auto& o : c.outputs) out.push_back(o->info);
    std::sort(out.begin(), out.end(), [](const Monitor& a, const Monitor& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    return out;
}

const Monitor* MainMonitor(const std::vector<Monitor>& monitors) {
    for (const Monitor& m : monitors)
        if (m.x == 0 && m.y == 0) return &m;
    return monitors.empty() ? nullptr : &monitors.front();
}

bool WaylandCaptureSupported() {
    Connection c;
    return c.Open() && c.shm && c.sources && c.copies;
}

std::unique_ptr<FrameSource> MakeWaylandSource(const std::string& monitor, bool cursor) {
    return std::make_unique<WaylandSource>(monitor, cursor);
}

std::unique_ptr<FrameSource> MakeWaylandWindowSource(const std::string& app, const std::string& title, bool cursor) {
    return std::make_unique<WaylandSource>(app, title, cursor);
}

}  // namespace ombra::lin
