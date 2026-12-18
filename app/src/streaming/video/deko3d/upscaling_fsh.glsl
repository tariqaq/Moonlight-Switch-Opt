#version 460

layout (location = 0) in vec2 vTextureCoord;
layout (location = 0) out vec4 outColor;

layout (binding = 0) uniform sampler2D plane0; // NV12 Luma (R8_Unorm)
layout (binding = 1) uniform sampler2D plane1; // NV12 Chroma (RG8_Unorm)

layout (std140, binding = 0) uniform EasuNv12Constants
{
    mat3 yuvmat;      // Exact BT.601 / BT.709 / BT.2020 (limited/full)
    vec4 offset_pad;  // xyz = YUV offset, w = unused
    uvec4 con0;
    uvec4 con1;
    uvec4 con2;
    uvec4 con3;
    vec4 dest_dither; // xy = destOrigin, z = ditherEnabled, w = ditherStrength
} u;

float APrxLoRcpF1(float a)
{
    return uintBitsToFloat(0x7ef07ebbu - floatBitsToUint(a));
}

float APrxLoRsqF1(float a)
{
    return uintBitsToFloat(0x5f347d74u - (floatBitsToUint(a) >> 1u));
}

float ARcpF1(float x)
{
    return 1.0 / x;
}

float ASatF1(float x)
{
    return clamp(x, 0.0, 1.0);
}

vec3 AMax3F3(vec3 x, vec3 y, vec3 z)
{
    return max(x, max(y, z));
}

vec3 AMin3F3(vec3 x, vec3 y, vec3 z)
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

void FsrEasuTapF(
    inout float aY,
    inout float aW,
    vec2 off,
    vec2 dir,
    vec2 len,
    float lob,
    float clp,
    float y)
{
    vec2 v;
    v.x = (off.x * dir.x) + (off.y * dir.y);
    v.y = (off.x * (-dir.y)) + (off.y * dir.x);
    v *= len;
    float d2 = v.x * v.x + v.y * v.y;
    d2 = min(d2, clp);
    float wB = (2.0 / 5.0) * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aY += y * w;
    aW += w;
}

void FsrEasuSetF(
    inout vec2 dir,
    inout float len,
    float w,
    float lA,
    float lB,
    float lC,
    float lD,
    float lE)
{
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = APrxLoRcpF1(lenX);
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = ASatF1(abs(dirX) * lenX);
    lenX *= lenX;
    len += lenX * w;

    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = APrxLoRcpF1(lenY);
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = ASatF1(abs(dirY) * lenY);
    lenY *= lenY;
    len += lenY * w;
}

void FsrEasuF(out vec3 pix, uvec2 ip, uvec4 con0, uvec4 con1, uvec4 con2, uvec4 con3)
{
    vec2 pp = vec2(ip) * uintBitsToFloat(con0.xy) + uintBitsToFloat(con0.zw);
    vec2 fp = floor(pp);
    pp -= fp;

    // 4 hardware textureGather(plane0) calls fetch all 12 luma taps directly in
    // YUV space (instead of 12 texelFetch + 12 textureSize + 12 chroma + 12 mat3).
    vec2 invSize = uintBitsToFloat(con1.xy);
    vec4 gTop = textureGather(plane0, (fp + vec2(1.0, 0.0)) * invSize, 0);
    vec4 gLft = textureGather(plane0, (fp + vec2(0.0, 1.0)) * invSize, 0);
    vec4 gRgt = textureGather(plane0, (fp + vec2(2.0, 1.0)) * invSize, 0);
    vec4 gBot = textureGather(plane0, (fp + vec2(1.0, 2.0)) * invSize, 0);

    // GLSL textureGather order: x=(0,1), y=(1,1), z=(1,0), w=(0,0)
    float bL = gTop.w;
    float cL = gTop.z;
    float fL = gTop.x;
    float gL = gTop.y;
    float eL = gLft.w;
    float iL = gLft.x;
    float jL = gLft.y;
    float hL = gRgt.z;
    float kL = gRgt.x;
    float lL = gRgt.y;
    float nL = gBot.x;
    float oL = gBot.y;

    vec2 dir = vec2(0.0);
    float len = 0.0;
    float wS = (1.0 - pp.x) * (1.0 - pp.y);
    float wT = pp.x * (1.0 - pp.y);
    float wU = (1.0 - pp.x) * pp.y;
    float wV = pp.x * pp.y;
    FsrEasuSetF(dir, len, wS, bL, eL, fL, gL, jL);
    FsrEasuSetF(dir, len, wT, cL, fL, gL, hL, kL);
    FsrEasuSetF(dir, len, wU, fL, iL, jL, kL, nL);
    FsrEasuSetF(dir, len, wV, gL, jL, kL, lL, oL);

    vec2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    bool zro = dirR < (1.0 / 32768.0);
    dirR = APrxLoRsqF1(dirR);
    dirR = zro ? 1.0 : dirR;
    dir.x = zro ? 1.0 : dir.x;
    dir *= vec2(dirR);
    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) *
                    APrxLoRcpF1(max(abs(dir.x), abs(dir.y)));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = APrxLoRcpF1(lob);

    float min4 = min(min(fL, gL), min(jL, kL));
    float max4 = max(max(fL, gL), max(jL, kL));
    float aY = 0.0;
    float aW = 0.0;
    FsrEasuTapF(aY, aW, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, bL);
    FsrEasuTapF(aY, aW, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, cL);
    FsrEasuTapF(aY, aW, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, iL);
    FsrEasuTapF(aY, aW, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, jL);
    FsrEasuTapF(aY, aW, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, fL);
    FsrEasuTapF(aY, aW, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, eL);
    FsrEasuTapF(aY, aW, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, kL);
    FsrEasuTapF(aY, aW, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, lL);
    FsrEasuTapF(aY, aW, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, hL);
    FsrEasuTapF(aY, aW, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, gL);
    FsrEasuTapF(aY, aW, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, oL);
    FsrEasuTapF(aY, aW, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, nL);

    float yOut = min(max4, max(min4, aY * ARcpF1(aW)));
    vec2 chromaUv = (fp + pp + vec2(0.5)) * invSize;
    vec2 cbcr = texture(plane1, chromaUv).rg;

    // Lightweight luma-guided edge-aligned chroma gated by EASU edge strength
    // (reuses already-fetched jL, kL, gL, fL with zero extra luma fetches).
    float edgeBlend = smoothstep(0.05, 0.25, len);
    if (edgeBlend > 0.001) {
        vec4 cb = textureGather(plane1, chromaUv, 0);
        vec4 cr = textureGather(plane1, chromaUv, 1);
        vec4 dy = vec4(jL, kL, gL, fL) - vec4(yOut);
        vec4 bil = vec4(wU, wV, wT, wS);
        vec4 wVec = bil / (vec4(0.004) + dy * dy);
        vec2 chromaEdge = vec2(dot(cb, wVec), dot(cr, wVec)) /
                          max(dot(wVec, vec4(1.0)), 1e-5);
        cbcr = mix(cbcr, chromaEdge, edgeBlend);
    }

    vec3 yuv = vec3(yOut, cbcr.x, cbcr.y) - u.offset_pad.xyz;
    pix = clamp(u.yuvmat * yuv, 0.0, 1.0);
}

void main()
{
    vec2 localPos = max(gl_FragCoord.xy - u.dest_dither.xy, vec2(0.0));
    vec3 rgb;
    FsrEasuF(rgb, uvec2(localPos), u.con0, u.con1, u.con2, u.con3);
    if (u.dest_dither.z > 0.5) {
        rgb = applyIgnDeband(rgb, u.dest_dither.w);
    }
    outColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
