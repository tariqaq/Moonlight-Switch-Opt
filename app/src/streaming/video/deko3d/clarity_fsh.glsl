#version 460

layout (location = 0) in vec2 vTextureCoord;
layout (location = 0) out vec4 outColor;

layout (binding = 0) uniform sampler2D plane0; // NV12 Luma (R8_Unorm)
layout (binding = 1) uniform sampler2D plane1; // NV12 Chroma (RG8_Unorm, half-res)

layout (std140, binding = 0) uniform ClarityUniforms
{
    mat3 yuvmat;       // Exact BT.601 / BT.709 / BT.2020 (limited/full)
    vec4 offset_pad;   // xyz = YUV offset, w = unused
    vec4 frame_info;   // xy = frameSize, zw = invFrameSize
    vec4 clarity_ctrl; // x = sharpness, y = artifactThreshold, z = chromaSharpness, w = downscaleMode
    vec4 deband_ctrl;  // x = ditherEnabled, y = ditherStrength, z = lumaRangeScale, w = invLumaRangeScale
} u;

float interleavedGradientNoise(vec2 pos)
{
    return fract(52.9829189 * fract(dot(pos, vec2(0.06711056, 0.00583715))));
}

vec3 applyIgnDeband(vec3 rgb, float strength)
{
    // Preserve pure OLED black (0, 0, 0) while applying full IGN across dark shadow bands.
    float maxCh = max(rgb.r, max(rgb.g, rgb.b));
    float blackGuard = smoothstep(0.0, 2.0 / 255.0, maxCh);
    float noise = interleavedGradientNoise(gl_FragCoord.xy);
    rgb += (strength * (1.0 / 255.0)) * (noise - 0.5) * blackGuard;
    return rgb;
}

// 5-tap optimized Catmull-Rom bicubic luma resampler for crisp supersampled
// downscaling (e.g. 900p/1080p -> 720p). Returns filtered luma and outputs the
// 4 cardinal neighbors for zero-extra-fetch CAS + chroma edge guidance.
float sampleCatmullRomLuma(vec2 uv, out float yN, out float yS, out float yW, out float yE)
{
    vec2 invSize = u.frame_info.zw;
    vec2 samplePos = uv * u.frame_info.xy;
    vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
    vec2 f = samplePos - texPos1;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;

    vec2 w0 = -0.5 * f3 + f2 - 0.5 * f;
    vec2 w1 =  1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w2 = -1.5 * f3 + 2.0 * f2 + 0.5 * f;
    vec2 w3 =  0.5 * f3 - 0.5 * f2;

    vec2 w12 = w1 + w2;
    vec2 offset12 = w2 / max(w12, vec2(1e-5));

    vec2 tc0  = (texPos1 - 1.0) * invSize;
    vec2 tc3  = (texPos1 + 2.0) * invSize;
    vec2 tc12 = (texPos1 + offset12) * invSize;

    yN = texture(plane0, vec2(tc12.x, tc0.y)).r;
    yW = texture(plane0, vec2(tc0.x,  tc12.y)).r;
    float yC = texture(plane0, tc12).r;
    yE = texture(plane0, vec2(tc3.x,  tc12.y)).r;
    yS = texture(plane0, vec2(tc12.x, tc3.y)).r;

    float wN = w12.x * w0.y;
    float wW = w0.x  * w12.y;
    float wC = w12.x * w12.y;
    float wE = w3.x  * w12.y;
    float wS = w12.x * w3.y;
    float totalW = wN + wW + wC + wE + wS;

    float yFiltered = (yN * wN + yW * wW + yC * wC + yE * wE + yS * wS) / max(totalW, 1e-5);

    // Soft-clamp Catmull-Rom ringing to local neighborhood bounds.
    float mn = min(yC, min(min(yN, yS), min(yW, yE)));
    float mx = max(yC, max(max(yN, yS), max(yW, yE)));
    return clamp(yFiltered, mn, mx);
}

// Joint bilateral luma-guided 4:2:0 chroma reconstruction.
// At each half-res chroma texel center, bilinear plane0 automatically gives the
// exact 2x2 block average luma. Weighting the 4 surrounding chroma texels by
// luma similarity snaps colored HUDs and small text to luma edges with zero bleed,
// while reducing exactly to standard bilinear interpolation on flat surfaces.
vec2 sampleEdgeAlignedChroma(vec2 uv, float yRef, float localContrast, float chromaSharpness)
{
    vec2 chromaBilinear = texture(plane1, uv).rg;

    // Coherent warp skip on flat surfaces (sky, walls, gradients): zero extra taps.
    float edgeBlend = smoothstep(0.02, 0.07, localContrast) * chromaSharpness;
    if (edgeBlend <= 0.001) {
        return chromaBilinear;
    }

    vec2 chromaSize = 0.5 * u.frame_info.xy;
    vec2 invChromaSize = 2.0 * u.frame_info.zw;

    vec2 cPos = uv * chromaSize - 0.5;
    vec2 cBase = floor(cPos);
    vec2 f = clamp(cPos - cBase, 0.0, 1.0);

    vec2 uv00 = (cBase + vec2(0.5, 0.5)) * invChromaSize;
    vec2 uv10 = (cBase + vec2(1.5, 0.5)) * invChromaSize;
    vec2 uv01 = (cBase + vec2(0.5, 1.5)) * invChromaSize;
    vec2 uv11 = (cBase + vec2(1.5, 1.5)) * invChromaSize;

    // Bilinear sample of plane0 at chroma texel center == exact 2x2 luma mean.
    float dy00 = texture(plane0, uv00).r - yRef;
    float dy10 = texture(plane0, uv10).r - yRef;
    float dy01 = texture(plane0, uv01).r - yRef;
    float dy11 = texture(plane0, uv11).r - yRef;

    // Tighter sigma in Crisp mode (chromaSharpness == 1.0), gentler in Balanced (0.65).
    float eps = mix(0.010, 0.0025, chromaSharpness);

    float w00 = ((1.0 - f.x) * (1.0 - f.y)) / (eps + dy00 * dy00);
    float w10 = (f.x         * (1.0 - f.y)) / (eps + dy10 * dy10);
    float w01 = ((1.0 - f.x) * f.y        ) / (eps + dy01 * dy01);
    float w11 = (f.x         * f.y        ) / (eps + dy11 * dy11);

    vec2 uvGather = (cBase + vec2(1.0)) * invChromaSize;
    vec4 cb = textureGather(plane1, uvGather, 0);
    vec4 cr = textureGather(plane1, uvGather, 1);

    // GLSL textureGather order: x=(0,1), y=(1,1), z=(1,0), w=(0,0)
    vec4 wVec = vec4(w01, w11, w10, w00);
    vec2 chromaEdge = vec2(dot(cb, wVec), dot(cr, wVec)) /
                      max(w00 + w10 + w01 + w11, 1e-5);

    return mix(chromaBilinear, chromaEdge, edgeBlend);
}

void main()
{
    vec2 uv = vTextureCoord;
    bool doDownscale = u.clarity_ctrl.w > 0.5;
    bool doClarity = u.clarity_ctrl.x > 0.001;
    bool doChroma = u.clarity_ctrl.z > 0.001;

    float yC;
    vec2 cbcr;

    if (!doDownscale && !doClarity) {
        // Ultra-fast passthrough path (Clarity Off / Sharpness 0 at native/upscale):
        // 1-tap luma + 1-tap bilinear chroma, skipping 4-neighbor CAS and edge chroma.
        yC = texture(plane0, uv).r;
        cbcr = texture(plane1, uv).rg;
    } else {
        float yN, yS, yW, yE;
        if (doDownscale) {
            yC = sampleCatmullRomLuma(uv, yN, yS, yW, yE);
        } else {
            vec2 invSize = u.frame_info.zw;
            yC = texture(plane0, uv).r;
            yN = texture(plane0, uv + vec2(0.0, -invSize.y)).r;
            yS = texture(plane0, uv + vec2(0.0,  invSize.y)).r;
            yW = texture(plane0, uv + vec2(-invSize.x, 0.0)).r;
            yE = texture(plane0, uv + vec2( invSize.x, 0.0)).r;
        }

        // Normalize luma to [0, 1] across limited/full range for consistent contrast gating.
        float lumaOffset = u.offset_pad.x;
        float lumaScale = u.deband_ctrl.z;
        float yCN = clamp((yC - lumaOffset) * lumaScale, 0.0, 1.0);
        float yNN = clamp((yN - lumaOffset) * lumaScale, 0.0, 1.0);
        float ySN = clamp((yS - lumaOffset) * lumaScale, 0.0, 1.0);
        float yWN = clamp((yW - lumaOffset) * lumaScale, 0.0, 1.0);
        float yEN = clamp((yE - lumaOffset) * lumaScale, 0.0, 1.0);

        float mn = min(yCN, min(min(yNN, ySN), min(yWN, yEN)));
        float mx = max(yCN, max(max(yNN, ySN), max(yWN, yEN)));
        float contrast = mx - mn;

        if (doChroma) {
            cbcr = sampleEdgeAlignedChroma(uv, yC, contrast, u.clarity_ctrl.z);
        } else {
            cbcr = texture(plane1, uv).rg;
        }

        if (doClarity) {
            // Suppress H.264/HEVC flat-area macroblock/quantization noise.
            float artifactThreshold = u.clarity_ctrl.y;
            float noiseGate = smoothstep(artifactThreshold * 0.5,
                                         artifactThreshold * 2.5, contrast);

            // RCAS-style 1-pixel noise / checkerboard damping.
            float avg4 = 0.25 * (yNN + ySN + yWN + yEN);
            float nz = clamp(abs(avg4 - yCN) / max(contrast, 1e-4), 0.0, 1.0);
            float ringingSuppress = 1.0 - 0.5 * nz;

            // CAS adaptive amplitude bounded away from 0/1 to prevent clipping halos.
            float distToBound = min(mn, 1.0 - mx);
            float amp = sqrt(clamp(distToBound / max(mx, 1e-4), 0.0, 1.0));

            // Negative lobe capped at RCAS limit (0.1875) and strictly clamped to [mn, mx].
            float w = -0.1875 * u.clarity_ctrl.x * amp * noiseGate * ringingSuppress;
            float ySharpN = (yCN + w * (yNN + ySN + yWN + yEN)) / (1.0 + 4.0 * w);
            ySharpN = clamp(ySharpN, mn, mx);

            yC += (ySharpN - yCN) * u.deband_ctrl.w;
        }
    }

    vec3 yuv = vec3(yC, cbcr.x, cbcr.y) - u.offset_pad.xyz;
    vec3 rgb = u.yuvmat * yuv;

    if (u.deband_ctrl.x > 0.5) {
        rgb = applyIgnDeband(rgb, u.deband_ctrl.y);
    }

    outColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
