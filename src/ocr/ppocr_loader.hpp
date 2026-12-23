// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/types.hpp"
#include "ocr/ocr_engine.hpp"
#include <memory>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

namespace spc {

// Width bucketing keeps GPU execution provider graphs stable across variable-length text lines.
int bucket_rec_width(int scaled_width);

// Greedy CTC decoder that also reconstructs per-character bounding boxes along the line width.
// Works identically for PP-OCRv6_small_rec and PP-OCRv6_medium_rec ([1, T, Vocab] output).
TextLine ctc_decode_with_boxes(
    const float* probs_or_logits,
    int time_steps,
    int vocab_size,
    const std::vector<std::string>& dict,
    const PixelROI& line_roi,
    int crop_width_used,
    int padded_width,
    bool apply_softmax = false
);

// DBNet probability map post-processor returning horizontal text-line boxes in original coordinates.
std::vector<PixelROI> dbnet_extract_line_boxes(
    const cv::Mat& prob_map,
    int orig_width,
    int orig_height,
    float threshold = 0.3f,
    float box_threshold = 0.5f,
    float unclip_ratio = 1.5f
);

// Dynamically loads ONNX Runtime and PP-OCRv6 models from ocr_dir (dlopen / LoadLibrary).
std::unique_ptr<OcrEngine> create_ppocr_engine(
    const std::string& ocr_dir,
    ComputeDevice device
);

}  // namespace spc
