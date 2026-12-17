#include "../app/src/streaming/video/deko3d/ClarityPipeline.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

void checkNear(float actual, float expected, float eps, const char* label,
               int line) {
    if (std::fabs(actual - expected) > eps) {
        std::fprintf(stderr,
                     "FAIL line %d (%s): actual=%.6f expected=%.6f eps=%.6f\n",
                     line, label, actual, expected, eps);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)
#define CHECK_NEAR(a, e, eps) checkNear((a), (e), (eps), #a, __LINE__)

void evalYuvToRgb(const dk_clarity::ClarityUniforms& u, float y, float cb,
                  float cr, float& r, float& g, float& b) {
    const float dy = y - u.offset_pad[0];
    const float dcb = cb - u.offset_pad[1];
    const float dcr = cr - u.offset_pad[2];
    r = u.yuvmat_col0[0] * dy + u.yuvmat_col1[0] * dcb + u.yuvmat_col2[0] * dcr;
    g = u.yuvmat_col0[1] * dy + u.yuvmat_col1[1] * dcb + u.yuvmat_col2[1] * dcr;
    b = u.yuvmat_col0[2] * dy + u.yuvmat_col1[2] * dcb + u.yuvmat_col2[2] * dcr;
}

void testNativeSinglePass() {
    dk_clarity::RenderConfig cfg;
    cfg.frameWidth = 1280;
    cfg.frameHeight = 720;
    cfg.screenWidth = 1280;
    cfg.screenHeight = 720;
    cfg.clarityLevel = dk_clarity::ClarityLevel::Balanced;
    cfg.sharpness = 0.30f;
    cfg.debanding = true;
    cfg.debandingStrength = 3.0f;
    cfg.upscalingEnabled = true; // Must NOT trigger upscaling at native!

    const auto plan = dk_clarity::selectPipelinePlan(cfg);
    CHECK(plan.mode == dk_clarity::PipelineMode::SinglePassClarity);
    CHECK(plan.passCount == 1);
    CHECK(plan.intermediateTargetCount == 0);
    CHECK(plan.isNative);
    CHECK(!plan.isDownscale);
    CHECK(!plan.isUpscale);
    CHECK(!plan.useEasu);
    CHECK(!plan.useRcas);
    CHECK(plan.useClarityFilter);
    CHECK(plan.useChromaEdgeAlign);
    CHECK(plan.useDebanding);
    CHECK(plan.clearPlan.skipFullClear);
    CHECK(plan.clearPlan.marginCount == 0);
    CHECK(plan.clearPlan.isOpaqueFullscreen(1280, 720));

    const auto u = dk_clarity::buildClarityUniforms(cfg, plan);
    CHECK_NEAR(u.clarity_ctrl[3], 0.0f, 1e-6f); // downscaleMode == 0
    CHECK_NEAR(u.deband_ctrl[0], 1.0f, 1e-6f);  // IGN folded in single pass
    CHECK_NEAR(u.deband_ctrl[1], 3.0f, 1e-6f);
    CHECK_NEAR(u.frame_info[0], 1280.0f, 1e-6f);
    CHECK_NEAR(u.frame_info[1], 720.0f, 1e-6f);
    CHECK_NEAR(u.frame_info[2], 1.0f / 1280.0f, 1e-7f);
    CHECK_NEAR(u.frame_info[3], 1.0f / 720.0f, 1e-7f);
}

void testDownscaleSinglePass() {
    const int downscaleCases[][2] = {
        {1600, 900},
        {1920, 1080},
    };

    for (const auto& dim : downscaleCases) {
        dk_clarity::RenderConfig cfg;
        cfg.frameWidth = dim[0];
        cfg.frameHeight = dim[1];
        cfg.screenWidth = 1280;
        cfg.screenHeight = 720;
        cfg.clarityLevel = dk_clarity::ClarityLevel::Crisp;
        cfg.sharpness = 0.40f;
        cfg.debanding = true;
        cfg.debandingStrength = 4.0f;
        cfg.upscalingEnabled = true; // Must NOT trigger EASU/RCAS on downscale!

        const auto plan = dk_clarity::selectPipelinePlan(cfg);
        CHECK(plan.mode == dk_clarity::PipelineMode::SinglePassClarity);
        CHECK(plan.passCount == 1);
        CHECK(plan.intermediateTargetCount == 0);
        CHECK(plan.isDownscale);
        CHECK(!plan.isUpscale);
        CHECK(!plan.isNative);
        CHECK(!plan.useEasu);
        CHECK(!plan.useRcas);
        CHECK(plan.clearPlan.skipFullClear);
        CHECK(plan.clearPlan.marginCount == 0);
        CHECK(plan.clearPlan.isOpaqueFullscreen(1280, 720));

        const auto u = dk_clarity::buildClarityUniforms(cfg, plan);
        CHECK_NEAR(u.clarity_ctrl[3], 1.0f, 1e-6f); // downscaleMode == 1
        CHECK_NEAR(u.deband_ctrl[0], 1.0f, 1e-6f);
        CHECK_NEAR(u.deband_ctrl[1], 4.0f, 1e-6f);
    }
}

void testUpscaleTwoPassAndCollapsedSinglePass() {
    // Case 1: 720p -> 1080p docked with FSR1 + Balanced clarity + Debanding
    {
        dk_clarity::RenderConfig cfg;
        cfg.frameWidth = 1280;
        cfg.frameHeight = 720;
        cfg.screenWidth = 1920;
        cfg.screenHeight = 1080;
        cfg.clarityLevel = dk_clarity::ClarityLevel::Balanced;
        cfg.sharpness = 0.30f;
        cfg.debanding = true;
        cfg.debandingStrength = 3.0f;
        cfg.upscalingEnabled = true;

        const auto plan = dk_clarity::selectPipelinePlan(cfg);
        CHECK(plan.mode == dk_clarity::PipelineMode::TwoPassEasuRcas);
        CHECK(plan.passCount == 2);
        CHECK(plan.intermediateTargetCount == 1);
        CHECK(plan.isUpscale);
        CHECK(!plan.isDownscale);
        CHECK(plan.useEasu);
        CHECK(plan.useRcas);
        CHECK(plan.useDebanding);

        // Verify NO double dithering: Pass 1 EASU disables IGN, Pass 2 RCAS enables IGN
        const auto easu = dk_clarity::buildEasuNv12Constants(cfg, plan);
        const auto rcas = dk_clarity::buildRcasConstants(plan);
        CHECK_NEAR(easu.dest_dither[2], 0.0f, 1e-6f);
        CHECK_NEAR(easu.dest_dither[3], 0.0f, 1e-6f);
        CHECK_NEAR(rcas.deband_ctrl[0], 1.0f, 1e-6f);
        CHECK_NEAR(rcas.deband_ctrl[1], 3.0f, 1e-6f);

        // Verify EASU scale ratios: 1280/1920 and 720/1080
        CHECK_NEAR(dk_clarity::bitsToFloat(easu.con0[0]), 1280.0f / 1920.0f,
                   1e-6f);
        CHECK_NEAR(dk_clarity::bitsToFloat(easu.con0[1]), 720.0f / 1080.0f,
                   1e-6f);

        // Verify RCAS sharpness linear: exp2(-2 * (1 - effectiveSharpness))
        const float expectedSharpLinear =
            std::exp2(-2.0f * (1.0f - plan.effectiveSharpness));
        CHECK_NEAR(dk_clarity::bitsToFloat(rcas.control[0]),
                   expectedSharpLinear, 1e-6f);
        CHECK_NEAR(dk_clarity::bitsToFloat(rcas.control[1]),
                   plan.artifactThreshold, 1e-6f);
        CHECK(rcas.control[2] == 0u);
        CHECK(rcas.control[3] == 0u);
    }

    // Case 2: 540p -> 720p handheld with FSR1 + Clarity Off -> collapses to 1-pass EASU+IGN
    {
        dk_clarity::RenderConfig cfg;
        cfg.frameWidth = 960;
        cfg.frameHeight = 540;
        cfg.screenWidth = 1280;
        cfg.screenHeight = 720;
        cfg.clarityLevel = dk_clarity::ClarityLevel::Off;
        cfg.sharpness = 0.50f;
        cfg.debanding = true;
        cfg.debandingStrength = 5.0f;
        cfg.upscalingEnabled = true;

        const auto plan = dk_clarity::selectPipelinePlan(cfg);
        CHECK(plan.mode == dk_clarity::PipelineMode::SinglePassEasu);
        CHECK(plan.passCount == 1);
        CHECK(plan.intermediateTargetCount == 0);
        CHECK(plan.useEasu);
        CHECK(!plan.useRcas);

        const auto easu = dk_clarity::buildEasuNv12Constants(cfg, plan);
        CHECK_NEAR(easu.dest_dither[2], 1.0f, 1e-6f);
        CHECK_NEAR(easu.dest_dither[3], 5.0f, 1e-6f);
    }

    // Case 3: 720p -> 1080p with upscaling OFF -> single-pass clarity
    {
        dk_clarity::RenderConfig cfg;
        cfg.frameWidth = 1280;
        cfg.frameHeight = 720;
        cfg.screenWidth = 1920;
        cfg.screenHeight = 1080;
        cfg.clarityLevel = dk_clarity::ClarityLevel::Balanced;
        cfg.upscalingEnabled = false;

        const auto plan = dk_clarity::selectPipelinePlan(cfg);
        CHECK(plan.mode == dk_clarity::PipelineMode::SinglePassClarity);
        CHECK(plan.passCount == 1);
        CHECK(plan.intermediateTargetCount == 0);
        CHECK(!plan.useEasu);
        CHECK(!plan.useRcas);
    }

    // Case 4: Upscaling shaders unavailable -> safe fallback to SinglePassClarity
    {
        dk_clarity::RenderConfig cfg;
        cfg.frameWidth = 1280;
        cfg.frameHeight = 720;
        cfg.screenWidth = 1920;
        cfg.screenHeight = 1080;
        cfg.upscalingEnabled = true;
        cfg.upscalingShadersAvailable = false;

        const auto plan = dk_clarity::selectPipelinePlan(cfg);
        CHECK(plan.mode == dk_clarity::PipelineMode::SinglePassClarity);
        CHECK(plan.passCount == 1);
        CHECK(plan.intermediateTargetCount == 0);
    }
}

void testZeroWastedPassesInvariant() {
    const int frames[][2] = {{960, 540},   {1280, 720}, {1600, 900},
                             {1920, 1080}, {1920, 1200}, {2560, 1080}};
    const int screens[][2] = {{1280, 720}, {1920, 1080}};
    const dk_clarity::ClarityLevel levels[] = {
        dk_clarity::ClarityLevel::Off,
        dk_clarity::ClarityLevel::Balanced,
        dk_clarity::ClarityLevel::Crisp,
    };

    for (const auto& f : frames) {
        for (const auto& s : screens) {
            for (const auto level : levels) {
                for (bool deband : {false, true}) {
                    for (bool upscaling : {false, true}) {
                        dk_clarity::RenderConfig cfg;
                        cfg.frameWidth = f[0];
                        cfg.frameHeight = f[1];
                        cfg.screenWidth = s[0];
                        cfg.screenHeight = s[1];
                        cfg.clarityLevel = level;
                        cfg.sharpness = 0.35f;
                        cfg.debanding = deband;
                        cfg.debandingStrength = 3.0f;
                        cfg.upscalingEnabled = upscaling;

                        const auto plan = dk_clarity::selectPipelinePlan(cfg);
                        CHECK(plan.passCount >= 1 && plan.passCount <= 2);
                        CHECK(plan.intermediateTargetCount >= 0 &&
                              plan.intermediateTargetCount <= 1);
                        if (plan.passCount == 1) {
                            CHECK(plan.intermediateTargetCount == 0);
                        }
                        if (plan.passCount == 2) {
                            CHECK(plan.isUpscale);
                            CHECK(upscaling);
                            CHECK(plan.useEasu);
                            CHECK(plan.useRcas);
                            CHECK(plan.intermediateTargetCount == 1);
                        }
                        if (plan.isNative || plan.isDownscale) {
                            CHECK(plan.passCount == 1);
                            CHECK(plan.intermediateTargetCount == 0);
                        }
                    }
                }
            }
        }
    }
}

void testLetterboxAndPillarboxClearDetection() {
    // Exact 16:9 -> opaque fullscreen, 0 margins
    {
        const auto cp = dk_clarity::computeClearPlan(1600, 900, 1280, 720);
        CHECK(cp.skipFullClear);
        CHECK(cp.marginCount == 0);
        CHECK(cp.isOpaqueFullscreen(1280, 720));
        CHECK((cp.videoRect == dk_clarity::IntRect{0, 0, 1280, 720}));
    }

    // 16:10 (1920x1200) on 16:9 (1280x720) -> pillarbox left & right 64px bars
    {
        const auto cp = dk_clarity::computeClearPlan(1920, 1200, 1280, 720);
        CHECK(cp.skipFullClear);
        CHECK(!cp.isOpaqueFullscreen(1280, 720));
        CHECK((cp.videoRect == dk_clarity::IntRect{64, 0, 1152, 720}));
        CHECK(cp.marginCount == 2);
        CHECK((cp.margins[0] == dk_clarity::IntRect{0, 0, 64, 720}));
        CHECK((cp.margins[1] == dk_clarity::IntRect{1216, 0, 64, 720}));
        const int totalArea =
            cp.videoRect.width * cp.videoRect.height +
            cp.margins[0].width * cp.margins[0].height +
            cp.margins[1].width * cp.margins[1].height;
        CHECK(totalArea == 1280 * 720);
    }

    // 4:3 (1024x768) on 16:9 (1280x720) -> pillarbox 160px bars
    {
        const auto cp = dk_clarity::computeClearPlan(1024, 768, 1280, 720);
        CHECK(cp.skipFullClear);
        CHECK((cp.videoRect == dk_clarity::IntRect{160, 0, 960, 720}));
        CHECK(cp.marginCount == 2);
        CHECK((cp.margins[0] == dk_clarity::IntRect{0, 0, 160, 720}));
        CHECK((cp.margins[1] == dk_clarity::IntRect{1120, 0, 160, 720}));
    }

    // 21:9 (2560x1080) on 16:9 (1280x720) -> letterbox top & bottom 90px bars
    {
        const auto cp = dk_clarity::computeClearPlan(2560, 1080, 1280, 720);
        CHECK(cp.skipFullClear);
        CHECK(!cp.isOpaqueFullscreen(1280, 720));
        CHECK((cp.videoRect == dk_clarity::IntRect{0, 90, 1280, 540}));
        CHECK(cp.marginCount == 2);
        CHECK((cp.margins[0] == dk_clarity::IntRect{0, 0, 1280, 90}));
        CHECK((cp.margins[1] == dk_clarity::IntRect{0, 630, 1280, 90}));
    }

    // Letterboxed upscale passes destination origin to RCAS
    {
        dk_clarity::RenderConfig cfg;
        cfg.frameWidth = 800;
        cfg.frameHeight = 600;
        cfg.screenWidth = 1280;
        cfg.screenHeight = 720;
        cfg.clarityLevel = dk_clarity::ClarityLevel::Balanced;
        cfg.sharpness = 0.30f;
        cfg.upscalingEnabled = true;

        const auto plan = dk_clarity::selectPipelinePlan(cfg);
        CHECK(plan.mode == dk_clarity::PipelineMode::TwoPassEasuRcas);
        CHECK((plan.clearPlan.videoRect == dk_clarity::IntRect{160, 0, 960, 720}));
        const auto rcas = dk_clarity::buildRcasConstants(plan);
        CHECK(rcas.control[2] == 160u);
        CHECK(rcas.control[3] == 0u);
    }

    // Invalid dimensions -> must NOT skip clear
    {
        const auto cp = dk_clarity::computeClearPlan(0, 0, 1280, 720);
        CHECK(!cp.skipFullClear);
        CHECK(cp.marginCount == 0);
    }
}

void testColorMatricesAndRanges() {
    const dk_clarity::ColorSpace spaces[] = {
        dk_clarity::ColorSpace::BT601,
        dk_clarity::ColorSpace::BT709,
        dk_clarity::ColorSpace::BT2020,
    };

    for (auto cs : spaces) {
        for (bool full : {false, true}) {
            dk_clarity::RenderConfig cfg;
            cfg.frameWidth = 1280;
            cfg.frameHeight = 720;
            cfg.screenWidth = 1280;
            cfg.screenHeight = 720;
            cfg.colorSpace = cs;
            cfg.colorFull = full;

            const auto plan = dk_clarity::selectPipelinePlan(cfg);
            const auto u = dk_clarity::buildClarityUniforms(cfg, plan);

            // Check luma range scale and reciprocal
            CHECK_NEAR(u.deband_ctrl[2], full ? 1.0f : (255.0f / 219.0f),
                       1e-5f);
            CHECK_NEAR(u.deband_ctrl[3], full ? 1.0f : (219.0f / 255.0f),
                       1e-5f);

            // Check reference black -> (0, 0, 0)
            const float yBlack = full ? 0.0f : (16.0f / 255.0f);
            float r = 0, g = 0, b = 0;
            evalYuvToRgb(u, yBlack, 128.0f / 255.0f, 128.0f / 255.0f, r, g, b);
            CHECK_NEAR(r, 0.0f, 1e-4f);
            CHECK_NEAR(g, 0.0f, 1e-4f);
            CHECK_NEAR(b, 0.0f, 1e-4f);

            // Check reference white -> (1, 1, 1)
            const float yWhite = full ? 1.0f : (235.0f / 255.0f);
            evalYuvToRgb(u, yWhite, 128.0f / 255.0f, 128.0f / 255.0f, r, g, b);
            CHECK_NEAR(r, 1.0f, 2e-3f);
            CHECK_NEAR(g, 1.0f, 2e-3f);
            CHECK_NEAR(b, 1.0f, 2e-3f);

            // Check neutral mid-gray stays strictly neutral (R == G == B)
            evalYuvToRgb(u, 0.5f, 128.0f / 255.0f, 128.0f / 255.0f, r, g, b);
            CHECK_NEAR(r, g, 1e-5f);
            CHECK_NEAR(g, b, 1e-5f);
        }
    }

    // Verify exact BT.601 / BT.709 / BT.2020 limited matrix entries match Deko3D reference
    const auto m601 =
        dk_clarity::getColorMatrix(dk_clarity::ColorSpace::BT601, false);
    const auto m709 =
        dk_clarity::getColorMatrix(dk_clarity::ColorSpace::BT709, false);
    const auto m2020 =
        dk_clarity::getColorMatrix(dk_clarity::ColorSpace::BT2020, false);

    CHECK_NEAR(m601.col2[0], 1.5960f, 1e-5f);
    CHECK_NEAR(m709.col2[0], 1.7927f, 1e-5f);
    CHECK_NEAR(m2020.col2[0], 1.6781f, 1e-5f);
    CHECK_NEAR(m601.col1[1], -0.3917f, 1e-5f);
    CHECK_NEAR(m709.col1[1], -0.2132f, 1e-5f);
    CHECK_NEAR(m2020.col1[1], -0.1874f, 1e-5f);
}

void testClarityAndDebandingUniformMath() {
    dk_clarity::RenderConfig offCfg;
    offCfg.frameWidth = 1280;
    offCfg.frameHeight = 720;
    offCfg.screenWidth = 1280;
    offCfg.screenHeight = 720;
    offCfg.clarityLevel = dk_clarity::ClarityLevel::Off;
    offCfg.sharpness = 0.80f;
    offCfg.debanding = false;
    offCfg.debandingStrength = 5.0f;

    const auto offPlan = dk_clarity::selectPipelinePlan(offCfg);
    const auto offU = dk_clarity::buildClarityUniforms(offCfg, offPlan);
    CHECK_NEAR(offU.clarity_ctrl[0], 0.0f, 1e-6f);
    CHECK_NEAR(offU.clarity_ctrl[2], 0.0f, 1e-6f);
    CHECK_NEAR(offU.deband_ctrl[0], 0.0f, 1e-6f);
    CHECK_NEAR(offU.deband_ctrl[1], 0.0f, 1e-6f);

    dk_clarity::RenderConfig balCfg = offCfg;
    balCfg.clarityLevel = dk_clarity::ClarityLevel::Balanced;
    balCfg.sharpness = 0.30f;
    balCfg.debanding = true;
    balCfg.debandingStrength = 3.0f;

    dk_clarity::RenderConfig crispCfg = balCfg;
    crispCfg.clarityLevel = dk_clarity::ClarityLevel::Crisp;

    const auto balPlan = dk_clarity::selectPipelinePlan(balCfg);
    const auto crispPlan = dk_clarity::selectPipelinePlan(crispCfg);
    const auto balU = dk_clarity::buildClarityUniforms(balCfg, balPlan);
    const auto crispU = dk_clarity::buildClarityUniforms(crispCfg, crispPlan);

    // Crisp mode produces higher sharpness, tighter artifact threshold, stronger edge chroma
    CHECK(crispU.clarity_ctrl[0] > balU.clarity_ctrl[0]);
    CHECK(crispU.clarity_ctrl[1] < balU.clarity_ctrl[1]);
    CHECK(crispU.clarity_ctrl[2] > balU.clarity_ctrl[2]);

    // Clamping bounds on extreme slider inputs
    dk_clarity::RenderConfig extremeCfg = crispCfg;
    extremeCfg.sharpness = 5.0f;
    extremeCfg.debandingStrength = 42.0f;
    const auto extPlan = dk_clarity::selectPipelinePlan(extremeCfg);
    const auto extU = dk_clarity::buildClarityUniforms(extremeCfg, extPlan);
    CHECK_NEAR(extU.clarity_ctrl[0], 1.0f, 1e-6f);
    CHECK_NEAR(extU.deband_ctrl[1], 10.0f, 1e-6f);

    extremeCfg.sharpness = -1.0f;
    extremeCfg.debandingStrength = 0.25f;
    const auto lowPlan = dk_clarity::selectPipelinePlan(extremeCfg);
    const auto lowU = dk_clarity::buildClarityUniforms(extremeCfg, lowPlan);
    CHECK_NEAR(lowU.clarity_ctrl[0], 0.0f, 1e-6f);
    CHECK_NEAR(lowU.deband_ctrl[1], 1.0f, 1e-6f);
}

} // namespace

int main() {
    testNativeSinglePass();
    testDownscaleSinglePass();
    testUpscaleTwoPassAndCollapsedSinglePass();
    testZeroWastedPassesInvariant();
    testLetterboxAndPillarboxClearDetection();
    testColorMatricesAndRanges();
    testClarityAndDebandingUniformMath();

    if (g_failures != 0) {
        std::fprintf(stderr, "test_clarity_pipeline: %d FAILURE(S)\n",
                     g_failures);
        return 1;
    }

    std::printf("test_clarity_pipeline: ALL TESTS PASSED\n");
    return 0;
}
