#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dk_clarity {

enum class ColorSpace : int {
    BT601 = 0,
    BT709 = 1,
    BT2020 = 2,
};

enum class ClarityLevel : int {
    Off = 0,
    Balanced = 1,
    Crisp = 2,
};

enum class PipelineMode : int {
    // 1 fullscreen pass: clarity_fsh directly NV12 -> swapchain (0 intermediate targets).
    // Handles native, supersampled downscale (>screen), and non-FSR1 upscale.
    SinglePassClarity = 0,

    // 1 fullscreen pass: upscaling_fsh directly NV12 -> FSR1 EASU (+ optional IGN) -> swapchain
    // (0 intermediate targets). Used when FSR1 upscaling is enabled with Clarity Off.
    SinglePassEasu = 1,

    // 2 passes (1 intermediate RGBA8 target, down from 3-4 passes):
    //   Pass 1: upscaling_fsh (NV12 -> FSR1 EASU -> upscalingTarget)
    //   Pass 2: rcas_fsh (upscalingTarget -> RCAS + noise gate + IGN -> swapchain)
    TwoPassEasuRcas = 2,
};

struct IntRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    constexpr bool operator==(const IntRect& other) const {
        return x == other.x && y == other.y && width == other.width &&
               height == other.height;
    }
    constexpr bool operator!=(const IntRect& other) const {
        return !(*this == other);
    }
};

struct ClearPlan {
    IntRect videoRect;
    bool skipFullClear = false;
    int marginCount = 0;
    IntRect margins[2];

    [[nodiscard]] constexpr bool isOpaqueFullscreen(int screenWidth,
                                                    int screenHeight) const {
        return marginCount == 0 && videoRect.x == 0 && videoRect.y == 0 &&
               videoRect.width == screenWidth &&
               videoRect.height == screenHeight;
    }
};

struct RenderConfig {
    int frameWidth = 0;
    int frameHeight = 0;
    int screenWidth = 0;
    int screenHeight = 0;
    ColorSpace colorSpace = ColorSpace::BT709;
    bool colorFull = false;
    ClarityLevel clarityLevel = ClarityLevel::Balanced;
    float sharpness = 0.30f;
    bool debanding = true;
    float debandingStrength = 3.0f;
    bool upscalingEnabled = false;
    bool upscalingShadersAvailable = true;
};

struct PipelinePlan {
    PipelineMode mode = PipelineMode::SinglePassClarity;
    int passCount = 1;
    int intermediateTargetCount = 0;
    bool isDownscale = false;
    bool isUpscale = false;
    bool isNative = false;
    bool useEasu = false;
    bool useRcas = false;
    bool useClarityFilter = false;
    bool useChromaEdgeAlign = false;
    bool useDebanding = false;
    float effectiveSharpness = 0.0f;
    float artifactThreshold = 0.035f;
    float chromaSharpness = 0.0f;
    float effectiveDebandStrength = 0.0f;
    ClearPlan clearPlan;
};

struct ColorMatrix3x3 {
    // Column-major, matching GLSL mat3 layout:
    // col0 = Y -> (R, G, B)
    // col1 = Cb -> (R, G, B)
    // col2 = Cr -> (R, G, B)
    float col0[3];
    float col1[3];
    float col2[3];
};

struct ColorOffset3 {
    float v[3];
};

// std140 layout for clarity_fsh.glsl:
//   mat3 yuvmat;
//   vec4 offset_pad;
//   vec4 frame_info;
//   vec4 clarity_ctrl;
//   vec4 deband_ctrl;
struct ClarityUniforms {
    alignas(16) float yuvmat_col0[4];
    alignas(16) float yuvmat_col1[4];
    alignas(16) float yuvmat_col2[4];
    alignas(16) float offset_pad[4];   // xyz = YUV offset, w = -lumaOffset * lumaRangeScale
    alignas(16) float frame_info[4];   // xy = frameSize, zw = invFrameSize
    alignas(16) float clarity_ctrl[4]; // x = sharpness, y = artifactThreshold, z = chromaSharpness, w = downscaleMode
    alignas(16) float deband_ctrl[4];  // x = ditherEnabled, y = ditherStrength, z = lumaRangeScale, w = invLumaRangeScale
};

static_assert(sizeof(ClarityUniforms) == 112,
              "ClarityUniforms must match std140 layout");
static_assert(offsetof(ClarityUniforms, offset_pad) == 48,
              "Unexpected std140 offset for offset_pad");
static_assert(offsetof(ClarityUniforms, frame_info) == 64,
              "Unexpected std140 offset for frame_info");
static_assert(offsetof(ClarityUniforms, clarity_ctrl) == 80,
              "Unexpected std140 offset for clarity_ctrl");
static_assert(offsetof(ClarityUniforms, deband_ctrl) == 96,
              "Unexpected std140 offset for deband_ctrl");

// std140 layout for upscaling_fsh.glsl (Direct NV12 -> FSR1 EASU + optional IGN):
//   mat3 yuvmat;
//   vec4 offset_pad;
//   uvec4 con0;
//   uvec4 con1;
//   uvec4 con2;
//   uvec4 con3;
//   vec4 dest_dither;
struct EasuNv12Constants {
    alignas(16) float yuvmat_col0[4];
    alignas(16) float yuvmat_col1[4];
    alignas(16) float yuvmat_col2[4];
    alignas(16) float offset_pad[4];
    alignas(16) uint32_t con0[4];
    alignas(16) uint32_t con1[4];
    alignas(16) uint32_t con2[4];
    alignas(16) uint32_t con3[4];
    alignas(16) float dest_dither[4]; // xy = destOrigin, z = ditherEnabled, w = ditherStrength
};

static_assert(sizeof(EasuNv12Constants) == 144,
              "EasuNv12Constants must match std140 layout");
static_assert(offsetof(EasuNv12Constants, offset_pad) == 48,
              "Unexpected std140 offset for offset_pad");
static_assert(offsetof(EasuNv12Constants, con0) == 64,
              "Unexpected std140 offset for con0");
static_assert(offsetof(EasuNv12Constants, dest_dither) == 128,
              "Unexpected std140 offset for dest_dither");

// std140 layout for rcas_fsh.glsl (RCAS + artifact suppression + folded IGN):
//   uvec4 control;
//   vec4 deband_ctrl;
struct RcasConstants {
    alignas(16) uint32_t control[4];  // x = bits(sharpnessLinear), y = bits(artifactThreshold), z = destX, w = destY
    alignas(16) float deband_ctrl[4]; // x = ditherEnabled, y = ditherStrength, z = 0, w = 0
};

static_assert(sizeof(RcasConstants) == 32,
              "RcasConstants must match std140 layout");
static_assert(offsetof(RcasConstants, deband_ctrl) == 16,
              "Unexpected std140 offset for deband_ctrl");

inline uint32_t floatToBits(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

inline float bitsToFloat(uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline ColorOffset3 getColorOffset(bool colorFull) {
    if (colorFull) {
        return {{0.0f, 128.0f / 255.0f, 128.0f / 255.0f}};
    }
    return {{16.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f}};
}

inline ColorMatrix3x3 getColorMatrix(ColorSpace colorSpace, bool colorFull) {
    static constexpr ColorMatrix3x3 bt601Lim = {
        {1.1644f, 1.1644f, 1.1644f},
        {0.0f, -0.3917f, 2.0172f},
        {1.5960f, -0.8129f, 0.0f},
    };
    static constexpr ColorMatrix3x3 bt601Full = {
        {1.0f, 1.0f, 1.0f},
        {0.0f, -0.3441f, 1.7720f},
        {1.4020f, -0.7141f, 0.0f},
    };
    static constexpr ColorMatrix3x3 bt709Lim = {
        {1.1644f, 1.1644f, 1.1644f},
        {0.0f, -0.2132f, 2.1124f},
        {1.7927f, -0.5329f, 0.0f},
    };
    static constexpr ColorMatrix3x3 bt709Full = {
        {1.0f, 1.0f, 1.0f},
        {0.0f, -0.1873f, 1.8556f},
        {1.5748f, -0.4681f, 0.0f},
    };
    static constexpr ColorMatrix3x3 bt2020Lim = {
        {1.1644f, 1.1644f, 1.1644f},
        {0.0f, -0.1874f, 2.1418f},
        {1.6781f, -0.6505f, 0.0f},
    };
    static constexpr ColorMatrix3x3 bt2020Full = {
        {1.0f, 1.0f, 1.0f},
        {0.0f, -0.1646f, 1.8814f},
        {1.4746f, -0.5714f, 0.0f},
    };

    switch (colorSpace) {
    case ColorSpace::BT601:
        return colorFull ? bt601Full : bt601Lim;
    case ColorSpace::BT709:
        return colorFull ? bt709Full : bt709Lim;
    case ColorSpace::BT2020:
        return colorFull ? bt2020Full : bt2020Lim;
    default:
        return colorFull ? bt709Full : bt709Lim;
    }
}

inline ClearPlan computeClearPlan(int frameWidth, int frameHeight,
                                  int screenWidth, int screenHeight) {
    ClearPlan plan = {};
    if (frameWidth <= 0 || frameHeight <= 0 || screenWidth <= 0 ||
        screenHeight <= 0) {
        plan.videoRect = {0, 0, std::max(screenWidth, 0),
                          std::max(screenHeight, 0)};
        plan.skipFullClear = false;
        plan.marginCount = 0;
        return plan;
    }

    const int64_t lhs =
        static_cast<int64_t>(frameWidth) * static_cast<int64_t>(screenHeight);
    const int64_t rhs =
        static_cast<int64_t>(screenWidth) * static_cast<int64_t>(frameHeight);

    if (lhs == rhs) {
        plan.videoRect = {0, 0, screenWidth, screenHeight};
        plan.skipFullClear = true;
        plan.marginCount = 0;
        return plan;
    }

    if (lhs < rhs) {
        // Frame is narrower/taller than screen -> pillarbox (left/right bars)
        const int destH = screenHeight;
        const int destW = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(screenHeight) *
                                         static_cast<double>(frameWidth) /
                                         static_cast<double>(frameHeight))),
            1, screenWidth);
        if (destW >= screenWidth) {
            plan.videoRect = {0, 0, screenWidth, screenHeight};
            plan.skipFullClear = true;
            plan.marginCount = 0;
            return plan;
        }
        const int destX = (screenWidth - destW) / 2;
        plan.videoRect = {destX, 0, destW, destH};
        plan.skipFullClear = true;
        if (destX > 0) {
            plan.margins[plan.marginCount++] = {0, 0, destX, screenHeight};
        }
        const int rightX = destX + destW;
        const int rightW = screenWidth - rightX;
        if (rightW > 0) {
            plan.margins[plan.marginCount++] = {rightX, 0, rightW, screenHeight};
        }
        return plan;
    }

    // Frame is wider/shorter than screen -> letterbox (top/bottom bars)
    const int destW = screenWidth;
    const int destH = std::clamp(
        static_cast<int>(std::lround(static_cast<double>(screenWidth) *
                                     static_cast<double>(frameHeight) /
                                     static_cast<double>(frameWidth))),
        1, screenHeight);
    if (destH >= screenHeight) {
        plan.videoRect = {0, 0, screenWidth, screenHeight};
        plan.skipFullClear = true;
        plan.marginCount = 0;
        return plan;
    }
    const int destY = (screenHeight - destH) / 2;
    plan.videoRect = {0, destY, destW, destH};
    plan.skipFullClear = true;
    if (destY > 0) {
        plan.margins[plan.marginCount++] = {0, 0, screenWidth, destY};
    }
    const int bottomY = destY + destH;
    const int bottomH = screenHeight - bottomY;
    if (bottomH > 0) {
        plan.margins[plan.marginCount++] = {0, bottomY, screenWidth, bottomH};
    }
    return plan;
}

inline PipelinePlan selectPipelinePlan(const RenderConfig& cfg) {
    PipelinePlan plan = {};
    plan.clearPlan = computeClearPlan(cfg.frameWidth, cfg.frameHeight,
                                      cfg.screenWidth, cfg.screenHeight);

    const int destW = plan.clearPlan.videoRect.width;
    const int destH = plan.clearPlan.videoRect.height;
    const bool validDims = cfg.frameWidth > 0 && cfg.frameHeight > 0 &&
                           cfg.screenWidth > 0 && cfg.screenHeight > 0 &&
                           destW > 0 && destH > 0;

    plan.isDownscale =
        validDims && (cfg.frameWidth > destW || cfg.frameHeight > destH);
    plan.isUpscale = validDims && !plan.isDownscale &&
                     (destW > cfg.frameWidth || destH > cfg.frameHeight);
    plan.isNative = validDims && !plan.isDownscale && !plan.isUpscale;

    const float clampedSharpness = std::clamp(cfg.sharpness, 0.0f, 1.0f);
    switch (cfg.clarityLevel) {
    case ClarityLevel::Off:
        plan.effectiveSharpness = 0.0f;
        plan.artifactThreshold = 0.035f;
        plan.chromaSharpness = 0.0f;
        break;
    case ClarityLevel::Balanced:
        plan.effectiveSharpness = clampedSharpness * 0.80f;
        plan.artifactThreshold = 0.035f;
        plan.chromaSharpness = 0.65f;
        break;
    case ClarityLevel::Crisp:
        plan.effectiveSharpness = std::min(1.0f, clampedSharpness * 1.25f);
        plan.artifactThreshold = 0.020f;
        plan.chromaSharpness = 1.0f;
        break;
    }

    plan.useClarityFilter = validDims && (plan.effectiveSharpness > 0.001f);
    plan.useChromaEdgeAlign = validDims && (plan.chromaSharpness > 0.001f);
    plan.useDebanding =
        validDims && cfg.debanding && (cfg.debandingStrength > 0.0f);
    plan.effectiveDebandStrength =
        plan.useDebanding ? std::clamp(cfg.debandingStrength, 1.0f, 10.0f)
                          : 0.0f;

    const bool wantEasu =
        plan.isUpscale && cfg.upscalingEnabled && cfg.upscalingShadersAvailable;
    if (!wantEasu) {
        plan.mode = PipelineMode::SinglePassClarity;
        plan.passCount = 1;
        plan.intermediateTargetCount = 0;
        plan.useEasu = false;
        plan.useRcas = false;
    } else if (plan.useClarityFilter) {
        plan.mode = PipelineMode::TwoPassEasuRcas;
        plan.passCount = 2;
        plan.intermediateTargetCount = 1;
        plan.useEasu = true;
        plan.useRcas = true;
    } else {
        plan.mode = PipelineMode::SinglePassEasu;
        plan.passCount = 1;
        plan.intermediateTargetCount = 0;
        plan.useEasu = true;
        plan.useRcas = false;
    }

    return plan;
}

inline ClarityUniforms buildClarityUniforms(const RenderConfig& cfg,
                                            const PipelinePlan& plan) {
    ClarityUniforms u = {};
    const ColorMatrix3x3 mat = getColorMatrix(cfg.colorSpace, cfg.colorFull);
    const ColorOffset3 off = getColorOffset(cfg.colorFull);

    u.yuvmat_col0[0] = mat.col0[0];
    u.yuvmat_col0[1] = mat.col0[1];
    u.yuvmat_col0[2] = mat.col0[2];
    u.yuvmat_col0[3] = 0.0f;

    u.yuvmat_col1[0] = mat.col1[0];
    u.yuvmat_col1[1] = mat.col1[1];
    u.yuvmat_col1[2] = mat.col1[2];
    u.yuvmat_col1[3] = 0.0f;

    u.yuvmat_col2[0] = mat.col2[0];
    u.yuvmat_col2[1] = mat.col2[1];
    u.yuvmat_col2[2] = mat.col2[2];
    u.yuvmat_col2[3] = 0.0f;

    const float lumaRangeScale = cfg.colorFull ? 1.0f : (255.0f / 219.0f);
    u.offset_pad[0] = off.v[0];
    u.offset_pad[1] = off.v[1];
    u.offset_pad[2] = off.v[2];
    u.offset_pad[3] = -off.v[0] * lumaRangeScale;

    const float fw = static_cast<float>(std::max(cfg.frameWidth, 1));
    const float fh = static_cast<float>(std::max(cfg.frameHeight, 1));
    u.frame_info[0] = fw;
    u.frame_info[1] = fh;
    u.frame_info[2] = 1.0f / fw;
    u.frame_info[3] = 1.0f / fh;

    u.clarity_ctrl[0] = plan.useClarityFilter ? plan.effectiveSharpness : 0.0f;
    u.clarity_ctrl[1] = plan.artifactThreshold;
    u.clarity_ctrl[2] = plan.useChromaEdgeAlign ? plan.chromaSharpness : 0.0f;
    u.clarity_ctrl[3] = plan.isDownscale ? 1.0f : 0.0f;

    u.deband_ctrl[0] = plan.useDebanding ? 1.0f : 0.0f;
    u.deband_ctrl[1] = plan.effectiveDebandStrength;
    // Maps limited-range luma [16/255, 235/255] onto [0, 1] for consistent
    // contrast gating and CAS overshoot protection across limited/full range.
    u.deband_ctrl[2] = lumaRangeScale;
    u.deband_ctrl[3] = cfg.colorFull ? 1.0f : (219.0f / 255.0f);

    return u;
}

inline EasuNv12Constants buildEasuNv12Constants(const RenderConfig& cfg,
                                                const PipelinePlan& plan) {
    EasuNv12Constants c = {};
    const ColorMatrix3x3 mat = getColorMatrix(cfg.colorSpace, cfg.colorFull);
    const ColorOffset3 off = getColorOffset(cfg.colorFull);

    c.yuvmat_col0[0] = mat.col0[0];
    c.yuvmat_col0[1] = mat.col0[1];
    c.yuvmat_col0[2] = mat.col0[2];
    c.yuvmat_col0[3] = 0.0f;

    c.yuvmat_col1[0] = mat.col1[0];
    c.yuvmat_col1[1] = mat.col1[1];
    c.yuvmat_col1[2] = mat.col1[2];
    c.yuvmat_col1[3] = 0.0f;

    c.yuvmat_col2[0] = mat.col2[0];
    c.yuvmat_col2[1] = mat.col2[1];
    c.yuvmat_col2[2] = mat.col2[2];
    c.yuvmat_col2[3] = 0.0f;

    c.offset_pad[0] = off.v[0];
    c.offset_pad[1] = off.v[1];
    c.offset_pad[2] = off.v[2];
    c.offset_pad[3] = 0.0f;

    const float inW = static_cast<float>(std::max(cfg.frameWidth, 1));
    const float inH = static_cast<float>(std::max(cfg.frameHeight, 1));
    const float outW =
        static_cast<float>(std::max(plan.clearPlan.videoRect.width, 1));
    const float outH =
        static_cast<float>(std::max(plan.clearPlan.videoRect.height, 1));

    const float inWRcp = 1.0f / inW;
    const float inHRcp = 1.0f / inH;
    const float outWRcp = 1.0f / outW;
    const float outHRcp = 1.0f / outH;

    c.con0[0] = floatToBits(inW * outWRcp);
    c.con0[1] = floatToBits(inH * outHRcp);
    c.con0[2] = floatToBits(0.5f * inW * outWRcp - 0.5f);
    c.con0[3] = floatToBits(0.5f * inH * outHRcp - 0.5f);

    c.con1[0] = floatToBits(inWRcp);
    c.con1[1] = floatToBits(inHRcp);
    c.con1[2] = floatToBits(1.0f * inWRcp);
    c.con1[3] = floatToBits(-1.0f * inHRcp);

    c.con2[0] = floatToBits(-1.0f * inWRcp);
    c.con2[1] = floatToBits(2.0f * inHRcp);
    c.con2[2] = floatToBits(1.0f * inWRcp);
    c.con2[3] = floatToBits(2.0f * inHRcp);

    c.con3[0] = 0;
    c.con3[1] = floatToBits(4.0f * inHRcp);
    c.con3[2] = 0;
    c.con3[3] = 0;

    if (plan.mode == PipelineMode::SinglePassEasu) {
        // Direct to swapchain: account for letterbox/pillarbox origin and apply IGN here.
        c.dest_dither[0] = static_cast<float>(plan.clearPlan.videoRect.x);
        c.dest_dither[1] = static_cast<float>(plan.clearPlan.videoRect.y);
        c.dest_dither[2] = plan.useDebanding ? 1.0f : 0.0f;
        c.dest_dither[3] = plan.effectiveDebandStrength;
    } else {
        // Intermediate target at (0, 0) with size (destW, destH); IGN runs in RCAS pass.
        c.dest_dither[0] = 0.0f;
        c.dest_dither[1] = 0.0f;
        c.dest_dither[2] = 0.0f;
        c.dest_dither[3] = 0.0f;
    }

    return c;
}

inline RcasConstants buildRcasConstants(const PipelinePlan& plan) {
    RcasConstants c = {};
    const float clamped = std::clamp(plan.effectiveSharpness, 0.0f, 1.0f);
    const float sharpnessStops = 2.0f * (1.0f - clamped);
    const float sharpnessLinear = std::exp2(-sharpnessStops);

    c.control[0] = floatToBits(sharpnessLinear);
    c.control[1] = floatToBits(plan.artifactThreshold);
    c.control[2] = static_cast<uint32_t>(std::max(plan.clearPlan.videoRect.x, 0));
    c.control[3] = static_cast<uint32_t>(std::max(plan.clearPlan.videoRect.y, 0));

    c.deband_ctrl[0] = plan.useDebanding ? 1.0f : 0.0f;
    c.deband_ctrl[1] = plan.effectiveDebandStrength;
    c.deband_ctrl[2] = 0.0f;
    c.deband_ctrl[3] = 0.0f;

    return c;
}

} // namespace dk_clarity
