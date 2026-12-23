// SPDX-License-Identifier: AGPL-3.0-or-later
#include "media/decoder.hpp"

#if defined(__APPLE__)

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace spc::detail {
namespace {

ColorMatrix resolve_matrix(CVPixelBufferRef buf, ColorMatrix fallback) {
    CFTypeRef ref = CVBufferCopyAttachment(buf, kCVImageBufferYCbCrMatrixKey, nullptr);
    if (!ref) return fallback;
    ColorMatrix out = fallback;
    if (CFGetTypeID(ref) == CFStringGetTypeID()) {
        CFStringRef str = static_cast<CFStringRef>(ref);
        if (CFEqual(str, kCVImageBufferYCbCrMatrix_ITU_R_601_4)) {
            out = ColorMatrix::BT601;
        } else if (CFEqual(str, kCVImageBufferYCbCrMatrix_ITU_R_709_2)) {
            out = ColorMatrix::BT709;
        }
    }
    CFRelease(ref);
    return out;
}

ColorMatrix track_default_matrix(AVAssetTrack* track, int height) {
    NSArray* descs = track.formatDescriptions;
    if (descs.count > 0) {
        CMFormatDescriptionRef fmt = (__bridge CMFormatDescriptionRef)descs[0];
        CFDictionaryRef exts = CMFormatDescriptionGetExtensions(fmt);
        if (exts) {
            CFStringRef mat = static_cast<CFStringRef>(
                CFDictionaryGetValue(exts, kCMFormatDescriptionExtension_YCbCrMatrix));
            if (mat) {
                if (CFEqual(mat, kCMFormatDescriptionYCbCrMatrix_ITU_R_601_4)) {
                    return ColorMatrix::BT601;
                }
                if (CFEqual(mat, kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2)) {
                    return ColorMatrix::BT709;
                }
            }
        }
    }
    return (height >= 720) ? ColorMatrix::BT709 : ColorMatrix::BT601;
}

std::string fourcc_string(FourCharCode code) {
    char s[5] = {
        static_cast<char>((code >> 24) & 0xFF),
        static_cast<char>((code >> 16) & 0xFF),
        static_cast<char>((code >> 8) & 0xFF),
        static_cast<char>(code & 0xFF),
        '\0'
    };
    return std::string(s);
}

AVAssetReader* make_nv12_reader(AVURLAsset* asset, AVAssetTrack* track,
                                AVAssetReaderTrackOutput** out_output,
                                std::string& out_error) {
    NSError* err = nil;
    AVAssetReader* reader = [[AVAssetReader alloc] initWithAsset:asset error:&err];
    if (!reader) {
        out_error = err ? err.localizedDescription.UTF8String : "AVAssetReader init failed";
        return nil;
    }
    NSDictionary* settings = @{
        (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
    };
    AVAssetReaderTrackOutput* output =
        [[AVAssetReaderTrackOutput alloc] initWithTrack:track outputSettings:settings];
    output.alwaysCopiesSampleData = NO;
    if (![reader canAddOutput:output]) {
        out_error = "AVAssetReader cannot add NV12 track output";
        return nil;
    }
    [reader addOutput:output];
    if (![reader startReading]) {
        out_error = reader.error ? reader.error.localizedDescription.UTF8String
                                 : "AVAssetReader startReading failed";
        return nil;
    }
    *out_output = output;
    return reader;
}

struct PendingSample {
    CMSampleBufferRef sample = nullptr;
    double pts_sec = 0.0;

    PendingSample() = default;
    PendingSample(CMSampleBufferRef s, double p) : sample(s), pts_sec(p) {
        if (sample) CFRetain(sample);
    }
    PendingSample(const PendingSample&) = delete;
    PendingSample& operator=(const PendingSample&) = delete;
    PendingSample(PendingSample&& o) noexcept : sample(o.sample), pts_sec(o.pts_sec) {
        o.sample = nullptr;
    }
    PendingSample& operator=(PendingSample&& o) noexcept {
        if (this != &o) {
            if (sample) CFRelease(sample);
            sample = o.sample;
            pts_sec = o.pts_sec;
            o.sample = nullptr;
        }
        return *this;
    }
    ~PendingSample() {
        if (sample) CFRelease(sample);
    }
};

AVAssetTrack* load_first_video_track(AVURLAsset* asset) {
    __block AVAssetTrack* found = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    [asset loadTracksWithMediaType:AVMediaTypeVideo
                 completionHandler:^(NSArray<AVAssetTrack*>* tracks, NSError*) {
                     if (tracks.count > 0) found = tracks[0];
                     dispatch_semaphore_signal(sem);
                 }];
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    return found;
}

}  // namespace

bool mac_probe_video(const std::string& path, VideoMetadata& out_meta) {
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack* track = load_first_video_track(asset);
        if (!track) return false;
        CGSize sz = track.naturalSize;
        float fps = track.nominalFrameRate;
        if (sz.width < 2 || sz.height < 2 || fps <= 0.0f) return false;

        out_meta.path = path;
        out_meta.width = static_cast<int>(std::lround(sz.width));
        out_meta.height = static_cast<int>(std::lround(sz.height));
        out_meta.source_fps = static_cast<double>(fps);
        out_meta.duration_sec = CMTimeGetSeconds(asset.duration);
        if (track.formatDescriptions.count > 0) {
            CMFormatDescriptionRef fmt = (__bridge CMFormatDescriptionRef)track.formatDescriptions[0];
            out_meta.codec_name = fourcc_string(CMFormatDescriptionGetMediaSubType(fmt));
        }
        return true;
    }
}

bool mac_scan_frames(const std::string& path, const FrameCallback& callback, std::string& out_error) {
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack* track = load_first_video_track(asset);
        if (!track) {
            out_error = "No video track found";
            return false;
        }
        const double fps = static_cast<double>(track.nominalFrameRate);
        if (fps <= 0.0) {
            out_error = "Video track has no usable nominal frame rate";
            return false;
        }
        const int track_h = static_cast<int>(std::lround(track.naturalSize.height));
        const ColorMatrix fallback_matrix = track_default_matrix(track, track_h);
        const CMTimeRange tr = track.timeRange;
        const double track_end = CMTimeGetSeconds(CMTimeRangeGetEnd(tr));

        AVAssetReaderTrackOutput* output = nil;
        AVAssetReader* reader = make_nv12_reader(asset, track, &output, out_error);
        if (!reader) return false;

        auto emit_frame = [&](const PendingSample& frame, double end_sec) -> bool {
            CVPixelBufferRef buf = CMSampleBufferGetImageBuffer(frame.sample);
            if (!buf) return true;
            if (CVPixelBufferGetPlaneCount(buf) != 2) {
                out_error = "Expected two-plane NV12 pixel buffer";
                return false;
            }
            CVPixelBufferLockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
            const uint8_t* y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 0));
            const uint8_t* uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 1));
            if (!y || !uv) {
                CVPixelBufferUnlockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
                out_error = "NV12 pixel buffer returned null plane pointer";
                return false;
            }
            DecodedFrameInfo info;
            info.pts_sec = frame.pts_sec;
            info.end_sec = std::max(frame.pts_sec, end_sec);
            info.yuv.y = y;
            info.yuv.y_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(buf, 0));
            info.yuv.uv_or_u = uv;
            info.yuv.uv_or_u_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(buf, 1));
            info.yuv.width = static_cast<int>(CVPixelBufferGetWidth(buf));
            info.yuv.height = static_cast<int>(CVPixelBufferGetHeight(buf));
            info.yuv.format = PixelFormat::NV12;
            info.yuv.matrix = resolve_matrix(buf, fallback_matrix);
            callback(info);
            CVPixelBufferUnlockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
            return true;
        };

        bool has_pending = false;
        PendingSample pending;
        double last_delta = 1.0 / fps;
        bool ok = true;

        while (CMSampleBufferRef sample = [output copyNextSampleBuffer]) {
            const double pts = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample));
            if (!std::isfinite(pts)) {
                CFRelease(sample);
                continue;
            }
            if (has_pending) {
                if (pts > pending.pts_sec) {
                    last_delta = pts - pending.pts_sec;
                    ok = emit_frame(pending, pts);
                } else {
                    const double dur = CMTimeGetSeconds(CMSampleBufferGetDuration(pending.sample));
                    const double fd = (std::isfinite(dur) && dur > 0.0) ? dur : last_delta;
                    ok = emit_frame(pending, pending.pts_sec + fd);
                }
                if (!ok) {
                    CFRelease(sample);
                    [reader cancelReading];
                    return false;
                }
            }
            pending = PendingSample(sample, pts);
            has_pending = true;
            CFRelease(sample);
        }

        if (reader.status == AVAssetReaderStatusFailed) {
            out_error = reader.error ? reader.error.localizedDescription.UTF8String
                                     : "AVAssetReader failed";
            return false;
        }

        if (has_pending) {
            const double sdur = CMTimeGetSeconds(CMSampleBufferGetDuration(pending.sample));
            double end_sec = pending.pts_sec + last_delta;
            if (std::isfinite(sdur) && sdur > 0.0) {
                end_sec = pending.pts_sec + sdur;
            } else if (std::isfinite(track_end) && track_end > pending.pts_sec &&
                       (track_end - pending.pts_sec) <= std::max(last_delta, 1.0 / fps) * 4.0) {
                end_sec = track_end;
            }
            ok = emit_frame(pending, end_sec);
        }
        return ok;
    }
}

bool mac_extract_crops(
    const std::string& path,
    const std::vector<double>& sorted_pts,
    const PixelROI& roi,
    const CropCallback& callback,
    std::string& out_error
) {
    if (sorted_pts.empty()) return true;
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack* track = load_first_video_track(asset);
        if (!track) {
            out_error = "No video track found";
            return false;
        }
        const int track_h = static_cast<int>(std::lround(track.naturalSize.height));
        const ColorMatrix fallback_matrix = track_default_matrix(track, track_h);

        AVAssetReaderTrackOutput* output = nil;
        AVAssetReader* reader = make_nv12_reader(asset, track, &output, out_error);
        if (!reader) return false;

        size_t next_idx = 0;
        while (next_idx < sorted_pts.size()) {
            CMSampleBufferRef sample = [output copyNextSampleBuffer];
            if (!sample) break;
            const double pts = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample));
            if (!std::isfinite(pts)) {
                CFRelease(sample);
                continue;
            }

            if (pts + 0.002 < sorted_pts[next_idx]) {
                CFRelease(sample);
                continue;
            }

            CVPixelBufferRef buf = CMSampleBufferGetImageBuffer(sample);
            if (!buf || CVPixelBufferGetPlaneCount(buf) != 2) {
                CFRelease(sample);
                continue;
            }

            CVPixelBufferLockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
            const uint8_t* y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 0));
            const uint8_t* uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 1));
            if (y && uv) {
                YuvFrameView view;
                view.y = y;
                view.y_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(buf, 0));
                view.uv_or_u = uv;
                view.uv_or_u_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(buf, 1));
                view.width = static_cast<int>(CVPixelBufferGetWidth(buf));
                view.height = static_cast<int>(CVPixelBufferGetHeight(buf));
                view.format = PixelFormat::NV12;
                view.matrix = resolve_matrix(buf, fallback_matrix);

                cv::Mat crop = extract_roi_bgr(view, roi);
                while (next_idx < sorted_pts.size() &&
                       sorted_pts[next_idx] <= pts + 0.002) {
                    callback(sorted_pts[next_idx], pts, crop);
                    ++next_idx;
                }
            }
            CVPixelBufferUnlockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
            CFRelease(sample);
        }

        [reader cancelReading];
        if (next_idx != sorted_pts.size()) {
            out_error = "Could not locate all requested PTS timestamps";
            return false;
        }
        return true;
    }
}

}  // namespace spc::detail

#endif  // defined(__APPLE__)
