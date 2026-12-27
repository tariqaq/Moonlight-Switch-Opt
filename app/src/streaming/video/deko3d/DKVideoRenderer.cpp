#if defined(__SWITCH__) && defined(BOREALIS_USE_DEKO3D)

#define FF_API_AVPICTURE

#include "DKVideoRenderer.hpp"
#include "Settings.hpp"
#include <borealis/platforms/switch/switch_platform.hpp>

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_nvtegra.h>
#include <libavutil/imgutils.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace {
using PostProcessClock = std::chrono::steady_clock;

static constexpr unsigned StaticCmdSize = 0x10000;
static constexpr unsigned BindCmdSize = 0x1000;
static constexpr unsigned UpdateCmdSliceSize = 0x1000;
static constexpr size_t MaxFrameMappings = 32;
#ifdef SUPPORT_UPSCALING
static constexpr unsigned PresentCmdSize = 0x4000;
#endif

struct Vertex {
    float position[3];
    float uv[2];
};

constexpr std::array VertexAttribState = {
    DkVtxAttribState{0, 0, offsetof(Vertex, position), DkVtxAttribSize_3x32,
                     DkVtxAttribType_Float, 0},
    DkVtxAttribState{0, 0, offsetof(Vertex, uv), DkVtxAttribSize_2x32,
                     DkVtxAttribType_Float, 0},
};

constexpr std::array VertexBufferState = {
    DkVtxBufferState{sizeof(Vertex), 0},
};

constexpr std::array QuadVertexData = {
    Vertex{{-1.0f, +1.0f, 0.0f}, {0.0f, 0.0f}},
    Vertex{{-1.0f, -1.0f, 0.0f}, {0.0f, 1.0f}},
    Vertex{{+1.0f, -1.0f, 0.0f}, {1.0f, 1.0f}},
    Vertex{{+1.0f, +1.0f, 0.0f}, {1.0f, 0.0f}},
};

dk_clarity::ClarityLevel toClarityLevel(ClarityMode mode) {
    switch (mode) {
    case ClarityMode::OFF:
        return dk_clarity::ClarityLevel::Off;
    case ClarityMode::CRISP:
        return dk_clarity::ClarityLevel::Crisp;
    case ClarityMode::BALANCED:
    default:
        return dk_clarity::ClarityLevel::Balanced;
    }
}

void getFrameColorInfo(const AVFrame* frame,
                       dk_clarity::ColorSpace& colorSpace, bool& colorFull) {
    colorFull = (frame->color_range == AVCOL_RANGE_JPEG);

    // NVDEC/NVTEGRA frames can report JPEG range even when stream
    // negotiation requested limited range. This manifests as lifted blacks.
    if (frame->format == AV_PIX_FMT_NVTEGRA &&
        frame->color_range == AVCOL_RANGE_JPEG) {
        colorFull = false;
    }

    switch (frame->colorspace) {
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_BT470BG:
        colorSpace = dk_clarity::ColorSpace::BT601;
        break;
    case AVCOL_SPC_BT709:
        colorSpace = dk_clarity::ColorSpace::BT709;
        break;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
        colorSpace = dk_clarity::ColorSpace::BT2020;
        break;
    default:
        // Switch 1 requests COLORSPACE_REC_709; default unspecified frames to
        // BT.709 rather than BT.601 to avoid Rec.601 color shifts.
        colorSpace = dk_clarity::ColorSpace::BT709;
        break;
    }
}

bool configsEqual(const dk_clarity::RenderConfig& a,
                  const dk_clarity::RenderConfig& b) {
    return a.frameWidth == b.frameWidth && a.frameHeight == b.frameHeight &&
           a.screenWidth == b.screenWidth && a.screenHeight == b.screenHeight &&
           a.colorSpace == b.colorSpace && a.colorFull == b.colorFull &&
           a.clarityLevel == b.clarityLevel &&
           std::fabs(a.sharpness - b.sharpness) < 1e-4f &&
           a.debanding == b.debanding &&
           std::fabs(a.debandingStrength - b.debandingStrength) < 1e-4f &&
           a.upscalingEnabled == b.upscalingEnabled &&
           a.upscalingShadersAvailable == b.upscalingShadersAvailable;
}

void recordMarginClears(dk::CmdBuf& cb,
                        const dk_clarity::ClearPlan& clearPlan) {
    for (int i = 0; i < clearPlan.marginCount; ++i) {
        const auto& m = clearPlan.margins[i];
        if (m.width <= 0 || m.height <= 0) {
            continue;
        }
        cb.setScissors(
            0, {{{static_cast<uint32_t>(m.x), static_cast<uint32_t>(m.y),
                  static_cast<uint32_t>(m.width),
                  static_cast<uint32_t>(m.height)}}});
        cb.clearColor(0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
    }
}

void restoreFullscreenViewportScissor(dk::CmdBuf& cb, int screenWidth,
                                      int screenHeight) {
    cb.setViewports(0, {{{0.0f, 0.0f, static_cast<float>(screenWidth),
                          static_cast<float>(screenHeight), 0.0f, 1.0f}}});
    cb.setScissors(0, {{{0, 0, static_cast<uint32_t>(screenWidth),
                         static_cast<uint32_t>(screenHeight)}}});
}

uint64_t toMicroseconds(PostProcessClock::duration duration) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(duration)
            .count());
}
} // namespace

DKVideoRenderer::DKVideoRenderer() {}

DKVideoRenderer::~DKVideoRenderer() {
    if (vctx != nullptr) {
        vctx->setSkipNextClear(false);
        queue.waitIdle();
    }

    clearFrameMappings();
#ifdef SUPPORT_UPSCALING
    releaseUpscalingTarget();
    easuUniformBuffer.destroy();
    rcasUniformBuffer.destroy();
#endif
    releaseImageSlots();
    vertexBuffer.destroy();
    clarityUniformBuffer.destroy();
}

dk_clarity::RenderConfig
DKVideoRenderer::buildRenderConfig(int width, int height,
                                   AVFrame* frame) const {
    dk_clarity::RenderConfig cfg = {};
    cfg.frameWidth = frame ? frame->width : 0;
    cfg.frameHeight = frame ? frame->height : 0;
    cfg.screenWidth = width;
    cfg.screenHeight = height;

    if (frame) {
        getFrameColorInfo(frame, cfg.colorSpace, cfg.colorFull);
    }

    auto& settings = Settings::instance();
    cfg.clarityLevel = toClarityLevel(settings.clarity_mode());
    cfg.sharpness = settings.sharpness();
    cfg.debanding = settings.debanding();
    cfg.debandingStrength = settings.debanding_strength();
    cfg.upscalingEnabled = settings.upscaling();

#ifdef SUPPORT_UPSCALING
    cfg.upscalingShadersAvailable =
        static_cast<bool>(upscalingFragmentShader) &&
        static_cast<bool>(easuUniformBuffer);
#else
    cfg.upscalingShadersAvailable = false;
#endif
    return cfg;
}

void DKVideoRenderer::checkAndInitialize(int width, int height,
                                         AVFrame* frame) {
    if (m_is_initialized)
        return;

    brls::Logger::info("{}: {} / {}", __PRETTY_FUNCTION__, width, height);

    m_frame_width = frame->width;
    m_frame_height = frame->height;
    m_screen_width = width;
    m_screen_height = height;

    vctx = (brls::SwitchVideoContext*)brls::Application::getPlatform()
               ->getVideoContext();
    dev = vctx->getDeko3dDevice();
    queue = vctx->getQueue();

    // Create the memory pools
    pool_code.emplace(dev,
                      DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached |
                          DkMemBlockFlags_Code,
                      128 * 1024);
    pool_data.emplace(dev,
                      DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached,
                      1 * 1024 * 1024);
#ifdef SUPPORT_UPSCALING
    pool_images.emplace(dev,
                        DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
#endif

    // Static draw command buffer
    cmdbuf = dk::CmdBufMaker{dev}.create();
    CMemPool::Handle cmdmem = pool_data->allocate(StaticCmdSize);
    cmdbuf.addMemory(cmdmem.getMemBlock(), cmdmem.getOffset(),
                     cmdmem.getSize());

    // Per-FrameMapping texture bind command buffer (pre-recorded once per surface)
    bindCmdbuf = dk::CmdBufMaker{dev}.create();
    CMemPool::Handle bindCmdmem = pool_data->allocate(BindCmdSize);
    bindCmdbuf.addMemory(bindCmdmem.getMemBlock(), bindCmdmem.getOffset(),
                         bindCmdmem.getSize());

    // Dynamic descriptor update command buffer with a tiny ring
    updateCmdbuf = dk::CmdBufMaker{dev}.create();
    updateCmdMemRing.allocate(*pool_data, UpdateCmdSliceSize);
#ifdef SUPPORT_UPSCALING
    rcasPresentCmdbuf = dk::CmdBufMaker{dev}.create();
    CMemPool::Handle presentCmdmem = pool_data->allocate(PresentCmdSize);
    rcasPresentCmdbuf.addMemory(presentCmdmem.getMemBlock(),
                                presentCmdmem.getOffset(),
                                presentCmdmem.getSize());
#endif

    // Load shaders
    if (!vertexShader.load(*pool_code, "romfs:/shaders/basic_vsh.dksh")) {
        brls::Logger::error("{}: Failed to load basic vertex shader",
                            __PRETTY_FUNCTION__);
        return;
    }
    if (!clarityFragmentShader.load(*pool_code,
                                    "romfs:/shaders/clarity_fsh.dksh")) {
        brls::Logger::error("{}: Failed to load clarity fragment shader",
                            __PRETTY_FUNCTION__);
        return;
    }
    if (!passthroughFragmentShader.load(*pool_code,
                                        "romfs:/shaders/passthrough_fsh.dksh")) {
        brls::Logger::warning(
            "{}: Failed to load passthrough fragment shader, falling back to clarity_fsh",
            __PRETTY_FUNCTION__);
    }
#ifdef SUPPORT_UPSCALING
    if (!upscalingFragmentShader.load(*pool_code,
                                      "romfs:/shaders/upscaling_fsh.dksh")) {
        brls::Logger::warning("{}: Failed to load Switch EASU shader",
                              __PRETTY_FUNCTION__);
    }
    if (!rcasFragmentShader.load(*pool_code, "romfs:/shaders/rcas_fsh.dksh")) {
        brls::Logger::warning("{}: Failed to load Switch RCAS shader",
                              __PRETTY_FUNCTION__);
    }
#endif

    // Load the fullscreen quad vertex buffer
    vertexBuffer = pool_data->allocate(sizeof(QuadVertexData), alignof(Vertex));
    memcpy(vertexBuffer.getCpuAddr(), QuadVertexData.data(),
           vertexBuffer.getSize());

    // Allocate uniform buffers
    clarityUniformBuffer = pool_data->allocate(
        sizeof(dk_clarity::ClarityUniforms), DK_UNIFORM_BUF_ALIGNMENT);
#ifdef SUPPORT_UPSCALING
    easuUniformBuffer = pool_data->allocate(
        sizeof(dk_clarity::EasuNv12Constants), DK_UNIFORM_BUF_ALIGNMENT);
    rcasUniformBuffer = pool_data->allocate(sizeof(dk_clarity::RcasConstants),
                                            DK_UNIFORM_BUF_ALIGNMENT);
#endif

    // Allocate optional intermediate target descriptor slot for 2-pass EASU->RCAS
    // (luma/chroma descriptor slots are allocated per FrameMapping on first sight)
#ifdef SUPPORT_UPSCALING
    upscalingTextureId = vctx->allocateImageIndex();
    if (upscalingTextureId < 0) {
        brls::Logger::error("{}: Failed to reserve upscaling image descriptor slot",
                            __PRETTY_FUNCTION__);
        releaseImageSlots();
        return;
    }
    brls::Logger::debug("{}: Upscaling texture ID {}", __PRETTY_FUNCTION__,
                        upscalingTextureId);
#endif

    updateFrameLayouts();
    recordStaticCommands(frame);

    m_is_initialized = true;
}

void DKVideoRenderer::updateFrameLayouts() {
    dk::ImageLayoutMaker{dev}
        .setType(DkImageType_2D)
        .setFormat(DkImageFormat_R8_Unorm)
        .setDimensions(m_frame_width, m_frame_height, 1)
        .setFlags(DkImageFlags_UsageLoadStore | DkImageFlags_Usage2DEngine |
                  DkImageFlags_UsageVideo)
        .initialize(lumaMappingLayout);

    dk::ImageLayoutMaker{dev}
        .setType(DkImageType_2D)
        .setFormat(DkImageFormat_RG8_Unorm)
        .setDimensions(m_frame_width / 2, m_frame_height / 2, 1)
        .setFlags(DkImageFlags_UsageLoadStore | DkImageFlags_Usage2DEngine |
                  DkImageFlags_UsageVideo)
        .initialize(chromaMappingLayout);
}

#ifdef SUPPORT_UPSCALING
bool DKVideoRenderer::ensureUpscalingTarget(int width, int height) {
    if (!pool_images || upscalingTextureId < 0 || width <= 0 || height <= 0) {
        return false;
    }

    if (upscalingTargetHandle && m_upscaling_target_width == width &&
        m_upscaling_target_height == height) {
        return true;
    }

    releaseUpscalingTarget();

    dk::ImageLayoutMaker{dev}
        .setType(DkImageType_2D)
        .setFormat(DkImageFormat_RGBA8_Unorm)
        .setDimensions(width, height, 1)
        .setFlags(DkImageFlags_UsageRender)
        .initialize(upscalingTargetLayout);

    upscalingTargetHandle = pool_images->allocate(
        upscalingTargetLayout.getSize(), upscalingTargetLayout.getAlignment());
    if (!upscalingTargetHandle) {
        brls::Logger::error("{}: Failed to allocate upscaling render target",
                            __PRETTY_FUNCTION__);
        return false;
    }

    upscalingTargetImage.initialize(upscalingTargetLayout,
                                    upscalingTargetHandle.getMemBlock(),
                                    upscalingTargetHandle.getOffset());
    upscalingTargetDesc.initialize(upscalingTargetImage);

    updateCmdMemRing.begin(updateCmdbuf);
    const bool updated = vctx->updateImageDescriptor(
        updateCmdbuf, upscalingTextureId, upscalingTargetDesc);
    if (updated) {
        vctx->invalidateImageDescriptors(updateCmdbuf);
    }
    queue.submitCommands(updateCmdMemRing.end(updateCmdbuf));

    if (!updated) {
        brls::Logger::error("{}: Failed to bind upscaling target descriptor",
                            __PRETTY_FUNCTION__);
        releaseUpscalingTarget();
        return false;
    }

    m_upscaling_target_width = width;
    m_upscaling_target_height = height;
    return true;
}

void DKVideoRenderer::releaseUpscalingTarget() {
    upscalingTargetHandle.destroy();
    upscalingTargetImage = dk::Image{};
    upscalingTargetLayout = dk::ImageLayout{};
    upscalingTargetDesc = dk::ImageDescriptor{};
    m_upscaling_target_width = 0;
    m_upscaling_target_height = 0;
    m_last_easu_data0 = nullptr;
    m_last_easu_data1 = nullptr;
    m_last_easu_pts = AV_NOPTS_VALUE;
}

bool DKVideoRenderer::submitRcasPresentPass() {
    if (m_active_plan.mode != dk_clarity::PipelineMode::TwoPassEasuRcas ||
        !vctx || upscalingTextureId < 0 || !upscalingTargetHandle ||
        !rcasFragmentShader || !rcasUniformBuffer) {
        return false;
    }

    const int slot = vctx->getImageSlot();
    if (slot < 0 || slot >= static_cast<int>(brls::FRAMEBUFFERS_COUNT) ||
        rcasPresentCmdLists[slot] == 0) {
        return false;
    }

    const auto stageStart = PostProcessClock::now();

    queue.submitCommands(rcasPresentCmdLists[slot]);

    const uint64_t elapsedUs =
        toMicroseconds(PostProcessClock::now() - stageStart);
    m_video_render_stats_progress.total_sharpening_time += elapsedUs;
    m_video_render_stats_progress.sharpened_frames++;
    if (m_active_plan.useDebanding) {
        m_video_render_stats_progress.dithered_frames++;
    }
    return true;
}
#endif

void DKVideoRenderer::recordStaticCommands(AVFrame* frame) {
    dk_clarity::RenderConfig cfg =
        buildRenderConfig(m_screen_width, m_screen_height, frame);
    dk_clarity::PipelinePlan plan = dk_clarity::selectPipelinePlan(cfg);

#ifdef SUPPORT_UPSCALING
    if (plan.mode == dk_clarity::PipelineMode::TwoPassEasuRcas) {
        const auto& vr = plan.clearPlan.videoRect;
        const bool rcasReady =
            static_cast<bool>(rcasFragmentShader) &&
            static_cast<bool>(rcasUniformBuffer) &&
            ensureUpscalingTarget(vr.width, vr.height);
        if (!rcasReady) {
            brls::Logger::warning(
                "{}: RCAS resources unavailable, falling back to single-pass EASU",
                __PRETTY_FUNCTION__);
            plan.mode = dk_clarity::PipelineMode::SinglePassEasu;
            plan.passCount = 1;
            plan.intermediateTargetCount = 0;
            plan.useRcas = false;
            releaseUpscalingTarget();
        }
    } else {
        // Zero intermediate RGBA8 targets for 1-pass native/downscale/EASU!
        releaseUpscalingTarget();
    }
#else
    plan.mode = dk_clarity::PipelineMode::SinglePassClarity;
    plan.passCount = 1;
    plan.intermediateTargetCount = 0;
    plan.useEasu = false;
    plan.useRcas = false;
#endif

    dk::RasterizerState rasterizerState;
    dk::DepthStencilState depthStencilState;
    dk::ColorState colorState;
    dk::ColorWriteState colorWriteState;

    cmdbuf.clear();
#ifdef SUPPORT_UPSCALING
    if (rcasPresentCmdbuf) {
        rcasPresentCmdbuf.clear();
    }
    for (unsigned i = 0; i < brls::FRAMEBUFFERS_COUNT; ++i) {
        rcasPresentCmdLists[i] = 0;
    }
#endif

    auto bindFullscreenState = [&](const CShader& fragmentShaderRef) {
        cmdbuf.bindShaders(DkStageFlag_GraphicsMask,
                           {vertexShader, fragmentShaderRef});
        cmdbuf.bindRasterizerState(rasterizerState);
        cmdbuf.bindDepthStencilState(
            depthStencilState.setDepthTestEnable(false)
                .setDepthWriteEnable(false)
                .setStencilTestEnable(false));
        cmdbuf.bindColorState(colorState);
        cmdbuf.bindColorWriteState(colorWriteState);
        cmdbuf.bindVtxBuffer(0, vertexBuffer.getGpuAddr(),
                             vertexBuffer.getSize());
        cmdbuf.bindVtxAttribState(VertexAttribState);
        cmdbuf.bindVtxBufferState(VertexBufferState);
    };

    const auto& vr = plan.clearPlan.videoRect;

#ifdef SUPPORT_UPSCALING
    if (plan.mode == dk_clarity::PipelineMode::TwoPassEasuRcas) {
        const dk_clarity::EasuNv12Constants easuConstants =
            dk_clarity::buildEasuNv12Constants(cfg, plan);
        m_active_rcas_constants = dk_clarity::buildRcasConstants(plan);

        // Upload static UBOs once here instead of pushConstants every frame.
        updateCmdMemRing.begin(updateCmdbuf);
        updateCmdbuf.pushConstants(easuUniformBuffer.getGpuAddr(),
                                   easuUniformBuffer.getSize(), 0,
                                   sizeof(easuConstants), &easuConstants);
        updateCmdbuf.pushConstants(rcasUniformBuffer.getGpuAddr(),
                                   rcasUniformBuffer.getSize(), 0,
                                   sizeof(m_active_rcas_constants),
                                   &m_active_rcas_constants);
        queue.submitCommands(updateCmdMemRing.end(updateCmdbuf));

        // Pass 1: Direct NV12 -> exact YUV->RGB -> FSR1 EASU -> upscalingTargetImage
        // (No intermediate sourceTargetImage, no clearColor needed for opaque draw)
        dk::ImageView target{upscalingTargetImage};
        cmdbuf.bindRenderTargets(&target);
        cmdbuf.setViewports(
            0, {{{0.0f, 0.0f, static_cast<float>(vr.width),
                  static_cast<float>(vr.height), 0.0f, 1.0f}}});
        cmdbuf.setScissors(0, {{{0, 0, static_cast<uint32_t>(vr.width),
                                 static_cast<uint32_t>(vr.height)}}});

        bindFullscreenState(upscalingFragmentShader);
        cmdbuf.bindUniformBuffer(DkStage_Fragment, 0,
                                 easuUniformBuffer.getGpuAddr(),
                                 easuUniformBuffer.getSize());
        cmdbuf.draw(DkPrimitive_Quads, QuadVertexData.size(), 1, 0, 0);

        // RCAS samples a cross-tile 5-tap neighborhood, so wait for all fragments
        // and invalidate image caches before Pass 2 reads upscalingTargetImage.
        cmdbuf.barrier(DkBarrier_Fragments, DkInvalidateFlags_Image);

        // Pre-record Pass 2 (RCAS + IGN -> swapchain) once per swapchain slot,
        // re-attaching depthBuffer so subsequent NanoVG stencil fills work.
        if (rcasPresentCmdbuf && vctx) {
            dk::Image* depthBuffer = vctx->getDepthBuffer();
            for (unsigned slot = 0; slot < brls::FRAMEBUFFERS_COUNT; ++slot) {
                dk::Image* fb = vctx->getFramebuffer(static_cast<int>(slot));
                if (!fb) {
                    continue;
                }

                dk::ImageView colorTarget{*fb};
                if (depthBuffer) {
                    dk::ImageView depthTarget{*depthBuffer};
                    rcasPresentCmdbuf.bindRenderTargets(&colorTarget, &depthTarget);
                } else {
                    rcasPresentCmdbuf.bindRenderTargets(&colorTarget);
                }

                recordMarginClears(rcasPresentCmdbuf, plan.clearPlan);

                rcasPresentCmdbuf.setViewports(
                    0, {{{static_cast<float>(vr.x), static_cast<float>(vr.y),
                          static_cast<float>(vr.width),
                          static_cast<float>(vr.height), 0.0f, 1.0f}}});
                rcasPresentCmdbuf.setScissors(
                    0, {{{static_cast<uint32_t>(vr.x),
                          static_cast<uint32_t>(vr.y),
                          static_cast<uint32_t>(vr.width),
                          static_cast<uint32_t>(vr.height)}}});

                rcasPresentCmdbuf.bindRasterizerState(rasterizerState);
                rcasPresentCmdbuf.bindDepthStencilState(
                    depthStencilState.setDepthTestEnable(false)
                        .setDepthWriteEnable(false)
                        .setStencilTestEnable(false));
                rcasPresentCmdbuf.bindColorState(colorState);
                rcasPresentCmdbuf.bindColorWriteState(colorWriteState);
                rcasPresentCmdbuf.bindVtxBuffer(0, vertexBuffer.getGpuAddr(),
                                                vertexBuffer.getSize());
                rcasPresentCmdbuf.bindVtxAttribState(VertexAttribState);
                rcasPresentCmdbuf.bindVtxBufferState(VertexBufferState);

                rcasPresentCmdbuf.bindShaders(
                    DkStageFlag_GraphicsMask,
                    {vertexShader, rcasFragmentShader});
                rcasPresentCmdbuf.bindTextures(
                    DkStage_Fragment, 0,
                    dkMakeTextureHandle(upscalingTextureId, 0));
                rcasPresentCmdbuf.bindUniformBuffer(
                    DkStage_Fragment, 0, rcasUniformBuffer.getGpuAddr(),
                    rcasUniformBuffer.getSize());
                rcasPresentCmdbuf.draw(DkPrimitive_Quads, QuadVertexData.size(),
                                       1, 0, 0);

                if (plan.clearPlan.marginCount > 0) {
                    restoreFullscreenViewportScissor(
                        rcasPresentCmdbuf, m_screen_width, m_screen_height);
                }

                rcasPresentCmdLists[slot] = rcasPresentCmdbuf.finishList();
            }
        }
    } else if (plan.mode == dk_clarity::PipelineMode::SinglePassEasu) {
        const dk_clarity::EasuNv12Constants easuConstants =
            dk_clarity::buildEasuNv12Constants(cfg, plan);

        updateCmdMemRing.begin(updateCmdbuf);
        updateCmdbuf.pushConstants(easuUniformBuffer.getGpuAddr(),
                                   easuUniformBuffer.getSize(), 0,
                                   sizeof(easuConstants), &easuConstants);
        queue.submitCommands(updateCmdMemRing.end(updateCmdbuf));

        // Single pass: Direct NV12 -> FSR1 EASU + folded IGN -> swapchain
        recordMarginClears(cmdbuf, plan.clearPlan);
        cmdbuf.setViewports(
            0, {{{static_cast<float>(vr.x), static_cast<float>(vr.y),
                  static_cast<float>(vr.width), static_cast<float>(vr.height),
                  0.0f, 1.0f}}});
        cmdbuf.setScissors(
            0, {{{static_cast<uint32_t>(vr.x), static_cast<uint32_t>(vr.y),
                  static_cast<uint32_t>(vr.width),
                  static_cast<uint32_t>(vr.height)}}});

        bindFullscreenState(upscalingFragmentShader);
        cmdbuf.bindUniformBuffer(DkStage_Fragment, 0,
                                 easuUniformBuffer.getGpuAddr(),
                                 easuUniformBuffer.getSize());
        cmdbuf.draw(DkPrimitive_Quads, QuadVertexData.size(), 1, 0, 0);

        if (plan.clearPlan.marginCount > 0) {
            restoreFullscreenViewportScissor(cmdbuf, m_screen_width,
                                             m_screen_height);
        }
    } else
#endif
    {
        const dk_clarity::ClarityUniforms clarityUniforms =
            dk_clarity::buildClarityUniforms(cfg, plan);

        updateCmdMemRing.begin(updateCmdbuf);
        updateCmdbuf.pushConstants(clarityUniformBuffer.getGpuAddr(),
                                   clarityUniformBuffer.getSize(), 0,
                                   sizeof(clarityUniforms), &clarityUniforms);
        queue.submitCommands(updateCmdMemRing.end(updateCmdbuf));

        // Single pass: Direct NV12 -> clarity_fsh (downscale/edge-chroma/CAS/IGN)
        // directly to the already-bound swapchain framebuffer (0 intermediate targets!)
        recordMarginClears(cmdbuf, plan.clearPlan);
        cmdbuf.setViewports(
            0, {{{static_cast<float>(vr.x), static_cast<float>(vr.y),
                  static_cast<float>(vr.width), static_cast<float>(vr.height),
                  0.0f, 1.0f}}});
        cmdbuf.setScissors(
            0, {{{static_cast<uint32_t>(vr.x), static_cast<uint32_t>(vr.y),
                  static_cast<uint32_t>(vr.width),
                  static_cast<uint32_t>(vr.height)}}});

        const bool usePassthrough =
            static_cast<bool>(passthroughFragmentShader) &&
            clarityUniforms.clarity_ctrl[0] <= 0.001f &&
            clarityUniforms.clarity_ctrl[2] <= 0.001f &&
            clarityUniforms.clarity_ctrl[3] < 0.5f &&
            clarityUniforms.deband_ctrl[0] < 0.5f;
        bindFullscreenState(usePassthrough ? passthroughFragmentShader
                                           : clarityFragmentShader);
        cmdbuf.bindUniformBuffer(DkStage_Fragment, 0,
                                 clarityUniformBuffer.getGpuAddr(),
                                 clarityUniformBuffer.getSize());
        cmdbuf.draw(DkPrimitive_Quads, QuadVertexData.size(), 1, 0, 0);

        if (plan.clearPlan.marginCount > 0) {
            restoreFullscreenViewportScissor(cmdbuf, m_screen_width,
                                             m_screen_height);
        }
    }

    cmdlist = cmdbuf.finishList();
    m_active_config = cfg;
    m_active_plan = plan;
#ifdef SUPPORT_UPSCALING
    m_framebuffer_generation = vctx ? vctx->getFramebufferGeneration() : 0;
    m_last_easu_data0 = nullptr;
    m_last_easu_data1 = nullptr;
    m_last_easu_pts = AV_NOPTS_VALUE;
#endif
}

void DKVideoRenderer::updateRenderState(int width, int height, AVFrame* frame) {
    const dk_clarity::RenderConfig requested =
        buildRenderConfig(width, height, frame);
#ifdef SUPPORT_UPSCALING
    const uint32_t fbGen = vctx ? vctx->getFramebufferGeneration() : 0;
    if (configsEqual(requested, m_active_config) &&
        fbGen == m_framebuffer_generation) {
        return;
    }
#else
    if (configsEqual(requested, m_active_config)) {
        return;
    }
#endif

    const bool frameSizeChanged =
        m_frame_width != frame->width || m_frame_height != frame->height;

    queue.waitIdle();

    if (frameSizeChanged) {
        m_frame_width = frame->width;
        m_frame_height = frame->height;
        clearFrameMappings();
        updateFrameLayouts();
    }

    m_screen_width = width;
    m_screen_height = height;
    recordStaticCommands(frame);
}

void DKVideoRenderer::clearFrameMappings() {
    if (vctx != nullptr) {
        for (auto& mapping : frameMappings) {
            if (mapping.lumaTexId >= 0) {
                vctx->freeImageIndex(mapping.lumaTexId);
                mapping.lumaTexId = -1;
            }
            if (mapping.chromaTexId >= 0) {
                vctx->freeImageIndex(mapping.chromaTexId);
                mapping.chromaTexId = -1;
            }
        }
    }
    frameMappings.clear();
    if (bindCmdbuf) {
        bindCmdbuf.clear();
    }
    currentMappingIndex = -1;
    m_last_mapped_frame = nullptr;
    m_last_mapped_data0 = nullptr;
    m_last_mapped_data1 = nullptr;
#ifdef SUPPORT_UPSCALING
    m_last_easu_data0 = nullptr;
    m_last_easu_data1 = nullptr;
    m_last_easu_pts = AV_NOPTS_VALUE;
#endif
}

void DKVideoRenderer::updateFrameMapping(AVFrame* frame) {
    if (!frame || !vctx)
        return;

    if (currentMappingIndex >= 0 && frame == m_last_mapped_frame &&
        frame->data[0] == m_last_mapped_data0 &&
        frame->data[1] == m_last_mapped_data1) {
        return;
    }

    AVNVTegraMap* map = av_nvtegra_frame_get_fbuf_map(frame);
    if (!map)
        return;

    uint32_t handle = av_nvtegra_map_get_handle(map);
    void* cpuAddr = av_nvtegra_map_get_addr(map);
    uint32_t size = av_nvtegra_map_get_size(map);
    uint32_t chromaOffset =
        static_cast<uint32_t>(frame->data[1] - frame->data[0]);

    int mappingIndex = -1;
    if (currentMappingIndex >= 0 &&
        currentMappingIndex < static_cast<int>(frameMappings.size())) {
        const auto& currentMapping = frameMappings[currentMappingIndex];
        if (currentMapping.handle == handle &&
            currentMapping.cpuAddr == cpuAddr &&
            currentMapping.size == size &&
            currentMapping.chromaOffset == chromaOffset) {
            m_last_mapped_frame = frame;
            m_last_mapped_data0 = frame->data[0];
            m_last_mapped_data1 = frame->data[1];
            return;
        }
    }

    for (size_t i = 0; i < frameMappings.size(); ++i) {
        const auto& mapping = frameMappings[i];
        if (mapping.handle == handle && mapping.cpuAddr == cpuAddr &&
            mapping.size == size && mapping.chromaOffset == chromaOffset) {
            mappingIndex = static_cast<int>(i);
            break;
        }
    }

    if (mappingIndex < 0) {
        if (frameMappings.size() >= MaxFrameMappings) {
            queue.waitIdle();
            clearFrameMappings();
        }

        const int lumaTexId = vctx->allocateImageIndex();
        const int chromaTexId = vctx->allocateImageIndex();
        if (lumaTexId < 0 || chromaTexId < 0) {
            if (lumaTexId >= 0) {
                vctx->freeImageIndex(lumaTexId);
            }
            if (chromaTexId >= 0) {
                vctx->freeImageIndex(chromaTexId);
            }
            brls::Logger::error(
                "{}: Failed to allocate per-mapping image descriptor slots",
                __PRETTY_FUNCTION__);
            return;
        }

        FrameMapping mapping;
        mapping.handle = handle;
        mapping.cpuAddr = cpuAddr;
        mapping.size = size;
        mapping.chromaOffset = chromaOffset;
        mapping.lumaTexId = lumaTexId;
        mapping.chromaTexId = chromaTexId;

        mapping.memblock = dk::MemBlockMaker{dev, size}
                               .setFlags(DkMemBlockFlags_CpuUncached |
                                         DkMemBlockFlags_GpuCached |
                                         DkMemBlockFlags_Image)
                               .setStorage(cpuAddr)
                               .create();

        mapping.luma.initialize(lumaMappingLayout, mapping.memblock, 0);
        mapping.chroma.initialize(chromaMappingLayout, mapping.memblock,
                                  chromaOffset);

        mapping.lumaDesc.initialize(mapping.luma);
        mapping.chromaDesc.initialize(mapping.chroma);

        updateCmdMemRing.begin(updateCmdbuf);
        const bool updatedLuma = vctx->updateImageDescriptor(
            updateCmdbuf, mapping.lumaTexId, mapping.lumaDesc);
        const bool updatedChroma = vctx->updateImageDescriptor(
            updateCmdbuf, mapping.chromaTexId, mapping.chromaDesc);
        if (updatedLuma && updatedChroma) {
            vctx->invalidateImageDescriptors(updateCmdbuf);
        }
        queue.submitCommands(updateCmdMemRing.end(updateCmdbuf));

        if (!updatedLuma || !updatedChroma) {
            vctx->freeImageIndex(mapping.lumaTexId);
            vctx->freeImageIndex(mapping.chromaTexId);
            brls::Logger::error("{}: Failed to upload video descriptors",
                                __PRETTY_FUNCTION__);
            return;
        }

        bindCmdbuf.bindTextures(DkStage_Fragment, 0,
                                dkMakeTextureHandle(mapping.lumaTexId, 0));
        bindCmdbuf.bindTextures(DkStage_Fragment, 1,
                                dkMakeTextureHandle(mapping.chromaTexId, 0));
        mapping.bindCmdList = bindCmdbuf.finishList();
        if (mapping.bindCmdList == 0) {
            vctx->freeImageIndex(mapping.lumaTexId);
            vctx->freeImageIndex(mapping.chromaTexId);
            brls::Logger::error("{}: Failed to record bind command list",
                                __PRETTY_FUNCTION__);
            return;
        }

        frameMappings.emplace_back(std::move(mapping));
        mappingIndex = static_cast<int>(frameMappings.size()) - 1;

        brls::Logger::debug("{}: Added mapping for handle {} (luma={}, chroma={})",
                            __PRETTY_FUNCTION__, handle, lumaTexId,
                            chromaTexId);
    }

    currentMappingIndex = mappingIndex;
    m_last_mapped_frame = frame;
    m_last_mapped_data0 = frame->data[0];
    m_last_mapped_data1 = frame->data[1];
}

void DKVideoRenderer::invalidateHardwareResources() {
    if (!m_is_initialized) {
        return;
    }

    // frameMappings wrap decoder pool buffers keyed by their nvmap handle and
    // CPU address. After a sleep an entry can still match by handle while no
    // longer describing the memory the GPU samples, which faults the GPU
    // (orange screen, #306). Drop them all; updateFrameMapping() rebuilds the
    // one the next frame needs, as it does when the frame size changes.
    if (vctx != nullptr) {
        vctx->setSkipNextClear(false);
    }
    queue.waitIdle();
    clearFrameMappings();
}

void DKVideoRenderer::releaseImageSlots() {
    if (!vctx) {
        return;
    }

#ifdef SUPPORT_UPSCALING
    if (upscalingTextureId >= 0) {
        vctx->freeImageIndex(upscalingTextureId);
        upscalingTextureId = -1;
    }
#endif
}

int frames = 0;
uint64_t timeCount = 0;

void DKVideoRenderer::draw(NVGcontext* vg, int width, int height,
                           AVFrame* frame, int imageFormat) {
    checkAndInitialize(width, height, frame);
    if (!m_is_initialized) {
        return;
    }

    uint64_t before_render = LiGetMillis();

    if (!m_video_render_stats_progress.rendered_frames) {
        m_video_render_stats_progress.measurement_start_timestamp =
            before_render;
    }

    updateRenderState(width, height, frame);
    updateFrameMapping(frame);

    if (cmdlist != 0 && currentMappingIndex >= 0 &&
        currentMappingIndex < static_cast<int>(frameMappings.size()) &&
        frameMappings[currentMappingIndex].bindCmdList != 0) {
        const DkCmdList activeBindCmdList =
            frameMappings[currentMappingIndex].bindCmdList;
#ifdef SUPPORT_UPSCALING
        if (m_active_plan.mode == dk_clarity::PipelineMode::TwoPassEasuRcas) {
            const auto postProcessStart = PostProcessClock::now();
            const bool easuUpToDate =
                frame && m_last_easu_data0 != nullptr &&
                frame->data[0] == m_last_easu_data0 &&
                frame->data[1] == m_last_easu_data1 &&
                frame->pts != AV_NOPTS_VALUE &&
                frame->pts == m_last_easu_pts;

            if (!easuUpToDate) {
                const auto upscalingStageStart = PostProcessClock::now();

                // Pass 1 (NV12 -> EASU -> upscalingTargetImage) with fragment
                // barrier at end of cmdlist.
                queue.submitCommands(activeBindCmdList);
                queue.submitCommands(cmdlist);

                m_last_easu_data0 = frame ? frame->data[0] : nullptr;
                m_last_easu_data1 = frame ? frame->data[1] : nullptr;
                m_last_easu_pts = frame ? frame->pts : AV_NOPTS_VALUE;

                m_video_render_stats_progress.total_upscaling_time +=
                    toMicroseconds(PostProcessClock::now() -
                                   upscalingStageStart);
                m_video_render_stats_progress.upscaled_frames++;
            }

            // Pass 2 (upscalingTargetImage -> RCAS + IGN -> swapchain)
            // SwitchVideoContext::endFrame() flushes the queue on presentImage().
            const bool submittedPresent = submitRcasPresentPass();
            if (m_active_plan.clearPlan.skipFullClear) {
                vctx->setSkipNextClear(true);
            }

            if (submittedPresent) {
                m_video_render_stats_progress.total_post_process_time +=
                    toMicroseconds(PostProcessClock::now() - postProcessStart);
                m_video_render_stats_progress.post_processed_frames++;
            }
        } else {
            const auto singlePassStart =
                m_active_plan.useEasu ? PostProcessClock::now()
                                      : PostProcessClock::time_point{};
            queue.submitCommands(activeBindCmdList);
            queue.submitCommands(cmdlist);
            if (m_active_plan.clearPlan.skipFullClear) {
                vctx->setSkipNextClear(true);
            }

            if (m_active_plan.useEasu) {
                m_video_render_stats_progress.total_upscaling_time +=
                    toMicroseconds(PostProcessClock::now() - singlePassStart);
                m_video_render_stats_progress.upscaled_frames++;
            }
        }
#else
        queue.submitCommands(activeBindCmdList);
        queue.submitCommands(cmdlist);
        if (m_active_plan.clearPlan.skipFullClear) {
            vctx->setSkipNextClear(true);
        }
#endif
    }

    const uint64_t after_render = LiGetMillis();
    const uint64_t render_time = after_render - before_render;
    frames++;
    timeCount += render_time;

    if (timeCount >= 5000) {
        brls::Logger::debug("FPS: {}", frames / 5.0f);
        frames = 0;
        timeCount -= 5000;
    }

    m_video_render_stats_progress.total_render_time += render_time;
    m_video_render_stats_progress.rendered_frames++;

    const uint64_t stats_interval_ms = 200;
    const uint64_t stats_now = after_render;
    if (stats_now - m_video_render_stats_progress.measurement_start_timestamp >=
        stats_interval_ms) {
        m_video_render_stats_cache = m_video_render_stats_progress;
        m_video_render_stats_progress = {};

        const uint64_t elapsed_time =
            stats_now - m_video_render_stats_cache.measurement_start_timestamp;
        m_video_render_stats_cache.rendered_fps =
            elapsed_time && m_video_render_stats_cache.rendered_frames > 1
                ? (float)(m_video_render_stats_cache.rendered_frames - 1) /
                      ((float)elapsed_time / 1000.0f)
                : 0.0f;

        m_video_render_stats_cache.rendering_time =
            m_video_render_stats_cache.rendered_frames
                ? (float)m_video_render_stats_cache.total_render_time /
                      (float)m_video_render_stats_cache.rendered_frames
                : 0.0f;

        m_video_render_stats_cache.post_processing_time =
            m_video_render_stats_cache.post_processed_frames
                ? ((float)m_video_render_stats_cache.total_post_process_time /
                   (float)m_video_render_stats_cache.post_processed_frames) /
                      1000.0f
                : 0.0f;

        m_video_render_stats_cache.dithering_time =
            m_video_render_stats_cache.dithered_frames
                ? ((float)m_video_render_stats_cache.total_dithering_time /
                   (float)m_video_render_stats_cache.dithered_frames) /
                      1000.0f
                : 0.0f;

        m_video_render_stats_cache.upscaling_time =
            m_video_render_stats_cache.upscaled_frames
                ? ((float)m_video_render_stats_cache.total_upscaling_time /
                   (float)m_video_render_stats_cache.upscaled_frames) /
                      1000.0f
                : 0.0f;

        m_video_render_stats_cache.sharpening_time =
            m_video_render_stats_cache.sharpened_frames
                ? ((float)m_video_render_stats_cache.total_sharpening_time /
                   (float)m_video_render_stats_cache.sharpened_frames) /
                      1000.0f
                : 0.0f;
    }
}

VideoRenderStats* DKVideoRenderer::video_render_stats() {
    return &m_video_render_stats_cache;
}

#endif // defined(__SWITCH__) && defined(BOREALIS_USE_DEKO3D)
