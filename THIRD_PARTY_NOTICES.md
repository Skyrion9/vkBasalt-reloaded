# Third Party Notices

vkBasalt-reloaded contains the work of the projects below. Their full license texts are in the folder `LICENSES`.

## CMAA2 (Conservative Morphological Anti-Aliasing 2.0)

**Copyright (c) 2018, Intel Corporation**  
**Original Authors:** Filip Strugar, Adam Lake  
**Original Source:** https://github.com/GameTechDev/CMAA2  

Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file except in compliance with the License. You may obtain a copy of the License at:

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software distributed under the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the License for the specific language governing permissions and limitations under the License.

### Files derived from CMAA2:
- `src/effect_cmaa2.cpp`
- `src/effect_cmaa2.hpp`
- `src/shader/cmaa2_common.glsl`
- `src/shader/cmaa2_edges.comp.glsl`
- `src/shader/cmaa2_dispatch_args.comp.glsl`
- `src/shader/cmaa2_process_candidates.comp.glsl`
- `src/shader/cmaa2_deferred_apply.comp.glsl`
- `src/shader/cmaa2_debug_edges.comp.glsl`

A full copy of the Apache License 2.0 is included in this repository in the `LICENSES/Apache-2.0.txt` file.

---

## SMAA (Subpixel Morphological Antialiasing)

**Copyright (c) 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez**  
**Original Source:** https://github.com/iryoku/smaa  

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from SMAA:
- `src/shader/smaa.h`
- `src/shader/smaa_settings.h`
- `src/shader/smaa_edge_color.frag.glsl`
- `src/shader/smaa_edge_luma.frag.glsl`
- `src/shader/smaa_blend.frag.glsl`
- `src/shader/smaa_neighbor.frag.glsl`
- `src/shader/AreaTex.h`
- `src/shader/SearchTex.h`

---

## FXAA (Fast Approximate Anti-Aliasing 3.11)

**Copyright (c) 2010, 2011, 2014-2015, NVIDIA CORPORATION. All rights reserved.**  
**Original Author:** Timothy Lottes  
**Original Source:** NVIDIA GameWorks Graphics Samples, https://github.com/NVIDIAGameWorks/GraphicsSamples  

Licensed under the BSD 3-Clause license. A full copy of the license is available in `LICENSES/FXAA.txt`.

### Files derived from FXAA:
- `src/shader/fxaa3_11.h`
- `src/shader/fxaa.frag.glsl`
- `src/shader/crystalclear.frag.glsl`, in parts

---

## CAS (FidelityFX Contrast Adaptive Sharpening)

**Copyright (c) 2017-2020 Advanced Micro Devices, Inc. All rights reserved.**  
**Original Source:** https://github.com/GPUOpen-Effects/FidelityFX-CAS  

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from CAS:
- `src/shader/cas.frag.glsl`
- `src/shader/crystalclear.frag.glsl`, in parts

---

## RCAS (part of AMD FidelityFX Super Resolution 1)

**Copyright (c) 2021, 2026 Advanced Micro Devices, Inc. All rights reserved.**  
**Original Source:** https://github.com/GPUOpen-Effects/FidelityFX-FSR

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from RCAS:
- `src/shader/clarityrcas.frag.glsl`

---

## Image sharpening filter from GeForce Experience (DLS)

**Copyright 2019 Suketu J. Shah. All rights reserved.** Provided by NVIDIA Corporation.  

Licensed under the BSD 3-Clause license. A full copy of the license is available in `LICENSES/DLS.txt`.

### Files derived from it:
- `src/shader/dls.frag.glsl`

---

## Deband

**Copyright (c) 2015 Niklas Haas**  
**Original Source:** https://github.com/haasn/gentoo-conf/blob/xor/home/nand/.mpv/shaders/deband-pre.glsl  
Modified and optimized for ReShade by JPulowski.

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from it:
- `src/shader/deband.frag.glsl`

---

## Clarity, ClarityRCAS and CrystalClear

**Copyright (c) 2026 Skyrion9**

The parts written for this project are licensed under the MIT License, unlike the rest of it. A full copy of the license is available in `LICENSES/MIT.txt`.

Clarity is a single pass shader inspired by Clarity.fx for ReShade by Ioxa. The sampling, edge detection and HDR support were written for this project. The brightness weights, blend modes and Blend If follow the original. ClarityRCAS and CrystalClear are built on it. The parts from RCAS, CAS and FXAA keep the licenses of their authors, see above.

### Files:
- `src/shader/clarity.frag.glsl`
- `src/shader/clarity_filter.h`
- `src/shader/clarityrcas.frag.glsl`
- `src/shader/crystalclear.frag.glsl`

---

## ACES filmic tone mapping curve

**By Krzysztof Narkowicz**  
**Original Source:** https://knarkowicz.wordpress.com/2016/01/06/aces-filmic-tone-mapping-curve/

Free to use under CC0 (public domain) or the MIT License. This project uses it under CC0.

### Files with it:
- `src/color_math.cpp`, the function `tonemapACES`

---

## Reshade

**Copyright 2014 Patrick Mours. All rights reserved.**  
**Original Source:** https://github.com/crosire/reshade

Licensed under the BSD 3-Clause license. A full copy of the license is available in `LICENSES/ReShade.txt`.

### Files derived from reshade:
- `src/reshade` folder and its contents

### SPIR-V headers in that folder:
**Copyright (c) 2014-2024 The Khronos Group Inc.**, https://github.com/KhronosGroup/SPIRV-Headers, licensed under the MIT License, see `LICENSES/MIT.txt`.
- `src/reshade/GLSL.std.450.h`
- `src/reshade/spirv.hpp`

---

## stb (single-file public domain libraries for C/C++)

**Copyright (c) 2017 Sean Barrett.**  
**Original Source:** https://github.com/nothings/stb

Licensed under the MIT/ Public Domain Licenses. A full copy of the license is available in `LICENSES/MIT.txt` & `LICENSES/Unlicense.txt`.

### Files derived from stb:
- `src/stb_*`
- `src/stb_image_dds.h` is the DDS loader of SOIL by Jonathan Dummer (http://lonesock.net/soil.html), which is in the public domain

---

## mozjpeg

**Copyright (c) 2014, Mozilla Corporation. Copyright (C) 2009 - 2023 D. R. Commander. Copyright (C) 2015 Viktor Szathmáry. Copyright (C) 1991 - 2020, Thomas G. Lane, Guido Vollbeding.**  
**Original Source:** https://github.com/mozilla/mozjpeg

This software is based in part on the work of the Independent JPEG Group.

Licensed under the IJG License, the BSD 3-Clause license and the zlib license. Full copies are available in `LICENSES/Independent JPEG Group.txt` and `LICENSES/mozjpeg.txt`.

### Used unchanged, linked into the layer:
- The JPEG encoder and decoder, downloaded through `subprojects/mozjpeg.wrap`

---

## libultrahdr

**Copyright (c) 2022 The Android Open Source Project.**  
**Original Source:** https://github.com/google/libultrahdr

Licensed under the MIT License or the Apache License 2.0. Full copies are available in `LICENSES/MIT.txt` and `LICENSES/Apache-2.0.txt`.

This product includes Gain Map technology under license by Adobe.

It contains image_io (Copyright 2017 Google Inc., Apache License 2.0) and MODP_B64 (Copyright (c) 2005, 2006 Nick Galbreath, BSD 3-Clause license, see `LICENSES/MODP_B64.txt`).

### Linked into the layer:
- The library without HEIC and AVIF, downloaded through `subprojects/libultrahdr.wrap`
- Changed: `subprojects/packagefiles/libultrahdr/libultrahdr-number-format.patch` keeps the number format of the game out of the files

---

## vkPost

**Copyright (c) 2025 KowabungaOfficial. Copyright (c) 2019 - 2022 Georg Lehmann.**  
**Original Source:** https://github.com/KowabungaOfficial/vkPost

Licensed under the zlib license, the same as this project. See `LICENSE`.

### Files from vkPost, changed:
- `test/stress_test.cpp`

### Changes taken from it:
- The corrected sign of `kDenoiseMax` in `src/shader/dls.frag.glsl`

### Ideas from it, the code is our own:
- Cleaning up swapchains that outlive their device, in `src/basalt.cpp`
- Keeping the colors outside of sRGB in scRGB games, in the effect shaders

---

## vkDaedalus

**Copyright (c) 2019 - 2022 Georg Lehmann, changes by Daaboulex.**  
**Original Source:** https://github.com/Daaboulex/vkDaedalus

Licensed under the zlib license, the same as this project. See `LICENSE`.

### Changes taken from it:
- The checks against damaged files in `src/stb_image_dds.h`

### Ideas from it, the code is our own:
- Leaving devices without a graphics queue alone, and not rebuilding replaced swapchains, in `src/basalt.cpp`

---

## sample_layer

**Copyright (c) 2016, Baldur Karlsson. All rights reserved.**  
**Original Source:** https://github.com/baldurk/sample_layer

Licensed under the BSD 2-Clause license. A full copy of the license is available in `LICENSES/BSD 2-Clause.txt`.

### Files with parts of it:
- `src/basalt.cpp`, from the first versions of vkBasalt

---

## Dear ImGui

**Copyright (c) 2014-2026 Omar Cornut**  
**Original Source:** https://github.com/ocornut/imgui

Licensed under the MIT License. A full copy of the license is available in `LICENSES/Dear ImGui.txt`.

It contains the fonts ProggyClean (Copyright (c) 2004, 2005 Tristan Grimmer) and ProggyForever (Copyright (c) 2026 Disco Hello, Copyright (c) 2019, 2023 Tristan Grimmer), both under the MIT License, and parts of stb (Copyright (c) 2017 Sean Barrett, see above).

### Linked into the layer:
- The library and its Vulkan backend, downloaded through `subprojects/imgui.wrap`
- Changed: `subprojects/packagefiles/imgui/imgui-vkbasalt-layer.patch`
- `src/shader/imgui_overlay.vert.glsl` follows the shader of its Vulkan backend

---

## TinyEXR

**Copyright (c) 2014 - 2021, Syoyo Fujita and many contributors. All rights reserved.**  
**Original Source:** https://github.com/syoyo/tinyexr

Licensed under the BSD 3-Clause license. A full copy of the license is available in `LICENSES/TinyEXR.txt`.

It contains parts of OpenEXR (Copyright (c) 2002, 2004, Industrial Light & Magic, a division of Lucas Digital Ltd. LLC. All rights reserved.), also under the BSD 3-Clause license.

### Used unchanged, linked into the layer:
- `tinyexr.h`, downloaded through `subprojects/tinyexr.wrap`

---

## miniz

**Copyright 2013-2014 RAD Game Tools and Valve Software. Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC. Copyright 2016 Martin Raiber. All Rights Reserved.**  
**Original Source:** https://github.com/richgel999/miniz

Licensed under the MIT License. A full copy of the license is available in `LICENSES/miniz.txt`.

### Used unchanged, linked into the layer:
- The library, downloaded through `subprojects/miniz.wrap`

---

## Zstandard

**Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.**  
**Original Source:** https://github.com/facebook/zstd

Licensed under the BSD 3-Clause license. A full copy of the license is available in `LICENSES/Zstandard.txt`.

### Used unchanged:
- The library of the system, or linked into the layer through `subprojects/zstd.wrap` when the system has none

---

## wayland-protocols

**Original Source:** https://gitlab.freedesktop.org/wayland/wayland-protocols

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Code generated from these files is part of the layer:
- `relative-pointer-unstable-v1.xml`: Copyright (c) 2014 Jonas Ådahl, Copyright (c) 2015 Red Hat Inc.
- `xdg-output-unstable-v1.xml`: Copyright (c) 2017 Red Hat Inc.
- `color-management-v1.xml`: Copyright 2019 Sebastian Wick, 2019 Erwin Burema, 2020 AMD, 2020-2024 Collabora, Ltd., 2024 Xaver Hugl, 2022-2025 Red Hat, Inc.
