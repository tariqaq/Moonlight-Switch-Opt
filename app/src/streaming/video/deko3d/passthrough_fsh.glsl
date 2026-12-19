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

void main()
{
    float y = texture(plane0, vTextureCoord).r;
    vec2 cbcr = texture(plane1, vTextureCoord).rg;
    vec3 yuv = vec3(y, cbcr.x, cbcr.y) - u.offset_pad.xyz;
    outColor = vec4(clamp(u.yuvmat * yuv, 0.0, 1.0), 1.0);
}
