#pragma once

#include "IFFmpegVideoDecoder.hpp"
#include "AVFrameHolder.hpp"
#include "FFmpegVideoDecoderPlatformHelpers.hpp"
#include <mutex>

extern "C" {
#include <libavutil/buffer.h>
}

class FFmpegVideoDecoder : public IFFmpegVideoDecoder {
  public:
    FFmpegVideoDecoder();
    ~FFmpegVideoDecoder();

    int setup(int video_format, int width, int height, int redraw_rate,
              void* context, int dr_flags) override;
    void cleanup() override;
    int submit_decode_unit(PDECODE_UNIT decode_unit) override;
    int capabilities() const override;
    VideoDecodeStats* video_decode_stats() override;

  private:
    int decode(AVBufferRef* buf, int inlen, int64_t pts);
    int drain_frames();
    int get_frame(bool native_frame, AVFrame** frame);
    int configure_decoder_context();
    int open_decoder();
    int finalize_decoder_setup();

    AVPacket* m_packet = nullptr;
    AVFrame* m_staging_frame = nullptr;
    AVBufferRef* hw_device_ctx = nullptr;
    const AVCodec* m_decoder = nullptr;
    AVCodecContext* m_decoder_context = nullptr;

    int m_stream_fps = 0;
    int m_frame_duration_ms = 16;
    int m_video_format = 0;
    int m_video_width = 0;
    int m_video_height = 0;
    int m_frames_in = 0;
    int m_frames_out = 0;
    uint32_t m_last_frame = 0;
    AVCodecID m_codec_id = AV_CODEC_ID_NONE;

    bool m_hw_decode_active = false;
    bool m_decoder_ready = false;
    bool m_decoder_finalized = false;

    VideoDecodeStats m_video_decode_stats_progress = {};
    VideoDecodeStats m_video_decode_stats_published = {};
    VideoDecodeStats m_video_decode_stats_snapshot = {};
    mutable std::mutex m_stats_mutex;
    uint64_t m_stats_window_start = 0;
    int m_consecutive_decode_errors = 0;
    bool m_reconnect_requested = false;
    AVBufferPool* m_packet_pool = nullptr;
    size_t m_packet_pool_size = 0;
};
