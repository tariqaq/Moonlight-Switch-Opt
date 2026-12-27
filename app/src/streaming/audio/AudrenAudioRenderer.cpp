#ifdef __SWITCH__

#include "AudrenAudioRenderer.hpp"
#include "AudioCrossfade.hpp"
#include <Settings.hpp>
#include <borealis.hpp>
#include <algorithm>
#include <climits>
#include <inttypes.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

static const uint8_t m_sink_channels[] = {0, 1, 2, 3, 4, 5};

namespace {

// Audio waiting in moonlight-common-c or in audren beyond these limits is
// dropped, so a Wi-Fi stall cannot leave a permanent delay behind it.
// 55 ms queued = 11x 5 ms Opus packets of jitter reserve in audren.
constexpr int MAX_PENDING_MS = 40;
constexpr int MAX_QUEUED_MS = 55;
// 15 ms = 3x 5 ms Opus packets of startup/underrun pre-buffer cushion.
constexpr int PREBUFFER_MS = 15;

// 1.5 ms at 48 kHz: the audio after a drop fades in from where the dropped
// packet would have started.
constexpr int FADE_FRAMES = 72;

void applyVolume(s16* buffer, size_t sampleCount, int volume) {
    if (volume == 100)
        return;
    if (volume <= 0) {
        memset(buffer, 0, sampleCount * sizeof(s16));
        return;
    }

    const int scale = (volume * 32768 + 50) / 100;
    size_t i = 0;
#if defined(__aarch64__)
    if (volume < 100) {
        const int16_t scaleQ15 = static_cast<int16_t>(scale);
        for (; i + 8 <= sampleCount; i += 8) {
            int16x8_t v = vld1q_s16(buffer + i);
            vst1q_s16(buffer + i, vqrdmulhq_n_s16(v, scaleQ15));
        }
    } else {
        const int32_t scale32 = static_cast<int32_t>(scale);
        for (; i + 8 <= sampleCount; i += 8) {
            int16x8_t v = vld1q_s16(buffer + i);
            int32x4_t lo = vshrq_n_s32(vmulq_n_s32(vmovl_s16(vget_low_s16(v)), scale32), 15);
            int32x4_t hi = vshrq_n_s32(vmulq_n_s32(vmovl_s16(vget_high_s16(v)), scale32), 15);
            vst1q_s16(buffer + i, vcombine_s16(vqmovn_s32(lo), vqmovn_s32(hi)));
        }
    }
#endif
    for (; i < sampleCount; i++) {
        const int scaled = (static_cast<int>(buffer[i]) * scale) >> 15;
        buffer[i] = static_cast<s16>(std::min<int>(SHRT_MAX, std::max<int>(SHRT_MIN, scaled)));
    }
}

} // namespace

int AudrenAudioRenderer::init(int audio_configuration,
                              const POPUS_MULTISTREAM_CONFIGURATION opus_config,
                              void* context, int ar_flags) {
    m_channel_count = opus_config->channelCount;
    m_sample_rate = opus_config->sampleRate;
    m_frame_samples = opus_config->samplesPerFrame > 0
                          ? opus_config->samplesPerFrame
                          : AUDREN_SAMPLES_PER_FRAME_48KHZ;
    m_buffer_size = m_frame_samples * m_channel_count * sizeof(s16);
    m_last_volume = -1;
    m_dropped_packets = 0;
    m_fade_frames = 0;
    m_fade.assign(static_cast<size_t>(FADE_FRAMES) * m_channel_count, 0);

    brls::Logger::info("Audren: Init with channels: {}, sample rate: {}, frame: {} samples",
                       m_channel_count, m_sample_rate, m_frame_samples);

    m_decoded_buffer = (s16*)malloc(m_buffer_size);
    if (!m_decoded_buffer)
        return -1;

    int error;
    m_decoder = opus_multistream_decoder_create(
        opus_config->sampleRate, opus_config->channelCount,
        opus_config->streams, opus_config->coupledStreams, opus_config->mapping,
        &error);
    if (!m_decoder || error != OPUS_OK) {
        cleanup();
        return -1;
    }

    memset(&m_driver, 0, sizeof(m_driver));
    memset(m_wavebufs, 0, sizeof(m_wavebufs));

    int mempool_size =
        (m_buffer_size * BUFFER_COUNT + (AUDREN_MEMPOOL_ALIGNMENT - 1)) &
        ~(AUDREN_MEMPOOL_ALIGNMENT - 1);
    mempool_ptr = memalign(AUDREN_MEMPOOL_ALIGNMENT, mempool_size);

    // moonlight-common-c does not call cleanup() when init() fails, so free
    // what was allocated here on every failure path.
    if (!mempool_ptr) {
        brls::Logger::error("Audren: mempool alloc failed");
        cleanup();
        return -1;
    }

    const int voiceCount = std::max(m_channel_count, 2);
    const AudioRendererConfig ar_config = {
        .output_rate = AudioRendererOutputRate_48kHz,
        .num_voices = voiceCount,
        .num_effects = 0,
        .num_sinks = 1,
        .num_mix_objs = 1,
        .num_mix_buffers = voiceCount,
    };

    Result rc = audrenInitialize(&ar_config);
    if (R_FAILED(rc)) {
        brls::Logger::error("Audren: audrenInitialize: {:x}", rc);
        cleanup();
        return -1;
    }

    rc = audrvCreate(&m_driver, &ar_config, voiceCount);
    if (R_FAILED(rc)) {
        brls::Logger::error("Audren: audrvCreate: {:x}", rc);
        audrenExit();
        cleanup();
        return -1;
    }
    m_inited_driver = true;

    for (int i = 0; i < BUFFER_COUNT; i++) {
        m_wavebufs[i].data_raw = mempool_ptr;
        m_wavebufs[i].size = mempool_size;
        m_wavebufs[i].start_sample_offset = i * m_frame_samples;
        m_wavebufs[i].end_sample_offset =
            m_wavebufs[i].start_sample_offset + m_frame_samples;
    }

    int mpid = audrvMemPoolAdd(&m_driver, mempool_ptr, mempool_size);
    audrvMemPoolAttach(&m_driver, mpid);

    const int sinkChannels = std::min(m_channel_count, 6);
    audrvDeviceSinkAdd(&m_driver, AUDREN_DEFAULT_DEVICE_NAME, sinkChannels,
                       m_sink_channels);

    rc = audrenStartAudioRenderer();
    if (R_FAILED(rc)) {
        brls::Logger::error("Audren: audrenStartAudioRenderer: {:x}", rc);
        cleanup();
        return -1;
    }

    if (!audrvVoiceInit(&m_driver, 0, m_channel_count, PcmFormat_Int16,
                        m_sample_rate)) {
        brls::Logger::error("Audren: audrvVoiceInit failed (channels={}, rate={})",
                            m_channel_count, m_sample_rate);
        cleanup();
        return -1;
    }
    audrvVoiceSetDestinationMix(&m_driver, 0, AUDREN_FINAL_MIX_ID);

    for (int i = 0; i < m_channel_count; i++) {
        for (int j = 0; j < m_channel_count; j++) {
            audrvVoiceSetMixFactor(&m_driver, 0, i == j ? 1.0f : 0.0f, i, j);
        }
    }

    // Attach the memory pool cleanly before the first packet arrives;
    // Voice 0 starts once PREBUFFER_MS of decoded audio is queued.
    audrvUpdate(&m_driver);

    m_inited_driver = true;

    brls::Logger::info("Audren: Init done!");

    return DR_OK;
}

void AudrenAudioRenderer::cleanup() {
    brls::Logger::info("Audren: Cleanup... dropped {} late packets",
                       m_dropped_packets);

    // Stop and close the driver before freeing the memory pool it still uses.
    if (m_inited_driver) {
        m_inited_driver = false;
        audrvVoiceStop(&m_driver, 0);
        audrvClose(&m_driver);
        audrenExit();
    }

    if (m_decoder) {
        opus_multistream_decoder_destroy(m_decoder);
        m_decoder = nullptr;
    }

    if (m_decoded_buffer) {
        free(m_decoded_buffer);
        m_decoded_buffer = nullptr;
    }

    if (mempool_ptr) {
        free(mempool_ptr);
        mempool_ptr = nullptr;
    }

    brls::Logger::info("Audren: Cleanup done!");
}

// Audio handed to audren and not played yet. Counted from the wave buffer
// states rather than the voice's played-sample counter, which restarts when
// the voice runs dry and restarts.
int AudrenAudioRenderer::queued_ms() {
    int pending = 0;
    for (int i = 0; i < BUFFER_COUNT; i++) {
        if (m_wavebufs[i].state == AudioDriverWaveBufState_Waiting ||
            m_wavebufs[i].state == AudioDriverWaveBufState_Queued ||
            m_wavebufs[i].state == AudioDriverWaveBufState_Playing)
            pending++;
    }
    return pending * m_frame_samples * 1000 / m_sample_rate;
}

void AudrenAudioRenderer::decode_and_play_sample(char* data, int length) {
    if (!m_inited_driver || !m_decoder || !m_decoded_buffer || !mempool_ptr) {
        brls::Logger::error("Audren: Invalid call of decode_and_play_sample");
        return;
    }

    // Avoid an extra audren IPC round-trip per 5 ms packet in steady state:
    // the previous audrvUpdate() already refreshed wavebuf states. Only
    // refresh early if we appear full or over-queued.
    bool overQueued = queued_ms() > MAX_QUEUED_MS;
    ssize_t index = overQueued ? -1 : free_wavebuf_index();
    if (overQueued || index < 0) {
        audrvUpdate(&m_driver);
        overQueued = queued_ms() > MAX_QUEUED_MS;
        index = overQueued ? -1 : free_wavebuf_index();
    }

    const bool dropping = LiGetPendingAudioDuration() > MAX_PENDING_MS ||
                          overQueued ||
                          index < 0;

    // Decode directly into the free wavebuf slot on the normal play path to
    // avoid an intermediate PCM memcpy. On the drop path, decode into the
    // scratch buffer so Opus decoder state stays continuous without touching
    // any in-flight wavebuf.
    s16* decodeTarget =
        dropping ? m_decoded_buffer
                 : (static_cast<s16*>(mempool_ptr) +
                    static_cast<size_t>(index) * m_frame_samples * m_channel_count);

    // Always decode, even packets we drop, so the Opus decoder state stays
    // continuous. A NULL packet asks Opus for packet loss concealment.
    const int decoded = opus_multistream_decode(
        m_decoder, (const unsigned char*)data, data ? length : 0,
        decodeTarget, m_frame_samples, 0);
    if (decoded <= 0)
        return;

    if (dropping) {
        m_dropped_packets++;
        if (m_fade_frames == 0) {
            m_fade_frames = std::min(decoded, FADE_FRAMES);
            memcpy(m_fade.data(), decodeTarget,
                   static_cast<size_t>(m_fade_frames) * m_channel_count * sizeof(s16));
        }
        return;
    }

    const bool recoveredFromDrop = m_fade_frames > 0;
    if (recoveredFromDrop) {
        crossfadeAudio(m_fade.data(), decodeTarget,
                       std::min(decoded, m_fade_frames), m_channel_count);
        m_fade_frames = 0;
    }

    const int volume = Settings::instance().get_volume();
    if (volume <= 100) {
        if (volume != m_last_volume) {
            audrvVoiceSetVolume(&m_driver, 0, std::max(0, volume) / 100.0f);
            m_last_volume = volume;
        }
    } else {
        if (m_last_volume != 100) {
            audrvVoiceSetVolume(&m_driver, 0, 1.0f);
            m_last_volume = 100;
        }
        applyVolume(decodeTarget, static_cast<size_t>(decoded) * m_channel_count, volume);
    }

    AudioDriverWaveBuf* wavebuf = &m_wavebufs[index];
    const size_t bytes = static_cast<size_t>(decoded) * m_channel_count * sizeof(s16);
    armDCacheFlush(decodeTarget, bytes);

    wavebuf->end_sample_offset = wavebuf->start_sample_offset + decoded;

    audrvVoiceAddWaveBuf(&m_driver, 0, wavebuf);
    if (!audrvVoiceIsPlaying(&m_driver, 0) && queued_ms() >= PREBUFFER_MS) {
        audrvVoiceStart(&m_driver, 0);
    }

    // Flush every submitted 5 ms packet immediately so the audren DSP never
    // starves and wavebuf states stay fresh (still 1 IPC/packet vs upstream 2x).
    audrvUpdate(&m_driver);
}

int AudrenAudioRenderer::capabilities() {
    return 0;
}

ssize_t AudrenAudioRenderer::free_wavebuf_index() {
    for (int i = 0; i < BUFFER_COUNT; i++) {
        if (m_wavebufs[i].state == AudioDriverWaveBufState_Free ||
            m_wavebufs[i].state == AudioDriverWaveBufState_Done) {
            return i;
        }
    }
    return -1;
}

#endif //__SWITCH__
