<div align="center">

# Moonlight-Switch-Opt

**Ultra-low-latency, image-clarity optimized Moonlight game streaming client for Nintendo Switch 1**

[![Release](https://img.shields.io/github/v/release/tariqaq/Moonlight-Switch-Opt?style=flat-square&color=007ec6)](https://github.com/tariqaq/Moonlight-Switch-Opt/releases)
[![Platform](https://img.shields.io/badge/Platform-Nintendo%20Switch%201-e60012?style=flat-square&logo=nintendoswitch&logoColor=white)](https://github.com/tariqaq/Moonlight-Switch-Opt/releases)
[![Renderer](https://img.shields.io/badge/Renderer-Deko3D%20%2B%20NVDEC-2ea44f?style=flat-square)](#key-optimizations-v1020-switch1)
[![License](https://img.shields.io/github/license/tariqaq/Moonlight-Switch-Opt?style=flat-square)](LICENSE)

*A Nintendo Switch 1-focused fork of [Moonlight-Switch](https://github.com/XITRIX/Moonlight-Switch) and the [Moonlight Game Streaming Project](https://github.com/moonlight-stream), engineered for minimum input-to-photon latency at stock handheld clocks.*

</div>

---

## Performance & Benchmarks (Nintendo Switch 1 Handheld — `v1.0.19-switch1` Baseline)

Tested on Nintendo Switch 1 in handheld mode on **`v1.0.19-switch1`** (`720p @ 60 FPS`, `HEVC`, `12.8 Mbps`, `VSync: Off (3-Buffer Mailbox)`). Physical Switch 1 hardware validation for `v1.0.20-switch1` (pre-release) is pending.

### Test Hardware Profiles

| Profile | CPU | GPU | RAM |
| :--- | :---: | :---: | :---: |
| **Stock Clocks** | `1020 MHz` | `307 MHz` | `1331 MHz` |
| **Overclocked** | `2091 MHz` | `883 MHz` | `1996 MHz` |

### Test Stream Settings

| Category | Settings Used |
| :--- | :--- |
| **Quality** | `720p (1280×720)` · `60 FPS` · `HEVC (H.265)` · `12.8 Mbps` |
| **Image Adjustments** | Clarity Mode: `Crisp` · Sharpness: `30%` · Debanding (IGN): `On (Level 3)` · FSR1 Upscaler (sub-native): `On` |
| **Stream Settings** | Frame Pacing: `Ultra-Low Latency` · VSync: `Off (Mailbox)` · Stream Encryption (AES): `Off` · Optimal Playable Settings: `Off` · Play Audio on PC: `Off` · Volume Amplification: `Off` |

### Measured Latency Results

| Test Scenario | Profile | Arrival-to-Draw | Receive | NVDEC Decode | Queue Wait | Frame Delivery |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| **Idle** | Stock Clocks | **4.1 ms** | `0.00 ms` | `4.05 ms` | `0.15 ms` | `0 skipped \| 0 lost` |
| **In-Motion Gameplay** | Stock Clocks | **6.5 ms** | `1.60 ms` | `4.83 ms` | `0.01 ms` | `60 shown \| 0 skipped \| 0 lost` |
| **Screen Tearing Test** | Stock Clocks | **4.0 ms** | — | — | — | `60 shown \| 0 skipped \| 0 lost` · Tear-Free |
| **Idle** | Overclocked | **4.1 ms** | `0.00 ms` | `4.02 ms` | `0.02 ms` | `0 skipped \| 0 lost` |
| **In-Motion Gameplay** | Overclocked | **6.9 ms** | `1.77 ms` | `4.95 ms` | `0.01 ms` | `61 shown \| 0 skipped \| 0 lost` |
| **Screen Tearing Test** | Overclocked | **4.3 ms** | `0.07 ms` | `4.14 ms` | `0.01 ms` | `60 shown \| 0 skipped \| 0 lost` · Tear-Free |

### Benchmark Screenshots

| Stock Clocks (`1020 / 307 / 1331 MHz`) | Overclocked (`2091 / 883 / 1996 MHz`) |
| :---: | :---: |
| **Idle — Stock (`4.1 ms`)**<br>![Stock Idle](docs/images/stock_idle.jpg) | **Idle — Overclocked (`4.1 ms`)**<br>![OC Idle](docs/images/oc_idle.jpg) |
| **In-Motion Gameplay — Stock (`6.5 ms`)**<br>![Stock Motion](docs/images/stock_motion.jpg) | **In-Motion Gameplay — Overclocked (`6.9 ms`)**<br>![OC Motion](docs/images/oc_motion.jpg) |
| **Screen Tearing Test — Stock (`4.0 ms`, Tear-Free)**<br>![Stock Tear Test](docs/images/stock_tear.jpg) | **Screen Tearing Test — Overclocked (`4.3 ms`, Tear-Free)**<br>![OC Tear Test](docs/images/oc_tear.jpg) |

---

## Key Optimizations (`v1.0.20-switch1` Pre-Release)

> [!NOTE]
> `v1.0.20-switch1` integrates 21 stock-clock optimizations across networking, decoding, GPU/shaders, audio, input, pacing, UI, and build configuration. All 8 host regression test suites and clean `devkitA64` builds pass; physical Switch 1 hardware validation is pending.

### What's New in `v1.0.20-switch1`
- **Network & FEC**: O(1) sequence-indexed slot array + occupancy bitset in `RtpVideoQueue` (eliminating O(N²) sorting under Wi-Fi reordering), fixed `VIDEO_SLAB_POOL` pools in `ControlStream.c`, burst `nowUs` reuse in `VideoStream.c`, and reciprocal multiply-shift replacing 64-bit `udiv` in `VideoPacketPool.h`.
- **Decode & Pacing**: SIMD `memchr` Annex B start-code scan in `VideoDepacketizer.c`, 1 MB clamped `AVBufferPool` ceiling + precomputed `m_frame_duration_ms` in `FFmpegVideoDecoder`, unlocked `av_frame_unref()` + post-unlock condvar notify + fixed `vsyncSlipped` cadence + `streamFps`-gated supersede wait + stats-gated `recordArrival()` in `AVFrameHolder`.
- **GPU & Shaders**: Per-`FrameMapping` descriptor slots (zero per-frame descriptor uploads/GPU cache flushes), pre-recorded static per-swapchain-slot RCAS command lists (zero dynamic CPU command recording in 2-pass EASU+RCAS), Pass 1 EASU skip on unchanged frames (`pts` guarded), `rcas_fsh` `textureOffset` (-14.1% TGSI ops), and `clarity_fsh` (-4.5% ops, -1 `TEX`/edge pixel, 5× fused `FFMA.SAT`).
- **Audio**: Zero-copy direct Opus decode into Audren `mempool_ptr` wavebufs, hardware DSP volume (`audrvVoiceSetVolume()` for `0..100%`), and pool-backed `RtpaGetQueuedPacketAlloc()` for 100% heap-free OOO/FEC/PLC audio.
- **Input, Threading, UI & Build**: Opt-in **Zero-Delay Local Combos** (`zero_delay_combos` setting bypassing 60 ms `ComboHold` holdback), deduplicated per-frame controller polling, `pressedVkKeys` bitset in `dropInput()`, preferred-core `affinityMask` in `PlatformStuff.c`, `system_button_thread` at `0x2C` + `UEvent` (`UINT64_MAX`), `blockInputsTokens` UI bypass in Borealis `application.cpp`, and global Release `-ffunction-sections -fdata-sections -fvisibility=hidden` + non-PIC static `enet`.

### Networking & 3-Core Threading
- **Zero-Malloc SPSC Packet Pipeline**: Lock-free, cache-line-isolated SPSC ring buffer (`VIDEO_PACKET_RING`) with slab packet pools (`VideoPacketPool`) separating `VideoRecv` (Core 1) and `VideoProc` (Core 2) with zero per-packet `malloc`/`free`, batched wakeup barriers, and accurate socket-receive timestamps.
- **Zero-Allocation Slab-Pooled Audio Pipeline**: `AudioStream.c` reuses a lock-free 64-slot `VIDEO_SLAB_POOL` for `QUEUED_AUDIO_PACKET` buffers, eliminating per-packet audio `malloc`/`free` churn.
- **Adaptive `MSG_DONTWAIT` Burst Draining**: Eliminates wasted `EAGAIN` Core 3 `bsd:u` IPCs on paced Wi-Fi links.
- **Reusable FEC Workspace**: Preallocated FEC pointer/marker arrays and cached Reed-Solomon matrices (`RtpVideoQueue`) eliminate per-recovery heap allocations and GF(256) matrix regeneration spikes under packet loss.
- **Low-Contention Signaling**: Waiting-count-gated `LinkedBlockingQueue` condition variables and thread-local peer-data latches.

### Horizon OS System Core (Core 3) Offload
- **Host-Requested Motion Gating**: SixAxis/gyro polling and ENet motion UDP packets stay disabled unless explicitly requested by the host (eliminating ~120 unnecessary UDP packets/sec and `hid`/`bsd:u` load).
- **Clean, Low-IPC `audren:u` Audio**: Single per-packet `audrvUpdate()` (halving IPCs vs upstream without batching starvation), 15 ms startup/underrun pre-buffer cushion, 16-buffer / 55 ms Wi-Fi jitter headroom, dynamic `num_voices = max(channels, 2)` (Stereo and 5.1 surround), and NEON 8-wide fixed-point volume scaling.
- **Reduced Idle Wakeups**: 5x lower idle `ControlRecv` ENet wakeups (`waitTimeMs = 50` on Switch) and 250 ms `waitObjects` timeout in Borealis `SwitchInputManager`.

### Ultra-Low-Latency Decode & Frame Pacing
- **Direct-Submit NVDEC**: `CAPABILITY_DIRECT_SUBMIT` + `thread_type = 0` submits completed frames directly from `VideoProc` (Core 2) to NVDEC with zero queue handoff or context switch.
- **Zero-Copy FFmpeg Bitstream Pool**: Pooled reference-counted `AVBufferPool` packets eliminate FFmpeg's hidden `av_packet_ref()` per-frame copy, paired with atomic `AVFrameHolder::pushTransferredAndAcquire()` and a reusable staging `AVFrame`.
- **Hysteresis-Guarded JIT VSync & 3-Buffer Mailbox**:
  - **VSync On (Default)**: 5 ms empty-queue JIT micro-wait, 2.5 ms stale-frame catch (`frameAge >= 12 ms`), and >18 ms VSync-slip guard for rock-solid 60 FPS cadence at stock clocks.
  - **VSync Off (Optional)**: Backed by a permanent **3-buffer swapchain** (`FRAMEBUFFERS_COUNT = 3`) with zero runtime swapchain teardown on disconnect; switches seamlessly to **3-buffer Mailbox (`swapInterval = 0`)** with a **20 ms jitter-free frame-driven present**, automatically restoring `swapInterval = 1` on overlay, sleep, or disconnect.
- **AArch64 NEON / ASM Hot Paths**: 64-byte unrolled `ldp q`/`stp q` + `prfm pldl1keep` NAL reassembly, NEON audio volume scaling, and direct `cntpct_el0` 19.2 MHz fixed-point timers.

### Deko3D GPU, Clarity & Telemetry
- **Overlapped Present & Single-Flush Submit**: Permanent triple-buffered swapchain with overlapped `acquireImage()` before `frameFence.wait()`, single-flush Deko3D submission, static one-time UBO uploads, NanoVG/Box fast-path, and zero-allocation Borealis main/input loop (`Application::frame()` & `Application::processInput()` reusing static vectors to eliminate ~180 heap allocations/sec on Core 0).
- **Specialized Passthrough, 1-Pass Clarity & 2-Pass FSR 1.0**: Minimal `passthrough_fsh.glsl` fragment shader (~10 Maxwell registers, 2 texture taps) bound automatically when Clarity/Chroma/Downscale/Debanding are off; vectorized `textureGather` edge-aligned chroma, refined CAS sharpening, triangular-PDF IGN debanding, and optional 2-pass AMD FidelityFX Super Resolution 1.0 (luma-space EASU + vectorized RCAS) when enabled.
- **Coherent Stream Statistics HUD**: Thread-safe `VideoDecodeStats` and single-lock `AVFrameHolderStatsSnapshot` displaying live latency breakdown (`recv | dec | qwait | draw`), draw interval cadence, JIT/slip counters, VSync mode, and automatic bottleneck classification.

### Input & Controller Reliability
- **Input-Before-Draw**: Controller HID polling and packet transmission run ahead of `session->draw()` so input is never delayed behind video frame waits.
- **Selectable Controller Type**: **Xbox** default (`LI_CTYPE_XBOX`) for standard Xbox button prompts, or **PlayStation (Gyro)** (`LI_CTYPE_PS`) with SixAxis motion support.
- **Rejoin Controller Fix**: Exiting Moonlight without terminating the host game no longer sends `activeGamepadMask = 0`, keeping Sunshine/ViGEmBus virtual controllers alive on reconnect.

---

## Installation (Nintendo Switch 1)

1. Download the latest `Moonlight-Switch.nro` from [GitHub Releases](https://github.com/tariqaq/Moonlight-Switch-Opt/releases).
2. Copy `Moonlight-Switch.nro` to `sdmc:/switch/moonlight/Moonlight-Switch.nro`.
3. Launch **hbmenu** via **Title Redirection** (hold `R` while launching any installed title) for full RAM access.
4. Launch **Moonlight-Switch-Opt**.

> [!TIP]
> Stock clocks deliver **~6.5 ms** in-motion latency (`4.1 ms` idle, `0.01 ms` queue wait) at 720p60 with Clarity Crisp + IGN Debanding enabled. For high-bitrate 1080p60 docked streaming, overclocking CPU/GPU/RAM with [sys-clk](https://github.com/retronx-team/sys-clk) provides additional headroom.

---

## Recommended Settings (Switch 1)

| Setting | Recommended Value | Notes |
| :--- | :--- | :--- |
| **Codec** | `HEVC (H.265)` | Best quality-per-bitrate on Switch 1 NVDEC |
| **Frame Pacing** | `Ultra-Low-Latency` | Minimum input-to-photon latency (use `Smooth` on noisy Wi-Fi) |
| **VSync** | `Off` (Lowest Latency) / `On` (Default) | `Off` uses 3-buffer Mailbox (`swapInterval = 0`) with tear-free output |
| **Controller Type** | `Xbox` | Use `PlayStation (Gyro)` if you need SixAxis motion controls |
| **Stream Encryption** | `Off` (Trusted LAN) | Avoids per-packet software AES-GCM CPU overhead; control/input remain encrypted |
| **Audio** | `Stereo (48 kHz Opus)` | Lowest Audren IPC overhead |

---

## Controls

- **Gamepad**: Switch controllers map as Xbox 360 (`A`/`B` and `X`/`Y` swapped) by default; customizable in Settings. Supports up to 5 controllers and single Joy-Con mode.
- **SixAxis (Gyro & Accelerometer)**: Select **PlayStation (Gyro)** in Settings and configure Sunshine to emulate a DS4 controller (Player 1). Activates automatically only when requested by the host.
- **Mouse**: Move cursor via touchscreen, tap to left-click, 2-finger drag to scroll. While touching the screen, `ZR`/`ZL` act as left/right mouse buttons and `L`/`R` sticks scroll. USB mice are supported.
- **Keyboard**: Tap **3 fingers** on the touchscreen to toggle the on-screen keyboard. USB keyboards are supported.
- **In-Game Overlay**: Press **`-` + `+`** simultaneously (or hold `ESC` on a keyboard). Key combo and hold duration are configurable in Settings.

---

## NSP Forwarder

Add a game to your **Favorites** list first, or generate a forwarder using the [NSP Forwarder Generator](https://nsp-forwarder.vercel.app/moonlight).

Manual launch arguments for `Moonlight-Switch.nro`:
```text
--ip=192.168.1.101 --appid=1233211234 --appname=Steam
```

---

## Building for Nintendo Switch 1

### Local Build (`devkitPro` / `devkitA64`)
Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) with `switch-dev` and required Switch portlibs, then configure and build with the `switch1` CMake preset (`ccache` and LTO are automatically enabled when available):

```bash
git clone https://github.com/tariqaq/Moonlight-Switch-Opt.git --recursive
cd Moonlight-Switch-Opt
cmake --preset switch1 -G Ninja
cmake --build --preset switch1 --parallel
```

### CI Builds
GitHub Actions builds the Switch 1 `.nro` release using the `devkitpro/devkita64` toolchain and runs the host C++20 and Python regression test suites.

---

## Credits

- **Mystic99K** — Switch 1 low-latency, Core 3 offload, and clarity optimizations ([Moonlight-Switch-Opt](https://github.com/tariqaq/Moonlight-Switch-Opt))
- **tariqaq** — Repository hosting and CI releases
- **[XITRIX](https://github.com/XITRIX/Moonlight-Switch)** — Upstream Moonlight-Switch
- **[moonlight-stream](https://github.com/moonlight-stream)** — Moonlight Game Streaming Project & `moonlight-common-c`
- **[Rock88](https://github.com/rock88/moonlight-nx)** — Original Moonlight-NX streaming foundation
- **[xfangfang](https://github.com/xfangfang/borealis)** — Borealis UI library
- **[Averne](https://github.com/averne/FFmpeg)** — Switch NVDEC FFmpeg hardware decoding
- **[Cooler3D](https://github.com/Cooler3Ds)** — Deko3D rendering foundation
- **[devkitPro](https://devkitpro.org)** — `devkitA64`, `libnx`, `deko3d`, and Switch portlibs
- **AMD GPUOpen** — The Switch Deko3D upscaling path includes AMD FidelityFX Super Resolution 1.0 EASU and RCAS code translated from the MIT-licensed [GPUOpen FidelityFX-FSR](https://github.com/GPUOpen-Effects/FidelityFX-FSR) reference implementation. Copyright (c) Advanced Micro Devices, Inc. All rights reserved.
