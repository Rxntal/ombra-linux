#include "linux/encoder.h"

#include "linux/platform.h"
#include "ombra/log.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <thread>

namespace ombra::lin {
namespace {

std::string AvError(int e) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, text, sizeof(text));
    return text;
}

AVPixelFormat ToAv(PixelFormat f) {
    switch (f) {
        case PixelFormat::kRgbx: return AV_PIX_FMT_RGB0;
        case PixelFormat::kXbgr2101010: return AV_PIX_FMT_X2BGR10LE;
        case PixelFormat::kXrgb2101010: return AV_PIX_FMT_X2RGB10LE;
        default: return AV_PIX_FMT_BGR0;
    }
}

}  // namespace

struct Encoder::Impl {
    AVCodecContext*      ctx = nullptr;
    AVBufferRef*         device = nullptr;
    AVFrame*             nv12 = nullptr;
    AVFrame*             source = nullptr;
    AVFrame*             surface = nullptr;  // VAAPI's
    AVPacket*            packet = nullptr;
    SwsContext*          sws = nullptr;
    int                  sws_width = 0, sws_height = 0;
    AVPixelFormat        sws_format = AV_PIX_FMT_NONE;
    std::vector<uint8_t> header;
    VideoCodec           codec = VideoCodec::H264;
    int                  bitrate_kbps = 0;

    ~Impl() {
        sws_free_context(&sws);
        av_packet_free(&packet);
        av_frame_free(&surface);
        if (source) source->data[0] = nullptr;  // the capture's memory, not ours
        av_frame_free(&source);
        av_frame_free(&nv12);
        avcodec_free_context(&ctx);
        av_buffer_unref(&device);
    }

    bool Try(const std::string& name, VideoCodec want, const Settings& s, int width, int height, std::string* error) {
        const AVCodec* c = avcodec_find_encoder_by_name(name.c_str());
        const auto fail = [&](const std::string& why) {
            if (error) *error += (error->empty() ? "" : "; ") + name + ": " + why;
            return false;
        };
        if (!c) return fail("not in this FFmpeg");
        // One at a time: NVIDIA's libraries deadlock when one thread starts CUDA (which loads a library) while
        // another loads its VA-API driver (which starts CUDA as it loads).
        static std::mutex           opening;
        std::lock_guard<std::mutex> lock(opening);
        const bool vaapi = name.find("vaapi") != std::string::npos;
        const bool nvenc = name.find("nvenc") != std::string::npos;
        codec        = want;
        bitrate_kbps = lin::BitrateKbps(s, width, height, s.framerate, VideoCodecName(want));

        ctx = avcodec_alloc_context3(c);
        ctx->width           = width;
        ctx->height          = height;
        ctx->time_base       = {1, s.framerate};
        ctx->framerate       = {s.framerate, 1};
        ctx->pix_fmt         = vaapi ? AV_PIX_FMT_VAAPI : AV_PIX_FMT_NV12;
        ctx->gop_size        = s.framerate * s.keyframe_sec;
        ctx->max_b_frames    = 0;
        const bool constant_quality = s.rate_control == "cqp", constant_rate = s.rate_control == "cbr";
        const int  peak_kbps = constant_rate ? bitrate_kbps : s.max_bitrate_kbps > bitrate_kbps ? s.max_bitrate_kbps : bitrate_kbps * 5 / 4;
        // AV1 counts its quantizer to 255 where the others stop at 51.
        const int  qp = std::clamp(want == VideoCodec::AV1 ? s.cq * 5 : s.cq, 1, 255);
        if (!constant_quality) {
            ctx->bit_rate       = int64_t{bitrate_kbps} * 1000;
            ctx->rc_max_rate    = int64_t{peak_kbps} * 1000;
            ctx->rc_buffer_size = static_cast<int>(std::min<int64_t>(ctx->bit_rate * 2, INT32_MAX));
        }
        // What the MP4's colr box says (mux.cpp).
        ctx->color_range     = AVCOL_RANGE_MPEG;
        ctx->colorspace      = AVCOL_SPC_BT709;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc       = AVCOL_TRC_BT709;
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

        AVDictionary* options = nullptr;
        if (nvenc) {
            av_dict_set(&options, "preset", s.preset == "auto" ? "p4" : s.preset.c_str(), 0);
            av_dict_set(&options, "tune", "hq", 0);
            av_dict_set(&options, "rc", constant_quality ? "constqp" : constant_rate ? "cbr" : "vbr", 0);
            if (constant_quality) av_dict_set_int(&options, "qp", qp, 0);
            av_dict_set(&options, "delay", "0", 0);
            av_dict_set(&options, "zerolatency", "1", 0);
            av_dict_set(&options, "forced-idr", "1", 0);
            av_dict_set(&options, "spatial-aq", "1", 0);
        } else if (vaapi) {
            av_dict_set(&options, "async_depth", "1", 0);
            av_dict_set(&options, "rc_mode", constant_quality ? "CQP" : constant_rate ? "CBR" : "VBR", 0);
            if (constant_quality) ctx->global_quality = qp;
        } else {
            // p1..p7 as x264 names its own steps.
            static const char* const kSteps[] = {"ultrafast", "superfast", "veryfast", "faster", "fast", "medium", "slow"};
            const int step = s.preset.size() == 2 && s.preset[0] == 'p' ? std::clamp(s.preset[1] - '1', 0, 6) : 2;
            av_dict_set(&options, "preset", kSteps[step], 0);
            av_dict_set(&options, "tune", "zerolatency", 0);
            if (constant_quality) av_dict_set_int(&options, "qp", qp, 0);
            // Whole-frame threads would add delay, and slices are fine for a mux that keeps NALs apart.
            ctx->thread_count = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 8);
        }

        int e = 0;
        if (vaapi) {
            e = av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0);
            AVBufferRef* frames = e < 0 ? nullptr : av_hwframe_ctx_alloc(device);
            if (frames) {
                auto* f = reinterpret_cast<AVHWFramesContext*>(frames->data);
                f->format            = AV_PIX_FMT_VAAPI;
                f->sw_format         = AV_PIX_FMT_NV12;
                f->width             = width;
                f->height            = height;
                f->initial_pool_size = 4;
                e = av_hwframe_ctx_init(frames);
                if (e >= 0) ctx->hw_frames_ctx = av_buffer_ref(frames);
                av_buffer_unref(&frames);
            }
        }
        if (e >= 0) e = avcodec_open2(ctx, c, &options);
        av_dict_free(&options);
        if (e < 0) return fail(AvError(e));
        if (ctx->extradata_size <= 0) return fail("gave no codec header");
        header.assign(ctx->extradata, ctx->extradata + ctx->extradata_size);

        nv12 = av_frame_alloc();
        nv12->format = AV_PIX_FMT_NV12;
        nv12->width  = width;
        nv12->height = height;
        source  = av_frame_alloc();
        surface = av_frame_alloc();
        packet  = av_packet_alloc();
        return true;
    }

    bool Convert(const Frame& f) {
        const AVPixelFormat format = ToAv(f.format);
        if (!sws || sws_width != f.width || sws_height != f.height || sws_format != format) {
            sws_free_context(&sws);
            sws = sws_alloc_context();
            sws->src_w = sws_width = f.width;
            sws->src_h = sws_height = f.height;
            sws->src_format = sws_format = format;
            sws->dst_w      = ctx->width;
            sws->dst_h      = ctx->height;
            sws->dst_format = AV_PIX_FMT_NV12;
            sws->flags      = f.width == ctx->width && f.height == ctx->height ? SWS_POINT : SWS_BILINEAR;
            sws->threads    = f.width * f.height > 2560 * 1440 ? 4 : 2;
            if (sws_init_context(sws, nullptr, nullptr) < 0) return false;
            const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
            sws_setColorspaceDetails(sws, bt709, 1, bt709, 0, 0, 1 << 16, 1 << 16);
        }
        source->format      = format;
        source->width       = f.width;
        source->height      = f.height;
        source->data[0]     = const_cast<uint8_t*>(f.data);
        source->linesize[0] = f.stride;
        // The encoder may still hold the last one: a fresh buffer from FFmpeg's pool then.
        if (!nv12->buf[0] && av_frame_get_buffer(nv12, 0) < 0) return false;
        if (av_frame_make_writable(nv12) < 0) return false;
        return sws_scale(sws, source->data, source->linesize, 0, f.height, nv12->data, nv12->linesize) > 0;
    }
};

Encoder::Encoder() : impl_(std::make_unique<Impl>()) {}
Encoder::~Encoder() = default;

void OutputSize(const std::string& resolution, int source_width, int source_height, int& width, int& height) {
    const int limit = resolution == "1440p" ? 1440 : resolution == "1080p" ? 1080 : resolution == "720p" ? 720 : 0;
    // The short side, so a portrait screen scales as a landscape one does.
    const int    side  = std::min(source_width, source_height);
    const double scale = limit && side > limit ? static_cast<double>(limit) / side : 1.0;
    width  = static_cast<int>(std::lround(source_width * scale)) & ~1;
    height = static_cast<int>(std::lround(source_height * scale)) & ~1;
}

std::unique_ptr<Encoder> Encoder::Open(const Settings& s, int source_width, int source_height, std::string* error) {
    av_log_set_level(AV_LOG_FATAL);  // a GPU without a codec is expected here, and reported below
    int width = 0, height = 0;
    OutputSize(s.resolution, source_width, source_height, width, height);
    std::vector<std::string> apis;
    if (s.adapter == "auto" || s.adapter == "nvidia") apis.push_back("nvenc");
    if (s.adapter == "auto" || s.adapter == "amd" || s.adapter == "intel") apis.push_back("vaapi");
    std::vector<VideoCodec> codecs{ParseVideoCodec(s.codec)};
    if (codecs[0] != VideoCodec::H264) codecs.push_back(VideoCodec::H264);

    std::string tried;
    const auto attempt = [&](const std::string& name, VideoCodec codec) -> std::unique_ptr<Encoder> {
        std::unique_ptr<Encoder> e(new Encoder());
        if (!e->impl_->Try(name, codec, s, width, height, &tried)) return nullptr;
        if (!tried.empty()) Log::Warn("encoder: using %s (%s)", name.c_str(), tried.c_str());
        return e;
    };
    for (const std::string& api : apis)
        for (const VideoCodec codec : codecs)
            if (auto e = attempt(std::string(VideoCodecName(codec)) + "_" + api, codec)) return e;
    if (auto e = attempt("libx264", VideoCodec::H264)) return e;
    if (error) *error = tried;
    return nullptr;
}

bool Encoder::Encode(const Frame& frame, uint64_t tick, const Sink& sink) {
    Impl& m = *impl_;
    if (!m.Convert(frame)) {
        Log::Error("encoder: converting a %dx%d frame failed", frame.width, frame.height);
        return false;
    }
    AVFrame* in = m.nv12;
    if (m.ctx->hw_frames_ctx) {
        av_frame_unref(m.surface);
        if (av_hwframe_get_buffer(m.ctx->hw_frames_ctx, m.surface, 0) < 0 || av_hwframe_transfer_data(m.surface, m.nv12, 0) < 0) {
            Log::Error("encoder: uploading a frame failed");
            return false;
        }
        in = m.surface;
    }
    in->pts             = static_cast<int64_t>(tick);
    in->color_range     = AVCOL_RANGE_MPEG;
    in->colorspace      = AVCOL_SPC_BT709;
    in->color_primaries = AVCOL_PRI_BT709;
    in->color_trc       = AVCOL_TRC_BT709;
    int e = avcodec_send_frame(m.ctx, in);
    while (e >= 0) {
        e = avcodec_receive_packet(m.ctx, m.packet);
        if (e == AVERROR(EAGAIN)) return true;
        if (e < 0) break;
        sink(m.packet->data, static_cast<size_t>(m.packet->size), static_cast<uint64_t>(m.packet->pts),
             (m.packet->flags & AV_PKT_FLAG_KEY) != 0);
        av_packet_unref(m.packet);
    }
    Log::Error("encoder: %s failed: %s", m.ctx->codec->name, AvError(e).c_str());
    return false;
}

namespace {

std::string PciName(const std::string& vendor, const std::string& device) {
    for (const char* file : {"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids"}) {
        std::istringstream in(ReadTextFile(file));
        bool               mine = false;
        for (std::string line; std::getline(in, line);) {
            if (line.empty() || line[0] == '#') continue;
            if (line[0] != '\t') mine = line.compare(0, 4, vendor) == 0;
            else if (mine && line.size() > 7 && line[1] != '\t' && line.compare(1, 4, device) == 0) {
                // "Navi 31 [Radeon RX 7900 XT]": the bracket is the name on the box.
                const size_t a = line.find('['), b = line.rfind(']');
                return a != std::string::npos && b > a ? line.substr(a + 1, b - a - 1) : line.substr(7);
            }
        }
    }
    return {};
}

std::string FirstLine(const std::string& path) {
    const std::string text = ReadTextFile(path);
    return text.substr(0, text.find('\n'));
}

}  // namespace

std::vector<Gpu> ListGpus() {
    av_log_set_level(AV_LOG_FATAL);
    std::vector<Gpu> out;
    std::error_code  ec;
    for (const auto& card : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
        const std::string name = card.path().filename().string();
        if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) continue;
        const std::string device = card.path().string() + "/device/";
        std::string       vendor = FirstLine(device + "vendor"), id = FirstLine(device + "device");
        if (vendor.size() < 6 || id.size() < 6) continue;
        vendor = vendor.substr(2);
        Gpu g;
        g.vendor  = vendor == "10de" ? "nvidia" : vendor == "1002" ? "amd" : vendor == "8086" ? "intel" : "";
        if (g.vendor.empty()) continue;
        g.backend = g.vendor == "nvidia" ? "nvenc" : "vaapi";
        g.name    = PciName(vendor, id.substr(2));
        if (g.name.empty()) g.name = g.vendor == "nvidia" ? "NVIDIA GPU" : g.vendor == "amd" ? "AMD GPU" : "Intel GPU";
        for (const auto& output : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
            const std::string o = output.path().filename().string();
            g.drives_display |= o.rfind(name + "-", 0) == 0 && FirstLine(output.path().string() + "/status") == "connected";
        }
        // What it encodes is learned by opening each encoder once.
        Settings s;
        const auto opens = [&](VideoCodec codec) {
            Encoder e;
            return e.impl_->Try(std::string(VideoCodecName(codec)) + "_" + g.backend, codec, s, 1280, 720, nullptr);
        };
        if (!opens(VideoCodec::H264)) continue;
        g.hevc = opens(VideoCodec::HEVC);
        g.av1  = opens(VideoCodec::AV1);
        out.push_back(std::move(g));
    }
    return out;
}

const std::vector<uint8_t>& Encoder::Header() const { return impl_->header; }
VideoCodec  Encoder::Codec() const { return impl_->codec; }
int         Encoder::Width() const { return impl_->ctx->width; }
int         Encoder::Height() const { return impl_->ctx->height; }
int         Encoder::BitrateKbps() const { return impl_->bitrate_kbps; }
std::string Encoder::Name() const { return impl_->ctx->codec->name; }

}  // namespace ombra::lin
