#ifndef COLOR_SPACE_GLSL
#define COLOR_SPACE_GLSL

// Specialization constants: the ones that every effect shares are 964 to 999, because glslang up to 16.2 refuses high numbers.
// An effect of its own counts from 0.
#define CSP_SDR_SRGB              0
#define CSP_HDR10_PQ              1
#define CSP_HDR_HLG               2
#define CSP_HDR_SCRGB             3
#define CSP_HDR_BT2020_LINEAR     4
#define CSP_HDR_DISPLAY_P3_LINEAR 5
#define CSP_DISPLAY_P3_NONLINEAR  6
#define CSP_DISPLAY_GAMMA22       7 // output only: ready for the display, see displayCodeNits in hdr_output.h

layout(constant_id = 999) const int colorSpaceMode = CSP_SDR_SRGB;
layout(constant_id = 994) const int hdrFastPq =
    0; // 1 = approximate PQ decode in the spatial filters and the HDR output. PQ_ALWAYS_EXACT ignores it

const bool isHDR = (colorSpaceMode != CSP_SDR_SRGB && colorSpaceMode != CSP_DISPLAY_P3_NONLINEAR);

// sRGB Transfer Functions
vec3 srgb_to_linear(vec3 c)
{
    // (c + 0.055) / 1.055 as one multiply add
    return mix(c / 12.92, pow(c * (1.0 / 1.055) + (0.055 / 1.055), vec3(2.4)), greaterThanEqual(c, vec3(0.04045)));
}
vec3 linear_to_srgb(vec3 c)
{
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

// ST 2084 (PQ) Transfer Functions
const float PQ_M1 = 0.1593017578125;
const float PQ_M2 = 78.84375;
const float PQ_C1 = 0.8359375;
const float PQ_C2 = 18.8515625;
const float PQ_C3 = 18.6875;

// PQ linear: 1.0 = 10,000 nits. Scale by 100 so 1.0 = SDR white (100 nits), matches the scRGB convention that hdrNorm thresholds are calibrated for.
vec3 pq_to_linear(vec3 c)
{
    vec3 N      = pow(max(c, vec3(0.0)), vec3(1.0 / PQ_M2));
    vec3 linear = pow(max(N - PQ_C1, vec3(0.0)) / (PQ_C2 - PQ_C3 * N), vec3(1.0 / PQ_M1));
    return linear * 100.0;
}
vec3 linear_to_pq(vec3 c)
{
    vec3 L = pow(max(c / 100.0, vec3(0.0)), vec3(PQ_M1));
    return pow((PQ_C1 + PQ_C2 * L) / (vec3(1.0) + PQ_C3 * L), vec3(PQ_M2));
}

// Approximate PQ decode, only used when hdrFastPq is set: the square of a rational minimax fit. One reciprocal per channel,
// where the exact curve needs five quarter rate operations. Off by at most 0.03 of a 10 bit code value, monotonic.
// Only valid for 0 to 1 (wantsFastPq keeps it off for float formats). Channel by channel, so fewer intermediate values are
// alive at once than with vectors.
float pq_to_linear_fast(float c)
{
    float p = 75.6077423;
    p       = p * c + 28.553669;
    p       = p * c + 309.879272;
    p       = p * c + 121.159752;
    p       = p * c + 0.68395704;
    p       = p * c + 2.24972518e-05;
    float q = 110.523521;
    q       = q * c - 362.738708;
    q       = q * c + 304.81076;
    q       = q * c + 1.0;
    float r = p / q;
    return r * r;
}
vec3 pq_to_linear_fast(vec3 c)
{
    return vec3(pq_to_linear_fast(c.r), pq_to_linear_fast(c.g), pq_to_linear_fast(c.b));
}

// Encode of c = nits / 10000, which must not be negative: degree 7 minimax polynomial in log2 of the luminance, instead of
// the two pow and the division per channel in linear_to_pq. Max error over 0 to 10000 nits is 0.19 of a 10 bit code value.
// Below 2^-32 PQ is under 0.01 code values, so the clamp maps black to 0.
vec3 pq_encode_fast(vec3 c)
{
    vec3 t = clamp(log2(c), -32.0, 0.0);
    vec3 r = vec3(3.2424205e-10);
    r      = r * t + 3.82980261e-08;
    r      = r * t + 1.65706638e-06;
    r      = r * t + 2.88941537e-05;
    r      = r * t + 9.00025916e-05;
    r      = r * t - 3.72052193e-04;
    r      = r * t + 7.33458772e-02;
    r      = r * t + 1.00014424;
    return r;
}

// HLG (Hybrid Log-Gamma) Transfer Functions
const float HLG_A = 0.17883277;
const float HLG_B = 0.28466892;
const float HLG_C = 0.55991073;

// HLG linear: 1.0 ≈ 1000 nits on a reference display. Scale by 10 so SDR white (~100 nits, scene linear ~0.1) maps to ~1.0.
vec3 hlg_to_linear(vec3 c)
{
    vec3 linear = mix(c * c / 3.0, (exp((c - HLG_C) / HLG_A) + HLG_B) / 12.0, step(vec3(0.5), c));
    return linear * 10.0;
}
vec3 linear_to_hlg(vec3 c)
{
    vec3 L = max(c / 10.0, vec3(0.0));
    return mix(sqrt(3.0 * L), HLG_A * log(max(12.0 * L - HLG_B, 0.0001)) + HLG_C, step(vec3(1.0 / 12.0), L));
}

// Phoometric grade (strictly linear) used by Frame Analyzer (scopes), AutoHDR Analyzer, NitCalibration tone mapping etc.
// SDR is linearized to ensure photometric accuracy for histograms and nit measurements.
vec3 decodeToLinear(vec3 c)
{
    if (colorSpaceMode == CSP_HDR10_PQ) return pq_to_linear(c);
    if (colorSpaceMode == CSP_HDR_HLG) return hlg_to_linear(c);
    if (colorSpaceMode == CSP_SDR_SRGB || colorSpaceMode == CSP_DISPLAY_P3_NONLINEAR) return srgb_to_linear(c);
    return c; // scRGB/BT2020/P3 Linear are already linear
}

vec3 encodeFromLinear(vec3 c)
{
    if (colorSpaceMode == CSP_HDR10_PQ) return linear_to_pq(c);
    if (colorSpaceMode == CSP_HDR_HLG) return linear_to_hlg(c);
    if (colorSpaceMode == CSP_SDR_SRGB || colorSpaceMode == CSP_DISPLAY_P3_NONLINEAR) return linear_to_srgb(c);
    return c; // scRGB/BT2020/P3 Linear are already linear
}

bool isLinearFormat(int csm)
{
    return csm == CSP_HDR_SCRGB || csm == CSP_HDR_BT2020_LINEAR || csm == CSP_HDR_DISPLAY_P3_LINEAR;
}

// Linear float formats have 1.0 = 80 nits, everything measured in nits uses 1.0 = 100 nits.
float linearFormatScale(int csm)
{
    return isLinearFormat(csm) ? 0.8 : 1.0;
}

// Perceptual grade (spatial) used by CAS, Clarity, CrystalClear, FXAA, SMAA, Deband, DLS, LUT etc.
// SDR stays in gamma space because spatial heuristics are mathematically tuned for [0,1] perceptual values.
// Forcing them into linear light is wasteful, HDR still decodes to linear nits (hdrNorm scales the thresholds accordingly).
vec3 decodeToSpatial(vec3 c)
{
    if (colorSpaceMode == CSP_HDR10_PQ) {
#ifndef PQ_ALWAYS_EXACT
        if (hdrFastPq != 0) return pq_to_linear_fast(c);
#endif
        return pq_to_linear(c);
    }
    if (colorSpaceMode == CSP_HDR_HLG) return hlg_to_linear(c);
    // SDR sRGB and Display P3 Nonlinear stay in gamma space, scRGB/BT2020/P3 Linear are already linear nits.
    return c;
}

vec3 encodeFromSpatial(vec3 c)
{
    if (colorSpaceMode == CSP_HDR10_PQ) return linear_to_pq(c); // once per pixel, so exact even with hdrFastPq
    if (colorSpaceMode == CSP_HDR_HLG) return linear_to_hlg(c);
    // SDR stays in gamma space. No OETF encode needed.
    return c;
}

// Lower limit for an effect's output. The linear formats store colors outside of their primaries as negative numbers: those
// of the game stay, but an effect creates no new ones. raw = the pixel as the game made it.
vec3 lowestColor(vec3 raw)
{
    return isLinearFormat(colorSpaceMode) ? min(raw, vec3(0.0)) : vec3(0.0);
}

// Gamut Mapping Matrices (Operate in Linear Light)
vec3 rec709_to_rec2020(vec3 c)
{
    return vec3(
        0.6274 * c.r + 0.3293 * c.g + 0.0433 * c.b, 0.0691 * c.r + 0.9195 * c.g + 0.0114 * c.b,
        0.0164 * c.r + 0.0880 * c.g + 0.8956 * c.b);
}

vec3 rec2020_to_rec709(vec3 c)
{
    return vec3(
        1.6605 * c.r - 0.5876 * c.g - 0.0728 * c.b, -0.1246 * c.r + 1.1330 * c.g - 0.0084 * c.b,
        -0.0182 * c.r - 0.1006 * c.g + 1.1187 * c.b);
}

// Gamut Mapping Matrices (Rec.709 <-> Display P3 D65)
vec3 rec709_to_p3(vec3 c)
{
    return vec3(
        0.8225 * c.r + 0.1774 * c.g + 0.0000 * c.b, 0.0332 * c.r + 0.9669 * c.g + 0.0000 * c.b,
        0.0171 * c.r + 0.0724 * c.g + 0.9108 * c.b);
}

vec3 p3_to_rec709(vec3 c)
{
    return vec3(
        1.2249 * c.r - 0.2247 * c.g + 0.0000 * c.b, -0.0420 * c.r + 1.0419 * c.g + 0.0000 * c.b,
        -0.0196 * c.r - 0.0786 * c.g + 1.0984 * c.b);
}

// Luma Coefficients
const vec3 LUMA_REC709      = vec3(0.2126, 0.7152, 0.0722);
const vec3 LUMA_REC2020     = vec3(0.2627, 0.6780, 0.0593);
const vec3 LUMA_P3          = vec3(0.2289, 0.6917, 0.0793); // SMPTE RP 431-2 (DCI-P3 D65 / Display P3)
const vec3 LUMA_REC601      = vec3(0.299, 0.587, 0.114);    // Rec.601 (standard for gamma-space spatial AA)
const vec3 LUMA_ACESCG      = vec3(0.2722, 0.6741, 0.0537); // luminance of the ACEScg primaries (Academy S-2014-004)
const int PRIMARIES_REC709  = 0;
const int PRIMARIES_REC2020 = 1;
const int PRIMARIES_P3      = 2;

int getPrimaries(int csm)
{
    if (csm == CSP_HDR10_PQ || csm == CSP_HDR_HLG || csm == CSP_HDR_BT2020_LINEAR || csm == CSP_DISPLAY_GAMMA22)
        return PRIMARIES_REC2020;
    if (csm == CSP_HDR_DISPLAY_P3_LINEAR || csm == CSP_DISPLAY_P3_NONLINEAR) return PRIMARIES_P3;
    return PRIMARIES_REC709; // SDR_SRGB, HDR_SCRGB
}

vec3 getLumaCoeffs(int csm)
{
    int prim = getPrimaries(csm);
    if (prim == PRIMARIES_REC2020) return LUMA_REC2020;
    if (prim == PRIMARIES_P3) return LUMA_P3;
    return LUMA_REC709;
}

// Luma of Clarity, ClarityRCAS and CrystalClear. SDR takes the ACEScg weights as a matter of look: they give red more weight than
// Rec.709, which makes up for some of what the sum of gamma values loses in strong reds. The others use their own standard.
vec3 getClarityLumaCoeffs(int csm)
{
    return (csm == CSP_SDR_SRGB) ? LUMA_ACESCG : getLumaCoeffs(csm);
}

// Standardized edge detection luma for spatial AA algorithms (FXAA, SMAA, CMAA2).
// SDR: Evaluates gamma color using Rec.601 weights and a sqrt curve. sRGB images are UNORM, so never
// negative; Display P3 can be a float format.
// HDR: Evaluates linear nits using Rec.709 weights and a logarithmic compression curve
// that maps SDR white (1.0) to 1.0 and gracefully compresses extreme highlights.
float getEdgeLuma(vec3 spatialColor)
{
    if (isHDR) {
        float luma = dot(spatialColor, LUMA_REC709);
        return log2(1.0 + luma * 15.0) * 0.25;
    } else {
        if (colorSpaceMode == CSP_DISPLAY_P3_NONLINEAR) spatialColor = max(spatialColor, vec3(0.0));
        return dot(sqrt(spatialColor), LUMA_REC601);
    }
}

// Perceptual color space for color based edge detection (SMAA, CMAA2).
// Compresses HDR nits into a [0, ~1] perceptual range using the same log curve as getEdgeLuma.
// For SDR, assumes input is already in gamma/spatial space and passes through.
vec3 getEdgeColor(vec3 spatialColor)
{
    if (isHDR) {
        return log2(1.0 + spatialColor * 15.0) * 0.25;
    } else {
        return spatialColor;
    }
}

#endif
