# Third-Party Notices

Atlas includes and/or redistributes third-party software. License texts and required notices are shipped with deployed app bundles; for source checkouts, third-party license files live under `src/3rdparty/`.

## Where to find license texts

- **Deployed app bundles**: license texts are copied into the app under `Resources/licenses/` (platform-specific location; see below).
  - macOS: `Atlas.app/Contents/Resources/licenses/`
  - Linux: `Atlas.AppDir/Resources/licenses/`
  - Windows: `Atlas/Resources/licenses/`

## libjpeg-turbo

This software is based in part on the work of the Independent JPEG Group.
Atlas uses [libjpeg-turbo](https://libjpeg-turbo.org/) for JPEG support. The macOS Bio-Formats package
includes an adapted [TurboJPEG JNI wrapper](https://github.com/libjpeg-turbo/libjpeg-turbo/blob/2.1.5.1/turbojpeg-jni.c)
with changes to Java exception reporting and buffer checks. See `libjpeg-turbo-*/LICENSE.md` and
`turbojpeg-jni-2.1.5.1/LICENSE.md` in the bundled licenses.

## NVIDIA shader sources

Atlas includes shader source derived from NVIDIA samples for order-independent transparency (OIT):

- **Dual Depth Peeling + Weighted Average OIT shaders (Louis Bavoil)**:
  - Source: `src/atlas/Resources/shader/dual_peeling_*.frag`, `src/atlas/Resources/shader/wavg_*.frag`
  - License: `src/3rdparty/NVIDIA_OIT_DDP_WAVG/LICENSE.txt`
  - Required notice (per license): "This software contains source code provided by NVIDIA Corporation."
- **Weighted Blended OIT shaders**:
  - Source: `src/atlas/Resources/shader/wblended_init.frag`, `src/atlas/Resources/shader/wblended_final.frag`
  - License: `src/3rdparty/NVIDIA_WeightedBlendedOIT/LICENSE.txt`

## Linear assignment provenance

Atlas' linear assignment solver (`src/img/zlinearassignment.*`) implements the Jonker-Volgenant shortest augmenting path
family. The following permissively licensed sources are relevant to the implementation and regression coverage:

- **SciPy `linear_sum_assignment` rectangular LSAP implementation**
  - Project: https://github.com/scipy/scipy
  - License: BSD 3-Clause
- **gatagat/lap LAPJV/LAPMOD implementation and tests**
  - Project: https://github.com/gatagat/lap
  - License: BSD 2-Clause

## Runtime binary sources

- FFmpeg binary sources by platform
  - macOS Intel — [Evermeet](https://evermeet.cx/ffmpeg/)
  - macOS Apple Silicon — [Martin Riedl](https://ffmpeg.martin-riedl.de/)
  - Linux and Windows — [FFmpeg-Builds](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases)
- JRE binaries are sourced from Eclipse Temurin (Adoptium): https://adoptium.net/temurin/releases/
- Vulkan SDK binaries/tools are sourced from LunarG: https://vulkan.lunarg.com/sdk/home
