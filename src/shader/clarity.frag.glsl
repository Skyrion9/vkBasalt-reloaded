// Copyright (c) 2026 Skyrion9
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#version 450
#extension GL_GOOGLE_include_directive : enable
#include "color_space.h"
#include "precision16.h"

// clarity inspired optimized single-pass cross-convolution contrast
// pure 9-tap architecture with gaussian bilateral weights and  smooth transitions

layout(set = 0, binding = 0) uniform sampler2D img;

layout(location = 0) in vec2 textureCoord;
layout(location = 0) out vec4 fragColor;

#define CLARITY_INPUT   img
#define CLARITY_ID_BASE 0
#include "clarity_filter.h"
#include "hdr_output_begin.h"

void main()
{
    fragColor = applyClarity(textureLod(img, textureCoord, 0.0));
}

#include "hdr_output_end.h"
