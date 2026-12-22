#version 450

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) buffer HistogramBuffer
{
    uint bins[256];
};
layout(set = 0, binding = 1) buffer TemporalBuffer
{
    float smoothedP99;
    float smoothedAvg;
    float padding1;
    float padding2;
}
temporal;
layout(set = 0, binding = 2) buffer MetricsBuffer
{
    float targetWhite;   // [0] For tone mapper / display metadata
    float targetPeak;    // [1] For tone mapper / display metadata
    float intensity;     // [2] For tone mapper / UI
    float measuredWhite; // [3] For UI (actual scene average)
    float measuredPeak;  // [4] For UI (actual scene peak)
    float chromaticCeiling; // [5] For tone mapper, peak of fully chromatic pixels
    float fastCompression;  // [6] For the fast tone mapper, targetWhite^2 / (4 * targetPeak)
    float padding1;
}
metrics;

layout(constant_id = 10) const float adaptationSpeed = 0.1;
layout(constant_id = 11) const float targetWhite     = 2.03;
layout(constant_id = 12) const float targetPeak      = 10.0;
layout(constant_id = 13) const float peakScale       = 1.0;
layout(constant_id = 14) const float midtoneRange    = 0.05;
layout(constant_id = 15) const int calibrationMode   = 0; // 0=adaptive expansion, 1=passthrough (measure only)

layout(push_constant) uniform PushConstants
{
    float deltaTime;
}
pc;

shared uint sharedPrefix[256];
shared float sharedWeighted[256];

void main()
{
    uint tid = gl_LocalInvocationID.x;

    uint val          = bins[tid];
    sharedPrefix[tid] = val;
    barrier();
    // Blelloch work efficient exclusive prefix sum. Up sweep (reduce) build partial sums from leaves to root, reduces shared memory writes.
    for (uint d = 1; d < 256; d *= 2) {
        uint index = (tid + 1) * d * 2 - 1;
        if (index < 256) {
            sharedPrefix[index] += sharedPrefix[index - d];
        }
        barrier();
    }
    if (tid == 0) sharedPrefix[255] = 0;
    barrier();
    // Down sweep distribute sums from root back to leaves.
    for (uint d = 128; d >= 1; d >>= 1) {
        uint index = (tid + 1) * d * 2 - 1;
        if (index < 256) {
            uint temp               = sharedPrefix[index - d];
            sharedPrefix[index - d] = sharedPrefix[index];
            sharedPrefix[index] += temp;
        }
        barrier();
    }
    // Convert exclusive -> inclusive (P99 search expects inclusive prefix sums)
    sharedPrefix[tid] += val;
    barrier();

    uint totalPixels = sharedPrefix[255];

    if (totalPixels == 0) {
        if (tid == 0) {
            metrics.targetWhite   = targetWhite;
            metrics.targetPeak    = targetPeak;
            metrics.intensity     = 1.0;
            metrics.measuredWhite = targetWhite;
            metrics.measuredPeak  = targetPeak;

            metrics.chromaticCeiling = min(targetWhite * 3.0, targetPeak);
            metrics.fastCompression  = targetWhite * targetWhite / (4.0 * targetPeak);
        }
        return;
    }

    // Parallel weighted sum reduction (avoids serial 256-iteration loop on thread 0)
    float binLuma    = (float(tid) + 0.5) / 256.0;
    float linearLuma = binLuma / (1.0 - binLuma);

    sharedWeighted[tid] = float(bins[tid]) * linearLuma;
    barrier();

    for (uint offset = 128; offset > 0; offset >>= 1) {
        if (tid < offset) {
            sharedWeighted[tid] += sharedWeighted[tid + offset];
        }
        barrier();
    }

    if (tid == 0) {
        uint targetP99 = uint(float(totalPixels) * 0.99);
        float p99Luma  = 0.0;
        // Binary search on the monotonic prefix sum
        uint lo = 0u, hi = 255u;
        while (lo < hi) {
            uint mid = (lo + hi) >> 1u;
            if (sharedPrefix[mid] >= targetP99)
                hi = mid;
            else
                lo = mid + 1u;
        }
        {
            float bL = (float(lo) + 0.5) / 256.0;
            p99Luma  = bL / (1.0 - bL);
        }
        float avgLuma = sharedWeighted[0] / float(totalPixels);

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
            float speedP99 = (p99Luma > temporal.smoothedP99) ? adaptationSpeed * 3.0 : adaptationSpeed;
            float speedAvg = (avgLuma > temporal.smoothedAvg) ? adaptationSpeed * 3.0 : adaptationSpeed;

            float alphaP99 = 1.0 - exp(-pc.deltaTime * speedP99);
            float alphaAvg = 1.0 - exp(-pc.deltaTime * speedAvg);

            temporal.smoothedP99 = temporal.smoothedP99 + alphaP99 * (p99Luma - temporal.smoothedP99);
            temporal.smoothedAvg = temporal.smoothedAvg + alphaAvg * (avgLuma - temporal.smoothedAvg);
        }

        if (calibrationMode == 1) {
            // Passthrough: Report raw measurements as metadata. The image passes through unchanged, but the display gets accurate MaxCLL/MaxFALL.
            metrics.targetWhite = temporal.smoothedAvg; // Measured frame average (MaxFALL)
            metrics.targetPeak =
                min(temporal.smoothedP99, targetPeak); // Measured peak (MaxCLL), capped at display limit
            metrics.intensity     = 1.0;
            metrics.measuredWhite = temporal.smoothedAvg;
            metrics.measuredPeak  = temporal.smoothedP99;
        } else {
            // Adaptive: Modulate gain based on scene brightness
            float avgRatio    = clamp(temporal.smoothedAvg / targetWhite, 0.0, 2.0);
            float midtoneBias = mix(1.0 + midtoneRange, 1.0 - midtoneRange, smoothstep(0.5, 1.5, avgRatio));

            // Normalize P99 relative to targetPeak to determine scene intensity
            float peakRatio      = clamp(temporal.smoothedP99 / targetPeak, 0.0, 1.0);
            float sceneIntensity = mix(1.0, 0.2, smoothstep(0.5, 1.0, peakRatio));
            float finalIntensity = mix(sceneIntensity, 1.0, peakScale);

            metrics.targetWhite = targetWhite * midtoneBias;
            metrics.targetPeak  = mix(targetWhite, targetPeak, finalIntensity);
            metrics.intensity   = finalIntensity;

            // Measured values for UI: scale relative linear luma by targetWhite to get absolute nits
            metrics.measuredWhite = temporal.smoothedAvg * targetWhite;
            metrics.measuredPeak  = temporal.smoothedP99 * targetWhite;
        }
        // Same for every pixel of the frame, so the tone mapper reads them instead of deriving them per pixel.
        metrics.chromaticCeiling = min(metrics.targetWhite * 3.0, metrics.targetPeak);
        metrics.fastCompression  = metrics.targetWhite * metrics.targetWhite / (4.0 * metrics.targetPeak);
    }
}
