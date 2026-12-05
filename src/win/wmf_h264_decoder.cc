// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/win/wmf_h264_decoder.h"

#include <objbase.h>

#include <cstring>

#include "api/video/i420_buffer.h"
#include "api/video/video_frame.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "rtc_base/logging.h"
#include "third_party/libyuv/include/libyuv/convert.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")

namespace webrtc {

namespace {

// CLSID_CMSH264DecoderMFT (wmcodecdsp.h), spelled out to avoid linking
// wmcodecdspuuid.lib.
constexpr GUID kMsH264DecoderClsid = {
    0x62CE7E72,
    0x4C71,
    0x4D20,
    {0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D}};

// Sample time unit for the private sequence number (100 ns ticks).
constexpr LONGLONG kSeqTicks = 10000;
constexpr size_t kMaxPending = 64;

HRESULT CreateMsH264Decoder(IMFTransform** out) {
  return CoCreateInstance(kMsH264DecoderClsid, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(out));
}

void EnsureCom() {
  // The decoder thread may not have COM yet. A thread that already uses an
  // apartment returns RPC_E_CHANGED_MODE, which is fine for an in-proc MFT.
  // Not balanced with CoUninitialize: Release may run on another thread.
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
}

}  // namespace

WmfH264Decoder::WmfH264Decoder() = default;

WmfH264Decoder::~WmfH264Decoder() {
  Release();
}

bool WmfH264Decoder::IsSupported() {
  EnsureCom();
  if (FAILED(MFStartup(MF_VERSION))) return false;
  Microsoft::WRL::ComPtr<IMFTransform> t;
  bool ok = SUCCEEDED(CreateMsH264Decoder(&t));
  t.Reset();
  MFShutdown();
  return ok;
}

bool WmfH264Decoder::Configure(const Settings& settings) {
  Release();
  EnsureCom();
  if (FAILED(MFStartup(MF_VERSION))) {
    RTC_LOG(LS_ERROR) << "WMF H.264: MFStartup failed";
    return false;
  }
  mf_started_ = true;

  HRESULT hr = CreateMsH264Decoder(&decoder_);
  if (FAILED(hr)) {
    RTC_LOG(LS_ERROR) << "WMF H.264: decoder not available, hr=" << hr;
    Release();
    return false;
  }

  Microsoft::WRL::ComPtr<IMFAttributes> attrs;
  if (SUCCEEDED(decoder_->GetAttributes(&attrs))) {
    // Same GUID as CODECAPI_AVLowLatencyMode: one frame in, one frame out.
    attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
  }

  if (FAILED(SetInputType()) || FAILED(SetOutputType())) {
    Release();
    return false;
  }
  decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  RTC_LOG(LS_INFO) << "WMF H.264 decoder initialized";
  return true;
}

HRESULT WmfH264Decoder::SetInputType() {
  Microsoft::WRL::ComPtr<IMFMediaType> type;
  HRESULT hr = MFCreateMediaType(&type);
  if (FAILED(hr)) return hr;
  type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
  type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  hr = decoder_->SetInputType(0, type.Get(), 0);
  if (FAILED(hr)) RTC_LOG(LS_ERROR) << "WMF H.264: SetInputType hr=" << hr;
  return hr;
}

HRESULT WmfH264Decoder::SetOutputType() {
  for (DWORD i = 0;; ++i) {
    Microsoft::WRL::ComPtr<IMFMediaType> type;
    HRESULT hr = decoder_->GetOutputAvailableType(0, i, &type);
    if (FAILED(hr)) {
      RTC_LOG(LS_ERROR) << "WMF H.264: no NV12 output type";
      return hr;
    }
    GUID subtype = {};
    if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
        subtype != MFVideoFormat_NV12) {
      continue;
    }
    hr = decoder_->SetOutputType(0, type.Get(), 0);
    if (FAILED(hr)) return hr;

    // The coded size is aligned (e.g. 1920x1088); the aperture is visible.
    MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &frame_width_,
                       &frame_height_);
    crop_x_ = crop_y_ = 0;
    crop_width_ = frame_width_;
    crop_height_ = frame_height_;
    MFVideoArea area = {};
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                reinterpret_cast<UINT8*>(&area), sizeof(area),
                                nullptr)) &&
        area.Area.cx > 0 && area.Area.cy > 0) {
      crop_x_ = static_cast<UINT32>(area.OffsetX.value);
      crop_y_ = static_cast<UINT32>(area.OffsetY.value);
      crop_width_ = static_cast<UINT32>(area.Area.cx);
      crop_height_ = static_cast<UINT32>(area.Area.cy);
    }
    UINT32 stride = 0;
    stride_ = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))
                  ? static_cast<LONG>(static_cast<INT32>(stride))
                  : static_cast<LONG>(frame_width_);
    return S_OK;
  }
}

int32_t WmfH264Decoder::Decode(const EncodedImage& input_image,
                               bool /*missing_frames*/,
                               int64_t /*render_time_ms*/) {
  if (!decoder_ || !callback_) return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  if (input_image.data() == nullptr || input_image.size() == 0) {
    return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
  }

  const int64_t seq = ++seq_;
  pending_.push_back({seq, input_image.RtpTimestamp(), input_image.ntp_time_ms_});
  while (pending_.size() > kMaxPending) pending_.pop_front();

  Microsoft::WRL::ComPtr<IMFSample> sample;
  Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
  const DWORD size = static_cast<DWORD>(input_image.size());
  if (FAILED(MFCreateSample(&sample)) ||
      FAILED(MFCreateMemoryBuffer(size, &buffer))) {
    return WEBRTC_VIDEO_CODEC_MEMORY;
  }
  BYTE* dst = nullptr;
  if (FAILED(buffer->Lock(&dst, nullptr, nullptr))) {
    return WEBRTC_VIDEO_CODEC_MEMORY;
  }
  memcpy(dst, input_image.data(), size);
  buffer->Unlock();
  buffer->SetCurrentLength(size);
  sample->AddBuffer(buffer.Get());
  sample->SetSampleTime(seq * kSeqTicks);

  HRESULT hr = decoder_->ProcessInput(0, sample.Get(), 0);
  if (hr == MF_E_NOTACCEPTING) {
    if (FAILED(DrainOutput())) return WEBRTC_VIDEO_CODEC_ERROR;
    hr = decoder_->ProcessInput(0, sample.Get(), 0);
  }
  if (FAILED(hr)) {
    // A decode error makes the receiver ask the sender for a key frame.
    RTC_LOG(LS_WARNING) << "WMF H.264: ProcessInput hr=" << hr;
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  return FAILED(DrainOutput()) ? WEBRTC_VIDEO_CODEC_ERROR
                               : WEBRTC_VIDEO_CODEC_OK;
}

HRESULT WmfH264Decoder::DrainOutput() {
  for (;;) {
    MFT_OUTPUT_STREAM_INFO info = {};
    HRESULT hr = decoder_->GetOutputStreamInfo(0, &info);
    if (FAILED(hr)) return hr;
    const bool provides =
        (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;

    Microsoft::WRL::ComPtr<IMFSample> own;
    if (!provides) {
      DWORD size = info.cbSize;
      if (size == 0) {
        size = static_cast<DWORD>(stride_ > 0 ? stride_ : frame_width_) *
               frame_height_ * 3 / 2;
      }
      Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
      if (FAILED(MFCreateSample(&own)) ||
          FAILED(MFCreateMemoryBuffer(size, &buffer))) {
        return E_OUTOFMEMORY;
      }
      own->AddBuffer(buffer.Get());
    }

    MFT_OUTPUT_DATA_BUFFER out = {};
    out.dwStreamID = 0;
    out.pSample = own.Get();
    DWORD status = 0;
    hr = decoder_->ProcessOutput(0, 1, &out, &status);
    if (out.pEvents) out.pEvents->Release();

    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
      // New resolution (or first SPS): pick the output type again.
      hr = SetOutputType();
      if (FAILED(hr)) return hr;
      continue;
    }
    if (FAILED(hr)) return hr;

    IMFSample* result = provides ? out.pSample : own.Get();
    if (result) Deliver(result);
    if (provides && out.pSample) out.pSample->Release();
  }
}

HRESULT WmfH264Decoder::Deliver(IMFSample* sample) {
  LONGLONG time = 0;
  sample->GetSampleTime(&time);
  const int64_t seq = time / kSeqTicks;
  uint32_t rtp = 0;
  int64_t ntp = 0;
  while (!pending_.empty() && pending_.front().seq < seq) pending_.pop_front();
  if (!pending_.empty() && pending_.front().seq == seq) {
    rtp = pending_.front().rtp_timestamp;
    ntp = pending_.front().ntp_time_ms;
    pending_.pop_front();
  } else {
    return S_FALSE;  // no matching input (should not happen)
  }

  Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
  HRESULT hr = sample->GetBufferByIndex(0, &buffer);
  if (FAILED(hr)) hr = sample->ConvertToContiguousBuffer(&buffer);
  if (FAILED(hr)) return hr;

  BYTE* base = nullptr;
  LONG pitch = 0;
  Microsoft::WRL::ComPtr<IMF2DBuffer> buffer2d;
  bool locked_2d = false;
  if (SUCCEEDED(buffer.As(&buffer2d)) &&
      SUCCEEDED(buffer2d->Lock2D(&base, &pitch))) {
    locked_2d = true;
  } else {
    DWORD len = 0;
    hr = buffer->Lock(&base, nullptr, &len);
    if (FAILED(hr)) return hr;
    pitch = stride_ > 0 ? stride_ : static_cast<LONG>(frame_width_);
  }

  hr = S_OK;
  if (pitch <= 0 || crop_width_ == 0 || crop_height_ == 0 ||
      crop_x_ + crop_width_ > frame_width_ ||
      crop_y_ + crop_height_ > frame_height_) {
    hr = E_UNEXPECTED;
  } else {
    // NV12: Y plane of frame_height_ rows, then interleaved UV.
    const uint8_t* y = base + crop_y_ * pitch + crop_x_;
    const uint8_t* uv =
        base + frame_height_ * pitch + (crop_y_ / 2) * pitch + (crop_x_ & ~1u);
    scoped_refptr<I420Buffer> i420 =
        I420Buffer::Create(static_cast<int>(crop_width_),
                           static_cast<int>(crop_height_));
    libyuv::NV12ToI420(y, pitch, uv, pitch, i420->MutableDataY(),
                       i420->StrideY(), i420->MutableDataU(), i420->StrideU(),
                       i420->MutableDataV(), i420->StrideV(),
                       static_cast<int>(crop_width_),
                       static_cast<int>(crop_height_));
    VideoFrame frame = VideoFrame::Builder()
                           .set_video_frame_buffer(i420)
                           .set_rtp_timestamp(rtp)
                           .set_ntp_time_ms(ntp)
                           .build();
    callback_->Decoded(frame);
  }

  if (locked_2d) {
    buffer2d->Unlock2D();
  } else {
    buffer->Unlock();
  }
  return hr;
}

int32_t WmfH264Decoder::RegisterDecodeCompleteCallback(
    DecodedImageCallback* callback) {
  callback_ = callback;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t WmfH264Decoder::Release() {
  if (decoder_) {
    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    decoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    decoder_.Reset();
  }
  if (mf_started_) {
    MFShutdown();
    mf_started_ = false;
  }
  pending_.clear();
  frame_width_ = frame_height_ = 0;
  return WEBRTC_VIDEO_CODEC_OK;
}

const char* WmfH264Decoder::ImplementationName() const {
  return "WMF_H264";
}

VideoDecoder::DecoderInfo WmfH264Decoder::GetDecoderInfo() const {
  DecoderInfo info;
  info.implementation_name = "WMF_H264";
  info.is_hardware_accelerated = false;
  return info;
}

}  // namespace webrtc
