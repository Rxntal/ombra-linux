#include "export.h"

#include "linux/encoder.h"
#include "linux/settings.h"
#include "linux/toast.h"
#include "ombra/av1.h"
#include "ombra/clip_file.h"
#include "ombra/clip_ops.h"
#include "ombra/log.h"
#include "ombra/marker.h"
#include "ombra/mux.h"
#include "ombra/util.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <poll.h>
#include <string>
#include <unistd.h>
#include <vector>

using namespace ombra;

namespace {

// An inherited descriptor that becomes readable when its event is set or its process ends.
bool Signalled(int fd) {
    pollfd p{fd, POLLIN, 0};
    return fd >= 0 && ::poll(&p, 1, 0) == 1;
}

struct Decoder {
    AVFormatContext* file = nullptr;
    AVCodecContext*  ctx = nullptr;
    AVPacket*        packet = av_packet_alloc();
    SwsContext*      sws = nullptr;
    int              index = -1;
    bool             drained = false;

    ~Decoder() {
        sws_free_context(&sws);
        av_packet_free(&packet);
        avcodec_free_context(&ctx);
        avformat_close_input(&file);
    }

    bool Open(const std::string& path, std::string& error) {
        if (avformat_open_input(&file, path.c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(file, nullptr) < 0) {
            error = "could not open the clip";
            return false;
        }
        index = av_find_best_stream(file, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        const AVCodec* codec = index < 0 ? nullptr : avcodec_find_decoder(file->streams[index]->codecpar->codec_id);
        ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!ctx || avcodec_parameters_to_context(ctx, file->streams[index]->codecpar) < 0) {
            error = "no decoder for this clip";
            return false;
        }
        ctx->thread_count = 0;
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            error = "the decoder would not open";
            return false;
        }
        return true;
    }

    void Seek(double s) {
        av_seek_frame(file, index, std::llround(s / av_q2d(file->streams[index]->time_base)), AVSEEK_FLAG_BACKWARD);
    }

    // The next picture into `frame`. 0 at the end, negative on an error.
    int Next(AVFrame* frame) {
        for (;;) {
            const int e = avcodec_receive_frame(ctx, frame);
            if (e == 0) return 1;
            if (e == AVERROR_EOF) return 0;
            if (e != AVERROR(EAGAIN) || drained) return -1;
            if (av_read_frame(file, packet) < 0) {
                drained = true;
                avcodec_send_packet(ctx, nullptr);
                continue;
            }
            const int sent = packet->stream_index == index ? avcodec_send_packet(ctx, packet) : 0;
            av_packet_unref(packet);
            if (sent < 0) return -1;
        }
    }

    // `frame`'s top-left `width` x `height` as the 32-bit picture the encoder takes.
    bool Convert(const AVFrame* frame, int width, int height, std::vector<uint8_t>& out) {
        if (!sws) {
            sws = sws_alloc_context();
            sws->src_w = sws->dst_w = width;
            sws->src_h = sws->dst_h = height;
            sws->src_format = frame->format;
            sws->dst_format = AV_PIX_FMT_BGR0;
            sws->flags      = SWS_BILINEAR | SWS_ACCURATE_RND;
            sws->threads    = 0;  // as many as there are cores
            if (sws_init_context(sws, nullptr, nullptr) < 0) return false;
            const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
            sws_setColorspaceDetails(sws, bt709, 0, bt709, 1, 0, 1 << 16, 1 << 16);
        }
        out.resize(static_cast<size_t>(width) * height * 4);
        uint8_t* data[4] = {out.data()};
        int      stride[4] = {width * 4};
        return sws_scale(sws, frame->data, frame->linesize, 0, height, data, stride) == height;
    }
};

struct FrameFree { void operator()(AVFrame* f) const { av_frame_free(&f); } };
struct FileClose { void operator()(std::FILE* f) const { std::fclose(f); } };

// ReencodeClip of src/ombra/clip_reencode.cpp, through FFmpeg.
TrimResult Reencode(const std::wstring& src, const std::wstring& dst, double start_s, double end_s, const std::vector<bool>* keep_audio, int cancel) {
    TrimResult r;
    ClipInfo   info;
    if (!ReadClipInfo(src, info, &r.error)) return r;
    const int fps = static_cast<int>(std::lround(info.fps));
    if (fps <= 0 || info.duration_s <= 0 || !info.video_frames) { r.error = "the clip has no frame rate"; return r; }
    const double clip_end = info.video_offset_s + info.duration_s, eps = 0.5 / fps;
    end_s = std::min(end_s, clip_end);
    if (end_s <= start_s + eps) { r.error = "nothing to keep"; return r; }
    const uint32_t total = static_cast<uint32_t>(std::max(1LL, std::llround((end_s - start_s) * fps)));

    // The source's codec and about its bitrate, so the trim is about the size a copy would be.
    const int    width = static_cast<int>(info.picture_width), height = static_cast<int>(info.picture_height);
    const double kbits = static_cast<double>(info.video_bytes) * 8 / 1000;
    const double most  = static_cast<double>(width) * height * fps / 1000;
    lin::Settings s = lin::Derive(lin::LoadSettings());
    s.framerate    = fps;
    s.resolution   = "native";
    s.codec        = VideoCodecName(info.codec);
    s.quality      = "custom";
    s.rate_control = "vbr";
    s.max_bitrate_kbps = 0;
    s.bitrate_kbps = static_cast<int>(std::max({1000.0, kbits / info.duration_s, std::min(kbits * fps / static_cast<double>(info.video_frames), most)}));
    std::unique_ptr<lin::Encoder> encoder = lin::Encoder::Open(s, width, height, &r.error);
    if (!encoder) { r.error = "the encoder would not open: " + r.error; return r; }

    Decoder decoder;
    if (!decoder.Open(NarrowUtf8(src), r.error)) return r;
    double seek = info.video_offset_s;
    for (const double k : info.keyframes_s) if (k <= start_s + eps) seek = k;
    decoder.Seek(seek + eps / 2);

    std::unique_ptr<std::FILE, FileClose> spill(std::tmpfile());
    if (!spill) { r.error = "could not create the scratch file"; return r; }
    std::vector<MuxVideoSample>             samples;
    std::vector<std::pair<long, size_t>>    places;  // of each sample in the scratch file
    std::vector<uint8_t>                    pixels;
    double   first = -1, out_end = 0;
    uint64_t last_tick = 0;
    uint32_t last_pct = 101;
    // Encodes the converted picture, on screen from `t` until `until`.
    const auto take = [&](double t, double until, bool last) {
        if (first < 0) first = t;
        if (last) out_end = until = std::min(until, first + std::ceil((end_s - eps - first) * fps) / fps);
        uint64_t tick = static_cast<uint64_t>(std::max(0LL, std::llround((t - first) * fps)));
        if (!samples.empty() && tick <= last_tick) tick = last_tick + 1;
        lin::Frame f;
        f.data   = pixels.data();
        f.width  = width;
        f.height = height;
        f.stride = width * 4;
        const size_t before = samples.size();
        bool written = true;
        if (!encoder->Encode(f, tick, [&](const uint8_t* data, size_t size, uint64_t at, bool key) {
                places.emplace_back(std::ftell(spill.get()), size);
                written = written && std::fwrite(data, 1, size, spill.get()) == size;
                samples.push_back({key, at});
            }) || samples.size() != before + 1) {
            r.error = "encoding failed (see the log)";
            return false;
        }
        if (!written) { r.error = "could not write the scratch file (disk full?)"; return false; }
        if (!samples.front().is_keyframe) { r.error = "the encoder's first frame isn't a keyframe"; return false; }
        last_tick = tick;
        const uint32_t done = last ? total : std::min(total, static_cast<uint32_t>(std::llround((until - first) * fps)));
        if (const uint32_t pct = done * 50 / total; pct != last_pct || last) {
            last_pct = pct;
            std::printf("progress %u %u\n%s", done, total, last ? "phase finish\n" : "");
            std::fflush(stdout);
        }
        if (!last && Signalled(cancel)) { r.error = "cancelled"; return false; }
        return true;
    };

    const double base = av_q2d(decoder.file->streams[decoder.index]->time_base);
    std::unique_ptr<AVFrame, FrameFree> shown(av_frame_alloc()), next(av_frame_alloc());
    double shown_at = 0;
    bool   have = false;
    for (bool last = false; !last;) {
        const int got = decoder.Next(next.get());
        if (got < 0) { r.error = "decoding failed"; return r; }
        const double t = got ? static_cast<double>(next->best_effort_timestamp) * base : clip_end;
        last = !got || t >= end_s - eps;
        // One held from before the start opens the output, from the start.
        const bool inside = have && shown_at >= start_s - eps, held = have && !inside && t > start_s + eps;
        if (inside || held) {
            if (!decoder.Convert(shown.get(), width, height, pixels)) { r.error = "converting a frame failed"; return r; }
            if (!take(inside ? shown_at : shown_at + std::round((start_s - shown_at) * fps) / fps, t, last)) return r;
        }
        if (!got) break;
        av_frame_unref(shown.get());
        av_frame_move_ref(shown.get(), next.get());
        shown_at = t;
        have = true;
    }
    if (samples.empty()) { r.error = "no frames decoded in the range"; return r; }
    r.start_s = first;
    r.end_s   = out_end;
    const uint64_t end_tick = static_cast<uint64_t>(std::max(0LL, std::llround((out_end - first) * fps)));

    std::vector<MuxAudioTrack> audio;
    if (!ReadClipAudio(src, r.start_s, r.end_s, keep_audio, audio, r.error)) return r;
    const std::vector<uint8_t>& header = encoder->Header();
    uint32_t coded_w = static_cast<uint32_t>(encoder->Width()), coded_h = static_cast<uint32_t>(encoder->Height());
    if (encoder->Codec() == VideoCodec::AV1) Av1CodedSize(header.data(), header.size(), coded_w, coded_h);
    const auto read = [&](size_t i, std::vector<uint8_t>& out) {
        out.resize(places[i].second);
        return std::fseek(spill.get(), places[i].first, SEEK_SET) == 0 && std::fread(out.data(), 1, out.size(), spill.get()) == out.size();
    };
    const std::wstring part = dst + L".part";
    const MuxMarkers   markers = CutFileMarkers(info.markers_json, r.start_s - info.video_offset_s, r.end_s - info.video_offset_s, static_cast<uint32_t>(fps));
    if (!MuxWriteMp4(MuxFile(part), header, coded_w, coded_h, static_cast<uint32_t>(fps), samples, read, audio, encoder->Codec(),
                     static_cast<uint32_t>(end_tick > last_tick ? end_tick - last_tick : 1),
                     MuxPicture{static_cast<uint32_t>(encoder->Width()), static_cast<uint32_t>(encoder->Height())}, markers) ||
        std::rename(NarrowUtf8(part).c_str(), NarrowUtf8(dst).c_str()) != 0) {
        ::unlink(NarrowUtf8(part).c_str());
        r.error = "writing the trimmed clip failed (see the log)";
        return r;
    }
    Log::Info("export: %zu frames, %.3f-%.3f s, %s", samples.size(), r.start_s, r.end_s, encoder->Name().c_str());
    r.ok = true;
    return r;
}

}  // namespace

int RunExport(int argc, char** argv) {
    if (argc < 6) {
        std::printf("error usage: export SRC DST START END [--tracks 1,0,...] [--replace]\n");
        return 2;
    }
    std::vector<bool> tracks;
    bool              replace = false;
    int               cancel = -1, overlay = -1;  // descriptors the overlay hands on
    for (int i = 6; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--replace") replace = true;
        if (i + 1 >= argc) continue;
        if (arg == "--tracks") {
            for (const char* p = argv[i + 1]; *p; ++p) if (*p == '0' || *p == '1') tracks.push_back(*p == '1');
        }
        if (arg == "--cancel") cancel = std::atoi(argv[i + 1]);
        if (arg == "--overlay") overlay = std::atoi(argv[i + 1]);
    }
    const std::wstring src = WideFromUtf8(argv[2]), dst = WideFromUtf8(argv[3]);
    const ClipBusyLock busy(src);
    std::printf("phase encode\n");
    std::fflush(stdout);
    // Closed meanwhile, the overlay can't show the result: a popup does.
    const auto toast = [&](const char* event, double seconds) {
        if (Signalled(overlay)) lin::ShowToast(LoadConfig().config, event, seconds, "", 1);
    };
    const TrimResult r = Reencode(src, dst, std::atof(argv[4]), std::atof(argv[5]), tracks.empty() ? nullptr : &tracks, cancel);
    if (!r.ok) {
        Log::Warn("export failed: %s", r.error.c_str());
        std::printf("error %s\n", r.error.c_str());
        std::fflush(stdout);
        if (r.error != "cancelled") toast("trim_failed", 0);
        return 1;
    }
    const char* outcome = !replace ? "saved" : ReplaceWithEdited(src, dst) ? "replaced" : "kept";
    std::printf("done %.6f %.6f %s\n", r.start_s, r.end_s, outcome);
    std::fflush(stdout);
    toast(!replace ? "trim_saved" : std::strcmp(outcome, "replaced") == 0 ? "trim_replaced" : "trim_kept", r.end_s - r.start_s);
    return 0;
}
