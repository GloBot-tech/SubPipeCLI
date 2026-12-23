// SPDX-License-Identifier: AGPL-3.0-or-later
#include "media/decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

#if defined(__APPLE__)
#include <CoreVideo/CoreVideo.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace spc {
namespace {

struct FFmpegSession {
    AVFormatContext* fmt_ctx = nullptr;
    AVCodecContext* codec_ctx = nullptr;
    AVBufferRef* hw_device_ctx = nullptr;
    AVHWDeviceType hw_type = AV_HWDEVICE_TYPE_NONE;
    AVPixelFormat hw_pix_fmt = AV_PIX_FMT_NONE;
    int video_stream_index = -1;
    AVRational time_base{1, 1};
    double fps = 30.0;
    double duration_sec = 0.0;
    ColorMatrix fallback_matrix = ColorMatrix::BT709;
    std::string backend_name = "ffmpeg:sw";

    ~FFmpegSession() {
        if (codec_ctx) avcodec_free_context(&codec_ctx);
        if (hw_device_ctx) av_buffer_unref(&hw_device_ctx);
        if (fmt_ctx) avformat_close_input(&fmt_ctx);
    }
    FFmpegSession() = default;
    FFmpegSession(const FFmpegSession&) = delete;
    FFmpegSession& operator=(const FFmpegSession&) = delete;
};

static AVPixelFormat select_hw_format(AVCodecContext* ctx, const AVPixelFormat* pix_fmts) {
    auto* target = static_cast<AVPixelFormat*>(ctx->opaque);
    for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == *target) return *p;
    }
    return pix_fmts[0];
}

std::vector<AVHWDeviceType> platform_hw_priority() {
    std::vector<AVHWDeviceType> types;
#if defined(__APPLE__)
    types.push_back(AV_HWDEVICE_TYPE_VIDEOTOOLBOX);
#elif defined(_WIN32)
    types.push_back(AV_HWDEVICE_TYPE_D3D11VA);
    types.push_back(AV_HWDEVICE_TYPE_CUDA);
    types.push_back(AV_HWDEVICE_TYPE_QSV);
#elif defined(__linux__)
    types.push_back(AV_HWDEVICE_TYPE_CUDA);
    types.push_back(AV_HWDEVICE_TYPE_VAAPI);
#endif
    return types;
}

ColorMatrix frame_color_matrix(const AVFrame* f, ColorMatrix fallback) {
    switch (f->colorspace) {
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
            return ColorMatrix::BT601;
        case AVCOL_SPC_BT709:
            return ColorMatrix::BT709;
        default:
            return fallback;
    }
}

std::unique_ptr<FFmpegSession> open_session(const std::string& path, bool try_hwaccel) {
    auto s = std::make_unique<FFmpegSession>();
    if (avformat_open_input(&s->fmt_ctx, path.c_str(), nullptr, nullptr) < 0) {
        throw std::runtime_error("FFmpeg cannot open video: " + path);
    }
    if (avformat_find_stream_info(s->fmt_ctx, nullptr) < 0) {
        throw std::runtime_error("FFmpeg cannot read stream info: " + path);
    }
    const AVCodec* decoder = nullptr;
    s->video_stream_index = av_find_best_stream(s->fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (s->video_stream_index < 0 || !decoder) {
        throw std::runtime_error("FFmpeg found no video stream: " + path);
    }
    AVStream* stream = s->fmt_ctx->streams[s->video_stream_index];
    s->time_base = stream->time_base;
    if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
        s->fps = av_q2d(stream->avg_frame_rate);
    } else if (stream->r_frame_rate.num > 0 && stream->r_frame_rate.den > 0) {
        s->fps = av_q2d(stream->r_frame_rate);
    }
    if (s->fmt_ctx->duration != AV_NOPTS_VALUE && s->fmt_ctx->duration > 0) {
        s->duration_sec = static_cast<double>(s->fmt_ctx->duration) / AV_TIME_BASE;
    } else if (stream->duration != AV_NOPTS_VALUE && stream->duration > 0 && s->time_base.den > 0) {
        s->duration_sec = static_cast<double>(stream->duration) * av_q2d(s->time_base);
    }
    s->fallback_matrix = (stream->codecpar->height >= 720) ? ColorMatrix::BT709 : ColorMatrix::BT601;

    s->codec_ctx = avcodec_alloc_context3(decoder);
    if (!s->codec_ctx) throw std::runtime_error("avcodec_alloc_context3 failed");
    if (avcodec_parameters_to_context(s->codec_ctx, stream->codecpar) < 0) {
        throw std::runtime_error("avcodec_parameters_to_context failed");
    }

    if (try_hwaccel) {
        for (AVHWDeviceType candidate : platform_hw_priority()) {
            AVPixelFormat matched_fmt = AV_PIX_FMT_NONE;
            for (int i = 0;; ++i) {
                const AVCodecHWConfig* cfg = avcodec_get_hw_config(decoder, i);
                if (!cfg) break;
                if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
                    cfg->device_type == candidate) {
                    matched_fmt = cfg->pix_fmt;
                    break;
                }
            }
            if (matched_fmt == AV_PIX_FMT_NONE) continue;
            AVBufferRef* dev = nullptr;
            if (av_hwdevice_ctx_create(&dev, candidate, nullptr, nullptr, 0) < 0) continue;
            s->hw_device_ctx = dev;
            s->hw_type = candidate;
            s->hw_pix_fmt = matched_fmt;
            s->codec_ctx->hw_device_ctx = av_buffer_ref(dev);
            s->codec_ctx->opaque = &s->hw_pix_fmt;
            s->codec_ctx->get_format = select_hw_format;
            const char* name = av_hwdevice_get_type_name(candidate);
            s->backend_name = std::string("ffmpeg:") + (name ? name : "hw");
            break;
        }
    }

    if (!s->hw_device_ctx) {
        s->codec_ctx->thread_count = 0;  // auto multi-threaded software decode
        s->backend_name = "ffmpeg:sw";
    }

    if (avcodec_open2(s->codec_ctx, decoder, nullptr) < 0) {
        if (try_hwaccel && s->hw_device_ctx) {
            return open_session(path, false);
        }
        throw std::runtime_error("avcodec_open2 failed");
    }
    return s;
}

struct ConvertedStrip {
    std::vector<uint8_t> y;
    std::vector<uint8_t> uv_or_u;
    std::vector<uint8_t> v;
};

// Converts AVFrame planes into a YuvFrameView (zero-copy when already 8-bit NV12/YUV420P).
bool frame_to_yuv_view(
    const AVFrame* f,
    ColorMatrix fallback,
    YuvFrameView& out_view,
    ConvertedStrip& scratch
) {
    out_view = YuvFrameView{};
    out_view.width = f->width;
    out_view.height = f->height;
    out_view.matrix = frame_color_matrix(f, fallback);

    if (f->format == AV_PIX_FMT_NV12) {
        out_view.format = PixelFormat::NV12;
        out_view.y = f->data[0];
        out_view.y_stride = f->linesize[0];
        out_view.uv_or_u = f->data[1];
        out_view.uv_or_u_stride = f->linesize[1];
        return out_view.y && out_view.uv_or_u;
    }
    if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
        out_view.format = PixelFormat::YUV420P;
        out_view.y = f->data[0];
        out_view.y_stride = f->linesize[0];
        out_view.uv_or_u = f->data[1];
        out_view.uv_or_u_stride = f->linesize[1];
        out_view.v = f->data[2];
        out_view.v_stride = f->linesize[2];
        return out_view.y && out_view.uv_or_u && out_view.v;
    }
    if (f->format == AV_PIX_FMT_P010LE) {
        const int w = f->width;
        const int h = f->height;
        scratch.y.resize(static_cast<size_t>(w) * h);
        scratch.uv_or_u.resize(static_cast<size_t>(w) * (h / 2));
        for (int row = 0; row < h; ++row) {
            const auto* src = reinterpret_cast<const uint16_t*>(f->data[0] + static_cast<size_t>(row) * f->linesize[0]);
            uint8_t* dst = scratch.y.data() + static_cast<size_t>(row) * w;
            for (int x = 0; x < w; ++x) dst[x] = static_cast<uint8_t>(src[x] >> 8);
        }
        for (int row = 0; row < h / 2; ++row) {
            const auto* src = reinterpret_cast<const uint16_t*>(f->data[1] + static_cast<size_t>(row) * f->linesize[1]);
            uint8_t* dst = scratch.uv_or_u.data() + static_cast<size_t>(row) * w;
            for (int x = 0; x < w; ++x) dst[x] = static_cast<uint8_t>(src[x] >> 8);
        }
        out_view.format = PixelFormat::NV12;
        out_view.y = scratch.y.data();
        out_view.y_stride = w;
        out_view.uv_or_u = scratch.uv_or_u.data();
        out_view.uv_or_u_stride = w;
        return true;
    }
    if (f->format == AV_PIX_FMT_YUV420P10LE) {
        const int w = f->width;
        const int h = f->height;
        const int cw = w / 2;
        const int ch = h / 2;
        scratch.y.resize(static_cast<size_t>(w) * h);
        scratch.uv_or_u.resize(static_cast<size_t>(cw) * ch);
        scratch.v.resize(static_cast<size_t>(cw) * ch);
        for (int row = 0; row < h; ++row) {
            const auto* src = reinterpret_cast<const uint16_t*>(f->data[0] + static_cast<size_t>(row) * f->linesize[0]);
            uint8_t* dst = scratch.y.data() + static_cast<size_t>(row) * w;
            for (int x = 0; x < w; ++x) dst[x] = static_cast<uint8_t>(src[x] >> 2);
        }
        for (int row = 0; row < ch; ++row) {
            const auto* su = reinterpret_cast<const uint16_t*>(f->data[1] + static_cast<size_t>(row) * f->linesize[1]);
            const auto* sv = reinterpret_cast<const uint16_t*>(f->data[2] + static_cast<size_t>(row) * f->linesize[2]);
            uint8_t* du = scratch.uv_or_u.data() + static_cast<size_t>(row) * cw;
            uint8_t* dv = scratch.v.data() + static_cast<size_t>(row) * cw;
            for (int x = 0; x < cw; ++x) {
                du[x] = static_cast<uint8_t>(su[x] >> 2);
                dv[x] = static_cast<uint8_t>(sv[x] >> 2);
            }
        }
        out_view.format = PixelFormat::YUV420P;
        out_view.y = scratch.y.data();
        out_view.y_stride = w;
        out_view.uv_or_u = scratch.uv_or_u.data();
        out_view.uv_or_u_stride = cw;
        out_view.v = scratch.v.data();
        out_view.v_stride = cw;
        return true;
    }
    return false;
}

template <typename Handler>
void with_cpu_frame(AVFrame* frame, AVFrame* sw_frame, FFmpegSession& s, Handler&& handler) {
#if defined(__APPLE__)
    if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX && frame->data[3] != nullptr) {
        CVPixelBufferRef pix = reinterpret_cast<CVPixelBufferRef>(frame->data[3]);
        if (CVPixelBufferGetPlaneCount(pix) == 2 &&
            CVPixelBufferGetPixelFormatType(pix) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) {
            CVPixelBufferLockBaseAddress(pix, kCVPixelBufferLock_ReadOnly);
            YuvFrameView view;
            view.y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pix, 0));
            view.y_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(pix, 0));
            view.uv_or_u = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pix, 1));
            view.uv_or_u_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(pix, 1));
            view.width = static_cast<int>(CVPixelBufferGetWidth(pix));
            view.height = static_cast<int>(CVPixelBufferGetHeight(pix));
            view.format = PixelFormat::NV12;
            view.matrix = frame_color_matrix(frame, s.fallback_matrix);
            if (view.y && view.uv_or_u) {
                handler(view);
            }
            CVPixelBufferUnlockBaseAddress(pix, kCVPixelBufferLock_ReadOnly);
            return;
        }
    }
#endif
    AVFrame* active = frame;
    if (frame->hw_frames_ctx != nullptr) {
        av_frame_unref(sw_frame);
        if (av_hwframe_transfer_data(sw_frame, frame, 0) < 0) {
            throw std::runtime_error("av_hwframe_transfer_data failed");
        }
        sw_frame->colorspace = frame->colorspace;
        active = sw_frame;
    }
    ConvertedStrip scratch;
    YuvFrameView view;
    if (!frame_to_yuv_view(active, s.fallback_matrix, view, scratch)) {
        const char* pname = av_get_pix_fmt_name(static_cast<AVPixelFormat>(active->format));
        throw std::runtime_error(std::string("Unsupported decoded pixel format: ") + (pname ? pname : "unknown"));
    }
    handler(view);
}

double frame_pts_sec(const AVFrame* f, const FFmpegSession& s) {
    const int64_t ts = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
    if (ts == AV_NOPTS_VALUE || s.time_base.den <= 0) return -1.0;
    return static_cast<double>(ts) * av_q2d(s.time_base);
}

double frame_dur_sec(const AVFrame* f, const FFmpegSession& s) {
    if (f->duration > 0 && s.time_base.den > 0) {
        return static_cast<double>(f->duration) * av_q2d(s.time_base);
    }
    return 0.0;
}

template <typename Callback>
std::string scan_impl(const std::string& path, bool try_hwaccel, const Callback& callback) {
    auto sp = open_session(path, try_hwaccel);
    FFmpegSession& s = *sp;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* prev_frame = av_frame_alloc();
    AVFrame* sw_frame = av_frame_alloc();
    if (!pkt || !frame || !prev_frame || !sw_frame) {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        av_frame_free(&prev_frame);
        av_frame_free(&sw_frame);
        throw std::runtime_error("Failed to allocate FFmpeg packet/frame buffers");
    }

    auto cleanup = [&]() {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        av_frame_free(&prev_frame);
        av_frame_free(&sw_frame);
    };

    bool has_prev = false;
    double prev_pts = 0.0;
    double last_delta = (s.fps > 0.0) ? (1.0 / s.fps) : (1.0 / 30.0);

    try {
        auto emit_prev = [&](double end_sec) {
            with_cpu_frame(prev_frame, sw_frame, s, [&](const YuvFrameView& view) {
                DecodedFrameInfo info;
                info.pts_sec = prev_pts;
                info.end_sec = std::max(prev_pts, end_sec);
                info.yuv = view;
                callback(info);
            });
        };

        auto drain = [&]() {
            while (avcodec_receive_frame(s.codec_ctx, frame) == 0) {
                const double pts = frame_pts_sec(frame, s);
                if (pts < 0.0) {
                    av_frame_unref(frame);
                    continue;
                }
                if (has_prev) {
                    if (pts > prev_pts) {
                        last_delta = pts - prev_pts;
                        emit_prev(pts);
                    } else {
                        const double fd = frame_dur_sec(prev_frame, s);
                        emit_prev(prev_pts + (fd > 0.0 ? fd : last_delta));
                    }
                }
                av_frame_unref(prev_frame);
                av_frame_move_ref(prev_frame, frame);
                prev_pts = pts;
                has_prev = true;
            }
        };

        while (av_read_frame(s.fmt_ctx, pkt) >= 0) {
            if (pkt->stream_index == s.video_stream_index) {
                if (avcodec_send_packet(s.codec_ctx, pkt) == 0) {
                    drain();
                }
            }
            av_packet_unref(pkt);
        }
        avcodec_send_packet(s.codec_ctx, nullptr);
        drain();

        if (has_prev) {
            const double fd = frame_dur_sec(prev_frame, s);
            emit_prev(prev_pts + (fd > 0.0 ? fd : last_delta));
        }
    } catch (...) {
        cleanup();
        if (try_hwaccel && s.hw_device_ctx) {
            std::cerr << "[subpipecli] hardware decode failed (" << s.backend_name
                      << "), falling back to software decode\n";
            return scan_impl(path, false, callback);
        }
        throw;
    }

    cleanup();
    return s.backend_name;
}

}  // namespace

namespace detail {

VideoMetadata ffmpeg_probe_video(const std::string& path) {
    auto sp = open_session(path, false);
    FFmpegSession& s = *sp;
    AVStream* stream = s.fmt_ctx->streams[s.video_stream_index];
    VideoMetadata meta;
    meta.path = path;
    meta.width = stream->codecpar->width;
    meta.height = stream->codecpar->height;
    meta.source_fps = s.fps;
    meta.duration_sec = s.duration_sec;
    const char* cname = avcodec_get_name(stream->codecpar->codec_id);
    meta.codec_name = cname ? cname : "unknown";
    return meta;
}

std::string ffmpeg_scan_frames(
    const std::string& path,
    HwAccelMode hwaccel,
    const FrameCallback& callback
) {
    return scan_impl(path, hwaccel == HwAccelMode::Auto, callback);
}

std::string ffmpeg_extract_crops(
    const std::string& path,
    HwAccelMode hwaccel,
    const std::vector<double>& sorted_pts,
    const PixelROI& roi,
    const CropCallback& callback
) {
    if (sorted_pts.empty()) return "none";
    const bool try_hw = (hwaccel == HwAccelMode::Auto);
    auto sp = open_session(path, try_hw);
    FFmpegSession& s = *sp;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* sw_frame = av_frame_alloc();
    if (!pkt || !frame || !sw_frame) {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        av_frame_free(&sw_frame);
        throw std::runtime_error("Failed to allocate FFmpeg buffers for crop extraction");
    }
    auto cleanup = [&]() {
        av_packet_free(&pkt);
        av_frame_free(&frame);
        av_frame_free(&sw_frame);
    };

    size_t next_idx = 0;
    try {
        auto drain = [&]() {
            while (next_idx < sorted_pts.size() && avcodec_receive_frame(s.codec_ctx, frame) == 0) {
                const double pts = frame_pts_sec(frame, s);
                if (pts >= 0.0 && pts + 0.002 >= sorted_pts[next_idx]) {
                    with_cpu_frame(frame, sw_frame, s, [&](const YuvFrameView& view) {
                        cv::Mat crop = extract_roi_bgr(view, roi);
                        while (next_idx < sorted_pts.size() && sorted_pts[next_idx] <= pts + 0.002) {
                            callback(sorted_pts[next_idx], pts, crop);
                            ++next_idx;
                        }
                    });
                }
                av_frame_unref(frame);
            }
        };

        while (next_idx < sorted_pts.size() && av_read_frame(s.fmt_ctx, pkt) >= 0) {
            if (pkt->stream_index == s.video_stream_index) {
                if (avcodec_send_packet(s.codec_ctx, pkt) == 0) drain();
            }
            av_packet_unref(pkt);
        }
        if (next_idx < sorted_pts.size()) {
            avcodec_send_packet(s.codec_ctx, nullptr);
            drain();
        }
    } catch (...) {
        cleanup();
        if (try_hw && s.hw_device_ctx) {
            return ffmpeg_extract_crops(path, HwAccelMode::None, sorted_pts, roi, callback);
        }
        throw;
    }

    cleanup();
    if (next_idx != sorted_pts.size()) {
        throw std::runtime_error("FFmpeg could not locate all requested PTS timestamps");
    }
    return s.backend_name;
}

}  // namespace detail

VideoMetadata VideoDecoder::probe(const std::string& path, DecoderBackend backend) {
#if defined(__APPLE__)
    if (backend != DecoderBackend::FFmpeg) {
        VideoMetadata meta;
        if (detail::mac_probe_video(path, meta)) return meta;
        if (backend == DecoderBackend::AVFoundation) {
            throw std::runtime_error("AVFoundation cannot probe video: " + path);
        }
    }
#else
    (void)backend;
#endif
    return detail::ffmpeg_probe_video(path);
}

std::string VideoDecoder::scan_frames(
    const std::string& path,
    HwAccelMode hwaccel,
    const FrameCallback& callback,
    DecoderBackend backend
) {
#if defined(__APPLE__)
    if (backend != DecoderBackend::FFmpeg && hwaccel == HwAccelMode::Auto) {
        std::string err;
        if (detail::mac_scan_frames(path, callback, err)) {
            return "avfoundation";
        }
        if (backend == DecoderBackend::AVFoundation) {
            throw std::runtime_error("AVFoundation scan failed: " + err);
        }
        std::cerr << "[subpipecli] AVFoundation unavailable (" << err
                  << "), falling back to FFmpeg\n";
    }
#else
    (void)backend;
#endif
    return detail::ffmpeg_scan_frames(path, hwaccel, callback);
}

std::string VideoDecoder::extract_crops_at_pts(
    const std::string& path,
    HwAccelMode hwaccel,
    const std::vector<double>& sorted_pts,
    const PixelROI& roi,
    const CropCallback& callback,
    DecoderBackend backend
) {
#if defined(__APPLE__)
    if (backend != DecoderBackend::FFmpeg && hwaccel == HwAccelMode::Auto) {
        std::string err;
        if (detail::mac_extract_crops(path, sorted_pts, roi, callback, err)) {
            return "avfoundation";
        }
        if (backend == DecoderBackend::AVFoundation) {
            throw std::runtime_error("AVFoundation crop extraction failed: " + err);
        }
    }
#else
    (void)backend;
#endif
    return detail::ffmpeg_extract_crops(path, hwaccel, sorted_pts, roi, callback);
}

}  // namespace spc
