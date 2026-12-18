#include "FFmpegVideoDecoder.hpp"
#include "AVFrameHolder.hpp"
#include "FFmpegVideoDecoderPlatformHelpers.hpp"
#include "MoonlightSession.hpp"
#include "Settings.hpp"
#include "borealis.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavutil/hwcontext.h>
}

namespace {
constexpr size_t kDecoderBufferAlignment = 64;
constexpr size_t kDecoderBufferSize = 1024 * 1024;

#if defined(__aarch64__)
static inline void fastCopyChunkAArch64(void* dst, const void* src, size_t len) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    while (len >= 64) {
        asm volatile(
            "ldp q0, q1, [%[s]], #32\n\t"
            "ldp q2, q3, [%[s]], #32\n\t"
            "stp q0, q1, [%[d]], #32\n\t"
            "stp q2, q3, [%[d]], #32\n\t"
            : [d] "+r"(d), [s] "+r"(s)
            :
            : "v0", "v1", "v2", "v3", "memory");
        len -= 64;
    }
    if (len > 0) {
        std::memcpy(d, s, len);
    }
}
#endif
} // namespace

FFmpegVideoDecoder::FFmpegVideoDecoder() = default;

FFmpegVideoDecoder::~FFmpegVideoDecoder() = default;

int FFmpegVideoDecoder::configure_decoder_context() {
    if (m_decoder_context != nullptr) {
        avcodec_free_context(&m_decoder_context);
    }

    m_decoder_context = avcodec_alloc_context3(m_decoder);
    if (m_decoder_context == nullptr) {
        brls::Logger::error("FFmpeg: Couldn't allocate context");
        return AVERROR(ENOMEM);
    }

    m_decoder_context->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT | AV_CODEC_FLAG_LOW_DELAY;
    m_decoder_context->flags2 |= AV_CODEC_FLAG2_SHOW_ALL | AV_CODEC_FLAG2_FAST;

    if (hw_device_ctx == nullptr) {
        brls::Logger::error("FFmpeg: NVTEGRA hardware device context is missing");
        return AVERROR(EINVAL);
    }

    m_decoder_context->hw_device_ctx = av_buffer_ref(hw_device_ctx);
    if (m_decoder_context->hw_device_ctx == nullptr) {
        brls::Logger::error("FFmpeg: Couldn't retain hardware decoder context");
        return AVERROR(ENOMEM);
    }

    // NVTEGRA hardware decode is driven single-threaded with AV_CODEC_FLAG_LOW_DELAY;
    // thread_type = 0 avoids FFmpeg frame-threading wrapper overhead.
    m_decoder_context->thread_type = 0;
    m_decoder_context->thread_count = 1;

    m_decoder_context->width = m_video_width;
    m_decoder_context->height = m_video_height;

    // Hint full stock NVDEC DFS clock to switch-ffmpeg's av_nvtegra_dfs_init
    // (nvhost_ioctl clamps to Switch 1's standard stock max NVDEC frequency,
    // preventing DFS from downclocking NVDEC at 720p60).
    const int effective_fps = m_stream_fps > 0 ? m_stream_fps : 60;
    m_decoder_context->framerate = AVRational{std::max(effective_fps * 4, 240), 1};
    m_decoder_context->pkt_timebase = AVRational{1, 1000000000};

    if (ffmpeg::decoder::configureDeko3DDecoderContext(m_decoder_context, m_hw_decode_active) < 0) {
        return AVERROR(EINVAL);
    }

    return 0;
}

int FFmpegVideoDecoder::open_decoder() {
    int err = configure_decoder_context();
    if (err < 0) {
        return err;
    }

    brls::Logger::info(
        "FFmpeg: Opening NVTEGRA decoder={} {}x{} @ {}fps low_delay=on",
        m_decoder != nullptr && m_decoder->name != nullptr ? m_decoder->name : "unknown",
        m_video_width, m_video_height,
        m_decoder_context->framerate.num);

    err = avcodec_open2(m_decoder_context, m_decoder, nullptr);
    if (err < 0) {
        char error[512];
        av_strerror(err, error, sizeof(error));
        brls::Logger::error("FFmpeg: Couldn't open codec - {}", error);
        return err;
    }

    m_decoder_ready = true;
    return 0;
}

int FFmpegVideoDecoder::finalize_decoder_setup() {
    if (m_decoder_finalized) {
        return 0;
    }

    AVFrameHolder::instance().prepare(
        m_stream_fps, ffmpeg::decoder::useDeko3DZeroCopyHolder(m_hw_decode_active));

    m_decoder_finalized = true;
    return 0;
}

int FFmpegVideoDecoder::setup(int video_format, int width, int height,
                              int redraw_rate, void* context, int dr_flags) {
    (void)context;
    (void)dr_flags;

    m_stream_fps = redraw_rate;

    const char* format = "UNKNOWN";
    switch (video_format) {
        case VIDEO_FORMAT_H264:
            format = "H264";
            break;
        case VIDEO_FORMAT_H265:
            format = "HEVC";
            break;
        default:
            break;
    }
    brls::Logger::debug("FFMpeg's AVCodec version: {}.{}.{}",
                        AV_VERSION_MAJOR(avcodec_version()),
                        AV_VERSION_MINOR(avcodec_version()),
                        AV_VERSION_MICRO(avcodec_version()));
    brls::Logger::info(
        "FFmpeg: Setup with format: {}, width: {}, height: {}, fps: {}",
        format, width, height, redraw_rate);

    av_log_set_level(AV_LOG_WARNING);
#if LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 10, 100)
    avcodec_register_all();
#endif

    m_video_format = video_format;
    m_video_width = width;
    m_video_height = height;
    m_codec_id = AV_CODEC_ID_NONE;
    m_hw_decode_active = false;
    m_decoder_ready = false;
    m_decoder_finalized = false;
    m_frames_in = 0;
    m_frames_out = 0;
    m_last_frame = 0;

    m_packet = av_packet_alloc();
    if (m_packet == nullptr) {
        brls::Logger::error("FFmpeg: Couldn't allocate packet");
        return AVERROR(ENOMEM);
    }

    if (video_format & VIDEO_FORMAT_MASK_H264) {
        m_decoder = avcodec_find_decoder(AV_CODEC_ID_H264);
        m_codec_id = AV_CODEC_ID_H264;
    } else if (video_format & VIDEO_FORMAT_MASK_H265) {
        m_decoder = avcodec_find_decoder(AV_CODEC_ID_HEVC);
        m_codec_id = AV_CODEC_ID_HEVC;
    }

    if (m_decoder == nullptr) {
        brls::Logger::error("FFmpeg: Couldn't find decoder");
        cleanup();
        return -1;
    }

    int err = av_hwdevice_ctx_create(
        &hw_device_ctx, ffmpeg::decoder::deko3dHardwareDeviceType(), nullptr, nullptr, 0);
    if (err < 0) {
        char error[512];
        av_strerror(err, error, sizeof(error));
        brls::Logger::error("FFmpeg: Error initializing NVTEGRA hardware decoder - {}", error);
        cleanup();
        return err;
    }
    m_hw_decode_active = hw_device_ctx != nullptr;

    m_ffmpeg_buffer_capacity = kDecoderBufferSize;
    m_consecutive_decode_errors = 0;
    m_reconnect_requested = false;
    m_stats_window_start = 0;

    const size_t allocSize =
        (m_ffmpeg_buffer_capacity + AV_INPUT_BUFFER_PADDING_SIZE + kDecoderBufferAlignment - 1) &
        ~(kDecoderBufferAlignment - 1);
    m_ffmpeg_buffer = static_cast<char*>(std::aligned_alloc(kDecoderBufferAlignment, allocSize));
    if (m_ffmpeg_buffer == nullptr) {
        brls::Logger::error("FFmpeg: Not enough memory for decode buffer");
        cleanup();
        return AVERROR(ENOMEM);
    }

    err = open_decoder();
    if (err < 0) {
        cleanup();
        return err;
    }

    err = finalize_decoder_setup();
    if (err < 0) {
        cleanup();
        return err;
    }

    brls::Logger::info("FFmpeg: Setup done!");
    return DR_OK;
}

void FFmpegVideoDecoder::cleanup() {
    brls::Logger::info("FFmpeg: Cleanup...");

    m_decoder_ready = false;
    m_decoder_finalized = false;
    m_hw_decode_active = false;

    av_packet_free(&m_packet);

    if (m_staging_frame) {
        AVFrameHolder::instance().recycleWriteFrame(m_staging_frame);
    }

    if (hw_device_ctx) {
        av_buffer_unref(&hw_device_ctx);
    }

    if (m_decoder_context) {
        avcodec_free_context(&m_decoder_context);
    }

    if (m_ffmpeg_buffer) {
        free(m_ffmpeg_buffer);
        m_ffmpeg_buffer = nullptr;
    }
    m_ffmpeg_buffer_capacity = 0;

    AVFrameHolder::instance().cleanup();
    m_decoder = nullptr;
    m_codec_id = AV_CODEC_ID_NONE;

    brls::Logger::info("FFmpeg: Cleanup done!");
}

int FFmpegVideoDecoder::submit_decode_unit(PDECODE_UNIT decode_unit) {
    if (!decode_unit || decode_unit->fullLength <= 0)
        return DR_NEED_IDR;
    // Grow the cache-aligned reassembly buffer for oversized frames (large
    // keyframes at high bitrate) instead of dropping them.
    if (static_cast<size_t>(decode_unit->fullLength) > m_ffmpeg_buffer_capacity) {
        constexpr size_t kAlign = 64;
        const size_t capacity =
            (static_cast<size_t>(decode_unit->fullLength) * 3 / 2 + kAlign - 1) &
            ~(kAlign - 1);
        const size_t allocSize =
            (capacity + AV_INPUT_BUFFER_PADDING_SIZE + kAlign - 1) &
            ~(kAlign - 1);
        char* grown = static_cast<char*>(std::aligned_alloc(kAlign, allocSize));
        if (grown == nullptr) {
            brls::Logger::error("FFmpeg: Could not grow the decode buffer to {} bytes",
                                capacity);
            return DR_NEED_IDR;
        }
        free(m_ffmpeg_buffer);
        brls::Logger::info("FFmpeg: Decode buffer grown to {} bytes", capacity);
        m_ffmpeg_buffer = grown;
        m_ffmpeg_buffer_capacity = capacity;
    }

    {
        PLENTRY entry = decode_unit->bufferList;

        if (m_video_decode_stats_progress.measurement_start_timestamp == 0) {
            m_video_decode_stats_progress.measurement_start_timestamp = LiGetMillis();
        }

        if (!m_last_frame) {
            m_last_frame = decode_unit->frameNumber;
        } else {
            // Any frame number greater than m_last_frame + 1 represents a dropped frame
            m_video_decode_stats_progress.network_dropped_frames +=
                decode_unit->frameNumber - (m_last_frame + 1);
            m_video_decode_stats_progress.total_frames +=
                decode_unit->frameNumber - (m_last_frame + 1);
            m_last_frame = decode_unit->frameNumber;
        }

        m_video_decode_stats_progress.current_received_frames++;
        m_video_decode_stats_progress.total_frames++;

        if (!m_decoder_ready || m_decoder_context == nullptr) {
            return DR_NEED_IDR;
        }

        int length = 0;
        while (entry != nullptr) {
            if (entry->length < 0 || entry->length > decode_unit->fullLength - length)
                return DR_NEED_IDR;
#if defined(__aarch64__)
            if (entry->next != nullptr) {
                asm volatile("prfm pldl1keep, [%0]" :: "r"(entry->next));
                if (entry->next->data != nullptr) {
                    asm volatile("prfm pldl1keep, [%0]" :: "r"(entry->next->data));
                }
            }
            fastCopyChunkAArch64(m_ffmpeg_buffer + length, entry->data,
                                 static_cast<size_t>(entry->length));
#else
            memcpy(m_ffmpeg_buffer + length, entry->data, entry->length);
#endif
            length += entry->length;
            entry = entry->next;
        }
        if (length != decode_unit->fullLength)
            return DR_NEED_IDR;
        memset(m_ffmpeg_buffer + length, 0, AV_INPUT_BUFFER_PADDING_SIZE);

        // Microseconds: hardware decode usually takes well under 1 ms.
        const uint64_t before_decode = LiGetMicroseconds();
        m_video_decode_stats_progress.current_reassembly_time +=
            (before_decode / 1000) - (decode_unit->receiveTimeUs / 1000);
        m_frames_in++;

        m_packet->pts = int64_t(decode_unit->presentationTimeUs) * 1000;
        const int decoded_frames = decode(m_ffmpeg_buffer, length);
        if (decoded_frames >= 0) {
            m_consecutive_decode_errors = 0;

            if (decoded_frames == 0) {
                return DR_OK;
            }

            m_frames_out += decoded_frames;

            const uint64_t after_decode = LiGetMicroseconds();
            const uint64_t decodeTime = after_decode - before_decode;
            m_video_decode_stats_progress.current_decode_time += decodeTime;

            // Also count the frame-to-frame delay if the decoder is delaying
            // frames until a subsequent frame is submitted.
            int pending_frames = m_frames_in - m_frames_out;
            if (pending_frames < 0) {
                pending_frames = 0;
            }
            m_video_decode_stats_progress.current_decoder_delay_time +=
                pending_frames * (1000 / m_stream_fps);
            m_video_decode_stats_progress.current_decoded_frames += decoded_frames;

            // Publish the stats on a wall-clock window.
            const uint64_t statsNow = after_decode / 1000;
            if (m_stats_window_start == 0) {
                m_stats_window_start = statsNow;
            }
            if (statsNow - m_stats_window_start >= 500) {
                m_stats_window_start = statsNow;

                m_video_decode_stats_cache = m_video_decode_stats_progress;
                m_video_decode_stats_progress = {};

                // Preserve dropped frames count
                m_video_decode_stats_progress.total_received_frames =
                    m_video_decode_stats_cache.total_received_frames +
                    m_video_decode_stats_cache.current_received_frames;
                m_video_decode_stats_progress.total_decoded_frames =
                    m_video_decode_stats_cache.total_decoded_frames +
                    m_video_decode_stats_cache.current_decoded_frames;
                m_video_decode_stats_progress.total_reassembly_time =
                    m_video_decode_stats_cache.total_reassembly_time +
                    m_video_decode_stats_cache.current_reassembly_time;
                m_video_decode_stats_progress.total_decode_time =
                    m_video_decode_stats_cache.total_decode_time +
                    m_video_decode_stats_cache.current_decode_time;
                m_video_decode_stats_progress.total_decoder_delay_time =
                    m_video_decode_stats_cache.total_decoder_delay_time +
                    m_video_decode_stats_cache.current_decoder_delay_time;

                m_video_decode_stats_progress.network_dropped_frames =
                    m_video_decode_stats_cache.network_dropped_frames;

                const uint64_t now = statsNow;
                m_video_decode_stats_cache.current_host_fps =
                    (float)m_video_decode_stats_cache.total_frames /
                    ((float)(now - m_video_decode_stats_cache.measurement_start_timestamp) /
                     1000);
                m_video_decode_stats_cache.current_received_fps =
                    (float)m_video_decode_stats_cache.current_received_frames /
                    ((float)(now - m_video_decode_stats_cache.measurement_start_timestamp) /
                     1000);
                m_video_decode_stats_cache.current_decoded_fps =
                    (float)m_video_decode_stats_cache.current_decoded_frames /
                    ((float)(now - m_video_decode_stats_cache.measurement_start_timestamp) /
                     1000);

                m_video_decode_stats_cache.current_receive_time =
                    (float)m_video_decode_stats_cache.current_reassembly_time /
                    (float)m_video_decode_stats_cache.current_received_frames;
                m_video_decode_stats_cache.current_decoding_time =
                    (float)m_video_decode_stats_cache.current_decode_time / 1000.0f /
                    (float)m_video_decode_stats_cache.current_decoded_frames;
                m_video_decode_stats_cache.current_decoder_delay =
                    (float)m_video_decode_stats_cache.current_decoder_delay_time /
                    (float)m_video_decode_stats_cache.current_decoded_frames;

                m_video_decode_stats_cache.session_receive_time =
                    (float)m_video_decode_stats_cache.total_reassembly_time /
                    (float)m_video_decode_stats_cache.total_received_frames;
                m_video_decode_stats_cache.session_decoding_time =
                    (float)m_video_decode_stats_cache.total_decode_time / 1000.0f /
                    (float)m_video_decode_stats_cache.total_decoded_frames;
                m_video_decode_stats_cache.session_decoder_delay =
                    (float)m_video_decode_stats_cache.total_decoder_delay_time /
                    (float)m_video_decode_stats_cache.total_decoded_frames;
            }
        } else {
            // This runs on moonlight-common-c's video decoder thread, so it
            // must not stop the connection here: LiStopConnection() joins this
            // very thread. Flush the decoder and ask the host for a keyframe;
            // only a decoder that keeps failing gets a full reconnect, from
            // the main thread.
            m_consecutive_decode_errors++;
            avcodec_flush_buffers(m_decoder_context);
            m_frames_out = m_frames_in;

            if (m_consecutive_decode_errors >= 10 && !m_reconnect_requested) {
                m_reconnect_requested = true;
                brls::Logger::error("FFmpeg: Decoder keeps failing, reconnecting");
                MoonlightSession::requestRestart();
            }
            return DR_NEED_IDR;
        }
    }
    return DR_OK;
}

int FFmpegVideoDecoder::capabilities() const {
    return CAPABILITY_SLICES_PER_FRAME(4) | CAPABILITY_DIRECT_SUBMIT;
}

int FFmpegVideoDecoder::decode(char* indata, int inlen) {
    m_packet->data = (uint8_t*)indata;
    m_packet->size = inlen;

    int decoded_frames = 0;
    int err = avcodec_send_packet(m_decoder_context, m_packet);
    if (err == AVERROR(EAGAIN)) {
        decoded_frames = drain_frames();
        if (decoded_frames < 0) {
            return decoded_frames;
        }

        err = avcodec_send_packet(m_decoder_context, m_packet);
    }

    if (err != 0) {
        char error[512];
        av_strerror(err, error, sizeof(error));
        brls::Logger::error("FFmpeg: Decode failed - {}", error);
        return err;
    }

    const int drained_frames = drain_frames();
    if (drained_frames < 0) {
        return drained_frames;
    }

    return decoded_frames + drained_frames;
}

int FFmpegVideoDecoder::drain_frames() {
    int decoded_frames = 0;

    while (true) {
        AVFrame* frame = nullptr;
        const int err = get_frame(true, &frame);
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
            return decoded_frames;
        }

        if (err < 0) {
            return err;
        }

        if (!frame) {
            continue;
        }

        m_staging_frame = AVFrameHolder::instance().pushTransferredAndAcquire(frame);
        decoded_frames++;
    }
}

int FFmpegVideoDecoder::get_frame(bool native_frame, AVFrame** frame) {
    *frame = nullptr;
    if (!m_staging_frame) {
        m_staging_frame = AVFrameHolder::instance().acquireWriteFrame();
        if (!m_staging_frame) {
            brls::Logger::error("FFmpeg: Couldn't acquire frame from holder");
            return AVERROR(EAGAIN);
        }
    }

    int err = avcodec_receive_frame(m_decoder_context, m_staging_frame);
    if (err < 0) {
        if (err != AVERROR(EAGAIN)) {
            char a[AV_ERROR_MAX_STRING_SIZE] = {0};
            brls::Logger::error("FFmpeg: Error receiving frame with error {}",
                                av_make_error_string(a, AV_ERROR_MAX_STRING_SIZE, err));
        }
        // Retain m_staging_frame for the next receive call to avoid redundant
        // mutex lock/unlock pairs on every EAGAIN termination.
        return err;
    }

    AVFrame* resultFrame = m_staging_frame;
    m_staging_frame = nullptr;

    if (native_frame) {
        *frame = resultFrame;
        return 0;
    }

    AVFrameHolder::instance().recycleWriteFrame(resultFrame);
    return 0;
}

VideoDecodeStats* FFmpegVideoDecoder::video_decode_stats() {
    return (VideoDecodeStats*)&m_video_decode_stats_cache;
}
