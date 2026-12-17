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
    rgb += (strength * (1.0 / 255.0)) * (noise - 0.5) * blackGuard;
    return rgb;
}

vec4 FsrRcasLoadF(ivec2 p, ivec2 maxCoord)
{
    return texelFetch(inputTexture, clamp(p, ivec2(0), maxCoord), 0);
}

void FsrRcasF(out float pixR, out float pixG, out float pixB, ivec2 sp, uvec4 con)
{
    ivec2 maxCoord = textureSize(inputTexture, 0) - ivec2(1);
    vec3 b = FsrRcasLoadF(sp + ivec2(0, -1), maxCoord).rgb;
    vec3 d = FsrRcasLoadF(sp + ivec2(-1, 0), maxCoord).rgb;
    vec3 e = FsrRcasLoadF(sp, maxCoord).rgb;
    vec3 f = FsrRcasLoadF(sp + ivec2(1, 0), maxCoord).rgb;
    vec3 h = FsrRcasLoadF(sp + ivec2(0, 1), maxCoord).rgb;

    float bR = b.r;
    float bG = b.g;
    float bB = b.b;
    float dR = d.r;
    float dG = d.g;
    float dB = d.b;
    float eR = e.r;
    float eG = e.g;
    float eB = e.b;
    float fR = f.r;
    float fG = f.g;
    float fB = f.b;
    float hR = h.r;
    float hG = h.g;
    float hB = h.b;

    float bL = bB * 0.5 + (bR * 0.5 + bG);
    float dL = dB * 0.5 + (dR * 0.5 + dG);
    float eL = eB * 0.5 + (eR * 0.5 + eG);
    float fL = fB * 0.5 + (fR * 0.5 + fG);
    float hL = hB * 0.5 + (hR * 0.5 + hG);

    float maxL = AMax3F1(AMax3F1(bL, dL, eL), fL, hL);
    float minL = AMin3F1(AMin3F1(bL, dL, eL), fL, hL);
    float rangeL = maxL - minL;

    float nz = 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
    nz = ASatF1(abs(nz) * APrxMedRcpF1(max(rangeL, 1e-4)));
    nz = -0.5 * nz + 1.0;

    // Suppress sharpening on low-contrast compressed/flat regions (rangeL is in [0, 2]).
    float artifactThreshold = uintBitsToFloat(con.y);
    float noiseGate = smoothstep(artifactThreshold * 0.5,
                                 artifactThreshold * 2.5, 0.5 * rangeL);

    float mn4R = min(AMin3F1(bR, dR, fR), hR);
    float mn4G = min(AMin3F1(bG, dG, fG), hG);
    float mn4B = min(AMin3F1(bB, dB, fB), hB);
    float mx4R = max(AMax3F1(bR, dR, fR), hR);
    float mx4G = max(AMax3F1(bG, dG, fG), hG);
    float mx4B = max(AMax3F1(bB, dB, fB), hB);

    vec2 peakC = vec2(1.0, -4.0);
    float hitMinR = min(mn4R, eR) * ARcpF1(max(4.0 * mx4R, 1e-4));
    float hitMinG = min(mn4G, eG) * ARcpF1(max(4.0 * mx4G, 1e-4));
    float hitMinB = min(mn4B, eB) * ARcpF1(max(4.0 * mx4B, 1e-4));
    float hitMaxR = (peakC.x - max(mx4R, eR)) * ARcpF1(min(4.0 * mn4R + peakC.y, -1e-4));
    float hitMaxG = (peakC.x - max(mx4G, eG)) * ARcpF1(min(4.0 * mn4G + peakC.y, -1e-4));
    float hitMaxB = (peakC.x - max(mx4B, eB)) * ARcpF1(min(4.0 * mn4B + peakC.y, -1e-4));
    float lobeR = max(-hitMinR, hitMaxR);
    float lobeG = max(-hitMinG, hitMaxG);
    float lobeB = max(-hitMinB, hitMaxB);
    float lobe = max(-FSR_RCAS_LIMIT,
                     min(AMax3F1(lobeR, lobeG, lobeB), 0.0)) *
                 uintBitsToFloat(con.x);

    lobe *= nz * noiseGate;

    float rcpL = APrxMedRcpF1(4.0 * lobe + 1.0);
    pixR = (lobe * bR + lobe * dR + lobe * hR + lobe * fR + eR) * rcpL;
    pixG = (lobe * bG + lobe * dG + lobe * hG + lobe * fG + eG) * rcpL;
    pixB = (lobe * bB + lobe * dB + lobe * hB + lobe * fB + eB) * rcpL;
}

void main()
{
    ivec2 sp = ivec2(gl_FragCoord.xy) - ivec2(int(u.control.z), int(u.control.w));
    vec3 color;
    FsrRcasF(color.r, color.g, color.b, sp, u.control);
    if (u.deband_ctrl.x > 0.5) {
        color = applyIgnDeband(color, u.deband_ctrl.y);
    }
    outColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
