#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef __cplusplus
#include <atomic>
#include <new>
#define VPP_ATOMIC(T) std::atomic<T>
#define VPP_LOAD(p, ord) (p)->load(ord)
#define VPP_STORE(p, v, ord) (p)->store((v), (ord))
#define VPP_CAS_WEAK(p, exp, des, succ, fail) (p)->compare_exchange_weak(*(exp), (des), (succ), (fail))
#define VPP_FETCH_ADD(p, v, ord) (p)->fetch_add((v), (ord))
#define VPP_FETCH_SUB(p, v, ord) (p)->fetch_sub((v), (ord))
#define VPP_FENCE(ord) std::atomic_thread_fence(ord)
#define VPP_INIT_U32(p, v) (void)new (p) std::atomic<uint32_t>(v)
#define VPP_INIT_U64(p, v) (void)new (p) std::atomic<uint64_t>(v)
#define VPP_INIT_BOOL(p, v) (void)new (p) std::atomic<bool>(v)
#define VPP_MO_RELAXED std::memory_order_relaxed
#define VPP_MO_ACQUIRE std::memory_order_acquire
#define VPP_MO_RELEASE std::memory_order_release
#define VPP_MO_ACQ_REL std::memory_order_acq_rel
#define VPP_MO_SEQ_CST std::memory_order_seq_cst
#define VPP_ALIGNAS(n) alignas(n)
#else
#include <stdalign.h>
#include <stdatomic.h>
#define VPP_ATOMIC(T) _Atomic T
#define VPP_LOAD(p, ord) atomic_load_explicit((p), (ord))
#define VPP_STORE(p, v, ord) atomic_store_explicit((p), (v), (ord))
#define VPP_CAS_WEAK(p, exp, des, succ, fail) atomic_compare_exchange_weak_explicit((p), (exp), (des), (succ), (fail))
#define VPP_FETCH_ADD(p, v, ord) atomic_fetch_add_explicit((p), (v), (ord))
#define VPP_FETCH_SUB(p, v, ord) atomic_fetch_sub_explicit((p), (v), (ord))
#define VPP_FENCE(ord) atomic_thread_fence(ord)
#define VPP_INIT_U32(p, v) atomic_init((p), (v))
#define VPP_INIT_U64(p, v) atomic_init((p), (v))
#define VPP_INIT_BOOL(p, v) atomic_init((p), (v))
#define VPP_MO_RELAXED memory_order_relaxed
#define VPP_MO_ACQUIRE memory_order_acquire
#define VPP_MO_RELEASE memory_order_release
#define VPP_MO_ACQ_REL memory_order_acq_rel
#define VPP_MO_SEQ_CST memory_order_seq_cst
#define VPP_ALIGNAS(n) _Alignas(n)
#endif

#define VIDEO_CACHE_LINE_SIZE 64u
#define VIDEO_SLAB_INVALID_INDEX 0xFFFFFFFFu

#if defined(__GNUC__) || defined(__clang__)
#define VPP_LIKELY(x)   __builtin_expect(!!(x), 1)
#define VPP_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define VPP_PREFETCH_READ(p) __builtin_prefetch((p), 0, 3)
#else
#define VPP_LIKELY(x)   (x)
#define VPP_UNLIKELY(x) (x)
#define VPP_PREFETCH_READ(p) ((void)(p))
#endif

static inline bool videoIsPowerOfTwo(uint32_t value) {
    return value != 0u && (value & (value - 1u)) == 0u;
}

static inline size_t videoAlignUpSize(size_t value, size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static inline uintptr_t videoAlignUpPtr(uintptr_t value, uintptr_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

// -----------------------------------------------------------------------------
// Lock-Free Single-Producer / Single-Consumer (SPSC) Video Packet Ring Buffer
// -----------------------------------------------------------------------------

typedef struct _VIDEO_PACKET_RING_ITEM {
    void* buffer;
    int length;
    uint32_t reserved;
    uint64_t recvTimeUs;
} VIDEO_PACKET_RING_ITEM, *PVIDEO_PACKET_RING_ITEM;

typedef struct _VIDEO_PACKET_RING {
    VIDEO_PACKET_RING_ITEM* items;
    void* rawItems;
    uint32_t capacity;
    uint32_t mask;

    // Producer write cursor & cached consumer tail (isolated cache line)
    VPP_ALIGNAS(VIDEO_CACHE_LINE_SIZE) VPP_ATOMIC(uint32_t) head;
    uint32_t cachedTail;

    // Consumer read cursor & cached producer head (isolated cache line)
    VPP_ALIGNAS(VIDEO_CACHE_LINE_SIZE) VPP_ATOMIC(uint32_t) tail;
    uint32_t cachedHead;

    // Shutdown & sleep/wake coordination (isolated cache line)
    VPP_ALIGNAS(VIDEO_CACHE_LINE_SIZE) VPP_ATOMIC(bool) shutdown;
    VPP_ATOMIC(bool) consumerWaiting;
} VIDEO_PACKET_RING, *PVIDEO_PACKET_RING;

static inline bool videoPacketRingInit(VIDEO_PACKET_RING* ring, uint32_t capacity) {
    if (ring == NULL || !videoIsPowerOfTwo(capacity)) {
        return false;
    }

    ring->items = NULL;
    ring->rawItems = NULL;
    ring->capacity = 0u;
    ring->mask = 0u;
    VPP_INIT_U32(&ring->head, 0u);
    ring->cachedTail = 0u;
    VPP_INIT_U32(&ring->tail, 0u);
    ring->cachedHead = 0u;
    VPP_INIT_BOOL(&ring->shutdown, false);
    VPP_INIT_BOOL(&ring->consumerWaiting, false);

    size_t itemBytes = (size_t)capacity * sizeof(VIDEO_PACKET_RING_ITEM);
    void* raw = malloc(itemBytes + VIDEO_CACHE_LINE_SIZE);
    if (raw == NULL) {
        return false;
    }

    ring->rawItems = raw;
    ring->items = (VIDEO_PACKET_RING_ITEM*)videoAlignUpPtr((uintptr_t)raw, VIDEO_CACHE_LINE_SIZE);
    ring->capacity = capacity;
    ring->mask = capacity - 1u;

    return true;
}

static inline void videoPacketRingDestroy(VIDEO_PACKET_RING* ring) {
    if (ring == NULL) {
        return;
    }

    free(ring->rawItems);
    ring->rawItems = NULL;
    ring->items = NULL;
    ring->capacity = 0u;
    ring->mask = 0u;
    VPP_STORE(&ring->head, 0u, VPP_MO_RELAXED);
    ring->cachedTail = 0u;
    VPP_STORE(&ring->tail, 0u, VPP_MO_RELAXED);
    ring->cachedHead = 0u;
    VPP_STORE(&ring->shutdown, false, VPP_MO_RELAXED);
    VPP_STORE(&ring->consumerWaiting, false, VPP_MO_RELAXED);
}

static inline void videoPacketRingSignalShutdown(VIDEO_PACKET_RING* ring) {
    if (ring == NULL) {
        return;
    }

    VPP_STORE(&ring->shutdown, true, VPP_MO_RELEASE);
}

static inline bool videoPacketRingIsShutdown(VIDEO_PACKET_RING* ring) {
    if (ring == NULL) {
        return true;
    }

    return VPP_LOAD(&ring->shutdown, VPP_MO_ACQUIRE);
}

// Producer-only push. Returns false if full or shut down.
#ifdef __cplusplus
static inline bool videoPacketRingPush(VIDEO_PACKET_RING* ring, void* buffer, int length, uint64_t recvTimeUs = 0u) {
#else
static inline bool videoPacketRingPush(VIDEO_PACKET_RING* ring, void* buffer, int length, uint64_t recvTimeUs) {
#endif
    if (VPP_UNLIKELY(ring == NULL || ring->items == NULL)) {
        return false;
    }

    if (VPP_UNLIKELY(VPP_LOAD(&ring->shutdown, VPP_MO_ACQUIRE))) {
        return false;
    }

    uint32_t head = VPP_LOAD(&ring->head, VPP_MO_RELAXED);
    if (VPP_UNLIKELY((uint32_t)(head - ring->cachedTail) >= ring->capacity)) {
        ring->cachedTail = VPP_LOAD(&ring->tail, VPP_MO_ACQUIRE);
        if (VPP_UNLIKELY((uint32_t)(head - ring->cachedTail) >= ring->capacity)) {
            return false;
        }
    }

    uint32_t slot = head & ring->mask;
    ring->items[slot].buffer = buffer;
    ring->items[slot].length = length;
    ring->items[slot].reserved = 0u;
    ring->items[slot].recvTimeUs = recvTimeUs;

    VPP_STORE(&ring->head, head + 1u, VPP_MO_RELEASE);
    return true;
}

// Consumer-only pop. Returns false if empty.
static inline bool videoPacketRingPop(VIDEO_PACKET_RING* ring, VIDEO_PACKET_RING_ITEM* outItem) {
    if (VPP_UNLIKELY(ring == NULL || ring->items == NULL || outItem == NULL)) {
        return false;
    }

    uint32_t tail = VPP_LOAD(&ring->tail, VPP_MO_RELAXED);
    uint32_t avail = (uint32_t)(ring->cachedHead - tail);
    if (VPP_UNLIKELY(avail == 0u || avail > ring->capacity)) {
        ring->cachedHead = VPP_LOAD(&ring->head, VPP_MO_ACQUIRE);
        if (tail == ring->cachedHead) {
            return false;
        }
    }

    uint32_t slot = tail & ring->mask;
    *outItem = ring->items[slot];

    // Prefetch next ring slot and current packet header into L1 cache (prfm pldl1keep on AArch64)
    VPP_PREFETCH_READ(&ring->items[(tail + 1u) & ring->mask]);
    if (VPP_LIKELY(outItem->buffer != NULL)) {
        VPP_PREFETCH_READ(outItem->buffer);
    }

    VPP_STORE(&ring->tail, tail + 1u, VPP_MO_RELEASE);
    return true;
}

static inline bool videoPacketRingIsEmpty(VIDEO_PACKET_RING* ring) {
    if (ring == NULL || ring->items == NULL) {
        return true;
    }

    uint32_t tail = VPP_LOAD(&ring->tail, VPP_MO_ACQUIRE);
    uint32_t head = VPP_LOAD(&ring->head, VPP_MO_ACQUIRE);
    return tail == head;
}

static inline uint32_t videoPacketRingCount(VIDEO_PACKET_RING* ring) {
    if (ring == NULL || ring->items == NULL) {
        return 0u;
    }

    uint32_t head = VPP_LOAD(&ring->head, VPP_MO_ACQUIRE);
    uint32_t tail = VPP_LOAD(&ring->tail, VPP_MO_ACQUIRE);
    return (uint32_t)(head - tail);
}

// Dekker-style sleep/wake helpers to avoid mutex traffic on the hot path while
// preventing lost wakeups on weakly ordered ARM64 cores.
static inline void videoPacketRingSetConsumerWaiting(VIDEO_PACKET_RING* ring, bool waiting) {
    if (ring == NULL) {
        return;
    }

    VPP_STORE(&ring->consumerWaiting, waiting, VPP_MO_RELAXED);
    if (waiting) {
        VPP_FENCE(VPP_MO_SEQ_CST);
    }
}

static inline bool videoPacketRingShouldWakeConsumer(VIDEO_PACKET_RING* ring) {
    if (ring == NULL) {
        return false;
    }

    VPP_FENCE(VPP_MO_SEQ_CST);
    return VPP_LOAD(&ring->consumerWaiting, VPP_MO_ACQUIRE);
}

// -----------------------------------------------------------------------------
// Lock-Free Fixed-Slot MPMC Slab Pool (ABA-safe tagged-index freelist)
// -----------------------------------------------------------------------------

typedef struct _VIDEO_SLAB_POOL {
    uint8_t* slab;
    void* rawSlab;
    VPP_ATOMIC(uint32_t)* nextFree;
    uint32_t slotCount;
    size_t slotSize;
    size_t slotStride;
    size_t slabBytes;
    uint64_t strideRecip;
    uint32_t strideShift;

    VPP_ALIGNAS(VIDEO_CACHE_LINE_SIZE) VPP_ATOMIC(uint64_t) freeHead;
    VPP_ALIGNAS(VIDEO_CACHE_LINE_SIZE) VPP_ATOMIC(uint32_t) inUseCount;
    VPP_ATOMIC(uint32_t) fallbackCount;
} VIDEO_SLAB_POOL, *PVIDEO_SLAB_POOL;

static inline bool videoSlabPoolInit(VIDEO_SLAB_POOL* pool, uint32_t slotCount, size_t slotSize) {
    if (pool == NULL || slotCount == 0u || slotSize == 0u || slotCount >= VIDEO_SLAB_INVALID_INDEX) {
        return false;
    }

    pool->slab = NULL;
    pool->rawSlab = NULL;
    pool->nextFree = NULL;
    pool->slotCount = 0u;
    pool->slotSize = 0u;
    pool->slotStride = 0u;
    pool->slabBytes = 0u;
    pool->strideRecip = 0u;
    pool->strideShift = 0u;
    VPP_INIT_U64(&pool->freeHead, (uint64_t)VIDEO_SLAB_INVALID_INDEX);
    VPP_INIT_U32(&pool->inUseCount, 0u);
    VPP_INIT_U32(&pool->fallbackCount, 0u);

    size_t stride = videoAlignUpSize(slotSize, VIDEO_CACHE_LINE_SIZE);
    if (stride == 0u || (size_t)slotCount > (SIZE_MAX - VIDEO_CACHE_LINE_SIZE) / stride) {
        return false;
    }

    size_t slabBytes = (size_t)slotCount * stride;
    void* rawSlab = malloc(slabBytes + VIDEO_CACHE_LINE_SIZE);
    VPP_ATOMIC(uint32_t)* nextFree = (VPP_ATOMIC(uint32_t)*)malloc((size_t)slotCount * sizeof(*nextFree));
    if (rawSlab == NULL || nextFree == NULL) {
        free(rawSlab);
        free(nextFree);
        return false;
    }

    pool->rawSlab = rawSlab;
    pool->slab = (uint8_t*)videoAlignUpPtr((uintptr_t)rawSlab, VIDEO_CACHE_LINE_SIZE);
    pool->nextFree = nextFree;
    pool->slotCount = slotCount;
    pool->slotSize = slotSize;
    pool->slotStride = stride;
    pool->slabBytes = slabBytes;
    if ((stride & (stride - 1u)) == 0u) {
        uint32_t shift = 0u;
        size_t s = stride;
        while (s > 1u) {
            s >>= 1;
            shift++;
        }
        pool->strideRecip = 0u;
        pool->strideShift = shift;
    }
    else {
#if defined(__SIZEOF_INT128__)
        uint64_t stride64 = (uint64_t)(stride >> 6);
        pool->strideRecip = (uint64_t)((((unsigned __int128)1u << 64) + stride64 - 1u) / stride64);
        pool->strideShift = 6u;
#else
        pool->strideRecip = 0u;
        pool->strideShift = 0u;
#endif
    }

    for (uint32_t i = 0u; i + 1u < slotCount; i++) {
        VPP_INIT_U32(&nextFree[i], i + 1u);
    }
    VPP_INIT_U32(&nextFree[slotCount - 1u], VIDEO_SLAB_INVALID_INDEX);

    VPP_STORE(&pool->freeHead, 0u, VPP_MO_RELEASE);

    return true;
}

static inline void videoSlabPoolDestroy(VIDEO_SLAB_POOL* pool) {
    if (pool == NULL) {
        return;
    }

    free(pool->rawSlab);
    free(pool->nextFree);
    pool->slab = NULL;
    pool->rawSlab = NULL;
    pool->nextFree = NULL;
    pool->slotCount = 0u;
    pool->slotSize = 0u;
    pool->slotStride = 0u;
    pool->slabBytes = 0u;
    pool->strideRecip = 0u;
    pool->strideShift = 0u;
    VPP_STORE(&pool->freeHead, (uint64_t)VIDEO_SLAB_INVALID_INDEX, VPP_MO_RELAXED);
    VPP_STORE(&pool->inUseCount, 0u, VPP_MO_RELAXED);
    VPP_STORE(&pool->fallbackCount, 0u, VPP_MO_RELAXED);
}

static inline uint32_t videoSlabPoolOffsetToIndex(const VIDEO_SLAB_POOL* pool, uintptr_t offset) {
    if (pool->strideRecip == 0u) {
        if (pool->strideShift != 0u) {
            return (uint32_t)(offset >> pool->strideShift);
        }
        return (uint32_t)(offset / pool->slotStride);
    }
#if defined(__SIZEOF_INT128__)
    uint64_t offset64 = (uint64_t)(offset >> pool->strideShift);
    return (uint32_t)(((unsigned __int128)offset64 * pool->strideRecip) >> 64);
#else
    return (uint32_t)(offset / pool->slotStride);
#endif
}

static inline bool videoSlabPoolOwns(const VIDEO_SLAB_POOL* pool, const void* ptr) {
    if (pool == NULL || pool->slab == NULL || ptr == NULL) {
        return false;
    }

    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)pool->slab;
    if (p < base || p >= base + pool->slabBytes) {
        return false;
    }

    uintptr_t offset = p - base;
    if ((offset & (VIDEO_CACHE_LINE_SIZE - 1u)) != 0u) {
        return false;
    }

    uint32_t idx = videoSlabPoolOffsetToIndex(pool, offset);
    return (size_t)idx * pool->slotStride == offset;
}

// Allocates a slot from the lock-free pool, or falls back to malloc() if
// exhausted, uninitialized, or requestedSize exceeds pool->slotSize.
static inline void* videoSlabPoolAlloc(VIDEO_SLAB_POOL* pool, size_t requestedSize) {
    if (VPP_UNLIKELY(requestedSize == 0u)) {
        return NULL;
    }

    if (VPP_LIKELY(pool != NULL && pool->slab != NULL && requestedSize <= pool->slotSize)) {
        uint64_t oldHead = VPP_LOAD(&pool->freeHead, VPP_MO_ACQUIRE);
        for (;;) {
            uint32_t idx = (uint32_t)(oldHead & 0xFFFFFFFFu);
            if (VPP_UNLIKELY(idx == VIDEO_SLAB_INVALID_INDEX)) {
                break;
            }

            uint32_t nextIdx = VPP_LOAD(&pool->nextFree[idx], VPP_MO_RELAXED);
            if (VPP_LIKELY(nextIdx != VIDEO_SLAB_INVALID_INDEX)) {
                VPP_PREFETCH_READ(&pool->nextFree[nextIdx]);
            }
            uint32_t nextTag = (uint32_t)(oldHead >> 32) + 1u;
            uint64_t newHead = ((uint64_t)nextTag << 32) | (uint64_t)nextIdx;

            if (VPP_LIKELY(VPP_CAS_WEAK(&pool->freeHead, &oldHead, newHead, VPP_MO_ACQ_REL, VPP_MO_ACQUIRE))) {
                VPP_FETCH_ADD(&pool->inUseCount, 1u, VPP_MO_RELAXED);
                return (void*)(pool->slab + ((size_t)idx * pool->slotStride));
            }
        }
    }

    void* fallback = malloc(requestedSize);
    if (fallback != NULL && pool != NULL && pool->slab != NULL) {
        VPP_FETCH_ADD(&pool->fallbackCount, 1u, VPP_MO_RELAXED);
    }
    return fallback;
}

// Returns a slot back to the lock-free pool, or calls free() for fallback allocations.
static inline void videoSlabPoolFree(VIDEO_SLAB_POOL* pool, void* ptr) {
    if (ptr == NULL) {
        return;
    }

    if (pool != NULL && pool->slab != NULL) {
        uintptr_t p = (uintptr_t)ptr;
        uintptr_t base = (uintptr_t)pool->slab;
        if (p >= base && p < base + pool->slabBytes) {
            uintptr_t offset = p - base;
            if (VPP_LIKELY((offset & (VIDEO_CACHE_LINE_SIZE - 1u)) == 0u)) {
                uint32_t idx = videoSlabPoolOffsetToIndex(pool, offset);
                if (VPP_LIKELY((size_t)idx * pool->slotStride == offset)) {
                    uint64_t oldHead = VPP_LOAD(&pool->freeHead, VPP_MO_RELAXED);
                    for (;;) {
                        uint32_t oldIdx = (uint32_t)(oldHead & 0xFFFFFFFFu);
                        VPP_STORE(&pool->nextFree[idx], oldIdx, VPP_MO_RELAXED);
                        uint32_t nextTag = (uint32_t)(oldHead >> 32) + 1u;
                        uint64_t newHead = ((uint64_t)nextTag << 32) | (uint64_t)idx;

                        if (VPP_CAS_WEAK(&pool->freeHead, &oldHead, newHead, VPP_MO_RELEASE, VPP_MO_RELAXED)) {
                            VPP_FETCH_SUB(&pool->inUseCount, 1u, VPP_MO_RELAXED);
                            return;
                        }
                    }
                }
            }
        }
    }

    free(ptr);
}

static inline uint32_t videoSlabPoolInUse(VIDEO_SLAB_POOL* pool) {
    if (pool == NULL || pool->slab == NULL) {
        return 0u;
    }

    return VPP_LOAD(&pool->inUseCount, VPP_MO_ACQUIRE);
}

static inline uint32_t videoSlabPoolFallbackCount(VIDEO_SLAB_POOL* pool) {
    if (pool == NULL || pool->slab == NULL) {
        return 0u;
    }

    return VPP_LOAD(&pool->fallbackCount, VPP_MO_ACQUIRE);
}
