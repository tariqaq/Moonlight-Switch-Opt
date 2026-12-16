/*
    Copyright 2025 XITRIX

    Licensed under the Apache License, Version 2.0 (the "License");
    you may not use this file except in compliance with the License.
    You may obtain a copy of the License at

        http://www.apache.org/licenses/LICENSE-2.0

    Unless required by applicable law or agreed to in writing, software
    distributed under the License is distributed on an "AS IS" BASIS,
    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    See the License for the specific language governing permissions and
    limitations under the License.
*/

#include <borealis/core/thread_pool.hpp>
#include <borealis/core/logger.hpp>
#include <algorithm>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace brls {

#if defined(__SWITCH__)
namespace {

unsigned defaultThreadPoolSize() {
    // Switch 1 exposes 3 app cores; keep 2 background workers restricted to
    // Core 0/1 (0x3) so Core 2 stays dedicated to streaming decode/processing.
    return 2;
}

int countAllowedCores(u64 affinityMask) {
    int count = 0;
    for (s32 core = 0; core < 4; core++) {
        if (affinityMask & (1ULL << core)) {
            count++;
        }
    }
    return count;
}

s32 selectAllowedCore(u64 affinityMask, int ordinal) {
    s32 lastAllowedCore = -1;
    for (s32 core = 0; core < 4; core++) {
        if ((affinityMask & (1ULL << core)) == 0) {
            continue;
        }

        lastAllowedCore = core;
        if (ordinal == 0) {
            return core;
        }

        ordinal--;
    }

    return lastAllowedCore;
}

void applySwitchThreadPoolHints(int workerIndex) {
    s32 preferredCore = -1;
    u64 affinityMask = 0;
    if (R_SUCCEEDED(svcGetThreadCoreMask(&preferredCore, &affinityMask, CUR_THREAD_HANDLE))) {
        // Restrict ThreadPool workers to Core 0/1 (0x3), leaving Core 2 dedicated
        // to real-time packet processing and NVDEC feed.
        u64 targetMask = affinityMask & 0x3ULL;
        if (targetMask == 0) {
            targetMask = affinityMask;
        }

        const int allowedCoreCount = countAllowedCores(targetMask);
        if (allowedCoreCount > 0) {
            const int targetOrdinal = workerIndex % allowedCoreCount;
            const s32 targetCore = selectAllowedCore(targetMask, targetOrdinal);
            if (targetCore >= 0) {
                svcSetThreadCoreMask(CUR_THREAD_HANDLE, targetCore, static_cast<u32>(targetMask));
            }
        }
    }

    // Lower priority (0x36) so background HTTP/boxart/UI tasks never preempt
    // real-time streaming threads.
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x36);
}

} // namespace
#else
namespace {

unsigned defaultThreadPoolSize() {
    return 8;
}

} // namespace
#endif

// Create global ThreadPool with default amount of threads (probably should be configurable)
ThreadPool* ThreadPool::_global = new ThreadPool(defaultThreadPoolSize());

ThreadPool::ThreadPool(int threads) : shutdown_(false) {
    // Create the specified number of threads
    threads_.reserve(threads);
    for (int i = 0; i < threads; ++i)
        threads_.emplace_back([this, i] { threadEntry(i); });
}

ThreadPool::~ThreadPool() {
    {
        // Unblock any threads and tell them to stop
        std::unique_lock<std::mutex> l(lock_);

        shutdown_ = true;
        condVar_.notify_all();
    }

    // Wait for all threads to stop
    brls::Logger::info("Joining threads");
    for (auto &thread: threads_)
        thread.join();
}

void ThreadPool::async(std::function<void(void)> func) {
    // Place a job on the queue and unblock a thread
    std::unique_lock<std::mutex> l(lock_);

    if (shutdown_)
        return;

    jobs_.emplace(std::move(func));
    condVar_.notify_one();
}

void ThreadPool::shutdownGlobal() {
    ThreadPool* global = _global;
    if (!global)
        return;

    _global = nullptr;
    delete global;
}

void ThreadPool::threadEntry(int i) {
    std::function<void(void)> job;

#if defined(__SWITCH__)
    applySwitchThreadPoolHints(i);
#endif

    while (true) {
        {
            std::unique_lock<std::mutex> l(lock_);

            while (!shutdown_ && jobs_.empty())
                condVar_.wait(l);

            if (jobs_.empty()) {
                // No jobs to do and we are shutting down
                brls::Logger::info("Thread {} terminates", i);
                return;
            }

//            brls::Logger::info("Thread {} does a job", i);
            job = std::move(jobs_.front());
            jobs_.pop();
        }

        // Do the job without holding any locks
        job();
    }

}

} // namespace brls
