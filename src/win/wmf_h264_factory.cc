// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/win/wmf_h264_factory.h"

#include <optional>
#include <string>
#include <vector>

#include "api/environment/environment.h"
#include "api/video/resolution.h"
#include "api/video_codecs/sdp_video_format.h"
#include "media/base/media_constants.h"
#include "rtc_base/logging.h"
#include "src/win/wmf_h264_decoder.h"

namespace webrtc {

namespace {

SdpVideoFormat H264Format(const char* profile_level_id, const char* mode) {
  return SdpVideoFormat(kH264CodecName,
                        {{"level-asymmetry-allowed", "1"},
                         {"packetization-mode", mode},
                         {"profile-level-id", profile_level_id}});
}

std::vector<SdpVideoFormat> SupportedH264Formats() {
  // Constrained Baseline, Baseline, Main and High (level 3.1; the sender may
  // use a higher level thanks to level-asymmetry-allowed).
  return {H264Format("42e01f", "1"), H264Format("42e01f", "0"),
          H264Format("42001f", "1"), H264Format("4d001f", "1"),
          H264Format("640c1f", "1")};
}

class WmfH264VideoDecoderFactory : public VideoDecoderFactory {
 public:
  explicit WmfH264VideoDecoderFactory(
      std::unique_ptr<VideoDecoderFactory> builtin)
      : builtin_(std::move(builtin)),
        supported_(WmfH264Decoder::IsSupported()) {
    if (supported_) {
      RTC_LOG(LS_INFO) << "WMF H.264 decoder is available.";
    } else {
      RTC_LOG(LS_WARNING) << "WMF H.264 decoder is NOT available.";
    }
  }

  std::unique_ptr<VideoDecoder> Create(const Environment& env,
                                       const SdpVideoFormat& format) override {
    if (supported_ && absl::EqualsIgnoreCase(format.name, kH264CodecName)) {
      return std::make_unique<WmfH264Decoder>();
    }
    return builtin_->Create(env, format);
  }

  std::vector<SdpVideoFormat> GetSupportedFormats() const override {
    std::vector<SdpVideoFormat> formats = builtin_->GetSupportedFormats();
    if (supported_) {
      for (const SdpVideoFormat& f : SupportedH264Formats()) {
        formats.push_back(f);
      }
    }
    return formats;
  }

  CodecSupport QueryCodecSupport(
      const SdpVideoFormat& format,
      bool reference_scaling,
      std::optional<Resolution> resolution) const override {
    if (absl::EqualsIgnoreCase(format.name, kH264CodecName)) {
      return {.is_supported = supported_ && !reference_scaling,
              .is_power_efficient = false};
    }
    return builtin_->QueryCodecSupport(format, reference_scaling, resolution);
  }

 private:
  std::unique_ptr<VideoDecoderFactory> builtin_;
  bool supported_;
};

}  // namespace

std::unique_ptr<VideoDecoderFactory> CreateWmfH264DecoderFactory(
    std::unique_ptr<VideoDecoderFactory> builtin) {
  return std::make_unique<WmfH264VideoDecoderFactory>(std::move(builtin));
}

}  // namespace webrtc
