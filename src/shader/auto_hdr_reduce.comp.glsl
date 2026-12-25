#version 450

layout(local_size_x = 16, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) buffer HistogramBuffer
{
    uint bins[256];
};
layout(set = 0, binding = 1) buffer TemporalBuffer
{
    float smoothedP99;
    float smoothedAvg;
    float contentPeak; // brightest level the native HDR game showed, 1.0 = 100 nits
    float eyeLevel;    // scene brightness the eye is used to, in stops from mid grey plus EYE_OFFSET
}
temporal;
layout(set = 0, binding = 2) buffer MetricsBuffer
{
    float targetWhite;   // [0] For tone mapper / display metadata
    float targetPeak;    // [1] For tone mapper / display metadata
    float intensity;     // [2] For tone mapper / UI
    float measuredWhite; // [3] For UI (actual scene average)
    float measuredPeak;  // [4] For UI (actual scene peak)
    float contentPeakPq;    // [5] For the native HDR roll off, contentPeak after the calibration gain, PQ encoded
    float fastCompression;  // [6] For the fast tone mapper, targetWhite^2 / (4 * targetPeak)
    float highlightGain;    // [7] For tone mapper, extra gain of SDR white over targetWhite
    float eyeStops;         // [8] For UI, what the eye is used to, in stops from mid grey
    float nativeGain;       // [9] For native HDR games: brightness of the output relative to the game's image
}
metrics;

layout(constant_id = 12) const float targetPeak      = 10.0;
layout(constant_id = 15) const int calibrationMode   = 0; // 0=adaptive expansion, 1=passthrough (measure only)
layout(constant_id = 16) const int sdrSource         = 1; // measured luma: 1 = 1.0 is SDR white, 0 = 1.0 is 100 nits
layout(constant_id = 18) const int trackContentPeak    = 0; // native HDR game with roll off

const float MID_GREY = 0.18; // average luminance of a normally exposed scene, relative to white
const float HDR_REFERENCE_WHITE = 2.03; // white of native HDR games, SDR_WHITE_LINEAR in hdr_output.h

// Written by the CPU before every submit: command buffers are prerecorded, so a push constant could not change per frame.
layout(set = 0, binding = 3) readonly buffer FrameSlot
{
    uint dispatchArgs[8]; // read by the indirect dispatches, see AutoHdrAnalyzer::FrameSlot
    float deltaTime;      // seconds since the previous measurement
    // The user's settings, AutoHdrAnalyzer::Tuning. Here instead of in constants, so that dragging a slider rebuilds nothing.
    float adaptationSpeed;
    float targetWhite;
    float peakScale;
    float midtoneRange;
    float highlightStrength;
    float eyeAdaptation; // 0 = off
    float eyeSeconds;    // time constant toward dark scenes
    float eyeBrightSeconds;
}
frame;

// Eye adaptation: what the eye is used to follows the scene, quickly toward bright scenes and slowly toward dark ones. It sets
// the exposure of the whole image: more light for an eye used to the dark, less in glaring scenes, where it also takes over what
// Peak Stability does. White never passes the display's peak (shoulderToPeak), so extra light goes to dark and middle tones.
const float EYE_OFFSET         = 32.0; // zeroed memory must not look like a valid level
const float EYE_DARKEST        = -5.0; // a black loading screen counts as this, or the way back would take long
const float EYE_BRIGHTEST      = 2.5;
const float EYE_NORMAL_RANGE   = 0.5; // stops around mid grey with the usual exposure
const float EYE_DARK_SLOPE     = 0.5; // stops of exposure for each stop outside of that
const float EYE_BRIGHT_SLOPE   = 0.65;
const float EYE_MAX_EXPOSURE   = 2.0;  // stops
const float EYE_MIN_EXPOSURE   = -1.25;
const float EYE_GLARE          = 2.0; // stops above mid grey, from here on a scene is glaring
const float EYE_CALM_FACTOR    = 5.0; // times as long toward a scene at mid grey as toward a glaring one
const float EYE_RECOVERY_SPEED = 4.0; // back from glare to normal compared with getting used to the dark. A short flash must
                                      // not leave the image dim for seconds

// Native HDR games decide about their brightness themselves, and many adapt it too. So less exposure, and only for scenes that are
// clearly dark or glaring. Within the normal range the exposure is exactly 0, which keeps the game's image as it is.
const float EYE_NATIVE_NORMAL_RANGE = 1.0;
const float EYE_NATIVE_MAX_EXPOSURE = 1.0; // stops, both ways

// Same as AutoHdrAnalyzer::eyeExposure
float eyeExposure(float eye)
{
    bool sdr          = sdrSource == 1;
    float outside     = max(abs(eye) - (sdr ? EYE_NORMAL_RANGE : EYE_NATIVE_NORMAL_RANGE), 0.0);
    float maxExposure = sdr ? EYE_MAX_EXPOSURE : EYE_NATIVE_MAX_EXPOSURE;
    float minExposure = sdr ? EYE_MIN_EXPOSURE : -EYE_NATIVE_MAX_EXPOSURE;
    return (eye < 0.0) ? min(outside * EYE_DARK_SLOPE, maxExposure) : max(-outside * EYE_BRIGHT_SLOPE, minExposure);
}

// avgLuma: 1.0 = white
float followScene(float avgLuma)
{
    float now  = clamp(log2(max(avgLuma, 1e-5) / MID_GREY), EYE_DARKEST, EYE_BRIGHTEST);
    float eye  = temporal.eyeLevel - EYE_OFFSET;
    if (!(eye >= EYE_DARKEST - 0.01 && eye <= EYE_BRIGHTEST + 0.01)) eye = now; // first frame, or garbage and NaN
    // Glare is dimmed quickly. The less bright the new scene, the more time the eye takes.
    float brightSeconds = frame.eyeBrightSeconds * pow(EYE_CALM_FACTOR, 1.0 - smoothstep(0.0, EYE_GLARE, now));
    float seconds       = (now > eye) ? brightSeconds : frame.eyeSeconds;
    if (now < eye && eye > 0.0) seconds /= EYE_RECOVERY_SPEED;
    eye += (1.0 - exp(-frame.deltaTime / seconds)) * (now - eye);
    temporal.eyeLevel = eye + EYE_OFFSET;
    return eye;
}

// Two level sum over the 256 bins: each of the 16 threads sums one block of 16 bins, then thread 0 combines the blocks and
// walks them to the P99 bin. One barrier instead of a prefix sum's 16, and no subgroup support needed.
shared uint blockCount[16];
shared float blockWeighted[16];

float binToLinear(uint bin)
{
    float mapped = (float(bin) + 0.5) / 256.0;
    return mapped / (1.0 - mapped);
}

float linearToPq(float c) // 1.0 = 100 nits
{
    float L = pow(clamp(c / 100.0, 0.0, 1.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * L) / (1.0 + 18.6875 * L), 78.84375);
}

// Brightest level that at least 0.01 % of the samples reach, so single stray pixels don't count.
float measuredPeak(uint totalPixels)
{
    uint threshold = max(totalPixels / 10000, 8);
    uint running   = 0;
    for (uint bin = 255; bin > 0; bin--) {
        running += bins[bin];
        if (running < threshold) continue;
        // Passthrough takes the lower edge of the bin: a game that is set up for exactly the display's peak must not count as
        // brighter, or it would lose its bit exact image.
        if (calibrationMode == 1) return min(float(bin) / float(256 - bin), 100.0);
        // Upper edge otherwise. The last bin is open ended, 10000 nits is all PQ can hold.
        return (bin == 255) ? 100.0 : min(float(bin + 1) / float(255 - bin), 100.0);
    }
    return 0.0;
}

void main()
{
    uint tid = gl_LocalInvocationID.x;

    uint count     = 0;
    float weighted = 0.0;
    for (uint i = 0; i < 16; i++) {
        uint bin = tid * 16 + i;
        count += bins[bin];
        weighted += float(bins[bin]) * binToLinear(bin);
    }
    blockCount[tid]    = count;
    blockWeighted[tid] = weighted;
    barrier();
    if (tid != 0) return;

    uint totalPixels  = 0;
    float weightedSum = 0.0;
    for (uint i = 0; i < 16; i++) {
        totalPixels += blockCount[i];
        weightedSum += blockWeighted[i];
    }

    // Nothing was counted: keep the last metrics. The CPU can turn the accumulate dispatch off while an older frame that
    // uses the same slot is still in flight, and falling back to defaults would flash.
    if (totalPixels == 0) return;

    {
        // P99: first bin whose running total reaches the target. Skip whole blocks, then walk the bins of one.
        uint targetP99 = uint(float(totalPixels) * 0.99);
        uint running   = 0;
        uint block     = 0;
        while (block < 15 && running + blockCount[block] < targetP99) {
            running += blockCount[block];
            block++;
        }
        uint bin = block * 16;
        while (bin < 255) {
            running += bins[bin];
            if (running >= targetP99) break;
            bin++;
        }
        float p99Luma = binToLinear(bin);
        float avgLuma = weightedSum / float(totalPixels);

        // Guard against uninitialized DEVICE_LOCAL memory (NaN or out of range garbage). This handles the edge case where the first acquired swapchain image is not index 0.
        bool temporalValid = (temporal.smoothedP99 == temporal.smoothedP99)
                             && (temporal.smoothedAvg == temporal.smoothedAvg)
                             && (temporal.smoothedP99 >= 0.0 && temporal.smoothedP99 <= 100.0)
                             && (temporal.smoothedAvg >= 0.0 && temporal.smoothedAvg <= 100.0);

        if (!temporalValid) {
            temporal.smoothedP99 = p99Luma;
            temporal.smoothedAvg = avgLuma;
        } else {
            // Asymmetric adaptation: adapt 3x faster to bright scenes (prevents blinding)
            // and slower to dark scenes (allows eyes to adjust).
            float speedP99 = (p99Luma > temporal.smoothedP99) ? frame.adaptationSpeed * 3.0 : frame.adaptationSpeed;
            float speedAvg = (avgLuma > temporal.smoothedAvg) ? frame.adaptationSpeed * 3.0 : frame.adaptationSpeed;

            float alphaP99 = 1.0 - exp(-frame.deltaTime * speedP99);
            float alphaAvg = 1.0 - exp(-frame.deltaTime * speedAvg);

            temporal.smoothedP99 = temporal.smoothedP99 + alphaP99 * (p99Luma - temporal.smoothedP99);
            temporal.smoothedAvg = temporal.smoothedAvg + alphaAvg * (avgLuma - temporal.smoothedAvg);
        }

        // Also while it is off, turning it on then starts from the right level
        float eye        = followScene(avgLuma / ((sdrSource == 1) ? 1.0 : HDR_REFERENCE_WHITE));
        float eyeGain    = exp2(frame.eyeAdaptation * eyeExposure(eye));
        metrics.eyeStops = eye;

        if (calibrationMode == 1) {
            // Passthrough: the game's image, with the eye adaptation if it is on. The display gets its MaxCLL/MaxFALL.
            metrics.nativeGain  = eyeGain;
            metrics.targetWhite = temporal.smoothedAvg * eyeGain; // Measured frame average (MaxFALL)
            metrics.targetPeak =
                min(temporal.smoothedP99 * eyeGain, targetPeak); // Measured peak (MaxCLL), capped at display limit
            metrics.intensity     = 1.0;
            metrics.measuredWhite = temporal.smoothedAvg;
            metrics.measuredPeak  = temporal.smoothedP99;
        } else {
            // Adaptive: Modulate gain based on scene brightness
            // The scene average is compared with mid grey in stops, because perceived brightness is logarithmic and real
            // averages stay far below white. Without eye adaptation this only ever adds light: midtoneRange is the lift of normal and bright
            // scenes, and scenes two stops darker get twice that.
            float relativeToNits = (sdrSource == 1) ? frame.targetWhite : 1.0;
            float avgLinear      = temporal.smoothedAvg * relativeToNits;
            float p99Linear      = temporal.smoothedP99 * relativeToNits;
            float stops          = log2(max(avgLinear / frame.targetWhite, 1e-5) / MID_GREY);
            stops                = mix(stops, eye, frame.eyeAdaptation);
            float peakStability  = frame.peakScale * (1.0 - frame.eyeAdaptation);
            float midtoneBias = 1.0 + frame.midtoneRange * (2.0 - smoothstep(-2.0, 0.0, stops));

            // SDR highlights expand toward the peak. Scenes that are bright all over (two stops above mid grey) get a
            // quarter of it, which avoids glare without making anything darker. peakScale 1 turns that reduction off.
            float sceneExpansion =
                (sdrSource == 1) ? mix(mix(1.0, 0.25, smoothstep(0.0, 2.0, stops)), 1.0, peakStability) : 1.0;

            // More exposure uses up the room for highlights, less dims them with the rest of the image
            float dimmed          = min(eyeGain, 1.0);
            float undimmedWhite   = frame.targetWhite * midtoneBias * max(eyeGain, 1.0);
            metrics.targetWhite   = undimmedWhite * dimmed;
            metrics.targetPeak    = targetPeak;
            metrics.nativeGain    = metrics.targetWhite / HDR_REFERENCE_WHITE;
            metrics.intensity     = sceneExpansion;
            metrics.highlightGain =
                frame.highlightStrength * sceneExpansion * max(targetPeak - undimmedWhite, 0.0) * dimmed;

            // Measured values for UI, in units of 100 nits
            metrics.measuredWhite = avgLinear;
            metrics.measuredPeak  = p99Linear;
        }
        if (trackContentPeak == 1) {
            // Learn how bright the game gets: rise within a fraction of a second, forget over minutes. The roll off then
            // stands still after the first few bright scenes. Below the display's peak it does nothing.
            float peak = max(measuredPeak(totalPixels), targetPeak);
            if (!(temporal.contentPeak >= targetPeak && temporal.contentPeak <= 100.0)) {
                temporal.contentPeak = targetPeak;
            }
            float rate = (peak > temporal.contentPeak) ? 4.0 : 1.0 / 120.0;
            temporal.contentPeak += (1.0 - exp(-frame.deltaTime * rate)) * (peak - temporal.contentPeak);

            // With the gain of the image, so the roll off fits highlights that the calibration or the eye adaptation made brighter
            metrics.contentPeakPq = linearToPq(temporal.contentPeak * metrics.nativeGain);
        }
        // Same for every pixel of the frame, so the tone mapper reads them instead of deriving them per pixel.
        // The limit keeps its curve rising up to white when the lift goes beyond twice the peak.
        metrics.fastCompression  = min(metrics.targetWhite * metrics.targetWhite / (4.0 * metrics.targetPeak), 0.5 * metrics.targetWhite);
    }
}
