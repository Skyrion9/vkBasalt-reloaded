// Include after the effect's declarations and before its code, with hdr_output_end.h as the last line of the file.
// In the VKB_HDR_OUTPUT variant the effect's main() is renamed and wrapped, so every path that writes fragColor, early
// returns included, gets converted to HDR10 (or calibrated in a native HDR game). Without the define both files do nothing.
#ifdef VKB_HDR_OUTPUT
#include "hdr_output.h"
#define main effectMain
#endif
