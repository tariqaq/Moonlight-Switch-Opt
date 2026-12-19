#if defined(__SWITCH__) && defined(BOREALIS_USE_DEKO3D)

#pragma once
#include "ClarityPipeline.hpp"
#include "IVideoRenderer.hpp"
#include <deko3d.hpp>

#include <borealis.hpp>
#include <borealis/platforms/switch/switch_video.hpp>
#include <nanovg/framework/CCmdMemRing.h>
#include <nanovg/framework/CShader.h>
#include <optional>
#include <vector>

class DKVideoRenderer : public IVideoRenderer {
  public:
    DKVideoRenderer();
    ~DKVideoRenderer();

    void draw(NVGcontext* vg, int width, int height, AVFrame* frame,
              int imageFormat) override;

    VideoRenderStats* video_render_stats() override;

    void invalidateHardwareResources() override;

    int getDecoderColorspace() override { return COLORSPACE_REC_709; }

  private:
    void checkAndInitialize(int width, int height, AVFrame* frame);
    [[nodiscard]] dk_clarity::RenderConfig
    buildRenderConfig(int width, int height, AVFrame* frame) const;
    void updateRenderState(int width, int height, AVFrame* frame);
    void updateFrameMapping(AVFrame* frame);
    void updateFrameLayouts();
    void recordStaticCommands(AVFrame* frame);
#ifdef SUPPORT_UPSCALING
    [[nodiscard]] bool ensureUpscalingTarget(int width, int height);
    void releaseUpscalingTarget();
    [[nodiscard]] bool submitRcasPresentPass();
#endif
    void releaseImageSlots();

    bool m_is_initialized = false;

    int m_frame_width = 0;
    int m_frame_height = 0;
    int m_screen_width = 0;
    int m_screen_height = 0;

    brls::SwitchVideoContext* vctx = nullptr;
    dk::Device dev;
    dk::Queue queue;

    std::optional<CMemPool> pool_code;
    std::optional<CMemPool> pool_data;
#ifdef SUPPORT_UPSCALING
    std::optional<CMemPool> pool_images;
#endif

    dk::UniqueCmdBuf cmdbuf;
    dk::UniqueCmdBuf updateCmdbuf;
    CCmdMemRing<brls::FRAMEBUFFERS_COUNT> updateCmdMemRing;
#ifdef SUPPORT_UPSCALING
    dk::UniqueCmdBuf presentCmdbuf;
    CCmdMemRing<brls::FRAMEBUFFERS_COUNT> presentCmdMemRing;
#endif
    DkCmdList cmdlist = 0;

    CShader vertexShader;
    CShader clarityFragmentShader;
    CShader passthroughFragmentShader;
#ifdef SUPPORT_UPSCALING
    CShader upscalingFragmentShader;
    CShader rcasFragmentShader;
#endif

    CMemPool::Handle vertexBuffer;
    CMemPool::Handle clarityUniformBuffer;
#ifdef SUPPORT_UPSCALING
    CMemPool::Handle easuUniformBuffer;
    CMemPool::Handle rcasUniformBuffer;
#endif

    dk::ImageLayout lumaMappingLayout;
    dk::ImageLayout chromaMappingLayout;

    struct FrameMapping {
        uint32_t handle = 0;
        void* cpuAddr = nullptr;
        uint32_t size = 0;
        uint32_t chromaOffset = 0;
        dk::UniqueMemBlock memblock;
        dk::Image luma;
        dk::Image chroma;
        dk::ImageDescriptor lumaDesc;
        dk::ImageDescriptor chromaDesc;
    };

    std::vector<FrameMapping> frameMappings;
    int currentMappingIndex = -1;
    const AVFrame* m_last_mapped_frame = nullptr;
    const uint8_t* m_last_mapped_data0 = nullptr;
    const uint8_t* m_last_mapped_data1 = nullptr;

    int lumaTextureId = -1;
    int chromaTextureId = -1;
#ifdef SUPPORT_UPSCALING
    CMemPool::Handle upscalingTargetHandle;
    dk::ImageLayout upscalingTargetLayout;
    dk::Image upscalingTargetImage;
    dk::ImageDescriptor upscalingTargetDesc;
    int upscalingTextureId = -1;
    int m_upscaling_target_width = 0;
    int m_upscaling_target_height = 0;
#endif

    dk_clarity::RenderConfig m_active_config = {};
    dk_clarity::PipelinePlan m_active_plan = {};
#ifdef SUPPORT_UPSCALING
    dk_clarity::RcasConstants m_active_rcas_constants = {};
#endif

    VideoRenderStats m_video_render_stats_progress = {};
    VideoRenderStats m_video_render_stats_cache = {};
};

#endif // defined(__SWITCH__) && defined(BOREALIS_USE_DEKO3D)
