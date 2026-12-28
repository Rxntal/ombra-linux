// Single pictures: the overlay's previews of screens and windows, and screenshots.
#include "linux/frame.h"

#include "linux/platform.h"
#include "ombra/util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

#include <algorithm>

namespace ombra::lin {

bool WritePng(const Frame& f, const std::string& path, int max_side) {
    const double k = max_side ? std::min(1.0, static_cast<double>(max_side) / std::max(f.width, f.height)) : 1.0;
    const int    w = std::max(2, static_cast<int>(f.width * k)), h = std::max(2, static_cast<int>(f.height * k));
    const AVPixelFormat from = f.format == PixelFormat::kRgbx ? AV_PIX_FMT_RGB0 : f.format == PixelFormat::kXbgr2101010 ? AV_PIX_FMT_X2BGR10LE
                               : f.format == PixelFormat::kXrgb2101010 ? AV_PIX_FMT_X2RGB10LE : AV_PIX_FMT_BGR0;
    const AVCodec*  codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
    AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
    AVFrame*        frame = av_frame_alloc();
    AVPacket*       packet = av_packet_alloc();
    SwsContext*     sws = sws_getContext(f.width, f.height, from, w, h, AV_PIX_FMT_RGB24, k < 1 ? SWS_AREA : SWS_POINT, nullptr, nullptr, nullptr);
    bool            ok = false;
    if (ctx && sws) {
        ctx->width = frame->width = w;
        ctx->height = frame->height = h;
        ctx->pix_fmt      = AV_PIX_FMT_RGB24;
        ctx->time_base    = {1, 1};
        ctx->compression_level = 3;
        frame->format     = AV_PIX_FMT_RGB24;
        const uint8_t* const src[4] = {f.data};
        const int            strides[4] = {f.stride};
        ok = avcodec_open2(ctx, codec, nullptr) >= 0 && av_frame_get_buffer(frame, 0) >= 0 &&
             sws_scale(sws, src, strides, 0, f.height, frame->data, frame->linesize) > 0 &&
             avcodec_send_frame(ctx, frame) >= 0 && avcodec_receive_packet(ctx, packet) >= 0 &&
             WriteTextFile(path, std::string(reinterpret_cast<const char*>(packet->data), static_cast<size_t>(packet->size)));
    }
    sws_freeContext(sws);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    return ok;
}

std::shared_ptr<const Frame> TakeOne(std::unique_ptr<FrameSource> source) {
    std::string error;
    if (!source->Start(&error)) return nullptr;
    const int64_t until = QpcNow() + kSecond;
    while (!source->Latest() && !source->Dead() && QpcNow() < until) SleepUntil(QpcNow() + kSecond / 200);
    return source->Latest();
}

}  // namespace ombra::lin
