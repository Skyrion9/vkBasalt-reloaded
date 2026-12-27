// In C, because mozjpeg reports errors by leaving through longjmp, which would skip the destructors of C++.
#include "jpeg_writer.h"

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <jpeglib.h>

// Of its own, jpeg_mem_dest leaves a released buffer behind when an error comes after it has grown
typedef struct
{
    struct jpeg_destination_mgr base;
    unsigned char* data;
    size_t capacity;
    size_t size;
} Output;

typedef struct
{
    struct jpeg_error_mgr base;
    jmp_buf leave;
} Errors;

static void outOfMemory(j_compress_ptr jpeg)
{
    jpeg->err->error_exit((j_common_ptr) jpeg);
}

static void startOutput(j_compress_ptr jpeg)
{
    Output* out                = (Output*) jpeg->dest;
    out->base.next_output_byte = out->data;
    out->base.free_in_buffer   = out->capacity;
}

// Called when the buffer is full. The two values in base are out of date then.
static boolean growOutput(j_compress_ptr jpeg)
{
    Output* out         = (Output*) jpeg->dest;
    const size_t old    = out->capacity;
    unsigned char* data = old > SIZE_MAX / 2 ? NULL : realloc(out->data, old * 2);
    if (!data) outOfMemory(jpeg);
    out->data                  = data;
    out->capacity              = old * 2;
    out->base.next_output_byte = data + old;
    out->base.free_in_buffer   = old;
    return TRUE;
}

static void endOutput(j_compress_ptr jpeg)
{
    Output* out = (Output*) jpeg->dest;
    out->size   = out->capacity - out->base.free_in_buffer;
}

// The default ones end the game and print into its output
static void leaveOnError(j_common_ptr jpeg)
{
    longjmp(((Errors*) jpeg->err)->leave, 1);
}

static void printNothing(j_common_ptr jpeg)
{
    (void) jpeg;
}

unsigned char* vkbWriteJpeg(int width, int height, const unsigned char* rgb, int quality, size_t* size)
{
    if (width <= 0 || height <= 0) return NULL;

    Output out   = {0};
    out.capacity = 1 << 20;
    out.data     = malloc(out.capacity);
    if (!out.data) return NULL;

    struct jpeg_compress_struct jpeg = {0};
    Errors errors;
    jpeg.err                   = jpeg_std_error(&errors.base);
    errors.base.error_exit     = leaveOnError;
    errors.base.output_message = printNothing;
    if (setjmp(errors.leave)) {
        jpeg_destroy_compress(&jpeg);
        free(out.data);
        return NULL;
    }

    jpeg_create_compress(&jpeg);
    out.base.init_destination    = startOutput;
    out.base.empty_output_buffer = growOutput;
    out.base.term_destination    = endOutput;
    jpeg.dest                    = &out.base;

    jpeg.image_width      = (JDIMENSION) width;
    jpeg.image_height     = (JDIMENSION) height;
    jpeg.input_components = 3;
    jpeg.in_color_space   = JCS_RGB;
    jpeg_set_defaults(&jpeg);
    jpeg_set_quality(&jpeg, quality, TRUE);
    // Trying many ways to split the file into scans takes 35 to 46 % of the work and saves about 1 %
    jpeg_c_set_bool_param(&jpeg, JBOOLEAN_OPTIMIZE_SCANS, FALSE);
    jpeg_simple_progression(&jpeg);
    for (int i = 0; i < jpeg.num_components; i++) {
        jpeg.comp_info[i].h_samp_factor = 1;
        jpeg.comp_info[i].v_samp_factor = 1;
    }

    jpeg_start_compress(&jpeg, TRUE);
    while (jpeg.next_scanline < jpeg.image_height) {
        JSAMPROW row = (JSAMPROW) (rgb + (size_t) jpeg.next_scanline * width * 3);
        jpeg_write_scanlines(&jpeg, &row, 1);
    }
    jpeg_finish_compress(&jpeg);
    jpeg_destroy_compress(&jpeg);

    *size = out.size;
    return out.data;
}
