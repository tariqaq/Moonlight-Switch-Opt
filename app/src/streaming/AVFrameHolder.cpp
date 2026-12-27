//
//  AVFrameHolder.cpp
//  Moonlight
//
// Created by XITRIX on 31.03.2025.
//

#include "AVFrameHolder.hpp"

#include <algorithm>

namespace {

constexpr size_t kBurstHeadroomFrames = 5;
constexpr size_t kSmoothQueueSize = 3;
constexpr auto kArrivalRateWindow = std::chrono::milliseconds(250);
constexpr auto kArrivalRateResetGap = std::chrono::milliseconds(500);
constexpr double kArrivalRateSmoothing = 0.35;
constexpr double kOccupancyCorrectionPerFrame = 0.01;
constexpr double kMaximumOccupancyCorrection = 0.08;

void freeFrameQueue(std::queue<AVFrame*>& frames) {
    for (; !frames.empty(); frames.pop()) {
        AVFrame* frame = frames.front();
        av_frame_free(&frame);
    }
}

} // namespace

AVFrameQueue::AVFrameQueue() {}

AVFrameQueue::~AVFrameQueue() {
    cleanup();
    freeFrameQueue(freeQueue);
}

size_t AVFrameQueue::capacityFor(size_t configuredQueueSize) {
    if (configuredQueueSize <= 1) {
        return 1;
    }
    return configuredQueueSize + kBurstHeadroomFrames;
}

bool AVFrameQueue::push(AVFrame* item) {
    if (!item) {
        return false;
    }

    bool shouldNotify = false;
    bool result = false;
    DetachedFrames detached;
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        if (transferOwnership) {
            result = pushTransferredLocked(item, shouldNotify, detached);
        } else {
            AVFrame* queuedFrame = acquireFrameLocked();
            if (!queuedFrame) {
                return false;
            }

            if (av_frame_ref(queuedFrame, item) < 0) {
                av_frame_free(&queuedFrame);
                return false;
            }

            result = pushTransferredLocked(queuedFrame, shouldNotify, detached);
        }
    }

    if (shouldNotify) {
        m_frameReadyCv.notify_one();
    }
    unrefAndReturnFrames(detached);
    return result;
}

bool AVFrameQueue::pushTransferred(AVFrame* item) {
    bool shouldNotify = false;
    bool result = false;
    DetachedFrames detached;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        result = pushTransferredLocked(item, shouldNotify, detached);
    }

    if (shouldNotify) {
        m_frameReadyCv.notify_one();
    }
    unrefAndReturnFrames(detached);
    return result;
}

AVFrame* AVFrameQueue::pushTransferredAndAcquire(AVFrame* item) {
    bool shouldNotify = false;
    AVFrame* nextFrame = nullptr;
    DetachedFrames detached;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        pushTransferredLocked(item, shouldNotify, detached);
        if (detached.empty()) {
            nextFrame = acquireFrameLocked();
        }
    }

    if (shouldNotify) {
        m_frameReadyCv.notify_one();
    }

    if (!nextFrame && !detached.empty()) {
        // Reuse the last detached frame directly after unref outside m_mutex.
        // Popping from the back makes detached.empty() true in the common 1-frame
        // case, avoiding a redundant second m_mutex lock in unrefAndReturnFrames().
        if (!detached.overflow.empty()) {
            nextFrame = detached.overflow.back();
            detached.overflow.pop_back();
        } else {
            nextFrame = detached.inlineBuf[--detached.inlineCount];
            detached.inlineBuf[detached.inlineCount] = nullptr;
        }
        av_frame_unref(nextFrame);
    }
    unrefAndReturnFrames(detached);
    return nextFrame;
}

AVFrame* AVFrameQueue::pop(bool* consumed) {
    DetachedFrames detached;
    AVFrame* result = nullptr;
    {
        std::unique_lock<std::mutex> lock(m_mutex);

        if (consumed) {
            *consumed = false;
        }

        const auto entryNow = std::chrono::steady_clock::now();
        auto now = entryNow;
        updateFrameCounterLocked(now);
        updateDrawIntervalWindowLocked(now);

        if (lowLatencyMode) {
            if (!vsyncEnabled) {
                // VSync Off (frame-driven present): block up to 20 ms waiting for
                // the next decoded frame (50 Hz floor when static/paused while
                // absorbing normal 60 FPS arrival jitter of 16.0-19.0 ms without
                // spurious timeouts).
                if (queue.empty()) {
                    m_waitingForFrame = true;
                    m_frameReadyCv.wait_for(
                        lock, std::chrono::milliseconds(20),
                        [this] {
                            return !queue.empty() || !lowLatencyMode || vsyncEnabled;
                        });
                    m_waitingForFrame = false;
                    if (!lowLatencyMode) {
                        pushesSincePop = 0;
                        return bufferFrame;
                    }
                    now = std::chrono::steady_clock::now();
                    updateFrameCounterLocked(now);
                    if (!queue.empty()) {
                        jitCatchStat++;
                    } else if (bufferFrame != nullptr) {
                        jitTimeoutStat++;
                    }
                }
            } else {
                // Ultra-Low-Latency mode with VSync On:
                // - If queue is empty, wait up to 5 ms for NVDEC to finish a frame.
                // - If the queued frame is already >=12 ms old (on >=55 FPS streams),
                //   wait up to 2.5 ms for a fresher frame to supersede it.
                // - If the previous VSync already slipped (>18 ms between pop entries),
                //   skip waiting so the swapchain catches up immediately instead of
                //   compounding slips.
                const bool vsyncSlipped =
                    lastLowLatencyPop != std::chrono::steady_clock::time_point{} &&
                    (entryNow - lastLowLatencyPop) > std::chrono::milliseconds(18);
                if (vsyncSlipped) {
                    vsyncSlipStat++;
                }
                if (bufferFrame != nullptr && !vsyncSlipped) {
                    if (queue.empty()) {
                        m_waitingForFrame = true;
                        m_frameReadyCv.wait_for(
                            lock, std::chrono::milliseconds(5),
                            [this] {
                                return !queue.empty() || !lowLatencyMode ||
                                       bufferFrame == nullptr;
                            });
                        m_waitingForFrame = false;
                        if (!lowLatencyMode) {
                            pushesSincePop = 0;
                            return bufferFrame;
                        }
                        now = std::chrono::steady_clock::now();
                        updateFrameCounterLocked(now);
                        if (!queue.empty()) {
                            jitCatchStat++;
                        } else {
                            jitTimeoutStat++;
                        }
                    } else if ((streamFps == 0 || streamFps >= 55) &&
                               !queuePushTimes.empty() &&
                               (now - queuePushTimes.front()) >= std::chrono::milliseconds(12)) {
                        const size_t initialPushes = pushesSincePop;
                        m_waitingForFrame = true;
                        m_frameReadyCv.wait_for(
                            lock, std::chrono::microseconds(2500),
                            [this, initialPushes] {
                                return pushesSincePop > initialPushes ||
                                       !lowLatencyMode ||
                                       bufferFrame == nullptr;
                            });
                        m_waitingForFrame = false;
                        if (!lowLatencyMode) {
                            pushesSincePop = 0;
                            return bufferFrame;
                        }
                        now = std::chrono::steady_clock::now();
                        updateFrameCounterLocked(now);
                        if (pushesSincePop > initialPushes) {
                            jitCatchStat++;
                        }
                    }
                }
            }

            pushesSincePop = 0;

            if (queue.empty()) {
                if (bufferFrame) {
                    fakeFrameUsedStat++;
                    emptyQueueStat++;
                }
                lastLowLatencyPop = entryNow;
                return bufferFrame;
            }

            detached.push(bufferFrame);
            while (queue.size() > 1) {
                AVFrame* skippedFrame = queue.front();
                queue.pop();
                if (!queuePushTimes.empty()) {
                    queuePushTimes.pop();
                }
                detached.push(skippedFrame);
                framesDroppedStat++;
                pacingSkipStat++;
            }

            bufferFrame = queue.front();
            queue.pop();
            if (!queuePushTimes.empty()) {
                recordQueueWaitLocked(queuePushTimes.front(), now);
                queuePushTimes.pop();
            }

            if (consumed) {
                *consumed = true;
            }
            localClockPacedFrameStat++;
            countPresentedLocked(bufferFrame, now);
            lastLowLatencyPop = entryNow;
            result = bufferFrame;
        } else {
            pushesSincePop = 0;

            if (!drawClockStarted) {
                lastDraw = now;
                drawClockStarted = true;
            } else {
                const auto drawInterval =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(now - lastDraw);
                lastDraw = now;

                // App suspension and debugger pauses must not turn into a large burst
                // of overdue video frames when drawing resumes.
                if (drawInterval <= std::chrono::nanoseconds::zero() ||
                    drawInterval > std::chrono::milliseconds(250)) {
                    averageDrawInterval = std::chrono::nanoseconds::zero();
                    frameCredit = 0.0;
                    playoutResyncNeeded = true;
                } else if (averageDrawInterval == std::chrono::nanoseconds::zero()) {
                    averageDrawInterval = drawInterval;
                } else {
                    averageDrawInterval =
                        (averageDrawInterval * 15 + drawInterval) / 16;
                }
            }

            if (startupBuffering && queue.size() <= targetBufferedFrames) {
                if (bufferFrame) {
                    fakeFrameUsedStat++;
                    rebufferHoldStat++;
                }
                return bufferFrame;
            }

            if (startupBuffering) {
                // Establish a small jitter reserve once at startup. Rebuilding the
                // whole reserve after every ordinary miss batches a variable-rate
                // source into visible freeze-and-catch-up cycles.
                startupBuffering = false;
                frameCredit = 0.0;
                playoutResyncNeeded = true;
            }

            size_t dueFrames = 0;
            const bool backlogResync = limit > 0 && queue.size() >= limit;
            if ((playoutResyncNeeded || backlogResync) && !queue.empty()) {
                // Resume immediately after a real miss. If latency has reached the
                // hard limit, discard the stale backlog once instead of repeatedly
                // overflowing the oldest frame while playback remains frozen.
                trimToPlayoutWindowLocked(detached);
                if (backlogResync) {
                    resetArrivalRateEstimatorLocked();
                }
                playoutResyncNeeded = false;
                frameCredit = 0.0;
                playoutResyncStat++;
                dueFrames = 1;
            } else if (arrivalRateSamples == 0 ||
                       adaptiveFrameInterval <= std::chrono::nanoseconds::zero() ||
                       averageDrawInterval <= std::chrono::nanoseconds::zero()) {
                // During the short measurement warm-up, consume only above the jitter
                // reserve. This follows arrivals without assuming configured FPS is
                // the FPS the host is actually producing.
                dueFrames = queue.size() > targetBufferedFrames ? 1 : 0;
            } else if (adaptiveFrameInterval > std::chrono::nanoseconds::zero() &&
                       averageDrawInterval > std::chrono::nanoseconds::zero()) {
                const double baseFramesPerDraw =
                    static_cast<double>(averageDrawInterval.count()) /
                    static_cast<double>(adaptiveFrameInterval.count());
                const double desiredDepth =
                    static_cast<double>(targetBufferedFrames + 1);
                const double depthError =
                    static_cast<double>(queue.size()) - desiredDepth;
                const double occupancyCorrection = std::clamp(
                    depthError * kOccupancyCorrectionPerFrame,
                    -kMaximumOccupancyCorrection, kMaximumOccupancyCorrection);
                const double framesPerDraw =
                    std::max(0.0, baseFramesPerDraw + occupancyCorrection);

                if (baseFramesPerDraw >= 0.98 && baseFramesPerDraw <= 1.02 &&
                    depthError == 0.0) {
                    frameCredit = 0.0;
                    dueFrames = 1;
                } else {
                    frameCredit += framesPerDraw;
                    const size_t wholeFrames = static_cast<size_t>(frameCredit);
                    frameCredit -= static_cast<double>(wholeFrames);
                    dueFrames = std::min(wholeFrames, limit);
                }
            }

            if (dueFrames == 0) {
                scheduledHoldStat++;
                return bufferFrame;
            }

            if (queue.empty()) {
                if (bufferFrame) {
                    fakeFrameUsedStat++;
                    emptyQueueStat++;
                }
                frameCredit = 0.0;
                playoutResyncNeeded = true;
                // The measured cadence may now be too high because the host FPS fell.
                // Relearn it from fresh arrivals while occupancy pacing protects the
                // jitter reserve, rather than causing repeated underflow/resume cycles.
                resetArrivalRateEstimatorLocked();
                return bufferFrame;
            }

            const size_t consumeCount = std::min(queue.size(), dueFrames);

            detached.push(bufferFrame);
            for (size_t i = 0; i < consumeCount; i++) {
                AVFrame* item = queue.front();
                queue.pop();
                std::chrono::steady_clock::time_point pushTime{};
                if (!queuePushTimes.empty()) {
                    pushTime = queuePushTimes.front();
                    queuePushTimes.pop();
                }

                if (i + 1 < consumeCount) {
                    detached.push(item);
                    framesDroppedStat++;
                    pacingSkipStat++;
                } else {
                    bufferFrame = item;
                    if (pushTime != std::chrono::steady_clock::time_point{}) {
                        recordQueueWaitLocked(pushTime, now);
                    }
                }
            }

            if (consumed) {
                *consumed = true;
            }
            localClockPacedFrameStat++;
            countPresentedLocked(bufferFrame, now);
            result = bufferFrame;
        }
    }

    unrefAndReturnFrames(detached);
    return result;
}

AVFrame* AVFrameQueue::acquireWriteFrame() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return acquireFrameLocked();
}

void AVFrameQueue::recycleWriteFrame(AVFrame*& frame) {
    if (!frame) {
        return;
    }
    av_frame_unref(frame);
    std::lock_guard<std::mutex> lock(m_mutex);
    freeQueue.push(frame);
    frame = nullptr;
}

void AVFrameQueue::configure(
    size_t queueLimit, int configuredStreamFps, bool transferOwnershipEnabled, size_t capacityLimit) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const size_t configuredDepth = std::max<size_t>(queueLimit, 1);
    configuredCapacityLimit = capacityLimit;
    lowLatencyMode = configuredDepth <= 1;
    transferOwnership = transferOwnershipEnabled;
    streamFps = configuredStreamFps;
    adaptiveFrameInterval = std::chrono::nanoseconds::zero();
    drawClockStarted = false;
    lastLowLatencyPop = {};
    averageDrawInterval = std::chrono::nanoseconds::zero();
    jitCatchStat = 0;
    jitTimeoutStat = 0;
    vsyncSlipStat = 0;
    avgQueueWaitMs = 0.0;
    hasQueueWaitSample = false;
    lastPopTimestamp = {};
    drawWindowStart = {};
    drawWindowSumMs = 0.0;
    drawWindowCount = 0;
    drawWindowMaxMs = 0.0;
    lastAvgDrawIntervalMs = 0.0;
    lastMaxDrawIntervalMs = 0.0;
    arrivalClockStarted = false;
    arrivalWindowFrames = 0;
    arrivalRateSamples = 0;
    estimatedSourceFps = 0.0;
    frameCredit = 0.0;

    if (lowLatencyMode) {
        limit = 1;
        targetBufferedFrames = 0;
        startupBuffering = false;
        playoutResyncNeeded = false;
    } else {
        limit = capacityFor(configuredDepth);
        if (capacityLimit)
            limit = std::min(limit, capacityLimit);
        targetBufferedFrames =
            configuredDepth > 1 ? std::min<size_t>(configuredDepth - 1, 2) : 0;
        targetBufferedFrames = std::min(targetBufferedFrames, limit - 1);
        startupBuffering = true;
        playoutResyncNeeded = true;
    }
}

void AVFrameQueue::setLowLatencyMode(bool enabled) {
    bool shouldNotify = false;
    DetachedFrames detached;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (lowLatencyMode == enabled) {
            return;
        }

        lowLatencyMode = enabled;
        lastLowLatencyPop = {};
        frameCredit = 0.0;
        if (lowLatencyMode) {
            limit = 1;
            targetBufferedFrames = 0;
            startupBuffering = false;
            playoutResyncNeeded = false;
            while (queue.size() > 1) {
                AVFrame* droppedFrame = queue.front();
                queue.pop();
                if (!queuePushTimes.empty()) {
                    queuePushTimes.pop();
                }
                detached.push(droppedFrame);
                framesDroppedStat++;
                pacingSkipStat++;
            }
        } else {
            limit = capacityFor(kSmoothQueueSize);
            if (configuredCapacityLimit) {
                limit = std::min(limit, configuredCapacityLimit);
            }
            targetBufferedFrames = std::min<size_t>(kSmoothQueueSize - 1, limit - 1);
            drawClockStarted = false;
            averageDrawInterval = std::chrono::nanoseconds::zero();
            startupBuffering = true;
            playoutResyncNeeded = true;
            resetArrivalRateEstimatorLocked();
        }
        shouldNotify = m_waitingForFrame;
    }

    if (shouldNotify) {
        m_frameReadyCv.notify_all();
    }
    unrefAndReturnFrames(detached);
}

bool AVFrameQueue::isLowLatencyMode() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return lowLatencyMode;
}

void AVFrameQueue::setVsyncEnabled(bool enabled) {
    bool shouldNotify = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (vsyncEnabled == enabled) {
            return;
        }
        vsyncEnabled = enabled;
        shouldNotify = m_waitingForFrame;
    }
    if (shouldNotify) {
        m_frameReadyCv.notify_all();
    }
}

bool AVFrameQueue::isVsyncEnabled() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return vsyncEnabled;
}

size_t AVFrameQueue::size() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return queue.size();
}

size_t AVFrameQueue::targetDepth() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return targetBufferedFrames;
}

size_t AVFrameQueue::capacity() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return limit;
}

size_t AVFrameQueue::getFakeFrameUsage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return fakeFrameUsedStat;
}

size_t AVFrameQueue::getFramesDropStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return framesDroppedStat;
}

size_t AVFrameQueue::getEmptyQueueStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return emptyQueueStat;
}

size_t AVFrameQueue::getRebufferHoldStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return rebufferHoldStat;
}

size_t AVFrameQueue::getOverflowDropStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return overflowDropStat;
}

size_t AVFrameQueue::getPacingSkipStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return pacingSkipStat;
}

size_t AVFrameQueue::getScheduledHoldStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return scheduledHoldStat;
}

size_t AVFrameQueue::getMaxPushBurstStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return maxPushBurstStat;
}

size_t AVFrameQueue::getLocalClockPacedFrameStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return localClockPacedFrameStat;
}

size_t AVFrameQueue::getPlayoutResyncStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return playoutResyncStat;
}

double AVFrameQueue::getEstimatedSourceFps() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return estimatedSourceFps;
}

double AVFrameQueue::getAverageQueueWaitMs() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return avgQueueWaitMs;
}

double AVFrameQueue::getAverageDrawIntervalMs() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (lastAvgDrawIntervalMs > 0.0) {
        return lastAvgDrawIntervalMs;
    }
    return drawWindowCount > 0 ? (drawWindowSumMs / static_cast<double>(drawWindowCount)) : 0.0;
}

double AVFrameQueue::getMaxDrawIntervalMs() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (lastMaxDrawIntervalMs > 0.0) {
        return lastMaxDrawIntervalMs;
    }
    return drawWindowMaxMs;
}

size_t AVFrameQueue::getJitCatchStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return jitCatchStat;
}

size_t AVFrameQueue::getJitTimeoutStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return jitTimeoutStat;
}

size_t AVFrameQueue::getVsyncSlipStat() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return vsyncSlipStat;
}

AVFrameHolderStatsSnapshot AVFrameQueue::getStatsSnapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    AVFrameHolderStatsSnapshot snap;
    snap.lowLatencyMode = lowLatencyMode;
    snap.vsyncEnabled = vsyncEnabled;
    snap.fakeFrameStat = fakeFrameUsedStat;
    snap.frameDropStat = framesDroppedStat;
    snap.queueEmptyStat = emptyQueueStat;
    snap.rebufferHoldStat = rebufferHoldStat;
    snap.overflowDropStat = overflowDropStat;
    snap.pacingSkipStat = pacingSkipStat;
    snap.scheduledHoldStat = scheduledHoldStat;
    snap.localClockPacedFrameStat = localClockPacedFrameStat;
    snap.playoutResyncStat = playoutResyncStat;
    snap.estimatedSourceFps = estimatedSourceFps;
    snap.maxPushBurstStat = maxPushBurstStat;
    snap.queueSize = queue.size();
    snap.targetDepth = targetBufferedFrames;
    snap.capacity = limit;
    snap.avgQueueWaitMs = avgQueueWaitMs;
    snap.avgDrawIntervalMs =
        lastAvgDrawIntervalMs > 0.0
            ? lastAvgDrawIntervalMs
            : (drawWindowCount > 0
                   ? (drawWindowSumMs / static_cast<double>(drawWindowCount))
                   : 0.0);
    snap.maxDrawIntervalMs =
        lastMaxDrawIntervalMs > 0.0 ? lastMaxDrawIntervalMs : drawWindowMaxMs;
    snap.jitCatchStat = jitCatchStat;
    snap.jitTimeoutStat = jitTimeoutStat;
    snap.vsyncSlipStat = vsyncSlipStat;
    return snap;
}

AVFrame* AVFrameQueue::acquireFrameLocked() {
    if (!freeQueue.empty()) {
        AVFrame* frame = freeQueue.front();
        freeQueue.pop();
        return frame;
    }

    return av_frame_alloc();
}

bool AVFrameQueue::pushTransferredLocked(AVFrame* item, bool& shouldNotify, DetachedFrames& detached) {
    if (!item) {
        return false;
    }

    const auto pushNow = std::chrono::steady_clock::now();
    queue.push(item);
    queuePushTimes.push(pushNow);
    pushesSincePop++;
    maxPushBurstStat = std::max(maxPushBurstStat, pushesSincePop);

    if (lowLatencyMode) {
        // Cap backlog strictly to 1 newest frame so superseded intermediate
        // frames during Wi-Fi bursts are recycled back to NVDEC immediately.
        while (queue.size() > 1) {
            AVFrame* droppedFrame = queue.front();
            queue.pop();
            if (!queuePushTimes.empty()) {
                queuePushTimes.pop();
            }
            detached.push(droppedFrame);
            framesDroppedStat++;
            overflowDropStat++;
        }
        shouldNotify = m_waitingForFrame;
        return true;
    }

    recordArrivalLocked(pushNow);

    if (queue.size() > limit) {
        const size_t keepFrames = targetBufferedFrames + 1;
        while (queue.size() > keepFrames) {
            AVFrame* droppedFrame = queue.front();
            queue.pop();
            if (!queuePushTimes.empty()) {
                queuePushTimes.pop();
            }
            detached.push(droppedFrame);
            framesDroppedStat++;
            overflowDropStat++;
        }
        resetArrivalRateEstimatorLocked();
        playoutResyncNeeded = true;
    }

    return true;
}

void AVFrameQueue::unrefAndReturnFrames(DetachedFrames& detached) {
    if (detached.empty()) {
        return;
    }

    for (size_t i = 0; i < detached.inlineCount; ++i) {
        if (detached.inlineBuf[i]) {
            av_frame_unref(detached.inlineBuf[i]);
        }
    }
    for (AVFrame* frame : detached.overflow) {
        if (frame) {
            av_frame_unref(frame);
        }
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (size_t i = 0; i < detached.inlineCount; ++i) {
        if (detached.inlineBuf[i]) {
            freeQueue.push(detached.inlineBuf[i]);
            detached.inlineBuf[i] = nullptr;
        }
    }
    detached.inlineCount = 0;
    for (AVFrame* frame : detached.overflow) {
        if (frame) {
            freeQueue.push(frame);
        }
    }
    detached.overflow.clear();
}

void AVFrameQueue::recordArrivalLocked(
    std::chrono::steady_clock::time_point now) {
    if (!arrivalClockStarted) {
        arrivalClockStarted = true;
        arrivalWindowStart = now;
        lastArrival = now;
        arrivalWindowFrames = 1;
        return;
    }

    if (now - lastArrival > kArrivalRateResetGap) {
        // Do not interpret a network pause or app suspension as a permanent
        // low source rate. Start a fresh window when frames resume.
        arrivalWindowStart = now;
        lastArrival = now;
        arrivalWindowFrames = 1;
        return;
    }

    lastArrival = now;
    arrivalWindowFrames++;
    const auto elapsed = now - arrivalWindowStart;
    if (elapsed < kArrivalRateWindow) {
        return;
    }

    if (arrivalWindowFrames > 1) {
        const double elapsedSeconds =
            std::chrono::duration<double>(elapsed).count();
        double sampleFps =
            static_cast<double>(arrivalWindowFrames - 1) / elapsedSeconds;
        const double maximumFps =
            streamFps > 0 ? static_cast<double>(streamFps) : 240.0;
        sampleFps = std::clamp(sampleFps, 1.0, maximumFps);

        if (arrivalRateSamples == 0) {
            estimatedSourceFps = sampleFps;
        } else {
            // The quarter-second sample ignores short decoder bursts. The EMA
            // follows sustained FPS changes without making network jitter a
            // new presentation cadence every window.
            estimatedSourceFps =
                estimatedSourceFps * (1.0 - kArrivalRateSmoothing) +
                sampleFps * kArrivalRateSmoothing;
        }
        arrivalRateSamples++;
        adaptiveFrameInterval = std::chrono::nanoseconds(
            static_cast<int64_t>(1000000000.0 / estimatedSourceFps));
    }

    arrivalWindowStart = now;
    arrivalWindowFrames = 1;
}

void AVFrameQueue::resetArrivalRateEstimatorLocked() {
    arrivalClockStarted = false;
    arrivalWindowFrames = 0;
    arrivalRateSamples = 0;
    estimatedSourceFps = 0.0;
    adaptiveFrameInterval = std::chrono::nanoseconds::zero();
}

void AVFrameQueue::trimToPlayoutWindowLocked(DetachedFrames& detached) {
    const size_t keepFrames = targetBufferedFrames + 1;
    while (queue.size() > keepFrames) {
        AVFrame* droppedFrame = queue.front();
        queue.pop();
        if (!queuePushTimes.empty()) {
            queuePushTimes.pop();
        }
        detached.push(droppedFrame);
        framesDroppedStat++;
        pacingSkipStat++;
    }
}

void AVFrameQueue::recordArrival(int64_t pts, std::chrono::steady_clock::time_point arrival) {
    std::lock_guard<std::mutex> lock(m_mutex);
    arrivals[nextArrival] = {pts, arrival};
    nextArrival = (nextArrival + 1) & (arrivals.size() - 1);
}

FrameCounter AVFrameQueue::frameCounter() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return lastFrameCounter;
}

void AVFrameQueue::updateFrameCounterLocked(std::chrono::steady_clock::time_point now) {
    if (counterStart == std::chrono::steady_clock::time_point{}) {
        counterStart = now;
        counterSkippedBase = framesDroppedStat;
        return;
    }
    if (now - counterStart < std::chrono::seconds(1)) {
        return;
    }

    lastFrameCounter.second++;
    lastFrameCounter.presented = counterPresented;
    lastFrameCounter.skipped = framesDroppedStat - counterSkippedBase;
    if (counterLatencySamples > 0) {
        lastFrameCounter.latencyMs =
            std::chrono::duration<double, std::milli>(counterLatency).count() / counterLatencySamples;
    }

    counterStart = now;
    counterPresented = 0;
    counterSkippedBase = framesDroppedStat;
    counterLatency = std::chrono::nanoseconds::zero();
    counterLatencySamples = 0;
}

void AVFrameQueue::updateDrawIntervalWindowLocked(std::chrono::steady_clock::time_point now) {
    if (lastPopTimestamp == std::chrono::steady_clock::time_point{}) {
        lastPopTimestamp = now;
        drawWindowStart = now;
        return;
    }

    const double intervalMs =
        std::chrono::duration<double, std::milli>(now - lastPopTimestamp).count();
    lastPopTimestamp = now;

    if (intervalMs > 0.0 && intervalMs <= 250.0) {
        drawWindowSumMs += intervalMs;
        drawWindowCount++;
        if (intervalMs > drawWindowMaxMs) {
            drawWindowMaxMs = intervalMs;
        }
    }

    if (now - drawWindowStart >= std::chrono::seconds(1)) {
        if (drawWindowCount > 0) {
            lastAvgDrawIntervalMs =
                drawWindowSumMs / static_cast<double>(drawWindowCount);
            lastMaxDrawIntervalMs = drawWindowMaxMs;
        }
        drawWindowStart = now;
        drawWindowSumMs = 0.0;
        drawWindowCount = 0;
        drawWindowMaxMs = 0.0;
    }
}

void AVFrameQueue::recordQueueWaitLocked(std::chrono::steady_clock::time_point pushTime,
                                         std::chrono::steady_clock::time_point popTime) {
    if (popTime < pushTime) {
        return;
    }
    const double waitMs =
        std::chrono::duration<double, std::milli>(popTime - pushTime).count();
    if (!hasQueueWaitSample) {
        avgQueueWaitMs = waitMs;
        hasQueueWaitSample = true;
    } else {
        avgQueueWaitMs = avgQueueWaitMs * 0.85 + waitMs * 0.15;
    }
}

void AVFrameQueue::countPresentedLocked(const AVFrame* frame, std::chrono::steady_clock::time_point now) {
    counterPresented++;
    const size_t mask = arrivals.size() - 1;
    for (size_t offset = 1; offset <= arrivals.size(); ++offset) {
        auto& arrival = arrivals[(nextArrival - offset) & mask];
        if (arrival.pts == frame->pts && arrival.time != std::chrono::steady_clock::time_point{}) {
            counterLatency += now - arrival.time;
            counterLatencySamples++;
            arrival = {};
            break;
        }
    }
}

void AVFrameQueue::cleanup() {
    AVFrame* detachedBufferFrame = nullptr;
    std::queue<AVFrame*> detachedQueue;
    std::queue<AVFrame*> detachedFreeQueue;
    bool shouldNotify = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        arrivals = {};
        nextArrival = 0;
        counterStart = {};
        counterPresented = 0;
        counterSkippedBase = 0;
        counterLatency = std::chrono::nanoseconds::zero();
        counterLatencySamples = 0;
        lastFrameCounter = {};
        fakeFrameUsedStat = 0;
        framesDroppedStat = 0;
        emptyQueueStat = 0;
        rebufferHoldStat = 0;
        overflowDropStat = 0;
        pacingSkipStat = 0;
        scheduledHoldStat = 0;
        pushesSincePop = 0;
        maxPushBurstStat = 0;
        localClockPacedFrameStat = 0;
        playoutResyncStat = 0;
        jitCatchStat = 0;
        jitTimeoutStat = 0;
        vsyncSlipStat = 0;
        avgQueueWaitMs = 0.0;
        hasQueueWaitSample = false;
        lastPopTimestamp = {};
        drawWindowStart = {};
        drawWindowSumMs = 0.0;
        drawWindowCount = 0;
        drawWindowMaxMs = 0.0;
        lastAvgDrawIntervalMs = 0.0;
        lastMaxDrawIntervalMs = 0.0;
        drawClockStarted = false;
        lastLowLatencyPop = {};
        averageDrawInterval = std::chrono::nanoseconds::zero();
        arrivalClockStarted = false;
        arrivalWindowFrames = 0;
        arrivalRateSamples = 0;
        estimatedSourceFps = 0.0;
        adaptiveFrameInterval = std::chrono::nanoseconds::zero();
        frameCredit = 0.0;
        startupBuffering = !lowLatencyMode;
        playoutResyncNeeded = !lowLatencyMode;

        detachedBufferFrame = bufferFrame;
        bufferFrame = nullptr;
        std::swap(detachedQueue, queue);
        std::swap(detachedFreeQueue, freeQueue);
        queuePushTimes = {};
        shouldNotify = m_waitingForFrame;
    }

    if (shouldNotify) {
        m_frameReadyCv.notify_all();
    }
    if (detachedBufferFrame) {
        av_frame_free(&detachedBufferFrame);
    }
    freeFrameQueue(detachedQueue);
    freeFrameQueue(detachedFreeQueue);
}
