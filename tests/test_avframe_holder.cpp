// Host C++ unit test for Switch 1 AVFrameQueue (Ultra-Low-Latency & Smooth modes).
// Build: g++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp/src/streaming tests/test_avframe_holder.cpp -o test_avframe_holder

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

// Minimal FFmpeg AVFrame stub tracking allocations and active hardware buffer refs
// so we verify zero leaks and immediate release of superseded frames.
struct AVFrame {
    int64_t pts = 0;
    bool hasRef = false;
};

static std::atomic<int> g_liveFrames{0};
static std::atomic<int> g_activeRefs{0};

static AVFrame* av_frame_alloc() {
    g_liveFrames.fetch_add(1, std::memory_order_relaxed);
    return new AVFrame{};
}

static void av_frame_unref(AVFrame* frame) {
    if (frame && frame->hasRef) {
        frame->hasRef = false;
        g_activeRefs.fetch_sub(1, std::memory_order_relaxed);
    }
    if (frame) {
        frame->pts = 0;
    }
}

static void av_frame_free(AVFrame** frame) {
    if (!frame || !*frame) {
        return;
    }
    av_frame_unref(*frame);
    delete *frame;
    *frame = nullptr;
    g_liveFrames.fetch_sub(1, std::memory_order_relaxed);
}

static int av_frame_ref(AVFrame* dst, const AVFrame* src) {
    if (!dst || !src) {
        return -1;
    }
    av_frame_unref(dst);
    dst->pts = src->pts;
    dst->hasRef = true;
    g_activeRefs.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

#define AVFRAME_HOLDER_TEST_STUBS 1
#include "AVFrameHolder.cpp"

static void markDecoded(AVFrame* frame, int64_t pts) {
    assert(frame != nullptr);
    assert(!frame->hasRef);
    frame->pts = pts;
    frame->hasRef = true;
    g_activeRefs.fetch_add(1, std::memory_order_relaxed);
}

static void testUltraLowLatencyBurstAndImmediatePresent() {
    AVFrameQueue q;
    q.configure(1, 60, true);
    assert(q.isLowLatencyMode());
    assert(q.capacity() == 1);
    assert(q.targetDepth() == 0);

    // Empty pop before any frame arrives returns nullptr without fake-frame count.
    bool consumed = true;
    assert(q.pop(&consumed) == nullptr);
    assert(!consumed);
    assert(q.getFakeFrameUsage() == 0);
    assert(q.getEmptyQueueStat() == 0);

    // First frame arrives -> presented immediately (zero startup buffering hold).
    AVFrame* f1 = q.acquireWriteFrame();
    markDecoded(f1, 100);
    assert(q.pushTransferred(f1));
    assert(q.size() == 1);
    assert(g_activeRefs.load() == 1);

    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr);
    assert(consumed);
    assert(out->pts == 100);
    assert(q.size() == 0);
    assert(g_activeRefs.load() == 1); // bufferFrame holds frame 100

    // Wi-Fi burst: 5 frames arrive before the next VSync.
    // Backlog must stay capped at 1, dropping 4 superseded frames immediately
    // and releasing their hardware refs back to the decoder pool.
    for (int64_t pts = 200; pts <= 600; pts += 100) {
        AVFrame* f = q.acquireWriteFrame();
        markDecoded(f, pts);
        assert(q.pushTransferred(f));
        assert(q.size() == 1);
        // At most 2 active refs: 1 displayed bufferFrame + 1 queued newest frame.
        assert(g_activeRefs.load() == 2);
    }

    assert(q.getFramesDropStat() == 4);
    assert(q.getOverflowDropStat() == 4);
    assert(q.getMaxPushBurstStat() == 5);

    // Next VSync pops newest frame (pts 600) immediately.
    out = q.pop(&consumed);
    assert(out != nullptr);
    assert(consumed);
    assert(out->pts == 600);
    assert(q.size() == 0);
    assert(g_activeRefs.load() == 1);

    // VSync with no new frame re-displays previous bufferFrame cleanly.
    out = q.pop(&consumed);
    assert(out != nullptr);
    assert(!consumed);
    assert(out->pts == 600);
    assert(q.getEmptyQueueStat() == 1);
    assert(q.getFakeFrameUsage() == 1);

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testUltraLowLatencyNonTransferPush() {
    AVFrameQueue q;
    q.configure(1, 60, false);
    assert(q.isLowLatencyMode());

    AVFrame src1{10, false};
    AVFrame src2{20, false};
    AVFrame src3{30, false};

    assert(q.push(&src1));
    assert(q.push(&src2));
    assert(q.push(&src3));
    assert(q.size() == 1);
    assert(q.getFramesDropStat() == 2);
    assert(g_activeRefs.load() == 1);

    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 30);

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testSmoothBufferedMode() {
    AVFrameQueue q;
    q.configure(3, 60, true);
    assert(!q.isLowLatencyMode());
    assert(q.targetDepth() == 2);
    assert(q.capacity() == AVFrameQueue::capacityFor(3));
    assert(q.capacity() == 8);

    // Push 2 frames: still below startup reserve (> targetDepth == 2), so pop holds.
    for (int64_t pts : {10, 20}) {
        AVFrame* f = q.acquireWriteFrame();
        markDecoded(f, pts);
        assert(q.pushTransferred(f));
    }
    assert(q.size() == 2);

    bool consumed = true;
    assert(q.pop(&consumed) == nullptr);
    assert(!consumed);
    assert(q.size() == 2);

    // Push 3rd frame: now queue.size() == 3 > 2, so startup reserve is satisfied
    // and oldest frame (pts 10) is presented in FIFO order.
    {
        AVFrame* f = q.acquireWriteFrame();
        markDecoded(f, 30);
        assert(q.pushTransferred(f));
    }
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 10);
    assert(q.size() == 2);

    // Overflow burst: push 10 frames (total 12 > limit 8).
    // Queue trims oldest down to targetBufferedFrames + 1 (3 newest frames).
    for (int64_t pts = 40; pts <= 130; pts += 10) {
        AVFrame* f = q.acquireWriteFrame();
        markDecoded(f, pts);
        assert(q.pushTransferred(f));
    }
    assert(q.size() <= q.capacity());
    assert(q.getOverflowDropStat() > 0);

    // Next pop after overflow resyncs and consumes in order.
    out = q.pop(&consumed);
    assert(out != nullptr && consumed);
    assert(out->pts >= 100);

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testLiveModeSwitch() {
    AVFrameQueue q;
    q.configure(3, 60, true);
    assert(!q.isLowLatencyMode());

    for (int64_t pts : {1, 2, 3}) {
        AVFrame* f = q.acquireWriteFrame();
        markDecoded(f, pts);
        assert(q.pushTransferred(f));
    }
    assert(q.size() == 3);

    // Switching live to Ultra-Low-Latency immediately trims to newest frame (pts 3).
    q.setLowLatencyMode(true);
    assert(q.isLowLatencyMode());
    assert(q.size() == 1);
    assert(q.capacity() == 1);
    assert(q.getPacingSkipStat() == 2);

    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 3);

    // Switch back to Smooth mode.
    q.setLowLatencyMode(false);
    assert(!q.isLowLatencyMode());
    assert(q.targetDepth() == 2);
    assert(q.capacity() == 8);

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testConcurrentProducerConsumerUltraLowLatency() {
    AVFrameQueue q;
    q.configure(1, 60, true);

    std::atomic<bool> done{false};
    constexpr int kTotalFrames = 2000;

    std::thread producer([&]() {
        for (int i = 1; i <= kTotalFrames; ++i) {
            AVFrame* f = q.acquireWriteFrame();
            markDecoded(f, i);
            assert(q.pushTransferred(f));
            assert(q.size() <= 1);
        }
        done.store(true, std::memory_order_release);
    });

    int64_t lastPts = 0;
    size_t consumedCount = 0;
    while (!done.load(std::memory_order_acquire) || q.size() > 0) {
        bool consumed = false;
        AVFrame* f = q.pop(&consumed);
        if (consumed) {
            assert(f != nullptr);
            assert(f->pts > lastPts);
            lastPts = f->pts;
            consumedCount++;
        }
    }

    producer.join();
    assert(consumedCount > 0);
    assert(lastPts == kTotalFrames);
    assert(consumedCount + q.getFramesDropStat() == static_cast<size_t>(kTotalFrames));

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testPushTransferredAndAcquireAndArrivalLookup() {
    AVFrameQueue q;
    q.configure(1, 60, true);

    AVFrame* staging = q.acquireWriteFrame();
    assert(staging != nullptr);
    const auto now = std::chrono::steady_clock::now();

    for (int64_t pts = 1; pts <= 10; ++pts) {
        q.recordArrival(pts, now - std::chrono::milliseconds(5));
        markDecoded(staging, pts);
        staging = q.pushTransferredAndAcquire(staging);
        assert(staging != nullptr);
        assert(!staging->hasRef);
        assert(q.size() == 1);

        bool consumed = false;
        AVFrame* out = q.pop(&consumed);
        assert(out != nullptr && consumed && out->pts == pts);
    }

    q.recycleWriteFrame(staging);
    assert(staging == nullptr);
    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testUltraLowLatencyJitMicroWait() {
    AVFrameQueue q;
    q.configure(1, 60, true);

    // Seed bufferFrame so JIT micro-wait is active on empty queue.
    AVFrame* f1 = q.acquireWriteFrame();
    markDecoded(f1, 100);
    assert(q.pushTransferred(f1));
    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 100);

    // 1. Producer pushes a frame shortly after pop() starts waiting -> wakes immediately.
    // Use a short steady_clock spin instead of sleep_for(1ms) because Windows'
    // default timer tick is 15.6 ms, which would outlast the 3 ms wait window.
    std::atomic<bool> startProducer{false};
    std::thread producer([&]() {
        while (!startProducer.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::microseconds(500);
        while (std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        AVFrame* f2 = q.acquireWriteFrame();
        markDecoded(f2, 200);
        assert(q.pushTransferred(f2));
    });

    startProducer.store(true, std::memory_order_release);
    out = q.pop(&consumed);
    producer.join();
    assert(out != nullptr && consumed && out->pts == 200);
    assert(q.getEmptyQueueStat() == 0);
    assert(q.getJitCatchStat() == 1);
    assert(q.getJitTimeoutStat() == 0);
    assert(q.getAverageQueueWaitMs() >= 0.0);

    // 2. No frame arrives -> times out cleanly (~5 ms) and returns stale bufferFrame.
    out = q.pop(&consumed);
    assert(out != nullptr && !consumed && out->pts == 200);
    assert(q.getEmptyQueueStat() == 1);
    assert(q.getFakeFrameUsage() == 1);
    assert(q.getJitTimeoutStat() == 1);

    // 3. Hysteresis-guarded stale-frame catch: seed a fresh pop so
    // lastLowLatencyPop is now, push a frame and let it age >=12 ms (12.5 ms),
    // then push a fresher frame 1.5 ms into pop() (within the 2.5 ms window) ->
    // fresher frame supersedes the stale one and collapses qwait to <2 ms.
    {
        AVFrame* seed = q.acquireWriteFrame();
        markDecoded(seed, 250);
        assert(q.pushTransferred(seed));
        out = q.pop(&consumed);
        assert(out != nullptr && consumed && out->pts == 250);

        AVFrame* stale = q.acquireWriteFrame();
        markDecoded(stale, 300);
        assert(q.pushTransferred(stale));

        const auto ageDeadline =
            std::chrono::steady_clock::now() + std::chrono::microseconds(12500);
        while (std::chrono::steady_clock::now() < ageDeadline) {
            std::this_thread::yield();
        }

        std::atomic<bool> startFresh{false};
        std::thread freshProducer([&]() {
            while (!startFresh.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            const auto d =
                std::chrono::steady_clock::now() + std::chrono::microseconds(1500);
            while (std::chrono::steady_clock::now() < d) {
                std::this_thread::yield();
            }
            AVFrame* fresh = q.acquireWriteFrame();
            markDecoded(fresh, 400);
            assert(q.pushTransferred(fresh));
        });

        startFresh.store(true, std::memory_order_release);
        out = q.pop(&consumed);
        freshProducer.join();
        assert(out != nullptr && consumed && out->pts == 400);
        assert(q.getJitCatchStat() == 2);
        assert(q.getAverageQueueWaitMs() < 2.0);
    }

    // 4. VSync-slip guard: if >18 ms elapsed since lastLowLatencyPop, skip the
    // JIT wait completely (0 ms wait) so the swapchain catches up.
    std::this_thread::sleep_for(std::chrono::milliseconds(22));
    const auto slipStart = std::chrono::steady_clock::now();
    out = q.pop(&consumed);
    const auto slipElapsed = std::chrono::steady_clock::now() - slipStart;
    assert(out != nullptr && !consumed && out->pts == 400);
    assert(slipElapsed < std::chrono::milliseconds(3));
    assert(q.getEmptyQueueStat() == 2);
    assert(q.getVsyncSlipStat() == 1);
    assert(q.getAverageDrawIntervalMs() > 0.0);
    assert(q.getMaxDrawIntervalMs() >= 18.0);

    q.cleanup();
    assert(q.getJitCatchStat() == 0);
    assert(q.getJitTimeoutStat() == 0);
    assert(q.getVsyncSlipStat() == 0);
    assert(q.getAverageQueueWaitMs() == 0.0);
    assert(q.getAverageDrawIntervalMs() == 0.0);
    assert(q.getMaxDrawIntervalMs() == 0.0);
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testUltraLowLatencyVsyncOffFrameDriven() {
    AVFrameQueue q;
    q.configure(1, 60, true);
    assert(q.isVsyncEnabled());
    q.setVsyncEnabled(false);
    assert(!q.isVsyncEnabled());

    // Seed bufferFrame.
    AVFrame* f1 = q.acquireWriteFrame();
    markDecoded(f1, 100);
    assert(q.pushTransferred(f1));
    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 100);

    // 1. Frame pushed after ~3 ms wakes pop() immediately with zero VSync slips.
    std::atomic<bool> startProducer{false};
    std::thread producer([&]() {
        while (!startProducer.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        const auto d =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
        while (std::chrono::steady_clock::now() < d) {
            std::this_thread::yield();
        }
        AVFrame* f2 = q.acquireWriteFrame();
        markDecoded(f2, 200);
        assert(q.pushTransferred(f2));
    });

    startProducer.store(true, std::memory_order_release);
    out = q.pop(&consumed);
    producer.join();
    assert(out != nullptr && consumed && out->pts == 200);
    assert(q.getJitCatchStat() >= 1);
    assert(q.getVsyncSlipStat() == 0);

    // 2. Empty queue times out cleanly after ~20 ms without spinning.
    const auto t0 = std::chrono::steady_clock::now();
    out = q.pop(&consumed);
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    assert(out != nullptr && !consumed && out->pts == 200);
    assert(elapsed >= std::chrono::milliseconds(14));
    assert(q.getJitTimeoutStat() >= 1);
    assert(q.getVsyncSlipStat() == 0);

    // vsyncEnabled is preserved across cleanup() and configure().
    q.cleanup();
    assert(!q.isVsyncEnabled());
    q.configure(1, 60, true);
    assert(!q.isVsyncEnabled());
    q.setVsyncEnabled(true);
    assert(q.isVsyncEnabled());
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testStatsSnapshot() {
    AVFrameQueue q;
    q.configure(1, 60, true);
    q.setVsyncEnabled(false);

    AVFrame* f1 = q.acquireWriteFrame();
    markDecoded(f1, 10);
    assert(q.pushTransferred(f1));
    AVFrame* f2 = q.acquireWriteFrame();
    markDecoded(f2, 20);
    assert(q.pushTransferred(f2)); // overflows f1

    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 20);

    const AVFrameHolderStatsSnapshot snap = q.getStatsSnapshot();
    assert(snap.lowLatencyMode == q.isLowLatencyMode());
    assert(snap.vsyncEnabled == q.isVsyncEnabled());
    assert(snap.fakeFrameStat == q.getFakeFrameUsage());
    assert(snap.frameDropStat == q.getFramesDropStat());
    assert(snap.queueEmptyStat == q.getEmptyQueueStat());
    assert(snap.rebufferHoldStat == q.getRebufferHoldStat());
    assert(snap.overflowDropStat == q.getOverflowDropStat());
    assert(snap.pacingSkipStat == q.getPacingSkipStat());
    assert(snap.scheduledHoldStat == q.getScheduledHoldStat());
    assert(snap.localClockPacedFrameStat == q.getLocalClockPacedFrameStat());
    assert(snap.playoutResyncStat == q.getPlayoutResyncStat());
    assert(snap.estimatedSourceFps == q.getEstimatedSourceFps());
    assert(snap.maxPushBurstStat == q.getMaxPushBurstStat());
    assert(snap.queueSize == q.size());
    assert(snap.targetDepth == q.targetDepth());
    assert(snap.capacity == q.capacity());
    assert(snap.avgQueueWaitMs == q.getAverageQueueWaitMs());
    assert(snap.avgDrawIntervalMs == q.getAverageDrawIntervalMs());
    assert(snap.maxDrawIntervalMs == q.getMaxDrawIntervalMs());
    assert(snap.jitCatchStat == q.getJitCatchStat());
    assert(snap.jitTimeoutStat == q.getJitTimeoutStat());
    assert(snap.vsyncSlipStat == q.getVsyncSlipStat());

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testVsyncSlipDetectedAfterJitCatch() {
    AVFrameQueue q;
    q.configure(1, 60, true);

    // Seed bufferFrame.
    AVFrame* f1 = q.acquireWriteFrame();
    markDecoded(f1, 100);
    assert(q.pushTransferred(f1));
    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 100);

    // Trigger a ~3.5 ms JIT catch on empty queue.
    std::atomic<bool> startProducer{false};
    std::thread producer([&]() {
        while (!startProducer.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        const auto d =
            std::chrono::steady_clock::now() + std::chrono::microseconds(3500);
        while (std::chrono::steady_clock::now() < d) {
            std::this_thread::yield();
        }
        AVFrame* f2 = q.acquireWriteFrame();
        markDecoded(f2, 200);
        assert(q.pushTransferred(f2));
    });

    startProducer.store(true, std::memory_order_release);
    out = q.pop(&consumed);
    producer.join();
    assert(out != nullptr && consumed && out->pts == 200);
    assert(q.getJitCatchStat() == 1);
    assert(q.getVsyncSlipStat() == 0);

    // Wait 16.5 ms after pop() exit -> ~20 ms since previous pop() entry (>18 ms),
    // but <18 ms since pop() exit. With entry-based lastLowLatencyPop, this must
    // be detected as a VSync slip and skip the 5 ms JIT wait.
    const auto slipWait =
        std::chrono::steady_clock::now() + std::chrono::microseconds(16500);
    while (std::chrono::steady_clock::now() < slipWait) {
        std::this_thread::yield();
    }

    const auto t0 = std::chrono::steady_clock::now();
    out = q.pop(&consumed);
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    assert(out != nullptr && !consumed && out->pts == 200);
    assert(q.getVsyncSlipStat() == 1);
    assert(elapsed < std::chrono::milliseconds(3));

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

static void testThirtyFpsSkipsSupersedeWait() {
    AVFrameQueue q;
    q.configure(1, 30, true);

    // Seed bufferFrame.
    AVFrame* f1 = q.acquireWriteFrame();
    markDecoded(f1, 100);
    assert(q.pushTransferred(f1));
    bool consumed = false;
    AVFrame* out = q.pop(&consumed);
    assert(out != nullptr && consumed && out->pts == 100);

    // Push a frame and let it age 14 ms (>= 12 ms threshold, but < 18 ms VSync slip).
    AVFrame* f2 = q.acquireWriteFrame();
    markDecoded(f2, 200);
    assert(q.pushTransferred(f2));
    const auto ageDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(14);
    while (std::chrono::steady_clock::now() < ageDeadline) {
        std::this_thread::yield();
    }

    // At 30 FPS, the 2.5 ms stale-frame supersede wait must be skipped.
    const auto t0 = std::chrono::steady_clock::now();
    out = q.pop(&consumed);
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    assert(out != nullptr && consumed && out->pts == 200);
    assert(elapsed < std::chrono::milliseconds(2));

    q.cleanup();
    assert(g_liveFrames.load() == 0);
    assert(g_activeRefs.load() == 0);
}

int main() {
    testUltraLowLatencyBurstAndImmediatePresent();
    testUltraLowLatencyNonTransferPush();
    testSmoothBufferedMode();
    testLiveModeSwitch();
    testConcurrentProducerConsumerUltraLowLatency();
    testPushTransferredAndAcquireAndArrivalLookup();
    testUltraLowLatencyJitMicroWait();
    testUltraLowLatencyVsyncOffFrameDriven();
    testStatsSnapshot();
    testVsyncSlipDetectedAfterJitCatch();
    testThirtyFpsSkipsSupersedeWait();
    std::printf("test_avframe_holder: all tests passed\n");
    return 0;
}
