#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // Encodes rgb (8 bit, three bytes per pixel) with mozjpeg. Returns the file, which the caller releases with free(), or
    // NULL when it fails. Every pixel keeps its own color, and the file starts with a start of image marker and a JFIF
    // segment (20 bytes).
    unsigned char* vkbWriteJpeg(int width, int height, const unsigned char* rgb, int quality, size_t* size);

#ifdef __cplusplus
}
#endif
