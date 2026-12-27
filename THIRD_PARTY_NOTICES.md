# Third Party Notices

This software includes components derived from Intel's Conservative Morphological Anti-Aliasing 2.0 (CMAA2).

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

**Copyright (c) 2013 Jorge Jimenez, Jose I. Echevarria, Tiago Sousa, Belen Masia, Jose R. Aranda, Diego Gutierrez**  
**Original Source:** https://github.com/iryoku/smaa  

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from SMAA:
- `src/shader/smaa.h`
- `src/shader/smaa_settings.h`
- `src/shader/smaa_edge_color.frag.glsl`
- `src/shader/smaa_edge_luma.frag.glsl`
- `src/shader/smaa_edge.vert.glsl`
- `src/shader/smaa_blend.frag.glsl`
- `src/shader/smaa_blend.vert.glsl`
- `src/shader/smaa_neighbor.frag.glsl`
- `src/shader/smaa_neighbor.vert.glsl`
- `src/shader/AreaTex.h`
- `src/shader/SearchTex.h`

---

## FXAA (Fast Approximate Anti-Aliasing 3.11)

**Copyright (c) 2014-2015, NVIDIA Corporation. All rights reserved.**  
**Original Author:** Timothy Lottes  
**Original Source:** https://github.com/NVIDIAGameWorks/FXAA  

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from FXAA:
- `src/shader/fxaa3_11.h`
- `src/shader/fxaa.frag.glsl`

---

## CAS (FidelityFX Contrast Adaptive Sharpening)

**Copyright (c) 2020 Advanced Micro Devices, Inc. All rights reserved.**  
**Original Source:** https://github.com/GPUOpen-Effects/FidelityFX-CAS  

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from CAS:
- `src/shader/cas.frag.glsl`

---

## Nvsharpen (part of Nvidia Image Scaling)

**Copyright(c) 2022 NVIDIA CORPORATION & AFFILIATES. All rights reserved.**  
**Original Source:** https://github.com/NVIDIAGameWorks/NVIDIAImageScaling

Licensed under the MIT License. A full copy of the license is available in `LICENSES/MIT.txt`.

### Files derived from Nvidia Image Scaling:
- `src/shader/dls.frag.glsl`

---

## Reshade

**Copyright(c) Copyright 2014 Patrick Mours. All rights reserved..**  
**Original Source:** https://github.com/crosire/reshade

Licensed under the BSD 3-Clause license. A full copy of the license is available in `LICENSES/BSD 3-Clause.txt`.

### Files derived from reshade:
- `src/reshade` folder and its contents

---

## stb (single-file public domain libraries for C/C++)

**Copyright (c) 2017 Sean Barrett.**  
**Original Source:** https://github.com/nothings/stb

Licensed under the MIT/ Public Domain Licenses. A full copy of the license is available in `LICENSES/MIT.txt` & `LICENSES/Unlicense.txt`.

### Files derived from stb:
- `src/stb_*`

---

## mozjpeg

**Copyright (c) 2014, Mozilla Corporation. Copyright (C) 2009 - 2023 D. R. Commander. Copyright (C) 2015 Viktor Szathmáry. Copyright (C) 1991 - 2020, Thomas G. Lane, Guido Vollbeding.**  
**Original Source:** https://github.com/mozilla/mozjpeg

This software is based in part on the work of the Independent JPEG Group.

Licensed under the IJG License (`README.ijg` in its source), the BSD 3-Clause license and the zlib license. A full copy of the BSD 3-Clause license is available in `LICENSES/BSD 3-Clause.txt`.

### Used unchanged, linked into the layer:
- The JPEG encoder and decoder, downloaded through `subprojects/mozjpeg.wrap`

---

## libultrahdr

**Copyright (c) 2022 The Android Open Source Project.**  
**Original Source:** https://github.com/google/libultrahdr

Licensed under the MIT License or the Apache License 2.0. Full copies are available in `LICENSES/MIT.txt` and `LICENSES/Apache-2.0.txt`.

This product includes Gain Map technology under license by Adobe.

It contains image_io (Copyright 2017 Google Inc., Apache License 2.0) and MODP_B64 (Copyright (c) 2005, 2006 Nick Galbreath, BSD 3-Clause license, see `LICENSES/BSD 3-Clause.txt`).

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
