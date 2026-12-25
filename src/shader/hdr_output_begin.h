// Include after the effect's declarations and before its code, with hdr_output_end.h as the last line of the file.
// The effect's main() is renamed and wrapped, so every path that writes fragColor, early returns included, runs through the
// stages that would otherwise be passes of their own:
// VKB_LUT_OUTPUT: the color lookup of a LUT effect that comes right after this one.
// VKB_HDR_OUTPUT: conversion to HDR10 (or the calibration of a native HDR game), when the effect runs last.
// Without either define both files do nothing. The effects use descriptor set 0, the stages the ones after it.
#ifdef VKB_LUT_OUTPUT
#define LUT_SET         1
#define HDR_METRICS_SET 2
#include "lut_output.h"
#endif
#ifdef VKB_HDR_OUTPUT
#include "hdr_output.h"
#endif
#if defined(VKB_LUT_OUTPUT) || defined(VKB_HDR_OUTPUT)
#define main effectMain
#endif
