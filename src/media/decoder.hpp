// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/pixel_kernel.hpp"
#include "core/types.hpp"
#include <functional>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

namespace spc {

enum class HwAccelMode {
    Auto,
    None
};

enum class DecoderBackend {
    Auto,
    AVFoundation,
    FFmpeg
};

struct DecodedFrameInfo {
    double pts_sec = 0.0;
    double end_sec = 0.0;
    YuvFrameView yuv;
};

using FrameCallback = std::function<void(const DecodedFrameInfo& frame)>;
using CropCallback = std::function<void(double requested_pts, double actual_pts, const cv::Mat& bgr_crop)>;

class VideoDecoder {
public:
    static VideoMetadata probe(const std::string& path, DecoderBackend backend = DecoderBackend::Auto);

    // Streams every frame in presentation order using previous-PTS -> next-PTS duration semantics.
    // Returns the name of the backend actually used (e.g. "avfoundation", "ffmpeg:videotoolbox", "ffmpeg:sw").
    static std::string scan_frames(
        const std::string& path,
        HwAccelMode hwaccel,
        const FrameCallback& callback,
        DecoderBackend backend = DecoderBackend::Auto
    );

    // Extracts BGR crops for the requested sorted PTS timestamps (within a small tolerance).
    static std::string extract_crops_at_pts(
        const std::string& path,
        HwAccelMode hwaccel,
        const std::vector<double>& sorted_pts,
        const PixelROI& roi,
        const CropCallback& callback,
        DecoderBackend backend = DecoderBackend::Auto
    );
};

// Internal platform-specific entry points.
namespace detail {
#if defined(__APPLE__)
bool mac_probe_video(const std::string& path, VideoMetadata& out_meta);
bool mac_scan_frames(const std::string& path, const FrameCallback& callback, std::string& out_error);
bool mac_extract_crops(
    const std::string& path,
    const std::vector<double>& sorted_pts,
    const PixelROI& roi,
    const CropCallback& callback,
    std::string& out_error
);
#endif

VideoMetadata ffmpeg_probe_video(const std::string& path);
std::string ffmpeg_scan_frames(
    const std::string& path,
    HwAccelMode hwaccel,
    const FrameCallback& callback
);
std::string ffmpeg_extract_crops(
    const std::string& path,
    HwAccelMode hwaccel,
    const std::vector<double>& sorted_pts,
    const PixelROI& roi,
    const CropCallback& callback
);
}  // namespace detail

}  // namespace spc
