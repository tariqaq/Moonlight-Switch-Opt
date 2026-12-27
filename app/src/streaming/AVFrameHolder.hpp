#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <vector>

#ifndef AVFRAME_HOLDER_TEST_STUBS
#include "Singleton.hpp"
#include "Settings.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
}
#endif

struct FrameCounter {
    uint64_t second = 0;
    size_t presented = 0;
    size_t skipped = 0;
    double latencyMs = -1.0;
};

struct AVFrameHolderStatsSnapshot {
    bool lowLatencyMode = true;
    bool vsyncEnabled = true;
    size_t fakeFrameStat = 0;
    size_t frameDropStat = 0;
    size_t queueEmptyStat = 0;
    size_t rebufferHoldStat = 0;
    size_t overflowDropStat = 0;
    size_t pacingSkipStat = 0;
    size_t scheduledHoldStat = 0;
    size_t localClockPacedFrameStat = 0;
    size_t playoutResyncStat = 0;
    double estimatedSourceFps = 0.0;
    size_t maxPushBurstStat = 0;
    size_t queueSize = 0;
    size_t targetDepth = 0;
    size_t capacity = 0;
    double avgQueueWaitMs = 0.0;
    double avgDrawIntervalMs = 0.0;
    double maxDrawIntervalMs = 0.0;
    size_t jitCatchStat = 0;
    size_t jitTimeoutStat = 0;
    size_t vsyncSlipStat = 0;
};

class AVFrameQueue {
public:
    explicit AVFrameQueue();
    ~AVFrameQueue();

    bool push(AVFrame* item);
    bool pushTransferred(AVFrame* item);
    AVFrame* pushTransferredAndAcquire(AVFrame* item);
    AVFrame* pop(bool* consumed = nullptr);
    AVFrame* acquireWriteFrame();
    void recycleWriteFrame(AVFrame*& frame);
    void configure(size_t queueLimit, int streamFps, bool transferOwnershipEnabled, size_t capacityLimit = 0);
    void setLowLatencyMode(bool enabled);
    [[nodiscard]] bool isLowLatencyMode() const;
    void setVsyncEnabled(bool enabled);
    [[nodiscard]] bool isVsyncEnabled() const;
    static size_t capacityFor(size_t configuredQueueSize);

    [[nodiscard]] size_t size() const;
    [[nodiscard]] size_t targetDepth() const;
    [[nodiscard]] size_t capacity() const;
    [[nodiscard]] size_t getFakeFrameUsage() const;
    [[nodiscard]] size_t getFramesDropStat() const;
    [[nodiscard]] size_t getEmptyQueueStat() const;
    [[nodiscard]] size_t getRebufferHoldStat() const;
    [[nodiscard]] size_t getOverflowDropStat() const;
    [[nodiscard]] size_t getPacingSkipStat() const;
    [[nodiscard]] size_t getScheduledHoldStat() const;
    [[nodiscard]] size_t getMaxPushBurstStat() const;
    [[nodiscard]] size_t getLocalClockPacedFrameStat() const;
    [[nodiscard]] size_t getPlayoutResyncStat() const;
    [[nodiscard]] double getEstimatedSourceFps() const;
    [[nodiscard]] double getAverageQueueWaitMs() const;
    [[nodiscard]] double getAverageDrawIntervalMs() const;
    [[nodiscard]] double getMaxDrawIntervalMs() const;
    [[nodiscard]] size_t getJitCatchStat() const;
    [[nodiscard]] size_t getJitTimeoutStat() const;
    [[nodiscard]] size_t getVsyncSlipStat() const;
    [[nodiscard]] AVFrameHolderStatsSnapshot getStatsSnapshot() const;

    void setTrackArrivals(bool enabled) {
        m_trackArrivals.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] bool isTrackArrivalsEnabled() const {
        return m_trackArrivals.load(std::memory_order_relaxed);
    }
    void recordArrival(int64_t pts, std::chrono::steady_clock::time_point arrival);
    [[nodiscard]] FrameCounter frameCounter() const;

    void cleanup();

private:
    friend class AVFrameHolder;
    struct DetachedFrames {
        std::array<AVFrame*, 16> inlineBuf{};
        size_t inlineCount = 0;
        std::vector<AVFrame*> overflow;

        void push(AVFrame*& frame) {
            if (!frame) {
                return;
            }
            if (inlineCount < inlineBuf.size()) {
                inlineBuf[inlineCount++] = frame;
            } else {
                overflow.push_back(frame);
            }
            frame = nullptr;
        }

        [[nodiscard]] bool empty() const {
            return inlineCount == 0 && overflow.empty();
        }
    };

    AVFrame* acquireFrameLocked();
    bool pushTransferredLocked(AVFrame* item, bool& shouldNotify, DetachedFrames& detached);
    void unrefAndReturnFrames(DetachedFrames& detached);
    void recordArrivalLocked(std::chrono::steady_clock::time_point now);
    void resetArrivalRateEstimatorLocked();
    void trimToPlayoutWindowLocked(DetachedFrames& detached);
    void updateFrameCounterLocked(std::chrono::steady_clock::time_point now);
    void updateDrawIntervalWindowLocked(std::chrono::steady_clock::time_point now);
    void recordQueueWaitLocked(std::chrono::steady_clock::time_point pushTime,
                               std::chrono::steady_clock::time_point popTime);
    void countPresentedLocked(const AVFrame* frame, std::chrono::steady_clock::time_point now);

    struct Arrival {
        int64_t pts = 0;
        std::chrono::steady_clock::time_point time{};
    };
    std::array<Arrival, 64> arrivals{};
    size_t nextArrival = 0;
    std::chrono::steady_clock::time_point counterStart{};
    size_t counterPresented = 0;
    size_t counterSkippedBase = 0;
    std::chrono::nanoseconds counterLatency{0};
    size_t counterLatencySamples = 0;
    FrameCounter lastFrameCounter;
    size_t limit = 1;
    size_t configuredCapacityLimit = 0;
    std::atomic<bool> m_trackArrivals{false};
    bool lowLatencyMode = true;
    bool vsyncEnabled = true;
    std::queue<AVFrame*> queue;
    std::queue<std::chrono::steady_clock::time_point> queuePushTimes;
    std::queue<AVFrame*> freeQueue;
    AVFrame* bufferFrame = nullptr;
    bool transferOwnership = false;
    size_t targetBufferedFrames = 0;
    int streamFps = 0;
    std::chrono::nanoseconds adaptiveFrameInterval{0};
    std::chrono::steady_clock::time_point lastDraw{};
    std::chrono::steady_clock::time_point lastLowLatencyPop{};
    std::chrono::nanoseconds averageDrawInterval{0};
    std::chrono::steady_clock::time_point arrivalWindowStart{};
    std::chrono::steady_clock::time_point lastArrival{};
    size_t arrivalWindowFrames = 0;
    size_t arrivalRateSamples = 0;
    double estimatedSourceFps = 0.0;
    double frameCredit = 0.0;
    bool drawClockStarted = false;
    bool arrivalClockStarted = false;
    bool startupBuffering = false;
    bool playoutResyncNeeded = false;
    mutable std::mutex m_mutex;
    std::condition_variable m_frameReadyCv;
    bool m_waitingForFrame = false;
    size_t fakeFrameUsedStat = 0;
    size_t framesDroppedStat = 0;
    size_t emptyQueueStat = 0;
    size_t rebufferHoldStat = 0;
    size_t overflowDropStat = 0;
    size_t pacingSkipStat = 0;
    size_t scheduledHoldStat = 0;
    size_t pushesSincePop = 0;
    size_t maxPushBurstStat = 0;
    size_t localClockPacedFrameStat = 0;
    size_t playoutResyncStat = 0;
    size_t jitCatchStat = 0;
    size_t jitTimeoutStat = 0;
    size_t vsyncSlipStat = 0;
    double avgQueueWaitMs = 0.0;
    bool hasQueueWaitSample = false;
    std::chrono::steady_clock::time_point lastPopTimestamp{};
    std::chrono::steady_clock::time_point drawWindowStart{};
    double drawWindowSumMs = 0.0;
    size_t drawWindowCount = 0;
    double drawWindowMaxMs = 0.0;
    double lastAvgDrawIntervalMs = 0.0;
    double lastMaxDrawIntervalMs = 0.0;
};

#ifndef AVFRAME_HOLDER_TEST_STUBS
class AVFrameHolder : public Singleton<AVFrameHolder> {
  public:
    void push(AVFrame* frame) {
        m_frame_queue.push(frame);
    }

    void pushTransferred(AVFrame* frame) {
        m_frame_queue.pushTransferred(frame);
    }

    AVFrame* pushTransferredAndAcquire(AVFrame* frame) {
        return m_frame_queue.pushTransferredAndAcquire(frame);
    }

    template <typename Fn>
    void get(Fn&& fn, bool* consumed = nullptr) {
        auto frame = m_frame_queue.pop(consumed);

        if (frame) {
            fn(frame);
        }
    }

    AVFrame* acquireWriteFrame() {
        return m_frame_queue.acquireWriteFrame();
    }

    void recycleWriteFrame(AVFrame*& frame) {
        m_frame_queue.recycleWriteFrame(frame);
    }

    void prepare(int streamFps, bool transferOwnership = false, size_t capacityLimit = 0) {
        m_frame_queue.configure(Settings::instance().frames_queue_size(), streamFps, transferOwnership, capacityLimit);
    }

    void setLowLatencyMode(bool enabled) {
        m_frame_queue.setLowLatencyMode(enabled);
    }

    [[nodiscard]] bool isLowLatencyMode() const {
        return m_frame_queue.isLowLatencyMode();
    }

    void setVsyncEnabled(bool enabled) {
        m_frame_queue.setVsyncEnabled(enabled);
    }

    [[nodiscard]] bool isVsyncEnabled() const {
        return m_frame_queue.isVsyncEnabled();
    }

    void cleanup() {
        m_frame_queue.cleanup();
    }

    [[nodiscard]] size_t getFakeFrameStat() const { return m_frame_queue.getFakeFrameUsage(); }
    [[nodiscard]] size_t getFrameDropStat() const { return m_frame_queue.getFramesDropStat(); }
    [[nodiscard]] size_t getFrameQueueSize() const { return m_frame_queue.size(); }
    [[nodiscard]] size_t getFrameQueueTargetDepth() const { return m_frame_queue.targetDepth(); }
    [[nodiscard]] size_t getFrameQueueCapacity() const { return m_frame_queue.capacity(); }
    [[nodiscard]] size_t getFrameQueueEmptyStat() const { return m_frame_queue.getEmptyQueueStat(); }
    [[nodiscard]] size_t getFrameQueueRebufferHoldStat() const { return m_frame_queue.getRebufferHoldStat(); }
    [[nodiscard]] size_t getFrameQueueOverflowDropStat() const { return m_frame_queue.getOverflowDropStat(); }
    [[nodiscard]] size_t getFrameQueuePacingSkipStat() const { return m_frame_queue.getPacingSkipStat(); }
    [[nodiscard]] size_t getFrameQueueScheduledHoldStat() const { return m_frame_queue.getScheduledHoldStat(); }
    [[nodiscard]] size_t getFrameQueueMaxPushBurstStat() const { return m_frame_queue.getMaxPushBurstStat(); }
    [[nodiscard]] size_t getFrameQueueLocalClockPacedFrameStat() const { return m_frame_queue.getLocalClockPacedFrameStat(); }
    [[nodiscard]] size_t getFrameQueuePlayoutResyncStat() const { return m_frame_queue.getPlayoutResyncStat(); }
    [[nodiscard]] double getFrameQueueEstimatedSourceFps() const { return m_frame_queue.getEstimatedSourceFps(); }
    [[nodiscard]] double getAverageQueueWaitMs() const { return m_frame_queue.getAverageQueueWaitMs(); }
    [[nodiscard]] double getAverageDrawIntervalMs() const { return m_frame_queue.getAverageDrawIntervalMs(); }
    [[nodiscard]] double getMaxDrawIntervalMs() const { return m_frame_queue.getMaxDrawIntervalMs(); }
    [[nodiscard]] size_t getJitCatchStat() const { return m_frame_queue.getJitCatchStat(); }
    [[nodiscard]] size_t getJitTimeoutStat() const { return m_frame_queue.getJitTimeoutStat(); }
    [[nodiscard]] size_t getVsyncSlipStat() const { return m_frame_queue.getVsyncSlipStat(); }
    [[nodiscard]] AVFrameHolderStatsSnapshot getStatsSnapshot() const { return m_frame_queue.getStatsSnapshot(); }

    void setTrackArrivals(bool enabled) {
        m_frame_queue.setTrackArrivals(enabled);
    }
    [[nodiscard]] bool isTrackArrivalsEnabled() const {
        return m_frame_queue.isTrackArrivalsEnabled();
    }
    void recordArrival(int64_t pts, std::chrono::steady_clock::time_point arrival) {
        m_frame_queue.recordArrival(pts, arrival);
    }
    [[nodiscard]] FrameCounter getFrameCounter() const { return m_frame_queue.frameCounter(); }

  private:
    AVFrameQueue m_frame_queue;
};
#endif
