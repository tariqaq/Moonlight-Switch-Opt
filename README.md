# Moonlight-Switch-Opt

**Moonlight-Switch-Opt** is a Nintendo Switch 1-focused, low-latency and image-clarity optimized fork of [Moonlight-Switch](https://github.com/XITRIX/Moonlight-Switch) and the [Moonlight Game Streaming Project](https://github.com/moonlight-stream).

## Key Optimizations (`v1.0.16-switch1`)

- **3-Core Horizon OS Threading & Zero-Malloc Network Pipeline**
  - Lock-free, cache-line-isolated SPSC ring buffer (`VIDEO_PACKET_RING`) with slab packet pools (`VideoPacketPool`) separating `VideoRecv` (Core 1) and `VideoProc` (Core 2) with zero per-packet `malloc`/`free`, batched wakeup barriers, accurate socket-receive timestamps, reusable FEC recovery workspace & cached Reed-Solomon matrices (`RtpVideoQueue`), and adaptive `MSG_DONTWAIT` burst draining (eliminating wasted `EAGAIN` Core 3 `bsd:u` IPCs on paced Wi-Fi).
  - Waiting-count-gated `LinkedBlockingQueue` condition variable signaling and thread-local peer-data latches.
- **Horizon OS System Core (Core 3) Offload**
  - Host-requested motion gating (`setMotionEventState`): SixAxis/gyro polling and ENet motion UDP packets are disabled unless the host explicitly requests them (eliminating ~120 unnecessary UDP packets/sec and `hid`/`bsd:u` load).
  - Batched `audren:u` IPCs (`AudrenAudioRenderer`): batches 2x 5 ms Opus packets per `audrvUpdate()` in steady state (~100 IPCs/s vs ~400 IPCs/s), `num_voices = 1`, tightened 25/30 ms jitter caps, and fixed-point volume scaling.
  - 5x lower idle `ControlRecv` ENet wakeups (`waitTimeMs = 50` on Switch) and 250 ms `waitObjects` timeout in Borealis `SwitchInputManager`.
  - Standard 1392-byte LAN MTU packet size.
- **Ultra-Low-Latency Decode & Frame Pacing**
  - Direct-submit NVDEC (`CAPABILITY_DIRECT_SUBMIT` + `thread_type = 0`): `VideoProc` (Core 2) submits completed frames directly to NVDEC with zero `LinkedBlockingQueue` handoff, zero condvar wake, and zero context switch.
  - Ultra-Low-Latency frame pacing (`backlog = 1`, default) with **Hysteresis-Guarded JIT VSync Pacing** (`AVFrameHolder`: 5 ms empty-queue JIT micro-wait, 2.5 ms stale-frame catch only when `frameAge >= 12 ms`, >18 ms VSync-slip guard, and clean `AVFrameHolder::cleanup()` on session stop) for rock-solid 60 fps cadence with zero overflow/starvation oscillation at stock clocks.
  - Optional **VSync** toggle in Settings (On by default): backed by a permanent **3-buffer swapchain** (eliminating runtime swapchain teardown/recreation freezes on disconnect). When turned Off in Ultra-Low-Latency mode, switches seamlessly to **3-buffer Mailbox (`swapInterval = 0`)** with a **20 ms jitter-free frame-driven present** in `AVFrameHolder` to eliminate VSync queue wait entirely (automatically restoring `swapInterval = 1` when opening the in-game overlay, suspending, or ending the stream).
  - AArch64 NEON/ASM hot paths: 64-byte unrolled `ldp q`/`stp q` + `prfm pldl1keep` packet reassembly in `FFmpegVideoDecoder`, NEON 8-wide `applyVolume()` in `AudrenAudioRenderer`, and direct `cntpct_el0` 19.2 MHz fixed-point timers.
  - Atomic `AVFrameHolder::pushTransferredAndAcquire()` with reusable `m_staging_frame` in `FFmpegVideoDecoder` (cuts decode-thread mutex locks from 4/frame to 1/frame, 0 on `EAGAIN`).
  - Pooled refcounted `AVBufferPool` packets in `FFmpegVideoDecoder` eliminating FFmpeg's hidden `av_packet_ref()` per-frame copy, plus thread-safe `VideoDecodeStats` snapshots and single-lock `AVFrameHolderStatsSnapshot` telemetry.
  - Streaming input polled and transmitted ahead of `session->draw()` to cut input-to-host latency.
- **Deko3D GPU & Presentation Pipeline**
  - Double-buffered swapchain with overlapped `acquireImage()` before `frameFence.wait()` and single-flush Deko3D submit (cutting Core 3 `nvdrv` GPU submit ioctls in half).
  - 1-pass Deko3D Clarity pipeline (vectorized `textureGather` edge-aligned chroma, refined CAS sharpening, triangular-PDF IGN debanding) and 2-pass AMD FidelityFX Super Resolution 1.0 (luma-space `textureGather` EASU with edge-aligned chroma + vectorized RCAS + triangular-PDF IGN debanding).
  - Enhanced Stream Statistics HUD with live latency breakdown (`recv | dec | qwait | draw`), draw interval cadence (`avg | max`), JIT wait / VSync-slip counters, and automatic primary bottleneck classification.
  - Static one-time UBO uploads, NanoVG/Box fast-path during active streaming, and `-fno-math-errno -fno-trapping-math` Release builds.
- **Input & Controller Reliability**
  - Configurable **Controller Type** setting (**Xbox** default for Xbox button prompts via `LI_CTYPE_XBOX`, or **PlayStation (Gyro)** via `LI_CTYPE_PS` with SixAxis motion).
  - Fixed rejoin dead-controls bug: exiting Moonlight without terminating the host game and rejoining no longer sends `activeGamepadMask = 0` (keeping Sunshine/ViGEmBus virtual controllers alive).
  - Zero-allocation touch tracking (`std::array`) and hoisted per-frame controller/combo polling.

## Installing (Nintendo Switch 1)

1. Download the latest `Moonlight-Switch-Opt` release from [GitHub Releases](https://github.com/tariqaq/Moonlight-Switch-Opt/releases).
2. Copy `Moonlight-Switch.nro` to `sdmc:/switch/moonlight/Moonlight-Switch.nro`.
3. Launch **hbmenu** via **Title Redirection** (hold `R` while launching a game) for full RAM access.
4. Launch **Moonlight-Switch-Opt**.

> [!TIP]
> For high-bitrate 1080p60 streaming, overclocking CPU/GPU/RAM with [sys-clk](https://github.com/retronx-team/sys-clk) can provide extra headroom.

## Recommended Settings (Switch 1)

- **Codec:** HEVC (H.265) for best quality-per-bitrate on Switch 1 NVDEC.
- **Frame Pacing:** Ultra-Low-Latency (default) for minimum input-to-photon delay, or Smooth (Buffered) on noisy Wi-Fi.
- **Stream Encryption:** Off on trusted local LAN (default) to avoid per-packet software AES-GCM CPU overhead; pairing, control, and input remain encrypted.
- **Audio:** Stereo (48 kHz Opus).

## Controls

### Mouse
- **Touchscreen:** Move cursor, tap to left-click, 2-finger drag to scroll.
- While touching the screen, `ZR` / `ZL` act as left / right mouse buttons and `L` / `R` sticks act as scroll wheels.
- USB mice are also supported.

### Keyboard
- Tap **3 fingers** on the touchscreen to toggle the on-screen keyboard.
- USB keyboards are also supported.

### Gamepad
- By default, Switch gamepads map as Xbox 360 (`A`/`B` and `X`/`Y` swapped); button mapping is configurable in Settings.
- Up to 5 gamepads (including handheld mode) and single Joy-Con mode are supported.

### SixAxis (Gyro & Accelerometer)
- Configure Sunshine to emulate a **DS4 / PlayStation** controller to use Gyro and Accelerometer (Player 1). Motion streaming activates automatically only when requested by the host.

### Ingame Overlay
- Press **`-` + `+`** simultaneously (or hold `ESC` on a keyboard) to open the in-game overlay.
- Key combination and hold duration are configurable in Settings.

## NSP Forwarder

Moonlight-Switch-Opt supports NSP forwarders to launch a favorite game directly. Add the game to your **Favorites** list first, or generate a forwarder with the [NSP Forwarder Generator](https://nsp-forwarder.vercel.app/moonlight).

### Manual Arguments
Pass the following arguments to `Moonlight-Switch.nro`:
- `--ip` — IP address of your host PC
- `--appid` — App ID from your Favorites list (stored in `sdmc:/switch/moonlight/settings.json`)
- `--appname` — App name (without spaces)

Example:
```text
--ip=192.168.1.101 --appid=1233211234 --appname=Steam
```

## Building for Nintendo Switch 1

### Local Build (devkitPro / devkitA64)
Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) with `switch-dev` and required Switch portlibs, then configure and build using the `switch1` CMake preset (`ccache` and LTO are automatically enabled when available):

```bash
git clone https://github.com/tariqaq/Moonlight-Switch-Opt.git --recursive
cd Moonlight-Switch-Opt
cmake --preset switch1
cmake --build --preset switch1
```

### CI Builds
GitHub Actions builds the Switch 1 `.nro` release automatically using the `devkitpro/devkita64` toolchain and runs the host C++20 and Python regression test suites.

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
