#include "../extern/moonlight-common-c/src/VideoPacketPool.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);                 \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

struct FakeDecodeUnit {
    void* bufferList;
    int fullLength;
    int frameType;
    int frameNumber;
    uint64_t receiveTimeUs;
    uint64_t presentationTimeUs;
    uint64_t enqueueTimeUs;
    void* flink;
    void* blink;
    void* data;
};

static int testRingBasicAndInvalidInit() {
    VIDEO_PACKET_RING ring;

    // Invalid capacities (must be power of two)
    CHECK(!videoPacketRingInit(nullptr, 16));
    CHECK(!videoPacketRingInit(&ring, 0));
    CHECK(!videoPacketRingInit(&ring, 3));
    CHECK(!videoPacketRingInit(&ring, 1000));

    // Valid init
    CHECK(videoPacketRingInit(&ring, 8));
    CHECK(ring.items != nullptr);
    CHECK((reinterpret_cast<uintptr_t>(ring.items) % VIDEO_CACHE_LINE_SIZE) == 0);
    CHECK(videoPacketRingIsEmpty(&ring));
    CHECK(videoPacketRingCount(&ring) == 0);
    CHECK(!videoPacketRingIsShutdown(&ring));

    VIDEO_PACKET_RING_ITEM item{};
    CHECK(!videoPacketRingPop(&ring, &item));

    // Fill to exact capacity
    int payloads[9] = {10, 20, 30, 40, 50, 60, 70, 80, 90};
    for (int i = 0; i < 8; i++) {
        CHECK(videoPacketRingPush(&ring, &payloads[i], 100 + i));
        CHECK(videoPacketRingCount(&ring) == static_cast<uint32_t>(i + 1));
    }
    // 9th push must fail (ring full)
    CHECK(!videoPacketRingPush(&ring, &payloads[8], 108));
    CHECK(videoPacketRingCount(&ring) == 8);

    // Pop all 8 in FIFO order
    for (int i = 0; i < 8; i++) {
        CHECK(videoPacketRingPop(&ring, &item));
        CHECK(item.buffer == &payloads[i]);
        CHECK(item.length == 100 + i);
    }
    CHECK(videoPacketRingIsEmpty(&ring));
    CHECK(!videoPacketRingPop(&ring, &item));

    videoPacketRingDestroy(&ring);
    CHECK(ring.items == nullptr);
    return 0;
}

static int testRingWrapAround() {
    VIDEO_PACKET_RING ring;
    CHECK(videoPacketRingInit(&ring, 8));

    // Force uint32_t cursor wrap-around across 0xFFFFFFFF -> 0x00000000
    ring.head.store(0xFFFFFFFCu, std::memory_order_relaxed);
    ring.tail.store(0xFFFFFFFCu, std::memory_order_relaxed);

    int markers[16];
    for (int i = 0; i < 16; i++) {
        markers[i] = i;
    }

    // Push 8 items crossing UINT32_MAX (head goes 0xFFFFFFFC -> 0x00000004)
    for (int i = 0; i < 8; i++) {
        CHECK(videoPacketRingPush(&ring, &markers[i], 1000 + i));
    }
    CHECK(videoPacketRingCount(&ring) == 8);
    CHECK(!videoPacketRingPush(&ring, &markers[8], 1008));

    // Pop 4 items (tail reaches 0x00000000)
    VIDEO_PACKET_RING_ITEM item{};
    for (int i = 0; i < 4; i++) {
        CHECK(videoPacketRingPop(&ring, &item));
        CHECK(item.buffer == &markers[i]);
        CHECK(item.length == 1000 + i);
    }
    CHECK(videoPacketRingCount(&ring) == 4);

    // Push 4 more items after wrap-around
    for (int i = 8; i < 12; i++) {
        CHECK(videoPacketRingPush(&ring, &markers[i], 1000 + i));
    }
    CHECK(videoPacketRingCount(&ring) == 8);
    CHECK(!videoPacketRingPush(&ring, &markers[12], 1012));

    // Pop remaining 8 items in exact FIFO order
    for (int i = 4; i < 12; i++) {
        CHECK(videoPacketRingPop(&ring, &item));
        CHECK(item.buffer == &markers[i]);
        CHECK(item.length == 1000 + i);
    }
    CHECK(videoPacketRingIsEmpty(&ring));

    // Run 1000 continuous revolutions on a small ring
    for (int iter = 0; iter < 1000; iter++) {
        CHECK(videoPacketRingPush(&ring, &markers[iter % 16], iter));
        CHECK(videoPacketRingPop(&ring, &item));
        CHECK(item.buffer == &markers[iter % 16]);
        CHECK(item.length == iter);
    }
    CHECK(videoPacketRingIsEmpty(&ring));

    videoPacketRingDestroy(&ring);
    return 0;
}

static int testRingShutdownAndReinit() {
    VIDEO_PACKET_RING ring;
    CHECK(videoPacketRingInit(&ring, 16));

    int a = 1, b = 2, c = 3;
    CHECK(videoPacketRingPush(&ring, &a, 11));
    CHECK(videoPacketRingPush(&ring, &b, 22));

    videoPacketRingSignalShutdown(&ring);
    CHECK(videoPacketRingIsShutdown(&ring));

    // New pushes must fail once shutdown is signaled
    CHECK(!videoPacketRingPush(&ring, &c, 33));

    // Existing items must still be drainable for leak-free teardown
    VIDEO_PACKET_RING_ITEM item{};
    CHECK(videoPacketRingPop(&ring, &item));
    CHECK(item.buffer == &a && item.length == 11);
    CHECK(videoPacketRingPop(&ring, &item));
    CHECK(item.buffer == &b && item.length == 22);
    CHECK(!videoPacketRingPop(&ring, &item));

    videoPacketRingDestroy(&ring);

    // Re-init must clear shutdown state cleanly
    CHECK(videoPacketRingInit(&ring, 16));
    CHECK(!videoPacketRingIsShutdown(&ring));
    CHECK(videoPacketRingPush(&ring, &c, 33));
    CHECK(videoPacketRingPop(&ring, &item));
    CHECK(item.buffer == &c && item.length == 33);

    videoPacketRingDestroy(&ring);
    return 0;
}

static int testRingMultiThreadedSpscAndWakeup() {
    constexpr uint32_t kRingCap = 128;
    constexpr uint32_t kPoolSlots = 256;
    constexpr size_t kSlotSize = 256;
    constexpr uint32_t kTotalMessages = 100000;

    VIDEO_PACKET_RING ring;
    VIDEO_SLAB_POOL pool;
    CHECK(videoPacketRingInit(&ring, kRingCap));
    CHECK(videoSlabPoolInit(&pool, kPoolSlots, kSlotSize));

    std::mutex wakeMutex;
    std::condition_variable wakeCond;
    std::atomic<bool> consumerError{false};
    std::atomic<uint32_t> consumedCount{0};

    auto wakeConsumerIfWaiting = [&]() {
        if (videoPacketRingShouldWakeConsumer(&ring)) {
            std::lock_guard<std::mutex> lk(wakeMutex);
            wakeCond.notify_one();
        }
    };

    std::thread consumer([&]() {
        uint32_t expectedSeq = 0;
        for (;;) {
            VIDEO_PACKET_RING_ITEM item{};
            if (!videoPacketRingPop(&ring, &item)) {
                std::unique_lock<std::mutex> lk(wakeMutex);
                videoPacketRingSetConsumerWaiting(&ring, true);
                if (!videoPacketRingPop(&ring, &item)) {
                    if (videoPacketRingIsShutdown(&ring)) {
                        videoPacketRingSetConsumerWaiting(&ring, false);
                        break;
                    }
                    wakeCond.wait(lk);
                    videoPacketRingSetConsumerWaiting(&ring, false);
                    continue;
                }
                videoPacketRingSetConsumerWaiting(&ring, false);
            }

            auto* words = static_cast<uint32_t*>(item.buffer);
            uint32_t seq = words[0];
            uint32_t checksum = words[1];
            uint32_t expectedChecksum = (seq * 2654435761u) ^ 0xA5A55A5Au;
            if (seq != expectedSeq || checksum != expectedChecksum || item.length != static_cast<int>(sizeof(uint32_t) * 2)) {
                consumerError.store(true, std::memory_order_release);
            }

            videoSlabPoolFree(&pool, item.buffer);
            expectedSeq++;
            consumedCount.store(expectedSeq, std::memory_order_release);
        }
    });

    std::thread producer([&]() {
        for (uint32_t seq = 0; seq < kTotalMessages; seq++) {
            void* buf = videoSlabPoolAlloc(&pool, kSlotSize);
            if (buf == nullptr) {
                consumerError.store(true, std::memory_order_release);
                break;
            }

            auto* words = static_cast<uint32_t*>(buf);
            words[0] = seq;
            words[1] = (seq * 2654435761u) ^ 0xA5A55A5Au;

            while (!videoPacketRingPush(&ring, buf, static_cast<int>(sizeof(uint32_t) * 2))) {
                wakeConsumerIfWaiting();
                std::this_thread::yield();
            }
            wakeConsumerIfWaiting();

            // Periodically pause briefly so consumer enters sleep/wait path
            if ((seq & 0x3FFFu) == 0x1000u) {
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }

        // Wait briefly so consumer drains and enters blocking wait, then test shutdown wakeup
        while (consumedCount.load(std::memory_order_acquire) < kTotalMessages &&
               !consumerError.load(std::memory_order_acquire)) {
            wakeConsumerIfWaiting();
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));

        {
            std::lock_guard<std::mutex> lk(wakeMutex);
            videoPacketRingSignalShutdown(&ring);
            wakeCond.notify_all();
        }
    });

    producer.join();
    consumer.join();

    CHECK(!consumerError.load(std::memory_order_acquire));
    CHECK(consumedCount.load(std::memory_order_acquire) == kTotalMessages);
    CHECK(videoPacketRingIsEmpty(&ring));
    CHECK(videoSlabPoolInUse(&pool) == 0);

    videoPacketRingDestroy(&ring);
    videoSlabPoolDestroy(&pool);
    return 0;
}

static int testSlabPoolExhaustionFallbackRecycle() {
    constexpr uint32_t kSlots = 16;
    constexpr size_t kSlotSize = 1500;

    VIDEO_SLAB_POOL pool;
    CHECK(!videoSlabPoolInit(nullptr, kSlots, kSlotSize));
    CHECK(!videoSlabPoolInit(&pool, 0, kSlotSize));
    CHECK(!videoSlabPoolInit(&pool, kSlots, 0));

    CHECK(videoSlabPoolInit(&pool, kSlots, kSlotSize));
    CHECK(pool.slotStride == 1536u); // 1500 rounded up to 64-byte cache line
    CHECK((reinterpret_cast<uintptr_t>(pool.slab) % VIDEO_CACHE_LINE_SIZE) == 0);
    CHECK(videoSlabPoolInUse(&pool) == 0);
    CHECK(videoSlabPoolFallbackCount(&pool) == 0);

    // Allocate all 16 pool slots
    std::vector<void*> pooled;
    std::set<uintptr_t> uniqueAddrs;
    for (uint32_t i = 0; i < kSlots; i++) {
        void* p = videoSlabPoolAlloc(&pool, kSlotSize);
        CHECK(p != nullptr);
        CHECK(videoSlabPoolOwns(&pool, p));
        CHECK((reinterpret_cast<uintptr_t>(p) % VIDEO_CACHE_LINE_SIZE) == 0);
        CHECK(uniqueAddrs.insert(reinterpret_cast<uintptr_t>(p)).second);
        std::memset(p, static_cast<int>(i + 1), kSlotSize);
        pooled.push_back(p);
    }
    CHECK(videoSlabPoolInUse(&pool) == kSlots);
    CHECK(videoSlabPoolFallbackCount(&pool) == 0);

    // Exhausted pool must safely fall back to malloc
    std::vector<void*> fallbacks;
    for (int i = 0; i < 4; i++) {
        void* p = videoSlabPoolAlloc(&pool, kSlotSize);
        CHECK(p != nullptr);
        CHECK(!videoSlabPoolOwns(&pool, p));
        std::memset(p, 0xCC, kSlotSize);
        fallbacks.push_back(p);
    }
    CHECK(videoSlabPoolInUse(&pool) == kSlots);
    CHECK(videoSlabPoolFallbackCount(&pool) == 4);

    // Oversized request must also fall back safely even after recycling a slot
    videoSlabPoolFree(&pool, pooled.back());
    pooled.pop_back();
    CHECK(videoSlabPoolInUse(&pool) == kSlots - 1);

    void* oversized = videoSlabPoolAlloc(&pool, kSlotSize + 512);
    CHECK(oversized != nullptr);
    CHECK(!videoSlabPoolOwns(&pool, oversized));
    CHECK(videoSlabPoolFallbackCount(&pool) == 5);
    videoSlabPoolFree(&pool, oversized);

    // Free all fallback and pooled allocations
    for (void* p : fallbacks) {
        videoSlabPoolFree(&pool, p);
    }
    for (void* p : pooled) {
        videoSlabPoolFree(&pool, p);
    }
    CHECK(videoSlabPoolInUse(&pool) == 0);

    // Re-allocate all 16 slots: must come 100% from the recycled pool (0 new fallbacks)
    pooled.clear();
    uniqueAddrs.clear();
    for (uint32_t i = 0; i < kSlots; i++) {
        void* p = videoSlabPoolAlloc(&pool, kSlotSize);
        CHECK(p != nullptr);
        CHECK(videoSlabPoolOwns(&pool, p));
        CHECK(uniqueAddrs.insert(reinterpret_cast<uintptr_t>(p)).second);
        pooled.push_back(p);
    }
    CHECK(videoSlabPoolInUse(&pool) == kSlots);
    CHECK(videoSlabPoolFallbackCount(&pool) == 5);

    for (void* p : pooled) {
        videoSlabPoolFree(&pool, p);
    }
    CHECK(videoSlabPoolInUse(&pool) == 0);

    videoSlabPoolDestroy(&pool);
    return 0;
}

static int testDecodeUnitSlabReinitAndMpmcStress() {
    VIDEO_SLAB_POOL qduPool;

    // Simulate 5 consecutive stream session init / use / teardown cycles
    for (int session = 0; session < 5; session++) {
        CHECK(videoSlabPoolInit(&qduPool, 32, sizeof(FakeDecodeUnit)));
        CHECK(videoSlabPoolInUse(&qduPool) == 0);
        CHECK(videoSlabPoolFallbackCount(&qduPool) == 0);

        std::vector<FakeDecodeUnit*> units;
        for (int i = 0; i < 32; i++) {
            auto* u = static_cast<FakeDecodeUnit*>(videoSlabPoolAlloc(&qduPool, sizeof(FakeDecodeUnit)));
            CHECK(u != nullptr);
            CHECK(videoSlabPoolOwns(&qduPool, u));
            u->frameNumber = session * 1000 + i;
            units.push_back(u);
        }
        CHECK(videoSlabPoolInUse(&qduPool) == 32);

        for (auto* u : units) {
            videoSlabPoolFree(&qduPool, u);
        }
        CHECK(videoSlabPoolInUse(&qduPool) == 0);
        videoSlabPoolDestroy(&qduPool);
    }

    // Multi-threaded MPMC stress test (ABA safety + zero leaks)
    CHECK(videoSlabPoolInit(&qduPool, 64, sizeof(FakeDecodeUnit)));

    constexpr int kThreads = 4;
    constexpr int kOpsPerThread = 25000;
    std::atomic<bool> failed{false};
    std::vector<std::thread> workers;

    for (int t = 0; t < kThreads; t++) {
        workers.emplace_back([&, t]() {
            void* held[4] = {nullptr, nullptr, nullptr, nullptr};
            for (int op = 0; op < kOpsPerThread; op++) {
                int slot = op & 3;
                if (held[slot] != nullptr) {
                    videoSlabPoolFree(&qduPool, held[slot]);
                    held[slot] = nullptr;
                }
                void* p = videoSlabPoolAlloc(&qduPool, sizeof(FakeDecodeUnit));
                if (p == nullptr) {
                    failed.store(true, std::memory_order_release);
                    break;
                }
                auto* u = static_cast<FakeDecodeUnit*>(p);
                u->frameNumber = (t << 20) | op;
                held[slot] = p;
            }
            for (int i = 0; i < 4; i++) {
                if (held[i] != nullptr) {
                    videoSlabPoolFree(&qduPool, held[i]);
                }
            }
        });
    }

    for (auto& w : workers) {
        w.join();
    }

    CHECK(!failed.load(std::memory_order_acquire));
    CHECK(videoSlabPoolInUse(&qduPool) == 0);

    videoSlabPoolDestroy(&qduPool);
    return 0;
}

static int testCacheLineLayoutAndOwnershipBounds() {
    // Verify producer, consumer, and wake/shutdown fields sit on distinct cache lines
    size_t offHead = offsetof(VIDEO_PACKET_RING, head);
    size_t offCachedTail = offsetof(VIDEO_PACKET_RING, cachedTail);
    size_t offTail = offsetof(VIDEO_PACKET_RING, tail);
    size_t offCachedHead = offsetof(VIDEO_PACKET_RING, cachedHead);
    size_t offShutdown = offsetof(VIDEO_PACKET_RING, shutdown);

    CHECK((offHead % VIDEO_CACHE_LINE_SIZE) == 0);
    CHECK((offTail % VIDEO_CACHE_LINE_SIZE) == 0);
    CHECK((offShutdown % VIDEO_CACHE_LINE_SIZE) == 0);
    CHECK((offTail - offHead) >= VIDEO_CACHE_LINE_SIZE);
    CHECK((offShutdown - offTail) >= VIDEO_CACHE_LINE_SIZE);
    // cachedTail shares producer line with head; cachedHead shares consumer line with tail
    CHECK((offCachedTail / VIDEO_CACHE_LINE_SIZE) == (offHead / VIDEO_CACHE_LINE_SIZE));
    CHECK((offCachedHead / VIDEO_CACHE_LINE_SIZE) == (offTail / VIDEO_CACHE_LINE_SIZE));

    // Verify videoSlabPoolOwns rejects misaligned interior pointers
    VIDEO_SLAB_POOL pool;
    CHECK(videoSlabPoolInit(&pool, 4, 128));
    void* slot = videoSlabPoolAlloc(&pool, 128);
    CHECK(slot != nullptr);
    CHECK(videoSlabPoolOwns(&pool, slot));
    CHECK(!videoSlabPoolOwns(&pool, static_cast<uint8_t*>(slot) + 1));
    CHECK(!videoSlabPoolOwns(&pool, static_cast<uint8_t*>(slot) + VIDEO_CACHE_LINE_SIZE));
    videoSlabPoolFree(&pool, slot);
    CHECK(videoSlabPoolInUse(&pool) == 0);
    videoSlabPoolDestroy(&pool);
    return 0;
}

int main() {
    if (testRingBasicAndInvalidInit() != 0) return 1;
    if (testRingWrapAround() != 0) return 1;
    if (testRingShutdownAndReinit() != 0) return 1;
    if (testRingMultiThreadedSpscAndWakeup() != 0) return 1;
    if (testSlabPoolExhaustionFallbackRecycle() != 0) return 1;
    if (testDecodeUnitSlabReinitAndMpmcStress() != 0) return 1;
    if (testCacheLineLayoutAndOwnershipBounds() != 0) return 1;

    std::printf("ALL test_video_ring_pool TESTS PASSED\n");
    return 0;
}
