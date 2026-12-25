// See hdr_output_begin.h.
#if defined(VKB_CLARITY_OUTPUT) || defined(VKB_LUT_OUTPUT) || defined(VKB_HDR_OUTPUT)
#undef main
void main()
{
    effectMain();
#ifdef VKB_CLARITY_OUTPUT
    // What writing to a UNORM image in between does. scRGB and the other linear formats are float and keep their range.
    if (linearFormatScale(colorSpaceMode) == 1.0) fragColor.rgb = clamp(fragColor.rgb, 0.0, 1.0);
    fragColor = applyClarity(fragColor);
#endif
#ifdef VKB_LUT_OUTPUT
    fragColor.rgb = applyLut(fragColor.rgb);
#endif
#ifdef VKB_HDR_OUTPUT
    fragColor.rgb = effectToHdrOutput(fragColor.rgb);
#endif
}
#endif
