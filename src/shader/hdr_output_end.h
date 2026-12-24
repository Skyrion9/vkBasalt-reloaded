// See hdr_output_begin.h.
#ifdef VKB_HDR_OUTPUT
#undef main
void main()
{
    effectMain();
    fragColor.rgb = effectToHdrOutput(fragColor.rgb);
}
#endif
