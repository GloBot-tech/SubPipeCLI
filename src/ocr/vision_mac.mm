// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/ocr_engine.hpp"

#if defined(__APPLE__)

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <Vision/Vision.h>

#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <stdexcept>

namespace spc {
namespace {

PixelROI vision_rect_to_pixel_roi(CGRect box, int width, int height) {
    constexpr double kEps = 1e-9;
    const int x1 = std::max(0, std::min(width - 1, static_cast<int>(std::floor(box.origin.x * width + kEps))));
    const int x2 = std::max(x1 + 1, std::min(width, static_cast<int>(std::ceil((box.origin.x + box.size.width) * width - kEps))));
    const int y1 = std::max(0, std::min(height - 1, static_cast<int>(std::floor((1.0 - (box.origin.y + box.size.height)) * height + kEps))));
    const int y2 = std::max(y1 + 1, std::min(height, static_cast<int>(std::ceil((1.0 - box.origin.y) * height - kEps))));
    return PixelROI{x1, y1, x2, y2};
}

CGImageRef make_cgimage(const cv::Mat& input) {
    cv::Mat rgba;
    if (input.channels() == 1) {
        cv::cvtColor(input, rgba, cv::COLOR_GRAY2RGBA);
    } else if (input.channels() == 3) {
        cv::cvtColor(input, rgba, cv::COLOR_BGR2RGBA);
    } else {
        rgba = input.clone();
    }
    if (!rgba.isContinuous()) rgba = rgba.clone();

    const size_t bytes = rgba.total() * rgba.elemSize();
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, rgba.data, static_cast<CFIndex>(bytes));
    if (!data) return nullptr;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CFRelease(data);
    if (!provider) return nullptr;

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo info = static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) | kCGBitmapByteOrderDefault;
    CGImageRef img = CGImageCreate(
        static_cast<size_t>(rgba.cols), static_cast<size_t>(rgba.rows),
        8, 32, static_cast<size_t>(rgba.step),
        cs, info, provider, nullptr, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(provider);
    return img;
}

class VisionOcrEngine final : public OcrEngine {
public:
    VisionOcrEngine(const std::vector<std::string>& languages, bool auto_detect_language)
        : languages_(languages), auto_detect_language_(auto_detect_language) {}

    std::string name() const override { return "apple_vision"; }

    std::vector<TextLine> locate(const cv::Mat& bgr_crop, int target_width, int target_height) override {
        if (bgr_crop.empty()) return {};
        @autoreleasepool {
            CGImageRef cg = make_cgimage(bgr_crop);
            if (!cg) return {};

            VNRecognizeTextRequest* req = [[VNRecognizeTextRequest alloc] init];
            req.recognitionLevel = VNRequestTextRecognitionLevelAccurate;
            req.usesLanguageCorrection = YES;
            NSMutableArray<NSString*>* langs = [NSMutableArray array];
            for (const auto& l : languages_) {
                [langs addObject:[NSString stringWithUTF8String:l.c_str()]];
            }
            if (langs.count > 0) {
                req.recognitionLanguages = langs;
            }
            req.automaticallyDetectsLanguage = auto_detect_language_ ? YES : NO;

            VNImageRequestHandler* handler =
                [[VNImageRequestHandler alloc] initWithCGImage:cg options:@{}];
            NSError* err = nil;
            BOOL ok = [handler performRequests:@[req] error:&err];
            CGImageRelease(cg);
            if (!ok || err) return {};

            std::vector<TextLine> out;
            for (VNRecognizedTextObservation* obs in req.results) {
                VNRecognizedText* cand = [obs topCandidates:1].firstObject;
                if (!cand || cand.string.length == 0) continue;

                TextLine line;
                line.roi = vision_rect_to_pixel_roi(obs.boundingBox, target_width, target_height);
                line.text = cand.string.UTF8String ? std::string(cand.string.UTF8String) : "";
                line.confidence = cand.confidence;

                // Extract per-grapheme bounding boxes for stroke survival tracking.
                NSString* s = cand.string;
                NSUInteger idx = 0;
                while (idx < s.length) {
                    NSRange range = [s rangeOfComposedCharacterSequenceAtIndex:idx];
                    if (range.length == 0) break;
                    NSError* box_err = nil;
                    VNRectangleObservation* char_obs = [cand boundingBoxForRange:range error:&box_err];
                    if (char_obs && !box_err) {
                        NSString* sub = [s substringWithRange:range];
                        CharacterBox cb;
                        cb.text = sub.UTF8String ? std::string(sub.UTF8String) : "";
                        cb.bounds = vision_rect_to_pixel_roi(char_obs.boundingBox, target_width, target_height);
                        if (cb.bounds.valid()) {
                            line.char_boxes.push_back(std::move(cb));
                        }
                    }
                    idx = range.location + range.length;
                }
                out.push_back(std::move(line));
            }
            std::sort(out.begin(), out.end(), [](const TextLine& a, const TextLine& b) {
                if (a.roi.y1 != b.roi.y1) return a.roi.y1 < b.roi.y1;
                return a.roi.x1 < b.roi.x1;
            });
            return out;
        }
    }

    std::string recognize_line(const cv::Mat& image) override {
        if (image.empty()) return "";
        auto lines = locate(image, image.cols, image.rows);
        std::string joined;
        for (const auto& l : lines) joined += l.text;
        return joined;
    }

private:
    std::vector<std::string> languages_;
    bool auto_detect_language_ = true;
};

}  // namespace

std::unique_ptr<OcrEngine> create_vision_ocr_engine(
    const std::vector<std::string>& vision_tags,
    bool auto_detect_language
) {
    return std::make_unique<VisionOcrEngine>(vision_tags, auto_detect_language);
}

}  // namespace spc

#endif  // defined(__APPLE__)
