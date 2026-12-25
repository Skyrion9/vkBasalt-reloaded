#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "hdr_output.h"

layout(set = 0, binding = 0) uniform sampler2D img;

layout(constant_id = 0) const float sdrWhitePoint = 203.0;
layout(constant_id = 2) const int autoHdrEnabled  = 0;
layout(constant_id = 4) const int hardwareDecoded = 0; // 1 = the input view is _SRGB, texels arrive linear
layout(constant_id = 6) const int debugPattern    = 0; // 1 = the input is the HDR debug pattern, PQ in any format

// Shifted down to avoid collision with colorSpaceMode (65535) from color_space.h
layout(constant_id = 65533) const int sourceColorSpace = CSP_SDR_SRGB;
layout(constant_id = 65534) const int destColorSpace   = CSP_SDR_SRGB;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

vec3 decodeSource(vec3 c)
{
    if (hardwareDecoded == 1) return c;
    if (sourceColorSpace == CSP_HDR10_PQ) return decodeNativePq(c);
    if (sourceColorSpace == CSP_HDR_HLG) return hlg_to_linear(c);
    if (sourceColorSpace == CSP_SDR_SRGB || sourceColorSpace == CSP_DISPLAY_P3_NONLINEAR) {
        return (hdrToneMapperMode == HDR_TM_FAST) ? srgb_to_linear_fast(c) : srgb_to_linear(c);
    }
    return c * linearFormatScale(sourceColorSpace);
}

vec3 encodeDest(vec3 c)
{
    if (destColorSpace == CSP_HDR10_PQ) {
        // Native HDR games keep the exact encode, passthrough must not alter their image.
        return (autoHdrEnabled == 0) ? linear_to_pq(c) : encodeAutoHdr(max(c * autoHdrScale(), vec3(0.0)));
    }
    if (destColorSpace == CSP_DISPLAY_GAMMA22) return encodeAutoHdr(max(c * autoHdrScale(), vec3(0.0)));
    if (destColorSpace == CSP_HDR_HLG) return linear_to_hlg(c);
    if (destColorSpace == CSP_SDR_SRGB || destColorSpace == CSP_DISPLAY_P3_NONLINEAR) return linear_to_srgb(c);
    return c / linearFormatScale(destColorSpace);
}

const mat3 MAT_709_TO_P3 = mat3(0.8225, 0.0332, 0.0171, 0.1774, 0.9669, 0.0724, 0.0000, 0.0000, 0.9108);

const mat3 MAT_2020_TO_709 = mat3(1.6605, -0.1246, -0.0182, -0.5876, 1.1330, -0.1006, -0.0728, -0.0084, 1.1187);

const mat3 MAT_P3_TO_709 = mat3(1.2249, -0.0420, -0.0196, -0.2247, 1.0419, -0.0786, 0.0000, 0.0000, 1.0984);

const mat3 MAT_P3_TO_2020 = MAT_709_TO_2020 * MAT_P3_TO_709;
const mat3 MAT_2020_TO_P3 = MAT_709_TO_P3 * MAT_2020_TO_709;

void main()
{
    vec4 raw = textureLod(img, textureCoord, 0.0);

    if (debugPattern == 1) {
        vec3 code = (hardwareDecoded == 1) ? linear_to_srgb(raw.rgb) : raw.rgb;
        fragColor = vec4(encodeDest(pq_to_linear(code)), 1.0);
        return;
    }

    if (autoHdrEnabled == 0 && sourceColorSpace == CSP_HDR10_PQ && destColorSpace == CSP_HDR10_PQ) {
        fragColor = vec4(calibrateHdr10(max(raw.rgb, vec3(0.0))), raw.a);
        return;
    }

    vec3 linear = decodeSource(raw.rgb);

    // Gamut Mapping (Source Primaries -> Dest Primaries)
    int srcPrim = getPrimaries(sourceColorSpace);
    int dstPrim = getPrimaries(destColorSpace);
    if (srcPrim != dstPrim) {
        if (srcPrim == PRIMARIES_REC709 && dstPrim == PRIMARIES_REC2020)
            linear = MAT_709_TO_2020 * linear;
        else if (srcPrim == PRIMARIES_REC709 && dstPrim == PRIMARIES_P3)
            linear = MAT_709_TO_P3 * linear;
        else if (srcPrim == PRIMARIES_P3 && dstPrim == PRIMARIES_REC2020)
            linear = MAT_P3_TO_2020 * linear;
        else if (srcPrim == PRIMARIES_P3 && dstPrim == PRIMARIES_REC709)
            linear = MAT_P3_TO_709 * linear;
        else if (srcPrim == PRIMARIES_REC2020 && dstPrim == PRIMARIES_P3)
            linear = MAT_2020_TO_P3 * linear;
        else if (srcPrim == PRIMARIES_REC2020 && dstPrim == PRIMARIES_REC709)
            linear = MAT_2020_TO_709 * linear;
    }

    if (autoHdrEnabled == 1 && sourceColorSpace == CSP_SDR_SRGB) {
        linear = expandSdr(linear, dot(linear, getLumaCoeffs(destColorSpace)), 1.0);
    } else {
        linear = fitNativeHdr(linear); // Native HDR path (HDR -> HDR)
    }

    vec3 encoded = encodeDest(linear);
    fragColor    = vec4(encoded, raw.a);
}
