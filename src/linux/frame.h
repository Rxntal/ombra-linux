// One captured picture in system memory, and where the capture backends hand them over.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ombra::lin {

// 32-bit pixels, first byte first in memory. The fourth byte is ignored.
enum class PixelFormat { kBgrx, kRgbx, kXbgr2101010, kXrgb2101010 };

struct Frame {
    const uint8_t* data   = nullptr;
    int            width  = 0;
    int            height = 0;
    int            stride = 0;
    PixelFormat    format = PixelFormat::kBgrx;
    uint64_t       seq    = 0;  // rises with every new picture
};

// A screen being captured. The capture thread publishes frames; the pacer takes the newest at each tick and
// asks for the next, so a 360 Hz screen costs no more than the recording's frame rate.
class FrameSource {
public:
    virtual ~FrameSource() = default;
    virtual bool        Start(std::string* error) = 0;
    virtual void        Stop() = 0;
    virtual void        Request() = 0;   // copy the next change, unless one is already asked for
    virtual bool        Dead() const = 0;  // the screen or the session is gone: build a new source
    virtual std::string Name() const = 0;

    std::shared_ptr<const Frame> Latest() const {
        std::lock_guard<std::mutex> lock(latest_mutex_);
        return latest_;
    }

protected:
    void Publish(std::shared_ptr<const Frame> frame) {
        std::lock_guard<std::mutex> lock(latest_mutex_);
        latest_ = std::move(frame);
    }

private:
    mutable std::mutex           latest_mutex_;
    std::shared_ptr<const Frame> latest_;
};

struct Monitor {
    std::string name;         // the connector: "DP-1"
    std::string description;  // the maker's name for it
    std::string model;        // "VG248", when the compositor says
    int         x = 0, y = 0;
    int         width = 0, height = 0;  // pixels
    double      hz = 0;
};
std::vector<Monitor> ListMonitors();
// The one at the desktop's origin, else the first: what an empty capture.monitors records.
const Monitor* MainMonitor(const std::vector<Monitor>& monitors);

// ext-image-copy-capture (Hyprland, Sway, niri, COSMIC and others): no dialog, a monitor by name.
bool WaylandCaptureSupported();
std::unique_ptr<FrameSource> MakeWaylandSource(const std::string& monitor, bool cursor);
// One window's picture alone, by its app id and title.
std::unique_ptr<FrameSource> MakeWaylandWindowSource(const std::string& app, const std::string& title, bool cursor);
// The desktop's screen share portal over PipeWire (GNOME, KDE): the user picks the screen once, and the choice
// is remembered.
std::unique_ptr<FrameSource> MakePortalSource(bool cursor, int fps);

// `frame` as a PNG, scaled down until neither side is over `max_side` (0: as it is).
bool WritePng(const Frame& frame, const std::string& path, int max_side);
// One picture of `source`, started for it. Null if none comes within a second.
std::shared_ptr<const Frame> TakeOne(std::unique_ptr<FrameSource> source);

}  // namespace ombra::lin
