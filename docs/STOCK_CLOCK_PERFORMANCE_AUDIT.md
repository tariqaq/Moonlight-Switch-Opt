# Switch 1 stock-clock performance audit and optimization roadmap

**Review date:** 2026-12-18  
**Reviewed baseline:** [v1.0.14-switch1 / `2a2034f`](https://github.com/tariqaq/Moonlight-Switch-Opt/commit/2a2034f878004324d39ac75849013f9de7998380) (`master`)  
**Scope:** Nintendo Switch 1, Horizon OS, stock CPU/GPU/RAM clocks, with low-latency Moonlight streaming, image clarity, power efficiency, and stability as priorities.  
**Status:** Static source review and implementation proposals only. No source-code or build-configuration changes, hardware measurements, or claimed benchmark improvements are included.

## 1. What is already optimized

The current fork already addresses many of the conventional optimization targets:

- Three-core thread distribution and priority tuning, with system-core IPC load reduction as a design goal.
- Cache-line-isolated SPSC video packet ring, slab allocation, adaptive UDP burst draining, and waiting-count-gated queue signaling.
- Single-threaded direct NVDEC submission (`CAPABILITY_DIRECT_SUBMIT`): avoids a separate video decoder queue/thread on the main streaming path.
- Native decoded video frames mapped into Deko3D rather than copied into RGB CPU buffers.
- A reusable FFmpeg staging frame and combined frame-push/acquire operation.
- Latest-frame-only low-latency queue, JIT VSync pacing, and optional triple-buffered mailbox presentation.
- Batched Audren IPC, bounded audio queues, and fixed-point/NEON volume scaling.
- Host-requested motion sensor gating; changed-state controller transmission; cached controller state.
- One-pass clarity shader and optional FSR1 EASU / RCAS rendering.
- Cortex-A57-specific compiler tuning, Release `-O3`, LTO, and AArch64/NEON hot paths.

The remaining opportunities are predominantly **pipeline ownership, synchronization, worst-case frame latency, memory bandwidth, and reducing unnecessary system-service work**, rather than more generic compiler flags or higher clocks.

## 2. Prioritized opportunities

| Priority | Proposal | Intended benefit | Complexity |
| --- | --- | --- | --- |
| P0 (prerequisite) | Correct profiling and thread-safe stats | Accurate attribution and regression measurement | Medium |
| P1 | Reference-counted FFmpeg bitstream buffers | Remove hidden compressed-video copy/allocation | Medium |
| P1 | Independent input polling | Reduce input latency and avoid render-stall coupling | Medium–high |
| P1 | Deadline-aware frame pacing | Reduce missed VSync and jitter | High |
| P1 | Reusable FEC recovery workspace | Reduce processing spikes under loss/reordering | Medium |
| P2 | Per-slot GPU resources and fence pipelining | Reduce CPU/GPU serialization while preserving latency | High |
| P2 | Specialized clarity shader variants | Reduce GPU register/texture/bandwidth pressure | Medium |
| P2 | Bounded zero-allocation audio pipeline | Reduce hot-path allocations and audio jitter | Medium |
| P2 | Per-thread packet recycling | Reduce cross-core atomic and cache contention | Medium |
| P2 | Fullscreen streaming fast path in Borealis | Remove unnecessary UI work | High |
| P3 | Profile-guided build optimization | Improve frequently executed CPU code | Medium |
| P3 | Optional recording-service reduction | Investigate avoidable background overhead | Low (measurement required) |

Impact classifications are qualitative hypotheses, not hardware benchmark results.

## 3. Eliminate hidden FFmpeg packet copies (P1)

**Source:** [FFmpegVideoDecoder.cpp, packet reassembly](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/ffmpeg/FFmpegVideoDecoder.cpp#L266-L337) and [decode submission](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/ffmpeg/FFmpegVideoDecoder.cpp#L460-L487).

The decoder concatenates the NAL fragments into an aligned buffer and assigns it to `AVPacket::data`, without a reference-counted `AVBufferRef` backing the packet. FFmpeg's [send-packet implementation](https://github.com/Averne/FFmpeg/blob/master/libavcodec/decode.c#L708-L731) references packets internally; [av_packet_ref()](https://github.com/Averne/FFmpeg/blob/master/libavcodec/packet.c#L440-L466) allocates and copies packet payloads when the source packet has no backing buffer. Confirm this behavior against the exact Switch FFmpeg package version used in the build.

Proposed design:

- Create a bounded reusable pool of suitably aligned, reference-counted compressed bitstream buffers.
- Reassemble directly into the acquired buffer, with FFmpeg-required zero padding.
- Submit the reference-counted packet and recycle its storage only after all decoder references have been released.
- Retain a controlled oversized-keyframe path with sensible capacity limits.
- Preserve `EAGAIN` drain-and-retry semantics, packet timestamps, IDR recovery, and session teardown ownership.
- Inspect the NVTEGRA decoder backend for any further internal bitstream copies; do not assume removing the wrapper-layer copy makes the entire decoder input zero-copy.

**Validation:** allocations and bytes copied per frame, decode submit P50/P95/P99, memory footprint, long-duration playback, oversized IDRs, reconnect and sleep/resume. Compare custom AArch64 memcpy with system memcpy at real packet sizes.

## 4. Decouple input from rendering (P1)

**Source:** [streaming_view.cpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming_view.cpp#L337-L364), [InputManager.cpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/InputManager.cpp#L563-L613).

Controller input is sampled after `session->draw()`, which may wait for new video or perform rendering work. Video stalls can therefore delay input processing even when the control connection remains healthy.

- Start by moving streaming-specific input processing ahead of video wait/submission, after verifying relevant UI/overlay ordering.
- Prototype a lightweight independently scheduled input worker at 120 Hz (compare with the existing render-coupled behavior and 60 Hz independent polling).
- Use event/state-change-driven transmission; do not send redundant controller packets simply because polling is faster.
- Preserve the existing controller arrival/removal, virtual controller persistence, focus, overlay, rumble, touch, motion-gating and held-button release behavior.
- Avoid unsynchronized access to Borealis/HID caches and settings. Establish a thread-safe snapshot model or separate ownership.
- Make local multi-button combo buffering configurable or bypassable in a competitive latency profile. `ComboHold::update()` currently uses a 60 ms window for buttons involved in configured local combinations; the default overlay combination is BACK + START. Do not bypass unrelated safety/lifecycle behavior.

At uniformly distributed input arrival times, ideal sampling wait averages 8.33 ms at 60 Hz and 4.17 ms at 120 Hz. This is a theoretical reduction in the sampling component only; actual HID update rate, network, host and display timings must be measured. Faster polling can increase CPU/HID pressure, so select the rate based on real benefit.

## 5. Deadline-aware adaptive frame pacing (P1)

**Source:** [AVFrameHolder.cpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/AVFrameHolder.cpp#L101-L184).

The current heuristics use 5 ms empty-queue JIT waits, 2.5 ms stale-frame waits, a 12 ms frame-age threshold, an 18 ms VSync-slip threshold, and a 20 ms wait in mailbox mode.

These are sensible initial values but are not driven by measured render cost or actual presentation deadlines.

- Estimate the next display deadline from the actual output cadence and timing observations.
- Bound JIT waiting by `max(0, deadline - now - estimatedRenderBudget - safetyMargin)`.
- Estimate render budget from measured GPU completion and CPU command preparation, using a conservative tail-latency estimate.
- Skip waiting when the remaining budget is insufficient; maintain the latest-frame policy in Ultra Low Latency mode.
- Adapt to 30/40/60 FPS source streams and the actual display refresh cadence independently. Do not treat a 40 FPS source as a 40 Hz display.
- Compare frame-driven mailbox with VSync mode; avoid flooding presentation with duplicate frames when the stream is slow or paused.
- Preserve clean recovery across overlay opening, VSync switching, suspend/resume, and docking.

At 60 Hz, missing a display deadline can cost another 16.67 ms. Avoiding those misses can matter more than micro-optimizing individual CPU instructions.

## 6. Remove FEC recovery allocations and list traversal (P1)

**Sources:** [RtpVideoQueue.c](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/moonlight-common-c/src/RtpVideoQueue.c#L261-L332), [packet ordering](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/moonlight-common-c/src/RtpVideoQueue.c#L112-L182), [vendored nanors API](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/moonlight-common-c/nanors/rs.h).

The normal video path is slab-allocated, but the recovery path still allocates packet pointer/marker arrays and constructs a Reed-Solomon context per reconstruction.

- Preallocate bounded packet-pointer and erasure-marker arrays in the queue/workspace, validating shard counts before indexing.
- Reuse the Reed-Solomon workspace and cache frequently encountered data/parity shard configurations; `reed_solomon_new_static()` is already available.
- Allocate writable missing data shards only where permitted by the decoder API. The bundled implementation reconstructs data shards, leaving parity unchanged; preserve cleanup/error ownership and FEC validation paths.
- Consider sequence-indexed packet slots and occupancy bitsets to avoid repeated linked-list scans on reordered streams. Preserve 16-bit sequence wrap, multi-FEC block behavior, duplicate detection, speculative reference-frame invalidation, and keyframe recovery.
- Keep the existing no-recovery fast path. NEON is already present in the vendored FEC library, so avoid replacing it without profiling.

Expected benefit is concentrated in frame-time tails and loss/reordering scenarios, rather than clean-LAN average performance.

## 7. Improve GPU pipelining (P2)

**Source:** [switch_video.cpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/borealis/library/lib/platforms/switch/switch_video.cpp#L252-L288).

The renderer acquires its next swapchain slot before waiting on the previous frame fence, but still waits for that fence every frame to protect shared command buffers/descriptors.

Prototype per-slot command memory, descriptor state, completion fences, and retained NVDEC frame references. This may permit CPU preparation to overlap GPU execution and avoid a global prior-frame fence wait. An independent resource ring may also be suitable.

Only recycle a frame or overwrite GPU-visible resources after its specific fence signals. Do not increase effective frames-in-flight unnecessarily: a deeper queue can improve throughput while worsening input-to-photon latency. Test both VSync and mailbox presentation, including mode transitions, reconfiguration, sleep/resume, and teardown; retain a safe fallback. No unsafe removal of synchronization is proposed.

## 8. Specialized clarity shaders (P2)

**Sources:** [clarity_fsh.glsl](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/video/deko3d/clarity_fsh.glsl), [ClarityPipeline.hpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/video/deko3d/ClarityPipeline.hpp).

The existing one-pass clarity path is already well developed and includes a two-tap passthrough. Consider compile-time variants for individual paths to reduce register pressure or unused instructions:

| Variant | Intent |
| --- | --- |
| Passthrough | Native NV12 to RGB, minimal sampling |
| Clarity Lite | Lower-cost luma-based sharpening |
| Clarity Balanced | Existing sharpening and edge-aligned chroma |
| Clarity Crisp | Full-quality enhancement |
| FSR1 + RCAS | Optional higher-cost two-pass upscaling |

Experiment with supported reduced-precision arithmetic, texture fetch reuse, and visually equivalent approximations of expensive operations, only when compiler output and actual GPU timings justify them. Minimize redundant intermediate render targets and memory traffic. Existing uniform branches may already be efficient, so compare rather than assuming specialization wins.

Validate visual equivalence with text, HUD, gradients, motion, dark scenes, fine detail, colour-range handling and multiple scaling ratios. Use the existing clarity tests plus representative screenshots and actual hardware GPU timing; do not sacrifice image quality silently.

## 9. Bounded zero-allocation audio pipeline (P2)

**Sources:** [AudioStream.c](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/moonlight-common-c/src/AudioStream.c#L272-L412), [AudrenAudioRenderer.cpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/audio/AudrenAudioRenderer.cpp#L209-L305).

- Introduce a dedicated preallocated audio packet pool and bounded SPSC handoff.
- Recycle packet/FEC output buffers on every path, including flush, shutdown, and concealment.
- Investigate direct Opus decoding into an available Audren wave buffer, retaining scratch storage when dropping packets or applying crossfade. Respect DMA/cache coherency, buffer alignment and wave-buffer lifetime.
- Keep Opus state continuous through discarded/late packets and packet-loss concealment.
- Adapt queue reserve and Audren IPC batching to underruns, observed jitter, and playback depth, maintaining tight bounds so latency cannot increase indefinitely.
- Expose pending common-c duration and actual Audren estimated backlog separately.

Do **not** blindly enable direct audio submission: blocking the audio receive thread on Audren IPC could increase packet loss and stutter.

## 10. Reduce cross-core packet pool contention (P2)

**Source:** [VideoPacketPool.h](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/moonlight-common-c/src/VideoPacketPool.h#L362-L428).

The lock-free pool still requires a shared tagged atomic freelist, CAS loops, and atomic counters on normal allocation/free operations. Measure contention and experiment with thread-local freelists, an SPSC recycle ring for the common producer/consumer ownership path, batch recycling, and thread-local stats aggregated at intervals.

Retain a safe general allocator for unusual ownership transfers, recovery paths, and shutdown. Measure both load latency and fallback allocations. A large ring capacity does not itself cause latency, but accumulated backlog can: instrument packet age and high-water marks before tuning capacity. Do not discard arbitrary encoded/reference frames as a latency shortcut; use coordinated codec-safe recovery if backlog exceeds a measured latency budget.

## 11. Dedicated fullscreen streaming fast path in Borealis (P2)

**Sources:** [application.cpp, main loop](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/borealis/library/lib/core/application.cpp#L200-L264), [application.cpp, frame path](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/borealis/library/lib/core/application.cpp#L785-L847).

The streaming view avoids some unnecessary widget drawing, but the general application loop still processes UI and builds a temporary activity vector, begins/ends NanoVG, ticks animations, and checks notifications.

Consider a dedicated fullscreen path active only when no overlay, keyboard, notification, loading state or UI interaction requires the generic pipeline. Reuse activity-vector storage if a dedicated path is not justified. Keep necessary applet lifecycle, event dispatch, sync tasks, stop/reconnect logic and controller/touch routing. Immediately restore the generic UI path when needed.

## 12. Build and background-service optimization (P3)

- The root [CMakeLists.txt](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/CMakeLists.txt#L52-L78) already enables A57 tuning, CRC/crypto instructions, Release optimization and LTO. Compare `-O3` with profile-guided optimization; avoid global unsafe fast-math/`-Ofast` experiments unless correctness is proven.
- Verify hot-path assembly, actual compiler output, and portlib optimization settings; static dependencies built separately may not receive project-local flags.
- [main.cpp](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/main.cpp#L52-L78) calls `appletInitializeGamePlayRecording()`. Assess whether making recording support optional reduces resource usage on the Switch at all. Preserve screenshot/recording functionality by default until a hardware comparison establishes a benefit and users opt in.
- The main-thread core preference currently preserves the full affinity mask rather than strictly restricting the thread to Core 0. Verify actual scheduling and compare affinity policies instead of assuming strict pinning or moving work onto the Horizon OS system core. Preserve fairness and avoid starvation.

## 13. Fix instrumentation before claiming performance gains (P0)

| Current metric or behavior | Issue | Improvement |
| --- | --- | --- |
| Receive / reassembly timing | The first RTP receive timestamp is sampled in the processing thread rather than immediately after the socket read, so the receive-to-process ring wait is excluded | Record socket-read timestamp at reception and propagate per-frame first arrival; separately measure packet-ring residence |
| Draw / GPU time | Current render timer surrounds CPU-side command submission rather than GPU execution | Distinguish CPU command preparation, GPU completion and presentation timestamps; populate GPU stats using supported Deko3D timing mechanisms |
| Decode stats cache | Worker writes the stats structure while the main thread reads it without an apparent synchronized snapshot | Publish a coherent thread-safe snapshot, reset per-session counters and test teardown |
| Queue/arrival timings | Multiple individual getters lock the frame queue; sampling times are aggregated differently | Use one coherent stats snapshot and keep detailed aggregation optional |
| Audio queue | HUD pending audio excludes the entire Audren backlog | Track both software queue depth, Audren queued/playing estimate and underrun counts |
| Main-thread affinity | Preferred core does not equal a pinned core | Record actual core placement and scheduling behavior |
| Bottleneck labels | Fixed thresholds and coarse timings may misidentify the source of stutter | Classify using measured pipeline-stage distributions and source/output cadence |

Relevant sources: [RtpVideoQueue.c L700](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/extern/moonlight-common-c/src/RtpVideoQueue.c#L700), [DKVideoRenderer.cpp L811-L895](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/video/deko3d/DKVideoRenderer.cpp#L811-L895), [FFmpegVideoDecoder.cpp stats publication](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/ffmpeg/FFmpegVideoDecoder.cpp#L370-L434), [MoonlightSession.cpp stats consumption](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming/MoonlightSession.cpp#L522-L534), and [streaming_view.cpp bottleneck classification](https://github.com/tariqaq/Moonlight-Switch-Opt/blob/2a2034f878004324d39ac75849013f9de7998380/app/src/streaming_view.cpp#L532-L568).

Capture a consistent monotonic timestamp at each pipeline boundary:

1. UDP socket receive completes (not an on-air or host transmission timestamp).
2. Packet ring enqueue/dequeue.
3. RTP/FEC frame reassembly completes.
4. NVDEC packet submission and decoded frame availability.
5. Frame holder enqueue and render selection.
6. Deko3D command submission and GPU completion.
7. Presentation timing (distinguish queued presentation from actual display scanout).
8. Input sample, queuing, and transmit timing.

Capture P50/P95/P99 and maximum latency, queue high-water marks, dropped late/stale frames, pool fallback allocations, FEC recovery CPU cost, missed presentation deadlines, audio underruns, IPC frequency where measurable, and per-core utilization. Use low-overhead, opt-in telemetry and avoid logging every packet/frame to disk. True input-to-photon timing requires an external synchronized measurement (e.g. high-speed camera or dedicated hardware), not just adding internal stage averages.

## 14. Benchmark and regression plan

Before each change, establish a reproducible stock-clock baseline and keep host encoder/network/display settings fixed. Compare one optimization at a time using repeated runs under the same conditions.

| Scenario | What to test |
| --- | --- |
| Handheld 720p60, HEVC | Default settings, low-latency mode, balanced clarity |
| Docked 1080p60, HEVC | Native output, all clarity modes; VSync on vs mailbox |
| Alternate cadence | 30/40/60 FPS; native/downscale/upscale; FSR1 where enabled |
| Bitrate sweep | Low, default 10 Mbps, and representative higher bitrates within the tested network's capability |
| Network quality | Clean wired/strong Wi-Fi, controlled jitter, reordering, packet loss and burst traffic; recovery after loss |
| Input | Idle, rapid button changes, sticks, movement, keyboard/touch, multi-controller and requested gyro |
| Audio | Steady playback, packet loss, batching, volume/crossfade, underruns and recovery |
| Lifecycle | Overlay entry/exit, host disconnect/reconnect, stop/start, dock/undock, sleep/resume and long sessions |
| Build | Existing host C++20/Python regression tests, Switch build and hardware smoke tests |

Keep changes only when they measurably improve relevant metrics without increasing latency tails, harming image/audio quality, causing resource leaks, or breaking controller/session behavior. Measure power/thermal behavior where tooling permits; do not infer battery savings from reduced CPU use alone.

## 15. Proposed implementation sequence

Versions below are illustrative planning labels, not release commitments.

| Milestone | Focus |
| --- | --- |
| v1.0.15 | Correct latency instrumentation, coherent stats snapshots and thread-scheduling validation |
| v1.0.16 | Reference-counted bitstream pool and reusable FEC workspace |
| v1.0.17 | Independent input polling and optional local combo holdback tuning |
| v1.0.18 | Deadline-aware frame pacing and cadence-aware mailbox behavior |
| v1.0.19 | Bounded zero-allocation audio and packet-recycling improvements |
| v1.1.0 | Dedicated fullscreen rendering fast path, GPU resource pipelining and shader specialization |

**Recommendation:** Prioritize measurement reliability, hidden compressed-video copies, render-coupled input, frame deadlines and loss-recovery spikes. These are plausibly more valuable at stock clocks than further hand-written assembly or aggressive compiler flags. A custom clock governor or overclocking is not necessary for this roadmap and is outside the current scope.

All proposals require validation on actual Switch hardware. This audit does not implement them or assert measured improvements.
