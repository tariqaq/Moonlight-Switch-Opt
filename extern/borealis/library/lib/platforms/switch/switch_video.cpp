/*
Copyright 2020 Adubbz
Copyright 2020-2021 Luis Scheurenbrand
Copyright 2021 natinusala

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

#include <algorithm>
#include <borealis/core/application.hpp>
#include <borealis/core/input.hpp>
#include <borealis/platforms/switch/switch_video.hpp>

// nanovg implementation
#include <nanovg_dk.h>

#define HANDHELD_WIDTH 1280.0f
#define HANDHELD_HEIGHT 720.0f

#define DOCKED_WIDTH 1920.f
#define DOCKED_HEIGHT 1080.f

#define IMAGES_POOL_SIZE 4 * 1024 * 1024
#define CODE_POOL_SIZE 128 * 1024
#define DATA_POOL_SIZE 1 * 1024 * 1024

namespace brls
{

static constexpr const unsigned STATIC_CMD_SIZE = 0x1000;

SwitchVideoContext::SwitchVideoContext()
{
    // Get display resolution change event
    Result rc = appletGetDefaultDisplayResolutionChangeEvent(&this->defaultDisplayResolutionChangeEvent);

    if (R_FAILED(rc))
    {
        Logger::warning(fmt::runtime("switch: failed to get default display resolution change event ({:#x}), falling back to operation mode change event"), rc);
        Logger::warning(fmt::runtime("switch: resolution might not change properly when docking while the app is running using 3rd party docks!"));
        this->displayResolutionChangeEventReady = false; // default is true
    }

    // Setup scaling
    this->updateWindowSize();

    // Init deko
    this->device = dk::DeviceMaker {}.create();
    this->queue  = dk::QueueMaker(this->device)
        // Give this queue a high priority to help render the ui smoothly even if libmpv is hogging the gpu
        .setFlags(DkQueueFlags_Graphics | DkQueueFlags_DisableZcull | DkQueueFlags_HighPrio)
        .create();

    this->imagesPool.emplace(device, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, IMAGES_POOL_SIZE);
    this->codePool.emplace(device, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code, CODE_POOL_SIZE);
    this->dataPool.emplace(device, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, DATA_POOL_SIZE);

    this->cmdbuf            = dk::CmdBufMaker { device }.create();
    CMemPool::Handle cmdmem = this->dataPool->allocate(STATIC_CMD_SIZE);
    this->cmdbuf.addMemory(cmdmem.getMemBlock(), cmdmem.getOffset(), cmdmem.getSize());

    this->renderCmdbuf            = dk::CmdBufMaker { device }.create();
    CMemPool::Handle renderCmdmem = this->dataPool->allocate(STATIC_CMD_SIZE);
    this->renderCmdbuf.addMemory(renderCmdmem.getMemBlock(), renderCmdmem.getOffset(), renderCmdmem.getSize());

    // Create framebuffer resources
    this->createFramebufferResources();

    // Create renderer and nvg context
    this->renderer.emplace(this->framebufferWidth, this->framebufferHeight, this->device, this->queue, *this->imagesPool, *this->codePool, *this->dataPool);
    this->nvgContext = nvgCreateDk(&*this->renderer, NVG_ANTIALIAS | NVG_STENCIL_STROKES);

    Application::setWindowSize(this->framebufferWidth, this->framebufferHeight);

    setSwapInterval(VideoContext::swapInterval);
}

void SwitchVideoContext::createFramebufferResources()
{
    // Create layout for the depth buffer
    dk::ImageLayout depthBufferLayout;
    dk::ImageLayoutMaker { this->device }
        .setFlags(DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine)
        .setFormat(DkImageFormat_S8)
        .setDimensions(this->framebufferWidth, this->framebufferHeight)
        .initialize(depthBufferLayout);

    // Create the depth buffer
    this->depthBufferHandle = this->imagesPool->allocate(depthBufferLayout.getSize(), depthBufferLayout.getAlignment());
    this->depthBuffer.initialize(depthBufferLayout, depthBufferHandle.getMemBlock(), depthBufferHandle.getOffset());

    // Create layout for the framebuffers
    dk::ImageLayout framebufferLayout;
    dk::ImageLayoutMaker { device }
        .setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine)
        .setFormat(DkImageFormat_RGBA8_Unorm)
        .setDimensions(this->framebufferWidth, this->framebufferHeight)
        .initialize(framebufferLayout);

    // Create the framebuffers
    std::array<DkImage const*, FRAMEBUFFERS_COUNT> fbArray;
    uint64_t fbSize  = framebufferLayout.getSize();
    uint32_t fbAlign = framebufferLayout.getAlignment();

    for (unsigned i = 0; i < FRAMEBUFFERS_COUNT; i++)
    {
        // Allocate a framebuffer
        framebuffersHandles[i] = this->imagesPool->allocate(fbSize, fbAlign);
        this->framebuffers[i].initialize(framebufferLayout, framebuffersHandles[i].getMemBlock(), framebuffersHandles[i].getOffset());

        // Generate a command list that binds it
        dk::ImageView colorTarget { this->framebuffers[i] }, depthTarget { depthBuffer };
        this->cmdbuf.bindRenderTargets(&colorTarget, &depthTarget);
        framebuffersCmdLists[i] = this->cmdbuf.finishList();

        // Fill in the array for use later by the swapchain creation code
        fbArray[i] = &this->framebuffers[i];
    }

    // Create the swapchain using swapchainBufferCount framebuffers (2 by default, 3 for Mailbox VSync Off)
    this->swapchainBufferCount = std::clamp(this->desiredSwapchainBufferCount, 2u, FRAMEBUFFERS_COUNT);
    this->swapchain            = dk::SwapchainMaker { this->device, nwindowGetDefault(), fbArray.data(), this->swapchainBufferCount }.create();
    this->swapchain.setSwapInterval(VideoContext::swapInterval);

    // Generate the main rendering cmdlist
    this->recordStaticCommands();
}

void SwitchVideoContext::recordStaticCommands()
{
    // This method should always be called AFTER initializing the theme variant
    // since the static clear command uses the theme background color

    // Ensure no in-flight GPU work is reading the previous static command lists
    if (this->swapchain)
    {
        this->queue.waitIdle();
        this->frameFencePending = false;
    }

    this->renderCmdbuf.clear();

    // Initialize state structs with deko3d defaults
    dk::RasterizerState rasterizerState;
    dk::ColorState colorState;
    dk::ColorWriteState colorWriteState;

    auto recordViewportAndScissor = [this]()
    {
        this->renderCmdbuf.setViewports(0, { { 0.0f, 0.0f, this->framebufferWidth, this->framebufferHeight, 0.0f, 1.0f } });
        this->renderCmdbuf.setScissors(0, { { 0, 0, static_cast<uint32_t>(this->framebufferWidth), static_cast<uint32_t>(this->framebufferHeight) } });
    };

    auto recordPipelineState = [this, &rasterizerState, &colorState, &colorWriteState]()
    {
        this->renderCmdbuf.bindRasterizerState(rasterizerState);
        this->renderCmdbuf.bindColorState(colorState);
        this->renderCmdbuf.bindColorWriteState(colorWriteState);
    };

    // Standard frame setup: clears color and depth/stencil buffers to the theme background
    recordViewportAndScissor();

    Theme theme              = Application::getTheme();
    NVGcolor backgroundColor = theme["brls/background"];
    this->renderCmdbuf.clearColor(0, DkColorMask_RGBA, backgroundColor.r, backgroundColor.g, backgroundColor.b, 1.0f);
    this->renderCmdbuf.clearDepthStencil(true, 1.0f, 0xFF, 0);

    recordPipelineState();
    this->renderCmdlist = this->renderCmdbuf.finishList();

    // Opaque fullscreen video frame setup: skips redundant color and depth/stencil clears
    recordViewportAndScissor();
    recordPipelineState();
    this->renderNoClearCmdlist = this->renderCmdbuf.finishList();
}

void SwitchVideoContext::updateWindowSize()
{
    // First try to get actual resolution with GetDefaultDisplayResolution
    int32_t width, height;
    Result rc = appletGetDefaultDisplayResolution(&width, &height);
    if (R_SUCCEEDED(rc))
    {
        this->framebufferWidth  = (float)width;
        this->framebufferHeight = (float)height;
    }
    // If it failed, use hardcoded resolutions as fallback
    else
    {
        Logger::warning(fmt::runtime("switch: failed to detect display resolution ({:#x}), falling back to hardcoded resolution"));

        switch (appletGetOperationMode())
        {
            case AppletOperationMode_Handheld:
                this->framebufferWidth  = HANDHELD_WIDTH;
                this->framebufferHeight = HANDHELD_HEIGHT;
                break;
            case AppletOperationMode_Console:
                this->framebufferWidth  = DOCKED_WIDTH;
                this->framebufferHeight = DOCKED_HEIGHT;
                break;
            default:
                return;
        }
    }

    Application::onWindowResized(roundf(this->framebufferWidth), roundf(this->framebufferHeight));

    if (this->renderer.has_value())
        this->renderer->UpdateViewBounds(this->framebufferWidth, this->framebufferHeight);
}

void SwitchVideoContext::clear(NVGcolor color)
{
    // Unimplemented here (clear is made using a static command ran every frame)
}

void SwitchVideoContext::resetState()
{
    // Unimplemented
}

void SwitchVideoContext::resetFramebuffer()
{
    brls::Logger::error("resetFramebuffer");
    this->destroyFramebufferResources();
    this->updateWindowSize();
    this->createFramebufferResources();
}

void SwitchVideoContext::beginFrame()
{
    // Poll the display resolution change event
    if (this->displayResolutionChangeEventReady && R_SUCCEEDED(eventWait(&this->defaultDisplayResolutionChangeEvent, 0)))
        this->resetFramebuffer();

    // Recreate swapchain if buffer count changed (e.g. 2 <-> 3 for Mailbox VSync Off)
    if (this->swapchain && this->swapchainBufferCount != this->desiredSwapchainBufferCount)
        this->recreateSwapchain(this->desiredSwapchainBufferCount);

    // Acquire the next swapchain slot first so VSync wait overlaps with the
    // previous frame's GPU completion, then wait on the completion fence so
    // command buffers/descriptors are never overwritten while in flight.
    this->imageSlot = this->queue.acquireImage(this->swapchain);

    if (this->frameFencePending)
    {
        this->frameFence.wait();
        this->frameFencePending = false;
    }

    // Invalidate cached Switch controller state right after VSync/image acquire
    // so streaming input samples fresh post-VSync HID state once per frame.
    if (auto* platform = Application::getPlatform())
    {
        if (auto* input = platform->getInputManager())
            input->invalidatePadCache();
    }

    // Run the command list that attaches said framebuffer to the queue
    this->queue.submitCommands(this->framebuffersCmdLists[this->imageSlot]);

    // Run the main rendering command list (skip color/depth-stencil clear when
    // opaque fullscreen video will overwrite the entire framebuffer)
    const bool skipClear = this->skipNextClear;
    this->skipNextClear  = false;
    this->queue.submitCommands(skipClear ? this->renderNoClearCmdlist : this->renderCmdlist);
}

void SwitchVideoContext::endFrame()
{
    // Signal completion fence before presenting (presentImage flushes the queue)
    dkQueueSignalFence(this->queue, &this->frameFence, false);
    this->frameFencePending = true;

    // Now that we are done rendering, present it to the screen
    this->queue.presentImage(this->swapchain, this->imageSlot);
}

void SwitchVideoContext::waitIdle()
{
    if (this->queue)
    {
        this->queue.waitIdle();
        this->frameFencePending = false;
    }
}

void SwitchVideoContext::setSkipNextClear(bool skip)
{
    this->skipNextClear = skip;
}

bool SwitchVideoContext::getSkipNextClear() const
{
    return this->skipNextClear;
}

void SwitchVideoContext::recreateSwapchain(unsigned bufferCount)
{
    bufferCount = std::clamp(bufferCount, 2u, FRAMEBUFFERS_COUNT);
    if (!this->swapchain || bufferCount == this->swapchainBufferCount)
        return;

    this->queue.waitIdle();
    this->frameFencePending = false;
    this->swapchain.destroy();

    std::array<DkImage const*, FRAMEBUFFERS_COUNT> fbArray;
    for (unsigned i = 0; i < FRAMEBUFFERS_COUNT; i++)
        fbArray[i] = &this->framebuffers[i];

    this->swapchain            = dk::SwapchainMaker { this->device, nwindowGetDefault(), fbArray.data(), bufferCount }.create();
    this->swapchainBufferCount = bufferCount;
    this->swapchain.setSwapInterval(VideoContext::swapInterval);
}

void SwitchVideoContext::setSwapchainBufferCount(unsigned count)
{
    this->desiredSwapchainBufferCount = std::clamp(count, 2u, FRAMEBUFFERS_COUNT);
}

void SwitchVideoContext::setSwapInterval(int interval)
{
    VideoContext::swapInterval = interval;
    if (interval == 0 && this->desiredSwapchainBufferCount < 3)
        this->desiredSwapchainBufferCount = 3;
    if (this->swapchain)
        this->swapchain.setSwapInterval(interval);
}

void SwitchVideoContext::destroyFramebufferResources()
{
    // Return early if we have nothing to destroy
    if (!this->swapchain)
        return;

    // Make sure the queue is idle before destroying anything
    this->queue.waitIdle();
    this->frameFencePending = false;
    this->skipNextClear     = false;

    // Clear the static cmdbufs, destroying the static cmdlists in the process
    this->cmdbuf.clear();
    this->renderCmdbuf.clear();
    this->renderCmdlist        = 0;
    this->renderNoClearCmdlist = 0;

    // Destroy the swapchain
    this->swapchain.destroy();

    // Destroy the framebuffers
    for (unsigned i = 0; i < FRAMEBUFFERS_COUNT; i++)
        framebuffersHandles[i].destroy();

    // Destroy the depth buffer
    depthBufferHandle.destroy();
}

void SwitchVideoContext::appletCallback(AppletHookType hookType)
{
    // Only reset framebuffer if the display resolution change event isn't ready
    if (hookType == AppletHookType_OnOperationMode && !this->displayResolutionChangeEventReady)
        resetFramebuffer();
}

NVGcontext* SwitchVideoContext::getNVGContext()
{
    return this->nvgContext;
}

SwitchVideoContext::~SwitchVideoContext()
{
    // Destroy the framebuffer resources. This should be done first.
    this->destroyFramebufferResources();

    // Cleanup vg. This needs to be done first as it relies on the renderer.
    nvgDeleteDk(this->nvgContext);

    // Destroy the renderer
    this->renderer.reset();
}

double SwitchVideoContext::getScaleFactor()
{
    return 1.0;
}

dk::Device SwitchVideoContext::getDeko3dDevice() { return device; }

dk::Queue SwitchVideoContext::getQueue() { return queue; }

dk::Image* SwitchVideoContext::getFramebuffer()
{
    return &framebuffers[imageSlot];
}

dk::Image* SwitchVideoContext::getDepthBuffer()
{
    return &depthBuffer;
}

int SwitchVideoContext::allocateImageIndex() { return renderer->AllocateImageIndex(); }

bool SwitchVideoContext::freeImageIndex(int index) { return renderer->FreeImageIndex(index); }

bool SwitchVideoContext::updateImageDescriptor(dk::CmdBuf cmdbuf, int index, dk::ImageDescriptor const& descriptor)
{
    return renderer->UpdateImageDescriptor(cmdbuf, index, descriptor);
}

void SwitchVideoContext::invalidateImageDescriptors(dk::CmdBuf cmdbuf)
{
    renderer->InvalidateImageDescriptors(cmdbuf);
}

void SwitchVideoContext::queueWaitFence(DkFence* fence)
{
    dkQueueWaitFence(this->queue, fence);
}

void SwitchVideoContext::queueSignalFence(DkFence* fence, bool flash)
{
    dkQueueSignalFence(this->queue, fence, flash);
}

void SwitchVideoContext::queueFlush()
{
    dkQueueFlush(this->queue);
}

} // namespace brls
