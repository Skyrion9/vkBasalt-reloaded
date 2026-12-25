// See hdr_output_begin.h.
#if defined(VKB_LUT_OUTPUT) || defined(VKB_HDR_OUTPUT)
#undef main
void main()
{
    effectMain();
#ifdef VKB_LUT_OUTPUT
    fragColor.rgb = applyLut(fragColor.rgb);
#endif
#ifdef VKB_HDR_OUTPUT
    fragColor.rgb = effectToHdrOutput(fragColor.rgb);
#endif
}
#endif
