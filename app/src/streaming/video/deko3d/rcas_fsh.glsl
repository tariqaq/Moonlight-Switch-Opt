#version 460

layout (location = 0) in vec2 vTextureCoord;
layout (location = 0) out vec4 outColor;

layout (binding = 0) uniform sampler2D inputTexture;

layout (std140, binding = 0) uniform RcasConstants
{
    uvec4 control;     // x = bits(sharpnessLinear), y = bits(artifactThreshold), z = destX, w = destY
    vec4  deband_ctrl; // x = ditherEnabled, y = ditherStrength, z = 0, w = 0
} u;

const float FSR_RCAS_LIMIT = 0.25 - (1.0 / 16.0);

float APrxMedRcpF1(float a)
{
    float b = uintBitsToFloat(0x7ef19fffu - floatBitsToUint(a));
    return b * (-b * a + 2.0);
}

float ARcpF1(float x)
{
    return 1.0 / x;
}

float ASatF1(float x)
{
    return clamp(x, 0.0, 1.0);
}

float AMax3F1(float x, float y, float z)
{
    return max(x, max(y, z));
}

float AMin3F1(float x, float y, float z)
{
    return min(x, min(y, z));
}

float interleavedGradientNoise(vec2 pos)
{
    return fract(52.9829189 * fract(dot(pos, vec2(0.06711056, 0.00583715))));
}

vec3 applyIgnDeband(vec3 rgb, float strength)
{
    float maxCh = max(rgb.r, max(rgb.g, rgb.b));
    float blackGuard = smoothstep(0.0, 2.0 / 255.0, maxCh);
    float noise = interleavedGradientNoise(gl_FragCoord.xy);
    float t = noise * 2.0 - 1.0;
    t = sign(t) * (1.0 - sqrt(1.0 - abs(t)));
    rgb += (strength * (0.5 / 255.0)) * t * blackGuard;
    return rgb;
}

vec4 FsrRcasLoadF(ivec2 p, ivec2 maxCoord)
{
    return texelFetch(inputTexture, clamp(p, ivec2(0), maxCoord), 0);
}

void FsrRcasF(out vec3 pix, ivec2 sp, uvec4 con)
{
    ivec2 maxCoord = textureSize(inputTexture, 0) - ivec2(1);
    vec3 b = FsrRcasLoadF(sp + ivec2(0, -1), maxCoord).rgb;
    vec3 d = FsrRcasLoadF(sp + ivec2(-1, 0), maxCoord).rgb;
    vec3 e = FsrRcasLoadF(sp, maxCoord).rgb;
    vec3 f = FsrRcasLoadF(sp + ivec2(1, 0), maxCoord).rgb;
    vec3 h = FsrRcasLoadF(sp + ivec2(0, 1), maxCoord).rgb;

    const vec3 lumaW = vec3(0.5, 1.0, 0.5);
    float bL = dot(b, lumaW);
    float dL = dot(d, lumaW);
    float eL = dot(e, lumaW);
    float fL = dot(f, lumaW);
    float hL = dot(h, lumaW);

    float maxL = AMax3F1(AMax3F1(bL, dL, eL), fL, hL);
    float minL = AMin3F1(AMin3F1(bL, dL, eL), fL, hL);
    float rangeL = maxL - minL;

    float nz = 0.25 * (bL + dL + fL + hL) - eL;
    nz = ASatF1(abs(nz) * APrxMedRcpF1(max(rangeL, 1e-4)));
    nz = -0.5 * nz + 1.0;

    // Suppress sharpening on low-contrast compressed/flat regions (rangeL is in [0, 2]).
    float artifactThreshold = uintBitsToFloat(con.y);
    float noiseGate = smoothstep(artifactThreshold * 0.5,
                                 artifactThreshold * 2.5, 0.5 * rangeL);

    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));

    vec3 hitMin = min(mn4, e) / max(4.0 * mx4, vec3(1e-4));
    vec3 hitMax = (vec3(1.0) - max(mx4, e)) / min(4.0 * mn4 - vec3(4.0), vec3(-1e-4));
    vec3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-FSR_RCAS_LIMIT,
                     min(AMax3F1(lobeRGB.r, lobeRGB.g, lobeRGB.b), 0.0)) *
                 uintBitsToFloat(con.x);

    lobe *= nz * noiseGate;

    float rcpL = APrxMedRcpF1(4.0 * lobe + 1.0);
    pix = (lobe * (b + d + h + f) + e) * rcpL;
}

void main()
{
    ivec2 sp = ivec2(gl_FragCoord.xy) - ivec2(int(u.control.z), int(u.control.w));
    vec3 color;
    FsrRcasF(color, sp, u.control);
    if (u.deband_ctrl.x > 0.5) {
        color = applyIgnDeband(color, u.deband_ctrl.y);
    }
    outColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
