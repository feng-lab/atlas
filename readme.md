# Atlas

[![macOS](https://github.com/feng-lab/atlas/actions/workflows/macOS.yml/badge.svg)](https://github.com/feng-lab/atlas/actions/workflows/macOS.yml)
[![Linux](https://github.com/feng-lab/atlas/actions/workflows/Linux.yml/badge.svg)](https://github.com/feng-lab/atlas/actions/workflows/Linux.yml)
[![Windows](https://github.com/feng-lab/atlas/actions/workflows/Windows.yml/badge.svg)](https://github.com/feng-lab/atlas/actions/workflows/Windows.yml)

## Documentation

- User Guide: [Atlas User Guide](docs/USER_GUIDE.md)
- Developer Guide: [Atlas Developer Guide](docs/DEVELOPER_GUIDE.md)
- [Atlas Agents](docs/AGENTS_GUIDE.md)
- [Neuron tracing skill](.agents/skills/atlas-tracing/SKILL.md) and [setup instructions](python/atlas_agent/README.md#trace-neurons-with-an-existing-agent)

## Installation
### All: Python >=3.12 (required for build scripts)
Atlas build scripts require Python >=3.12 plus a few packages from PyPI (via `pip`). Any Python installers work (e.g. conda, `uv`, pyenv, or a custom install).

Clone Atlas, open the repository root and activate your Python environment. Install the build tools.

```bash
python -m pip install --upgrade --no-cache-dir aqtinstall requests packaging build twine boto3
```

The default test build uses the Vulkan SDK's `glslc` and `spirv-cross` executables. If your system
packages them separately, install the SPIRV-Cross command-line tool as well. CMake looks for
`spirv-cross` beside `glslc` and on `PATH`. You can also set `-DATLAS_SPIRV_CROSS=/path/to/spirv-cross`.

### macOS:
* Install full Xcode and open it once to finish setup. Select it as the active developer directory
  if `xcode-select -p` points elsewhere.
    ```bash
    sudo xcode-select --switch /Applications/Xcode.app/Contents/Developer
    ```
* Install a JDK for the Bio-Formats JNI headers. CI uses [Temurin 25](https://adoptium.net/temurin/releases/?version=25).
  The build uses `JAVA_HOME` when set and otherwise locates the JDK with `/usr/libexec/java_home`.
* Install Qt and the universal Qt Installer Framework.
    ```bash
    aqt install-qt --outputdir ~/Qt mac desktop 6.9.3 clang_64
    python util/install_qt_ifw.py
    ```
* install Vulkan SDK 1.3+ (and ensure your GPU driver exposes Vulkan 1.3): https://vulkan.lunarg.com/home/welcome

### Windows:
* install visual studio 2022 and git
* Run `./util/install_llvm_windows.ps1` in PowerShell to install the LLVM toolchain used by CI.
  Atlas probes `<repo>/llvm` first and also supports `C:\Program Files\LLVM`.
* install Perl 5.10.0 or newer and add it to `PATH`; use a Perl 5 distribution, not Perl 6. Strawberry Perl is a good default choice.
* Install Qt and the Qt Installer Framework.
    ```powershell
    aqt install-qt --outputdir c:/Qt windows desktop 6.9.3 win64_msvc2022_64
    python util/install_qt_ifw.py --qt-root C:/Qt
    ```
* install Vulkan SDK 1.3+ (and ensure your GPU driver exposes Vulkan 1.3): https://vulkan.lunarg.com/home/welcome

### Linux:
* install some required packages
    ```bash
    sudo apt-get update
    sudo apt-get install \
         curl wget ca-certificates gnupg lsb-release software-properties-common \
         zsh build-essential git zip unzip rsync p7zip-full \
         nasm gperf patchelf libgl1-mesa-dev libxrender-dev libxcursor-dev libglfw3-dev \
         libfreetype6-dev libfontconfig1-dev \
         libxcb-xinerama0 libxkbcommon0 libfontconfig1 libxcb-icccm4 libxcb-keysyms1 libxcb-image0 \
         libxcb-render-util0 libxcb-shape0 libxcb-xkb1 libxkbcommon-x11-0
    ```
* Install LLVM/Clang. Set `ATLAS_CLANG_MAJOR` in each shell used to build Atlas and its dependencies.
    ```bash
    export ATLAS_CLANG_MAJOR=23
    curl -fsSL https://apt.llvm.org/llvm.sh -o /tmp/llvm.sh
    chmod +x /tmp/llvm.sh
    sudo /tmp/llvm.sh "$ATLAS_CLANG_MAJOR"
    sudo apt-get install "clang-${ATLAS_CLANG_MAJOR}" "lld-${ATLAS_CLANG_MAJOR}" "clang-tools-${ATLAS_CLANG_MAJOR}"
    ```
* Install Qt and the Qt Installer Framework.
    ```bash
    aqt install-qt --outputdir ~/Qt linux desktop 6.9.3 linux_gcc_64
    python util/install_qt_ifw.py
    ```
* install Vulkan SDK 1.3+ (and ensure your GPU driver exposes Vulkan 1.3): https://vulkan.lunarg.com/home/welcome

### All:
* get submodules
    ```bash
    # in atlas repo
    git submodule update --init --recursive
    ```
* build atlas
    ```bash
    # in atlas repo
    # build external libraries and python packages
    python util/build_ext_libs.py all
    # build atlas
    python util/build_and_deploy_atlas.py [--skip-test|--run-test]
    # Windows: keep Release optimization and also emit Atlas.pdb
    python util/build_and_deploy_atlas.py --release-pdb [--skip-test|--run-test]
    # Note: tests run by default, except for clean release-tag builds (vX.Y[.Z...])
    # where tests are skipped by default. Use --run-test to force tests on tags.
    # or build CMakeLists.txt
    ```

## C++ Version Defines
* $Repository_DIR/CMakeLists.txt: set(CMAKE_CXX_STANDARD 20)
* $Repository_DIR/util/build_ext_libs.py: def cpp_standard() ... // fix to 20 now
* $Repository_DIR/src/python/CMakeLists.txt: set(CMAKE_CXX_STANDARD 20)

## Minimum macOS Defines
* $Repository_DIR/CMakeLists.txt: set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0)
* $Repository_DIR/util/build_ext_libs.py: def macos_min_version() ...
* $Repository_DIR/src/python/CMakeLists.txt: set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0)

## Visual Studio Update
* $Repository_DIR/util/common_dirs.py: 200: def vs_install_dir() -> str ...
* $Repository_DIR/util/common_dirs.py: change all 'v142' to 'v143'
* $Repository_DIR/util/build_atlas.py: 19: '-G', 'Visual Studio 17 2022', '-A', 'x64', '-T', 'host=x64'
* $Repository_DIR/util/build_ext_libs.py: 225: '-G', 'Visual Studio 17 2022', '-A', 'x64', '-T', 'host=x64'
* $Repository_DIR/util/build_ext_libs.py: change all 'v142' to 'v143'
* $Repository_DIR/util/build_ext_libs.py: change one 'vc16' to 'vc17'

## Python Package Build
```bash
# Builds the wheel; uploads to PyPI only when GIT_VERSION is exactly at a tag.
# The builder may be regular CPython at or above the minimum supported version;
# the published wheel target remains the configured `abi3` floor.
python util/publish_zimg.py

# install zimg from pypi
pip install zimg
```
