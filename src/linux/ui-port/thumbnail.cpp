// A clip's thumbnail: its first picture. What the Windows shell gives src/ombra-ui/clips_screen.cpp.
#include "ombra_gfx.h"

#include "ombra/util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <memory>

namespace {

struct Reader {
    AVFormatContext* file = nullptr;
    AVCodecContext*  codec = nullptr;
    AVPacket*        packet = av_packet_alloc();
    AVFrame*         frame = av_frame_alloc();
    AVFrame*         best = av_frame_alloc();
    ~Reader() {
        av_frame_free(&best);
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&codec);
        avformat_close_input(&file);
    }
};

BITMAP* ToBitmap(const AVFrame* f, int max_w, int max_h) {
    if (f->width <= 0 || f->height <= 0) return nullptr;
    const double k = std::min({1.0, static_cast<double>(max_w) / f->width, static_cast<double>(max_h) / f->height});
    const int    w = std::max(2, static_cast<int>(f->width * k)), h = std::max(2, static_cast<int>(f->height * k));
    SwsContext* sws = sws_getContext(f->width, f->height, static_cast<AVPixelFormat>(f->format), w, h, AV_PIX_FMT_BGRA, SWS_AREA, nullptr, nullptr, nullptr);
    if (!sws) return nullptr;
    const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(sws, bt709, 0, bt709, 1, 0, 1 << 16, 1 << 16);
    auto* b = new BITMAP{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * static_cast<size_t>(h) * 4)};
    uint8_t* const out[4] = {b->bgra.data()};
    const int      strides[4] = {w * 4};
    sws_scale(sws, f->data, f->linesize, 0, f->height, out, strides);
    sws_freeContext(sws);
    return b;
}

}  // namespace

static BITMAP* ReadPicture(const std::string& path, double at_s, SIZE size, bool exact) {
    Reader r;
    if (avformat_open_input(&r.file, path.c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(r.file, nullptr) < 0) return nullptr;
    const AVCodec* decoder = nullptr;
    const int      stream = av_find_best_stream(r.file, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (stream < 0 || !decoder) return nullptr;
    const AVStream* s = r.file->streams[stream];
    r.codec = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(r.codec, s->codecpar);
    r.codec->thread_count = 4;
    if (avcodec_open2(r.codec, decoder, nullptr) < 0) return nullptr;
    const int64_t want = static_cast<int64_t>(at_s / av_q2d(s->time_base)) + (s->start_time == AV_NOPTS_VALUE ? 0 : s->start_time);
    if (at_s > 0) av_seek_frame(r.file, stream, want, AVSEEK_FLAG_BACKWARD);

    bool have = false, done = false, draining = false;
    while (!done) {
        const int got = draining ? AVERROR_EOF : av_read_frame(r.file, r.packet);
        if (got < 0) {
            if (!draining) avcodec_send_packet(r.codec, nullptr);
            draining = true;
        } else {
            if (r.packet->stream_index == stream) avcodec_send_packet(r.codec, r.packet);
            av_packet_unref(r.packet);
        }
        int e;
        while (!done && (e = avcodec_receive_frame(r.codec, r.frame)) == 0) {
            if (have && r.frame->best_effort_timestamp > want) {
                done = true;
                break;
            }
            av_frame_unref(r.best);
            av_frame_move_ref(r.best, r.frame);
            have = true;
            done = !exact;
        }
        if (draining) done = true;
    }
    return have ? ToBitmap(r.best, size.cx, size.cy) : nullptr;
}

HRESULT IShellItemImageFactory::GetImage(SIZE size, int, HBITMAP* out) {
    *out = ReadPicture(ombra::NarrowUtf8(path), 0, size, false);
    return *out ? S_OK : E_FAIL;
}
