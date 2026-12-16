# Dependency package sources

Use this list when refreshing the release archives in `atlas_deps`. The [download manifest](../util/atlas_deps_filelist.py)
records the filenames, sizes and SHA-256 hashes for the published set. Git submodules have their own pins in Git
and their upstreams in [`.gitmodules`](../.gitmodules).

## Stage and review

1. Start with a copy of the current mirror in `~/Documents/atlas_deps`. Keep one version per platform and package.
   Move replaced files, digest files and review notes outside the tree. The [manifest generator](../util/generate_atlas_deps_filelist.py)
   walks subdirectories, and most archive patterns in [common_dirs.py](../util/common_dirs.py) require exactly one match.
2. Choose stable releases from the sources below. Check publisher digests or signatures where available. For a GitHub
   source archive, check the tag or pinned commit. Record the actual URL and local SHA-256, especially for rolling
   downloads and files whose names stay the same across releases.
3. Inspect the archive layout and check any source substitutions in [build_ext_libs.py](../util/build_ext_libs.py).
   `FilePatcher` expects exact upstream text. Review the changes before replacing the mirror.

The staging directory is independent of the build. In the internal environment, `src_package_dir()` selects
`~/Dropbox/code/my/proxy/static/atlas_deps`. Other builds use the repository's `atlas_deps/` cache.
Running the manifest generator directly reads the Dropbox mirror. Regenerate the manifest only after promoting
the reviewed files. Review the diff and preview the `atlas_deps` sync in [publish_r2.py](../util/publish_r2.py)
with `--dry-run` before publishing. The sync removes remote keys absent from the manifest.

## Build tools and runtimes

| Source | Download for Atlas |
| --- | --- |
| [Boost release archives](https://archives.boost.io/release/) | Use Boost 1.93 or later for Boost.Int128 on compilers without native 128-bit integers. In the version's `source/` folder, take `boost_X_Y_Z.7z` and verify against the adjacent `.7z.json`. |
| [Kitware CMake](https://cmake.org/download/) | Binary archives for `linux-x86_64.tar.gz`, `macos-universal.tar.gz` and `windows-x86_64.zip`, all from the same stable release. |
| [Ninja](https://github.com/ninja-build/ninja/releases) | Keep the exact names `ninja-linux.zip`, `ninja-mac.zip` and `ninja-win.zip`. Compare hashes to detect updates. `install_ninja()` reuses an existing executable, so refresh the cached binary when testing a new version. |
| [NASM release builds](https://www.nasm.us/pub/nasm/releasebuilds/) | Use the official `win64` ZIP for Windows and the [universal MacPorts package](#nasm-for-macos) for macOS. Linux uses the system package. |
| GnuWin32 [gperf](https://sourceforge.net/projects/gnuwin32/files/gperf/) and [gawk](https://sourceforge.net/projects/gnuwin32/files/gawk/) | Windows `-bin.zip` packages. The mirror retains gawk alongside the gperf tool used by the Windows build. |
| [Eclipse Temurin](https://adoptium.net/temurin/releases/) · [25 LTS assets](https://github.com/adoptium/temurin25-binaries/releases) | Choose HotSpot **JRE** archives from one build. Use macOS `aarch64` and `x64`, Linux `x64` (all `.tar.gz`), and Windows `x64` (`.zip`). Check that both macOS slices are available before changing JRE lines. |
| [OME Bio-Formats](https://downloads.openmicroscopy.org/bio-formats/) | Take the stable release's `artifacts/bioformats_package.jar` as `jars/bioformats_package.jar`. Check the separate [Python download pin](../python/zimg/src/zimg/bioformats.py) when upgrading. |

### Qt Installer Framework

[install_qt_ifw.py](../util/install_qt_ifw.py) pins the IFW release for each platform.
[deploy_atlas.py](../util/deploy_atlas.py) uses that release as the `fenglab.maintenance` component version.
When raising the version, update the component's release date and verify the maintenance tool upgrade
from an existing installation.

GitHub-hosted jobs cache the original IFW archive separately from the Qt SDK. The cache key includes
the installer script hash. Extracting a fresh copy keeps changes to `installerbase` out of the cache.

For Linux and Windows, the installer downloads x64 tools from Qt's
[Linux](https://download.qt.io/online/qtsdkrepository/linux_x64/ifw/) and
[Windows](https://download.qt.io/online/qtsdkrepository/windows_x86/ifw/) repositories.
When updating the script, use each archive's `.mirrorlist` page to verify its byte size and SHA-256.

### Qt Installer Framework for macOS

Keep `qt-ifw-4.11.0-macos-universal.7z` in the `atlas_deps` manifest for R2 publication.
Qt removed this build from its [package index](https://download.qt.io/online/qtsdkrepository/mac_x64/ifw/tools_ifw_411/qt.tools.ifw.411/).
Qt labels the 4.11.1 archive as universal, but its executables contain only Intel code.

The external library build skips the archive. When CI needs the tools,
[install_qt_ifw.py](../util/install_qt_ifw.py) fetches just this package from the configured Atlas
hosts or copies it from the internal mirror. It checks the pinned SHA-256 before extraction.

**Prefer Qt's official download URL.** At the next IFW update, run `lipo -archs` on every tool in
`REQUIRED_TOOLS`, including `maintenanceToolUpdater`. Verify that each contains both `x86_64` and
`arm64` and that both slices support Atlas's minimum macOS version.
Once an official release passes these checks, switch CI and standalone installs back to `download.qt.io`,
update the version and SHA-256 in the script, and retire the IFW-specific download from `atlas_deps`.

### NASM for macOS

Both Intel and Apple Silicon hosts need a native assembler for libjpeg-turbo's x86_64 SIMD pass.
The [upstream macOS ZIP](https://www.nasm.us/pub/nasm/releasebuilds/3.02/macosx/) contains i386 and x86_64 only.
Use [MacPorts binary archives](https://packages.macports.org/nasm/) and pick `+universal` with `arm64-x86_64`
for the oldest supported macOS version. The [3.02 build for macOS 12](https://packages.macports.org/nasm/nasm-3.02_1+universal.darwin_21.arm64-x86_64.tbz2)
has SHA-256 `9327faa4e56d74443ddc4fe5444dfc9f4ad1b43aa93bfbce40a6c6413c616ee5`.

1. Verify the adjacent `.sig` with the matching [MacPorts archive public key](https://github.com/macports/macports-base/tree/master/keys/archives).
2. Copy `./opt/local/bin/nasm` and `./opt/local/bin/ndisasm` from the archive to a new directory named
   `nasm-X.Y-macosx-universal`. Include `LICENSE` from the same upstream NASM release.
3. Confirm `lipo -archs <binary>` lists both `x86_64` and `arm64` for each tool. Use `otool -arch all -L` to select builds with
   system libraries only. Check the minimum macOS version of each slice with `vtool -show-build`.
4. Preserve executable permissions and archive the whole directory as `nasm-X.Y-macosx-universal.tar.xz`.
   Keep only this macOS archive in the staged set. The x86_64 build uses the extracted executable directly.

### FFmpeg

The [video encoder](../src/atlas/zvideoencoder.cpp) reads PNG frames and uses `libx264`. Keep that encoder available
on all platforms. Select the release build for each Mac architecture. Rename the **archives** to include lowercase
`intel` or `arm`. Each must unpack to a single executable called `ffmpeg` at the archive root.
`install_ffmpeg()` extracts them in sequence, combines the slices with `lipo` and signs the result.

| Platform | Source and selection |
| --- | --- |
| macOS x86_64 | [Evermeet](https://evermeet.cx/ffmpeg/) FFmpeg release 7z. For example, rename `ffmpeg-9.1.7z` to `ffmpeg-9.1intel.7z`. |
| macOS arm64 | [Martin Riedl](https://ffmpeg.martin-riedl.de/) → **Download Release Build** → **macOS (Apple Silicon/arm64)** → **FFmpeg (ZIP)**. Verify the adjacent SHA-256 and rename `ffmpeg.zip` to e.g. `ffmpeg-9.1arm.zip`. |
| Linux and Windows x86_64 | [FFmpeg-Builds](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/tag/latest). Use the matching numbered `nX.Y` branch, `linux64-gpl` tar.xz and `win64-gpl` ZIP. Skip master, shared and LGPL variants. Check `checksums.sha256` from the same build. The archive directory must contain `bin/ffmpeg` or `bin/ffmpeg.exe`. |

When changing Mac providers, check each slice's architecture, minimum macOS version and linked libraries with
`lipo -archs`, `otool -l` and `otool -L`. Confirm `lipo -archs ffmpeg` lists both `x86_64` and `arm64`.

## Networking, compression and data formats

| Source | Download for Atlas |
| --- | --- |
| [curl sources](https://curl.se/download.html) · [Windows binaries](https://curl.se/windows/) | Linux uses `curl-X.Y.Z.tar.xz`. Windows uses the full `curl-X.Y.Z_N-win64-mingw.zip` with headers, `libcurl-x64.dll` and `libcurl-x64.def`. macOS uses the system libcurl. |
| [curl CA Extract](https://curl.se/docs/caextract.html) | Stage `cacert-YYYY-MM-DD.pem` alongside the Windows curl ZIP and check its SHA-256. The Windows build verifies the bundle against the manifest and installs it as `bin/curl-ca-bundle.crt` for Atlas's PEM fallback. |
| [OpenSSL](https://openssl-library.org/source/) | Official `openssl-X.Y.Z.tar.gz` source distribution. Use the 3.5 LTS line with the current gRPC and Folly pins. Check [OpenSSL migration requirements](https://docs.openssl.org/4.1/man7/ossl-guide-migration/) before changing major versions. |
| [nghttp2](https://github.com/nghttp2/nghttp2/releases) · [nghttp3](https://github.com/ngtcp2/nghttp3/releases) · [ngtcp2](https://github.com/ngtcp2/ngtcp2/releases) | Named release `.tar.xz` source assets for the Linux curl build. Check ngtcp2's OpenSSL requirements. |
| [Brotli](https://github.com/google/brotli/releases) | GitHub **Source code (zip)** for the `vX.Y.Z` tag. |
| [zlib](https://zlib.net/) | Official source ZIP with digits only in the version, e.g. `zlib14.zip`. Check the generated static CMake package against `build_zlib()`. |
| [Jansson](https://github.com/akheron/jansson/releases) · [libsodium](https://github.com/jedisct1/libsodium/releases) | Named `.tar.bz2` release assets. For libsodium choose the numbered release. |

## Imaging

The distinction between an uploaded release asset and GitHub's generated source archive matters. They can have
the same filename and different contents.

| Source | Download for Atlas |
| --- | --- |
| [LibRaw](https://github.com/LibRaw/LibRaw/releases) · [LibRaw-cmake](https://github.com/LibRaw/LibRaw-cmake) | GitHub source tar.gz for the numbered LibRaw tag and a separate [commit archive](https://github.com/LibRaw/LibRaw-cmake/archive/eb98e4325aef2ce85d2eb031c2ff18640ca616d3.tar.gz) for its CMake project. Keep the full commit ID in the latter filename. |
| [OpenImageIO](https://github.com/AcademySoftwareFoundation/OpenImageIO/releases) · [libjxl](https://github.com/libjxl/libjxl/releases) · [libwebp](https://github.com/webmproject/libwebp/tags) | GitHub **Source code (tar.gz)** from each `v` tag. Check `build_openimageio()` against the new source before promotion. |
| [skcms](https://github.com/google/skcms/tags) | GitHub source tar.gz for the dated tag matching the skcms revision in the selected libjxl release's `deps.sh`. Atlas supplies this dependency separately. |
| [HDF5](https://github.com/HDFGroup/hdf5/releases) · [Highway](https://github.com/google/highway/releases) · [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo/releases) | Named upstream `.tar.gz` source assets in each release. |
| [TurboJPEG JNI source, tag 2.1.5.1](https://codeload.github.com/libjpeg-turbo/libjpeg-turbo/tar.gz/refs/tags/2.1.5.1) | Rename the unmodified GitHub source archive to `turbojpeg-jni-2.1.5.1.tar.gz` to keep it separate from the `libjpeg*` codec archive. SHA-256 `61846251941e5791005fb7face196eec24541fce04f12570c308557529e92c75`. Only the Java wrapper is compiled from this pin. See the [Bio-Formats packaging notes](#bio-formats-and-turbojpeg-on-macos). |
| [OpenJPEG](https://github.com/uclouvain/openjpeg/releases) | GitHub **Source code (zip)** for the `v` tag. |
| [giflib](https://sourceforge.net/projects/giflib/files/) · [libpng](https://sourceforge.net/projects/libpng/files/libpng16/) | SourceForge release `.tar.gz` files. Use the giflib major series and the libpng16 release directory. |

### Bio-Formats and TurboJPEG on macOS

Keep the upstream JAR intact in the mirror. Bio-Formats 8.5.0 ships an Intel library linked with
[SDK 10.8, which Apple rejects](https://github.com/ome/bioformats/issues/4170). Before switching from
Atlas's universal JNI library to the upstream binaries, verify that both architectures meet Apple's SDK
requirements and support Atlas's minimum macOS version. After updating either dependency, verify tiled
JPEG reads, malformed input handling and decoder recovery in the packaged JAR on both architectures.

[build_macos_libturbojpeg_dylib()](../util/build_ext_libs.py) builds the 2.1.5.1 JNI wrapper against
JDK headers and links it with Atlas's static TurboJPEG and zlib. The Java classes lack `TJException`,
so the wrapper reports codec errors through `java.io.IOException`.

For both Developer ID and ad hoc builds, [deploy_atlas.py](../util/deploy_atlas.py) signs the universal
JNI library and adds it to the app's copy of the JAR under both `META-INF/lib/osx_64` and
`META-INF/lib/osx_arm64`. SciJava selects the library for the host architecture. The cached JAR stays intact.

## Atlas-maintained packages

- `jars/atlas-bioformats-bridge.jar` comes from the [Atlas Java bridge](../src/bioformats_bridge/README.md).
  Check the separate runtime-assets manifest when changing it. The bridge publisher also writes the private mirror.
- `neurolabi-internal-src.zip` is an internal source snapshot containing `neurolabi/c/CMakeLists.txt`. The
  `packages-{Linux,Windows,macOS}/fenglab.neutube/` trees hold the Qt Installer Framework data archives and metadata.
  Keep these together and obtain replacements from the Atlas packaging workflow.
- `oneapi-mkl-*-macos-x64.tar.xz` is a repackaged Intel x86_64 installation with `oneapi/mkl/latest`.
  Preserve the macOS archive because [Intel discontinued macOS support with oneAPI 2024.0](https://www.intel.com/content/www/us/en/docs/onemkl/developer-guide-macos/2024-0/overview.html).
  Windows and Linux use [the separate oneAPI installer](../util/install_oneapi_pip.py).
