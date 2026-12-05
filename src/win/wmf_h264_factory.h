// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_WMF_H264_FACTORY_H_
#define LIB_WEBRTC_WIN_WMF_H264_FACTORY_H_

#include <memory>

#include "api/video_codecs/video_decoder_factory.h"

namespace webrtc {

// Adds H.264 decoding through the Windows Media Foundation decoder on top of
// [builtin] (used when libwebrtc is built with rtc_use_h264=false).
std::unique_ptr<VideoDecoderFactory> CreateWmfH264DecoderFactory(
    std::unique_ptr<VideoDecoderFactory> builtin);

}  // namespace webrtc

#endif  // LIB_WEBRTC_WIN_WMF_H264_FACTORY_H_
