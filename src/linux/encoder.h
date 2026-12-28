// The video encoder: FFmpeg's NVENC, VAAPI or x264, one frame in and one access unit out.
#pragma once

#include "linux/frame.h"
#include "linux/settings.h"
#include "ombra/video_codec.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ombra::lin {

// A graphics card that can record.
struct Gpu {
    std::string vendor;   // nvidia | amd | intel
    std::string backend;  // nvenc | vaapi
    std::string name;     // "GeForce RTX 4070"
    bool        hevc = false, av1 = false, drives_display = false;
};
std::vector<Gpu> ListGpus();  // opens each encoder once: a second or so

class Encoder {
public:
    // `tick` is the frame's place on the constant-rate timeline, as given to Encode.
    using Sink = std::function<void(const uint8_t* data, size_t size, uint64_t tick, bool keyframe)>;

    // Tries the wanted codec on each allowed GPU, then H.264 there, then x264 on the CPU.
    // Null with `error` when nothing opens.
    static std::unique_ptr<Encoder> Open(const Settings& settings, int source_width, int source_height, std::string* error);
    ~Encoder();

    // False when the encoder failed for good: open another.
    bool Encode(const Frame& frame, uint64_t tick, const Sink& sink);

    const std::vector<uint8_t>& Header() const;  // SPS/PPS (with VPS for HEVC) in Annex-B, or AV1's sequence header
    VideoCodec  Codec() const;
    int         Width() const;
    int         Height() const;
    int         BitrateKbps() const;
    std::string Name() const;  // "av1_nvenc"

private:
    friend std::vector<Gpu> ListGpus();
    Encoder();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The encoded picture's size: the source's, scaled down to the resolution setting, both sides even.
void OutputSize(const std::string& resolution, int source_width, int source_height, int& width, int& height);

}  // namespace ombra::lin
