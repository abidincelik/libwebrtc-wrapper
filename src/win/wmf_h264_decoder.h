// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef LIB_WEBRTC_WIN_WMF_H264_DECODER_H_
#define LIB_WEBRTC_WIN_WMF_H264_DECODER_H_

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <cstdint>
#include <deque>
#include <memory>

#include "api/video/encoded_image.h"
#include "api/video_codecs/video_decoder.h"

namespace webrtc {

// H.264 decoder backed by the Microsoft H.264 Video Decoder MFT that ships with
// Windows (CLSID_CMSH264DecoderMFT). No H.264 implementation is compiled into
// libwebrtc: decoding is done by the operating system's licensed decoder.
class WmfH264Decoder : public VideoDecoder {
 public:
  WmfH264Decoder();
  ~WmfH264Decoder() override;

  // True when the system decoder can be created (missing on Windows "N"
  // editions without the Media Feature Pack).
  static bool IsSupported();

  bool Configure(const Settings& settings) override;
  int32_t Decode(const EncodedImage& input_image, bool missing_frames,
                 int64_t render_time_ms) override;
  int32_t RegisterDecodeCompleteCallback(
      DecodedImageCallback* callback) override;
  int32_t Release() override;
  DecoderInfo GetDecoderInfo() const override;
  const char* ImplementationName() const override;

 private:
  struct Pending {
    int64_t seq;
    uint32_t rtp_timestamp;
    int64_t ntp_time_ms;
  };

  HRESULT SetInputType();
  HRESULT SetOutputType();
  HRESULT DrainOutput();
  HRESULT Deliver(IMFSample* sample);

  DecodedImageCallback* callback_ = nullptr;
  bool mf_started_ = false;
  Microsoft::WRL::ComPtr<IMFTransform> decoder_;

  // Output layout (NV12): coded size, visible area, row pitch.
  UINT32 frame_width_ = 0;
  UINT32 frame_height_ = 0;
  UINT32 crop_x_ = 0;
  UINT32 crop_y_ = 0;
  UINT32 crop_width_ = 0;
  UINT32 crop_height_ = 0;
  LONG stride_ = 0;

  // Sample times are a private sequence number; outputs are matched back to
  // the RTP/NTP timestamps of the input that produced them.
  int64_t seq_ = 0;
  std::deque<Pending> pending_;
};

}  // namespace webrtc

#endif  // LIB_WEBRTC_WIN_WMF_H264_DECODER_H_
