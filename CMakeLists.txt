cmake_minimum_required(VERSION 3.28.0)
project(atlas)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if (WIN32)
  # Atlas uses no C++ modules. With clang-cl and Ninja, the module scan for
  # targets linking atlas_lib exceeds cmd.exe's command-line limit.
  set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif ()
set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# set_target_properties(MyTarget PROPERTIES CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)

if (UNIX)
  list(APPEND CMAKE_IGNORE_PREFIX_PATH /usr/local)
  list(APPEND CMAKE_IGNORE_PATH /usr/local/bin)
  if (APPLE)
    list(APPEND CMAKE_IGNORE_PREFIX_PATH /opt/homebrew)
    list(APPEND CMAKE_IGNORE_PATH /opt/homebrew/bin)
  endif ()
endif ()
list(INSERT CMAKE_PREFIX_PATH 0 ${CMAKE_CURRENT_SOURCE_DIR}/src/3rdparty/build)
list(INSERT CMAKE_MODULE_PATH 0 ${CMAKE_CURRENT_SOURCE_DIR}/src/3rdparty/build)
set(CMAKE_FIND_LIBRARY_SUFFIXES .lib .a ${CMAKE_FIND_LIBRARY_SUFFIXES})

if (UNIX AND NOT APPLE)
  # excludes symbols in all archive libraries from automatic export.
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--exclude-libs,ALL")
  set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -Wl,--exclude-libs,ALL")
  # Prevent symbol relocations internal to our wrapper library to be
  # overwritten by the application.  And fail if there are missing
  # symbols.
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-Bsymbolic -Wl,-Bsymbolic-functions")
  set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -Wl,-Bsymbolic -Wl,-Bsymbolic-functions")

  # Fail if there are missing symbols, except when using Address Sanitizer
  # since libasan symbols are supposed to be preloaded.
  if (NOT ENABLE_ASAN)
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-z,defs")
    set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -Wl,-z,defs")
  endif ()
endif ()

if (UNIX)
  # Do not put non-global symbols in the output file's symbol table.
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-x")
  set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -Wl,-x")
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-x")
endif ()

LIST(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/src/cmake)

message(STATUS "CMAKE_CXX_COMPILER_ID: ${CMAKE_CXX_COMPILER_ID}")
message(STATUS "CMAKE_C_COMPILER: ${CMAKE_C_COMPILER}")
message(STATUS "CMAKE_CXX_COMPILER: ${CMAKE_CXX_COMPILER}")
message(STATUS "CMAKE_LINKER: ${CMAKE_LINKER}")

# Centralize linker selection for Linux+Clang builds. This avoids sprinkling
# per-target `target_link_options(... -fuse-ld=lld)` and ensures all binaries
# (including tests) can link against ThinLTO objects.
if (UNIX AND NOT APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  message(STATUS "Linux+Clang: forcing lld via -fuse-ld=lld")
  add_link_options(-fuse-ld=lld)
endif ()

# generate a version string from git tag-hash and current build time
include(GetGitRevisionDescription)
git_describe(GIT_VERSION)
string(TIMESTAMP BUILD_DATE " build %Y-%m-%dT%H:%M:%S%Z" UTC)
string(APPEND GIT_VERSION ${BUILD_DATE})
message(STATUS "GIT_VERSION: ${GIT_VERSION}")
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/version/version.h.in ${CMAKE_CURRENT_SOURCE_DIR}/src/version/version.h
               ESCAPE_QUOTES @ONLY)
# set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../build-atlas)

include(BuildType)

if (NOT CMAKE_DEBUG_POSTFIX)
  set(CMAKE_DEBUG_POSTFIX d)
endif ()
message(STATUS "CMAKE_DEBUG_POSTFIX: " ${CMAKE_DEBUG_POSTFIX})

option(ATLAS_SANITIZE_ADDRESS "Build Atlas with Address Sanitizer enabled and debug symbols." OFF)
if (ATLAS_SANITIZE_ADDRESS)
  add_compile_definitions(ATLAS_SANITIZE_ADDRESS)
endif ()
message(STATUS "ATLAS_SANITIZE_ADDRESS: ${ATLAS_SANITIZE_ADDRESS}")

option(ATLAS_DEBUG_VERSION "Build Atlas with debug symbols." ON)
if (ATLAS_DEBUG_VERSION)
  add_compile_definitions(ATLAS_DEBUG_VERSION)
endif ()
message(STATUS "ATLAS_DEBUG_VERSION: ${ATLAS_DEBUG_VERSION}")

option(ATLAS_ENABLE_RELEASE_PDB
       "Emit PDBs for optimized Release builds on MSVC-compatible Windows toolchains."
       OFF)
set(ATLAS_ENABLE_RELEASE_DEBUG_INFO OFF)
if (ATLAS_SANITIZE_ADDRESS OR ATLAS_DEBUG_VERSION OR (MSVC AND ATLAS_ENABLE_RELEASE_PDB))
  set(ATLAS_ENABLE_RELEASE_DEBUG_INFO ON)
endif ()

if (ATLAS_ENABLE_RELEASE_DEBUG_INFO)
  if (MSVC)
    # Keep Release code generation while emitting PDB-backed debug info on
    # MSVC/clang-cl. /DEBUG changes the linker's optimization defaults, so
    # restore the Release /OPT:REF and /OPT:ICF behavior explicitly.
    set(
      CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
      "$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>$<$<CONFIG:Release>:ProgramDatabase>")
    add_link_options(
      "$<$<CONFIG:Release>:/DEBUG:FULL>"
      "$<$<CONFIG:Release>:/OPT:REF>"
      "$<$<CONFIG:Release>:/OPT:ICF>")
  else ()
    set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -g")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -g")
  endif ()
endif ()
message(STATUS "ATLAS_ENABLE_RELEASE_PDB: ${ATLAS_ENABLE_RELEASE_PDB}")
message(STATUS "ATLAS_ENABLE_RELEASE_DEBUG_INFO: ${ATLAS_ENABLE_RELEASE_DEBUG_INFO}")

# Keep local debug-version builds fast to relink by disabling Release IPO/LTO.
# Production-style Release builds (ATLAS_DEBUG_VERSION=OFF) still keep IPO enabled.
set(ATLAS_ENABLE_RELEASE_IPO ON)
if (ATLAS_DEBUG_VERSION)
  set(ATLAS_ENABLE_RELEASE_IPO OFF)
endif ()
message(STATUS "ATLAS_ENABLE_RELEASE_IPO: ${ATLAS_ENABLE_RELEASE_IPO}")

option(
  ATLAS_ENABLE_CUSTOM_COMMAND
  "Enable the developer-only \"Help → Run Custom Command\" feature (ZCustomCommand)."
  ${ATLAS_DEBUG_VERSION})
message(STATUS "ATLAS_ENABLE_CUSTOM_COMMAND: ${ATLAS_ENABLE_CUSTOM_COMMAND}")

option(ATLAS_USE_OPENGLWIDGET "Build Atlas with OPENGLWIDGET, might be slower." OFF)
if (ATLAS_USE_OPENGLWIDGET)
  add_compile_definitions(ATLAS_USE_OPENGLWIDGET)
endif ()
message(STATUS "ATLAS_USE_OPENGLWIDGET: ${ATLAS_USE_OPENGLWIDGET}")

include(PrintCMakeTargetInfo)

include(LibsForImg)
add_subdirectory(src/img)

# The hosted Mac has 7 GB of RAM. Two simultaneous x86_64 Eigen/Dense compiles can
# exhaust it. Share one Ninja slot across these sources, leaving other work parallel.
if (APPLE AND CMAKE_GENERATOR MATCHES "^Ninja" AND "$ENV{RUNNER_ENVIRONMENT}" STREQUAL "github-hosted")
  set_property(GLOBAL APPEND PROPERTY JOB_POOLS atlas_eigen_dense=1)
  set_property(SOURCE
    src/img/zeigenutils.cpp src/img/zimage2dutils.cpp src/img/zpunctaio.cpp
    src/img/zpunctum.cpp src/img/zpunctadetection.cpp src/img/zstitchimage.cpp
    DIRECTORY src/img PROPERTY JOB_POOL_COMPILE atlas_eigen_dense)
  set_property(SOURCE test/zclustertest.cpp test/zfilereadtest.cpp PROPERTY JOB_POOL_COMPILE atlas_eigen_dense)
endif ()

# Export the heavy `img` target from the Atlas build tree so other projects
# (e.g. the standalone zimg Python wheel build) can reuse it without rebuilding.
export(TARGETS img FILE "${CMAKE_BINARY_DIR}/AtlasImgTargets.cmake")

# add_subdirectory(src/matlab)
add_subdirectory(src/atlas)

option(BUILD_TESTING "Enable tests" ON)

set(ATLAS_INTERNAL_NEUROLABI_SOURCE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/src/3rdparty/neurolabi")
set(ATLAS_HAS_INTERNAL_NEUROLABI OFF)
if (EXISTS "${ATLAS_INTERNAL_NEUROLABI_SOURCE_DIR}/c/CMakeLists.txt"
    AND EXISTS "${ATLAS_INTERNAL_NEUROLABI_SOURCE_DIR}/gui/CMakeLists.txt")
  set(ATLAS_HAS_INTERNAL_NEUROLABI ON)
endif ()
if (DEFINED ENV{CI} OR DEFINED ENV{GITHUB_ACTIONS})
  set(ATLAS_HAS_INTERNAL_NEUROLABI OFF)
endif ()

if (BUILD_TESTING AND (NOT ATLAS_SANITIZE_ADDRESS) AND (NOT CMAKE_CROSSCOMPILING))
  # neurolabi/neutu targets are only needed by the internal parity test.
  if (ATLAS_HAS_INTERNAL_NEUROLABI)
    add_subdirectory(src/3rdparty/neurolabi/c)
    add_subdirectory(src/3rdparty/neurolabi/gui)
    target_link_libraries(neutu PRIVATE Boost::filesystem)
  endif ()
  include(test/test.cmake)
endif ()
