#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

namespace ffmpeg::decoder {

AVHWDeviceType deko3dHardwareDeviceType();
int configureDeko3DDecoderContext(AVCodecContext* decoderContext, bool hw_decode_active);
bool useDeko3DZeroCopyHolder(bool hw_decode_active);
bool useDeko3DDirectHardwareFrames();

} // namespace ffmpeg::decoder
