cmake_minimum_required(VERSION 3.17.5)
project(Atlas)

if (APPLE)
  enable_language(OBJCXX)
  if (DEFINED CMAKE_CXX_STANDARD)
    set(CMAKE_OBJCXX_STANDARD ${CMAKE_CXX_STANDARD})
  endif ()
  if (DEFINED CMAKE_CXX_STANDARD_REQUIRED)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ${CMAKE_CXX_STANDARD_REQUIRED})
  endif ()
endif ()

# Version stamping: the top-level build generates `GIT_VERSION` and the codebase
# compiles it into `src/version/version.h`. For OS metadata (Info.plist / Windows
# VERSIONINFO) we additionally derive:
#  - a short marketing version (e.g. "1.2.3")
#  - a numeric 4-tuple (major.minor.patch.build) for platforms that require it
set(ATLAS_VERSION_FULL "${GIT_VERSION}")

# Keep the raw `git describe` portion (without the appended " build <timestamp>"
# suffix) for parsing and display.
set(ATLAS_GIT_DESCRIBE "${ATLAS_VERSION_FULL}")
string(REGEX REPLACE " build .*" "" ATLAS_GIT_DESCRIBE "${ATLAS_GIT_DESCRIBE}")

set(ATLAS_GIT_TAG_OR_HASH "${ATLAS_GIT_DESCRIBE}")
string(REPLACE "-" ";" _atlas_git_describe_parts "${ATLAS_GIT_DESCRIBE}")
list(LENGTH _atlas_git_describe_parts _atlas_git_describe_parts_len)
if (_atlas_git_describe_parts_len GREATER 0)
  list(GET _atlas_git_describe_parts 0 ATLAS_GIT_TAG_OR_HASH)
endif ()

# CFBundleShortVersionString is intended to be a human-readable marketing
# version. Prefer the leading semver tag from `git describe` and strip the
# common "v" prefix.
set(ATLAS_VERSION_MARKETING "0.0.0")
if (ATLAS_GIT_TAG_OR_HASH MATCHES "^v?[0-9]+\\.[0-9]+(\\.[0-9]+)?$")
  set(ATLAS_VERSION_MARKETING "${ATLAS_GIT_TAG_OR_HASH}")
  string(REGEX REPLACE "^v" "" ATLAS_VERSION_MARKETING "${ATLAS_VERSION_MARKETING}")
endif ()

set(ATLAS_VERSION_MAJOR 0)
set(ATLAS_VERSION_MINOR 0)
set(ATLAS_VERSION_PATCH 0)
if (ATLAS_VERSION_MARKETING MATCHES "^([0-9]+)\\.([0-9]+)(\\.([0-9]+))?$")
  set(ATLAS_VERSION_MAJOR "${CMAKE_MATCH_1}")
  set(ATLAS_VERSION_MINOR "${CMAKE_MATCH_2}")
  if (CMAKE_MATCH_4)
    set(ATLAS_VERSION_PATCH "${CMAKE_MATCH_4}")
  endif ()
endif ()

set(ATLAS_VERSION_BUILD 0)
if (ATLAS_GIT_DESCRIBE MATCHES "-([0-9]+)-g[0-9a-f]+$")
  set(ATLAS_VERSION_BUILD "${CMAKE_MATCH_1}")
endif ()

set(ATLAS_VERSION_NUMERIC "${ATLAS_VERSION_MAJOR}.${ATLAS_VERSION_MINOR}.${ATLAS_VERSION_PATCH}.${ATLAS_VERSION_BUILD}")
set(ATLAS_WIN_FILEVERSION "${ATLAS_VERSION_MAJOR},${ATLAS_VERSION_MINOR},${ATLAS_VERSION_PATCH},${ATLAS_VERSION_BUILD}")

cmake_policy(SET CMP0074 NEW)

# main stuff

## OpenSSL installation directory can be configured by setting OPENSSL_ROOT_DIR
## We expect to locate OpenSSL using the built-in cmake module as the openssl
## project itself does not provide installation support in its CMakeLists.txt
## See https://cmake.org/cmake/help/v3.6/module/FindOpenSSL.html
#set(OPENSSL_ROOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build)
#find_package(OpenSSL REQUIRED)
#if (TARGET OpenSSL::SSL)
#  print_target_properties(OpenSSL::SSL)
#  print_target_properties(OpenSSL::Crypto)
#  set(_Atlas_SSL_LIBRARIES OpenSSL::SSL OpenSSL::Crypto)
#else ()
#  # set(_Atlas_SSL_LIBRARIES ${OPENSSL_LIBRARIES})
#  message(FATAL_ERROR "OpenSSL targets not found")
#endif ()
#set(_Atlas_SSL_INCLUDE_DIR ${OPENSSL_INCLUDE_DIR})
#message(STATUS "_Atlas_SSL_INCLUDE_DIR: ${_Atlas_SSL_INCLUDE_DIR}")
#message(STATUS "_Atlas_SSL_LIBRARIES: ${_Atlas_SSL_LIBRARIES}")

# Find gRPC installation
# Looks for gRPCConfig.cmake file installed by gRPC's cmake installation.
find_package(gRPC CONFIG REQUIRED
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build NO_DEFAULT_PATH)
message(STATUS "Using gRPC ${gRPC_VERSION}")
print_target_properties(gRPC::grpc++)
print_target_properties(gRPC::grpc_cpp_plugin)

if (TARGET zstd::libzstd_static AND NOT TARGET zstd)
  # Vendored Proxygen exports a plain `zstd` dependency instead of the namespaced
  # zstd package target. Provide a compatibility target here so its link interface
  # resolves to our bundled static libzstd rather than a host `-lzstd`.
  add_library(zstd INTERFACE)
  target_link_libraries(zstd INTERFACE zstd::libzstd_static)
endif ()

find_package(proxygen CONFIG REQUIRED
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build NO_DEFAULT_PATH)
print_target_properties(proxygen::proxygen)

if (WIN32)
  file(GLOB _atlas_curl_roots LIST_DIRECTORIES true "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/curl-*win*")
  list(FILTER _atlas_curl_roots INCLUDE REGEX ".+")
  list(LENGTH _atlas_curl_roots _atlas_curl_root_count)
  if (_atlas_curl_root_count EQUAL 0)
    message(FATAL_ERROR "Windows curl SDK not found under src/3rdparty/build. Run `python util/build_ext_libs.py curl` first.")
  endif ()
  if (NOT _atlas_curl_root_count EQUAL 1)
    message(FATAL_ERROR "Expected exactly one unpacked Windows curl SDK under src/3rdparty/build, found: ${_atlas_curl_roots}")
  endif ()
  list(GET _atlas_curl_roots 0 _atlas_curl_root)

  set(_atlas_curl_include_dir "${_atlas_curl_root}/include")
  set(_atlas_curl_import_lib "${_atlas_curl_root}/lib/libcurl.lib")
  set(_atlas_curl_dll "${_atlas_curl_root}/bin/libcurl-x64.dll")
  set(_atlas_curl_ca_bundle "${_atlas_curl_root}/bin/curl-ca-bundle.crt")

  if (NOT EXISTS "${_atlas_curl_include_dir}/curl/curl.h")
    message(FATAL_ERROR "libcurl headers not found under '${_atlas_curl_root}'.")
  endif ()
  if (NOT EXISTS "${_atlas_curl_import_lib}")
    message(FATAL_ERROR "libcurl import library not found at '${_atlas_curl_import_lib}'. Run `python util/build_ext_libs.py curl` first.")
  endif ()
  if (NOT EXISTS "${_atlas_curl_dll}")
    message(FATAL_ERROR "libcurl runtime DLL not found at '${_atlas_curl_dll}'.")
  endif ()
  if (NOT EXISTS "${_atlas_curl_ca_bundle}")
    message(FATAL_ERROR "curl CA bundle not found at '${_atlas_curl_ca_bundle}'.")
  endif ()

  add_library(CURL::libcurl SHARED IMPORTED GLOBAL)
  set_target_properties(CURL::libcurl PROPERTIES
                        IMPORTED_IMPLIB "${_atlas_curl_import_lib}"
                        IMPORTED_LOCATION "${_atlas_curl_dll}"
                        INTERFACE_INCLUDE_DIRECTORIES "${_atlas_curl_include_dir}")
else ()
  if (UNIX AND NOT APPLE)
    set(OPENSSL_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build")
    set(OPENSSL_USE_STATIC_LIBS TRUE)
    set(ZLIB_USE_STATIC_LIBS TRUE)
    set(NGHTTP2_USE_STATIC_LIBS TRUE)
    set(NGHTTP3_USE_STATIC_LIBS TRUE)
    set(NGTCP2_USE_STATIC_LIBS TRUE)
    set(CURL_USE_PKGCONFIG OFF)
    set(CURL_USE_CMAKECONFIG ON)
    find_package(CURL CONFIG REQUIRED
                 COMPONENTS HTTP HTTPS SSL HTTP2 HTTP3 brotli zstd
                 PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build
                 NO_DEFAULT_PATH)

    set(_atlas_curl_target CURL::libcurl)
    get_target_property(_atlas_curl_aliased_target CURL::libcurl ALIASED_TARGET)
    if (_atlas_curl_aliased_target)
      set(_atlas_curl_target "${_atlas_curl_aliased_target}")
    endif ()

    set(_atlas_curl_imported_locations)
    foreach(_atlas_curl_prop IMPORTED_LOCATION IMPORTED_LOCATION_RELEASE IMPORTED_LOCATION_DEBUG)
      get_target_property(_atlas_curl_imported_location "${_atlas_curl_target}" "${_atlas_curl_prop}")
      if (_atlas_curl_imported_location)
        list(APPEND _atlas_curl_imported_locations "${_atlas_curl_imported_location}")
      endif ()
    endforeach ()

    if (NOT _atlas_curl_imported_locations)
      message(FATAL_ERROR
              "CURL::libcurl did not report an imported libcurl location. "
              "Atlas on Linux requires the bundled static libcurl from src/3rdparty/build. "
              "Run `python util/build_ext_libs.py curl` first.")
    endif ()

    foreach(_atlas_curl_imported_location IN LISTS _atlas_curl_imported_locations)
      if (_atlas_curl_imported_location MATCHES "\\.so($|\\.)")
        message(FATAL_ERROR
                "CURL::libcurl resolved shared libcurl at '${_atlas_curl_imported_location}'. "
                "Atlas on Linux requires the bundled static libcurl from src/3rdparty/build.")
      endif ()
      if (NOT _atlas_curl_imported_location MATCHES "\\.a$")
        message(FATAL_ERROR
                "CURL::libcurl resolved non-static libcurl at '${_atlas_curl_imported_location}'. "
                "Atlas on Linux requires the bundled static libcurl archive.")
      endif ()
    endforeach ()
  else ()
    find_package(CURL REQUIRED)
  endif ()
endif ()
print_target_properties(CURL::libcurl)

# Brotli does not install a CMake package config; link it via its installed static libraries.
find_path(BROTLI_INCLUDE_DIR
          NAMES brotli/decode.h
          PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/include
          NO_DEFAULT_PATH)
find_library(BROTLI_DEC_LIBRARY
             NAMES brotlidec libbrotlidec
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/lib
             NO_DEFAULT_PATH)
find_library(BROTLI_COMMON_LIBRARY
             NAMES brotlicommon libbrotlicommon
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/lib
             NO_DEFAULT_PATH)
if (NOT BROTLI_INCLUDE_DIR OR NOT BROTLI_DEC_LIBRARY OR NOT BROTLI_COMMON_LIBRARY)
  message(FATAL_ERROR "Brotli not found. Build 3rdparty Brotli via `util/build_ext_libs.py brotli`.")
endif ()

add_library(Brotli::brotlicommon STATIC IMPORTED)
set_target_properties(Brotli::brotlicommon PROPERTIES
                      IMPORTED_LOCATION "${BROTLI_COMMON_LIBRARY}"
                      INTERFACE_INCLUDE_DIRECTORIES "${BROTLI_INCLUDE_DIR}")
if (UNIX AND NOT APPLE)
  target_link_libraries(Brotli::brotlicommon INTERFACE m)
endif ()

add_library(Brotli::brotlidec STATIC IMPORTED)
set_target_properties(Brotli::brotlidec PROPERTIES
                      IMPORTED_LOCATION "${BROTLI_DEC_LIBRARY}"
                      INTERFACE_INCLUDE_DIRECTORIES "${BROTLI_INCLUDE_DIR}")
target_link_libraries(Brotli::brotlidec INTERFACE Brotli::brotlicommon)

print_target_properties(Brotli::brotlidec)

include(gRPCGenerateCPP)

set(PROTOS
    ${CMAKE_CURRENT_SOURCE_DIR}/../protos/imgprocess.proto
    ${CMAKE_CURRENT_SOURCE_DIR}/../protos/scene.proto
)
set(PROTO_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../protos)
set(protobuf_PROTOC_EXE protobuf::protoc) # for protobuf_generate
protobuf_generate(LANGUAGE cpp APPEND_PATH PROTOC_OUT_DIR ${CMAKE_CURRENT_BINARY_DIR} OUT_VAR PROTO_SRCS PROTOS ${PROTOS})
grpc_generate_cpp(GRPC_SRCS GRPC_HDRS ${CMAKE_CURRENT_BINARY_DIR} ${PROTOS})
set_property(SOURCE ${PROTO_SRCS} ${GRPC_SRCS} PROPERTY SKIP_AUTOGEN ON)
# Generate RPC headers before Qt scans dependent classes, including incremental schema changes.
add_custom_target(atlas_rpc_protos DEPENDS ${PROTO_SRCS} ${GRPC_SRCS})

#find_package(HDF5 REQUIRED COMPONENTS C CXX static
#             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build NO_DEFAULT_PATH)
#message(STATUS "HDF5_INCLUDE_DIR: ${HDF5_INCLUDE_DIR}")

set(OpenCV_STATIC ON)
find_package(OpenCV REQUIRED COMPONENTS imgproc
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build NO_DEFAULT_PATH)
message(STATUS "OpenCV_INCLUDE_DIRS: ${OpenCV_INCLUDE_DIRS}")
message(STATUS "OpenCV_LIBS: ${OpenCV_LIBS}")
print_target_properties(opencv_imgproc)

find_package(GLBINDING REQUIRED
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build NO_DEFAULT_PATH)
print_target_properties(glbinding::glbinding-aux)
print_target_properties(glbinding::glbinding)
print_target_properties(glbinding::KHRplatform)

set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 ${QT_VERSION} REQUIRED COMPONENTS Core Gui Widgets Network Svg SvgWidgets
             PATHS ${QT_HOST_PATH} NO_DEFAULT_PATH)
print_target_properties(Qt6::Core)
print_target_properties(Qt6::Gui)
print_target_properties(Qt6::Widgets)
print_target_properties(Qt6::Network)
print_target_properties(Qt6::Svg)
print_target_properties(Qt6::SvgWidgets)

if (ATLAS_USE_OPENGLWIDGET)
  find_package(Qt6 ${QT_VERSION} REQUIRED COMPONENTS OpenGLWidgets
               PATHS ${QT_HOST_PATH} NO_DEFAULT_PATH)
  print_target_properties(Qt6::OpenGLWidgets)
endif ()

#find_package(RocksDB REQUIRED
#             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build NO_DEFAULT_PATH)
#print_target_properties(RocksDB::rocksdb)

print_target_properties(img NO_LOCATION)


if (UNIX AND NOT APPLE)
  find_package(OpenGL REQUIRED COMPONENTS OpenGL EGL)
  print_target_properties(OpenGL::OpenGL)
  print_target_properties(OpenGL::EGL)
endif ()

message(STATUS "ATLAS_VULKAN_SDK: ${ATLAS_VULKAN_SDK}")
set(ENV{VULKAN_SDK} "${ATLAS_VULKAN_SDK}")
unset(Vulkan_INCLUDE_DIR CACHE)
unset(Vulkan_LIBRARY CACHE)
unset(Vulkan_GLSLC_EXECUTABLE CACHE)
unset(Vulkan_GLSLANG_VALIDATOR_EXECUTABLE CACHE)
find_package(Vulkan REQUIRED COMPONENTS glslc glslangValidator)
print_target_properties(Vulkan::glslc)

# Vulkan shader offline build (SPIR-V)
set(ATLAS_VULKAN_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/vulkan)
set(ATLAS_VULKAN_SHADER_OUT ${ATLAS_VULKAN_SHADER_DIR}/spv)

set(ATLAS_BLOCK_ID_READERS
    block_id_compact_append_parallel_flush.comp
    block_id_compact_storage_append_parallel_flush.comp
    block_id_compact_dense_bitset_storage.comp
    block_id_compact_dense_bitset_flags_storage.comp
    block_id_compact_storage_append_parallel_flush_gpu_unique_mark.comp)

set(ATLAS_VK_SHADER_SOURCES
    # Core
    almag.vert
    almag.frag
    background.frag
    line.vert
    line.frag
    sphere.vert
    sphere.frag
    mesh.vert
    mesh.frag
    mesh_depth.vert
    pass.vert
    transform_with_2dtexture.vert
    pass_with_2dtexture.vert

    # 2D single-channel
    image2d_with_colormap_single_channel.frag
    image2d_with_transfun_single_channel.frag

    # Copy
    copyimage.frag
    copyimage_color.frag
    glow.frag
    blur.frag

    # Block-ID compaction
    ${ATLAS_BLOCK_ID_READERS}
    block_id_compact_append_gpu_unique_emit.comp

    # 3D slice and transforms
    transform_with_3dtexture.vert
    transform_with_3dtexture_and_eye_coordinate.vert
    colormap_slice.vert
    image3d_slice_with_colormap.frag
    image3d_slice_with_transfun.frag
    image3d_slice_with_transfun_blockID.frag
    render_3dtexture_coordinate.frag
    render_3dtexture_coordinate_and_eye_coordinate.frag

    # 3D raycasters
    image3d_raycaster.frag
    image3d_raycaster_blockID.frag
    image3d_raycaster_blockID.comp

    # Volume single-channel
    volume_slice_with_colormap_single_channel.frag
    volume_slice_with_colormap_single_channel_push.frag
    volume_slice_with_transfun_single_channel.frag
    volume_raycaster_single_channel.frag

    # Ellipsoid
    ellipsoid.vert
    ellipsoid.frag

    # Cone
    cone.vert
    cone_2.vert
    cone.frag
    cone_2.frag

    # Compositors and copy
    compositor.frag
    image2d_array_compositor.frag
    image2d_array_compositor_depth_push.frag
    copy_raycaster_image.frag
    depth_ramp.frag

    # Wide line (non-GS)
    wideline1.vert
    wideline1.frag

    # Wide line (GS-based)
    wideline.vert
    wideline.geom
    wideline.frag

    # Dual depth peeling (final passes)
    dual_peeling_carry.frag
    dual_peeling_blend.frag
    dual_peeling_final.frag
    # Dual depth peeling (shape init/peel)
    dual_peeling_init_cone.frag
    dual_peeling_peel_cone.frag
    dual_peeling_init_cone_2.frag
    dual_peeling_peel_cone_2.frag
    dual_peeling_init_sphere.frag
    dual_peeling_peel_sphere.frag
    dual_peeling_init_ellipsoid.frag
    dual_peeling_peel_ellipsoid.frag
    dual_peeling_init_mesh.frag
    dual_peeling_peel_mesh.frag
    dual_peeling_init_wideline.frag
    dual_peeling_peel_wideline.frag
    dual_peeling_init_line.frag
    dual_peeling_peel_line.frag
    # Dual depth peeling (image init/peel)
    dual_peeling_init_image.frag
    dual_peeling_peel_image.frag

    # Weighted OIT (final passes)
    wavg_final.frag
    wblended_final.frag
    # Weighted OIT (shape init passes)
    wavg_init_cone.frag
    wavg_init_cone_2.frag
    wavg_init_sphere.frag
    wavg_init_ellipsoid.frag
    wavg_init_mesh.frag
    wavg_init_wideline.frag
    wavg_init_line.frag
    # Weighted OIT (image init)
    wavg_init_image.frag
    wblended_init_cone.frag
    wblended_init_cone_2.frag
    wblended_init_sphere.frag
    wblended_init_ellipsoid.frag
    wblended_init_mesh.frag
    wblended_init_wideline.frag
    wblended_init_line.frag
    # Weighted OIT (image init)
    wavg_init_image.frag
    wblended_init_image.frag

    # PPLL exact OIT (2-pass + resolve)
    ppll_count_mesh.frag
    ppll_store_mesh.frag
    ppll_count_sphere.frag
    ppll_store_sphere.frag
    ppll_count_cone.frag
    ppll_store_cone.frag
    ppll_cone_2.frag
    ppll_count_ellipsoid.frag
    ppll_store_ellipsoid.frag
    ppll_count_wideline.frag
    ppll_store_wideline.frag
    ppll_count_line.frag
    ppll_store_line.frag
    ppll_count_image.frag
    ppll_store_image.frag
    ppll_resolve.frag
    ppll_resolve_push.frag
    ppll_scan_local.comp

    # DDP helpers
    ddp_count.comp

    # Standalone paged sampling checks
    paged_probe.comp
    paged_probe.frag
)

set(_GLSLC_EXE "")
if (TARGET Vulkan::glslc)
  get_target_property(_GLSLC_EXE Vulkan::glslc IMPORTED_LOCATION)
endif ()
if (NOT _GLSLC_EXE)
  if (DEFINED Vulkan_GLSLC_EXECUTABLE)
    set(_GLSLC_EXE ${Vulkan_GLSLC_EXECUTABLE})
  elseif (DEFINED VULKAN_GLSLC_EXECUTABLE)
    set(_GLSLC_EXE ${VULKAN_GLSLC_EXECUTABLE})
  else ()
    set(_GLSLC_EXE glslc)
  endif ()
endif ()

set(ATLAS_VK_SPV_OUTPUTS)
# Track GLSL include changes to trigger SPIR-V rebuilds
file(GLOB ATLAS_VK_SHADER_INCLUDES CONFIGURE_DEPENDS ${ATLAS_VULKAN_SHADER_DIR}/include/*.glslinc)
list(APPEND ATLAS_VK_SHADER_INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/analytic_ray_segment.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/cone_hit.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/geometry_ray.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/mesh_projection.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/paged_lod_transition.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/paged_ray_traversal.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/slice_depth.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/weighted_blended.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/volume_dvr.glslinc
        ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/volume_projection.glslinc)
function(atlas_compile_vulkan_shader SRC MODULE)
  set(OUT ${ATLAS_VULKAN_SHADER_OUT}/${MODULE}.spv)
  add_custom_command(
          OUTPUT ${OUT}
          COMMAND ${CMAKE_COMMAND} -E make_directory ${ATLAS_VULKAN_SHADER_OUT}
          COMMAND ${_GLSLC_EXE}
          -O --target-env=vulkan1.3 ${ARGN}
          -I ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader
          -o ${OUT}
          ${ATLAS_VULKAN_SHADER_DIR}/${SRC}
          DEPENDS ${ATLAS_VULKAN_SHADER_DIR}/${SRC} ${ATLAS_VK_SHADER_INCLUDES}
          COMMENT "[glslc] ${SRC} -> ${OUT}"
          VERBATIM)
  set(ATLAS_VK_SPV_OUTPUTS ${ATLAS_VK_SPV_OUTPUTS} ${OUT} PARENT_SCOPE)
endfunction()

foreach(SRC ${ATLAS_VK_SHADER_SOURCES})
  atlas_compile_vulkan_shader(${SRC} ${SRC})
endforeach()

atlas_compile_vulkan_shader(volume_channel.comp volume_channel_rg.comp -DVOLUME_FORMAT=rg8ui)
atlas_compile_vulkan_shader(volume_channel.comp volume_channel_rgba.comp -DVOLUME_FORMAT=rgba8ui)

# Mesh depth and shading use different vertex programs, so only specialize
# single-pass meshes. Quad proxies test cuts in their shared vertex shader.
set(ATLAS_VK_UNCLIPPED_SHADERS
    mesh.vert mesh.frag wavg_init_mesh.frag wblended_init_mesh.frag)
foreach(SRC ${ATLAS_VK_UNCLIPPED_SHADERS})
  atlas_compile_vulkan_shader(${SRC} unclipped_${SRC} -DATLAS_NO_CLIP_PLANES)
endforeach()

# Slice and planar inputs have one lane. The emit pass reads only a buffer.
foreach(SRC ${ATLAS_BLOCK_ID_READERS})
  atlas_compile_vulkan_shader(${SRC} r32_${SRC} -DATLAS_SCALAR_BLOCK_ID)
endforeach()

# Compile progress checks separately so ordinary block discovery pays no
# cost for the guarded path, even with specialization disabled.
foreach(SRC image3d_raycaster.frag image3d_raycaster_blockID.frag image3d_raycaster_blockID.comp)
  atlas_compile_vulkan_shader(${SRC} guarded_${SRC} -DATLAS_GUARD_RAY_PROGRESS)
endforeach()

# The original module writes eight locations. Smaller leases need matching
# fragment outputs, including non-default attachment counts requested by flags.
foreach(COUNT RANGE 1 7)
  atlas_compile_vulkan_shader(image3d_raycaster_blockID.frag
                              image3d_raycaster_blockID_${COUNT}.frag
                              -DATLAS_BLOCK_ID_ATTACHMENTS=${COUNT})
  atlas_compile_vulkan_shader(image3d_raycaster_blockID.frag
                              guarded_image3d_raycaster_blockID_${COUNT}.frag
                              -DATLAS_BLOCK_ID_ATTACHMENTS=${COUNT} -DATLAS_GUARD_RAY_PROGRESS)
endforeach()

add_custom_target(vulkan_shaders ALL DEPENDS ${ATLAS_VK_SPV_OUTPUTS})

# get_cmake_property(_variableNames VARIABLES)
# foreach (_variableName ${_variableNames})
#   message(STATUS "${_variableName}=${${_variableName}}")
# endforeach()

# csv-parser sources. Keep Atlas in control of the source list instead of importing
# upstream CMake, which also builds example/program targets and tweaks global flags.
set(CSVPARSERDIR ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/csv-parser)
set(CSVPARSER_SOURCES
    ${CSVPARSERDIR}/include/internal/col_names.cpp
    ${CSVPARSERDIR}/include/internal/csv_format.cpp
    ${CSVPARSERDIR}/include/internal/csv_reader.cpp
    ${CSVPARSERDIR}/include/internal/csv_reader_iterator.cpp
    ${CSVPARSERDIR}/include/internal/csv_row.cpp
    ${CSVPARSERDIR}/include/internal/csv_utility.cpp
    ${CSVPARSERDIR}/include/internal/parser/driver.cpp
    ${CSVPARSERDIR}/include/internal/parser/guessing.cpp
    ${CSVPARSERDIR}/include/internal/parser/mmap.cpp
)
source_group(csv-parser FILES ${CSVPARSER_SOURCES})

# GPU memory capacity sources
set(ATLAS_GPU_SYSTEM_INFO_SOURCES
    zgpusysteminfo.h zpagingmemory.h)
if (WIN32)
  list(APPEND ATLAS_GPU_SYSTEM_INFO_SOURCES zgpusysteminfo_win.cpp)
elseif (APPLE)
  list(APPEND ATLAS_GPU_SYSTEM_INFO_SOURCES zgpusysteminfo_mac.mm)
  set_source_files_properties(zgpusysteminfo_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
else (WIN32)
  list(APPEND ATLAS_GPU_SYSTEM_INFO_SOURCES zgpusysteminfo_linux.cpp)
endif (WIN32)
source_group(gpusysteminfo FILES ${ATLAS_GPU_SYSTEM_INFO_SOURCES})

# main srcs

if (WIN32)
  set(ATLAS_WINDOWS_VERSION_RC "${CMAKE_CURRENT_BINARY_DIR}/atlas_version.rc")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/icons/atlas_version.rc.in" "${ATLAS_WINDOWS_VERSION_RC}" @ONLY)
  set(ASSETS
      ${CMAKE_CURRENT_SOURCE_DIR}/icons/app.rc
      ${ATLAS_WINDOWS_VERSION_RC})
elseif (APPLE)
  set(ASSETS
      ${CMAKE_CURRENT_SOURCE_DIR}/icons/app.icns
      ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/ffmpeg
      ${CMAKE_CURRENT_SOURCE_DIR}/neuroglancer_precomputed_examples.json)
  set(MACOSX_BUNDLE_ICON_FILE app.icns)
endif (WIN32)

set(FORMS)

set(RESOURCES
    atlas.qrc
)

set(SOURCES
    zimgdisplay.h zimgdisplay.cpp
    zsectionsregistrationdialog.h zsectionsregistrationdialog.cpp
    zstitchimagedialog.h zstitchimagedialog.cpp
    zpunctadetectiondialog.h zpunctadetectiondialog.cpp
    zbinarizeimagedialog.h zbinarizeimagedialog.cpp
    zsubtractbackgrounddialog.h zsubtractbackgrounddialog.cpp
    zsubtractbackgroundadaptivedialog.h zsubtractbackgroundadaptivedialog.cpp
    zenhancelinedialog.h zenhancelinedialog.cpp
    zgenerateanalysistextfile.h zgenerateanalysistextfile.cpp
    zanalysisworklistdialog.h zanalysisworklistdialog.cpp
    zanalysisworklistmodel.h zanalysisworklistmodel.cpp
    zcsvtable.h zcsvtable.cpp
    zstyleditemdelegate.h zstyleditemdelegate.cpp
    zitemeditorfactory.h zitemeditorfactory.cpp
    zflagfiledocument.h zflagfiledocument.cpp
    zflagsettingsdialog.h zflagsettingsdialog.cpp
    zflagsettingsregistry.h zflagsettingsregistry.cpp
    zmainwindow.h zmainwindow.cpp
    zmarkdownbrowser.h zmarkdownbrowser.cpp
    zimgdoc.h zimgdoc.cpp
    zneuroglancerprecomputeddatasetlist.h zneuroglancerprecomputeddatasetlist.cpp
    zloadneuroglancerprecomputeddialog.h zloadneuroglancerprecomputeddialog.cpp
    zimgview.h zimgview.cpp
    zseedtrace.h zseedtrace.cpp
    zspinboxwithscrollbar.h zspinboxwithscrollbar.cpp
    zgraphicsview.h zgraphicsview.cpp
    zview.h zview.cpp
    zdoc.h zdoc.cpp
    zvaa3dproject.h zvaa3dproject.cpp
    ztracesettings.h ztracesettings.cpp
    ztracesettingswidget.h ztracesettingswidget.cpp
    zbackgroundtaskmanager.h zbackgroundtaskmanager.cpp
    zbackgroundtaskmanagerwidget.h zbackgroundtaskmanagerwidget.cpp
    zbackgroundjob.h zbackgroundjob.cpp
    zautotracedialog.h zautotracedialog.cpp
    zbinarytoswcdialog.h zbinarytoswcdialog.cpp
    zsubtractswcsdialog.h zsubtractswcsdialog.cpp
    zrescaleswcdialog.h zrescaleswcdialog.cpp
    zobjdoc.h zobjdoc.cpp
    zobjview.h zobjview.cpp
    zimgfilter.h zimgfilter.cpp
    zobjmodel.h zobjmodel.cpp
    zobjwidget.h zobjwidget.cpp
    zshareitemselectionmodel.h zshareitemselectionmodel.cpp
    zitemselectionmodel.h zitemselectionmodel.cpp
    zmessageboxhelpers.h zmessageboxhelpers.cpp
    zinformationdialog.h zinformationdialog.cpp
    zresolutiondialog.h zresolutiondialog.cpp
    zswcskeletontransformdialog.h zswcskeletontransformdialog.cpp
    zswcsizedialog.h zswcsizedialog.cpp
    zswctypedialog.h zswctypedialog.cpp
    zviewsettingwidget.h zviewsettingwidget.cpp
    z3dmainwindow.h z3dmainwindow.cpp
    z3drenderingengine.h z3drenderingengine.cpp
    z3dtiledescriptor.h z3dtiledescriptor.cpp
    z3drenderedtile.h
    z3drenderedframe.h z3drenderedframe.cpp
    zvulkantileworkerpool_p.h zvulkantileworkerpool.cpp
    zqtexecutor.h zqtexecutor.cpp
    zrenderthreadexecutor_tls.h zrenderthreadexecutor_tls.cpp
    z3dobjview.h z3dobjview.cpp
    z3dimgview.h z3dimgview.cpp
    zviewsettinginterface.h
    zpunctadoc.h zpunctadoc.cpp
    z3dpunctaview.h z3dpunctaview.cpp
    z3dpunctafilter.h z3dpunctafilter.cpp
    z3dmeshfilter.h z3dmeshfilter.cpp
    z3dswcfilter.h z3dswcfilter.cpp z3dswcnodepick.h z3dperspectivebounds.h
    zmeshdoc.h zmeshdoc.cpp
    zskeletondoc.h zskeletondoc.cpp
    zswcdoc.h zswcdoc.cpp
    zskeletonfilter.h zskeletonfilter.cpp
    zskeletonview.h zskeletonview.cpp
    z3dswcview.h z3dswcview.cpp
    z3dmeshview.h z3dmeshview.cpp
    z3dskeletonfilter.h z3dskeletonfilter.cpp
    z3dskeletonview.h z3dskeletonview.cpp
    zobjfilter.h zobjfilter.cpp
    zanimation.h zanimation.cpp
    zparameteranimation.h zparameteranimation.cpp
    zparameterkey.h zparameterkey.cpp
    zcameraparameterkey.h zcameraparameterkey.cpp
    zcameraparameteranimation.h zcameraparameteranimation.cpp
    z3danimation.h z3danimation.cpp
    z3danimationdoc.h z3danimationdoc.cpp
    z3danimationtile.h z3danimationtile.cpp
    zsaveobjsdialog.h zsaveobjsdialog.cpp
    zanimationwidget.h zanimationwidget.cpp
    zobjeditwidget.h zobjeditwidget.cpp
    zparameterfactory.h zparameterfactory.cpp
    zfontparameter.h zfontparameter.cpp
    zfontwidget.h zfontwidget.cpp
    z2danimation.h z2danimation.cpp
    z2danimationdoc.h z2danimationdoc.cpp
    ztimelinewidget.h ztimelinewidget.cpp
    ztimelineobjview.h ztimelineobjview.cpp
    ztimelineeventview.h ztimelineeventview.cpp
    ztimelineobjscene.h ztimelineobjscene.cpp
    ztimelineeventscene.h ztimelineeventscene.cpp
    ztimelineaxisview.h ztimelineaxisview.cpp
    ztimelinekeyeditdialog.h ztimelinekeyeditdialog.cpp
    zdockwidget.h zdockwidget.cpp
    z3danimationview.h z3danimationview.cpp
    z3danimationfilter.h z3danimationfilter.cpp
    z3dcompositor.h z3dcompositor.cpp
    zvulkanfinalreadbackcompletion_p.h
    zvulkanreadbackretirement_p.h zvulkanreadbackretirement.cpp
    z3dgeometryfilter.h z3dgeometryfilter.cpp
    z3dboundedfilter.h z3dboundedfilter.cpp
    z3dmeshrenderer.h z3dmeshrenderer.cpp
    z3dtexturecopyrenderer.h z3dtexturecopyrenderer.cpp
    z3dtexturecoordinaterenderer.h z3dtexturecoordinaterenderer.cpp
    z3dtextureblendrenderer.h z3dtextureblendrenderer.cpp
    z3dsphererenderer.h z3dsphererenderer.cpp
    z3dlinewithfixedwidthcolorrenderer.h z3dlinewithfixedwidthcolorrenderer.cpp
    z3dlinerenderer.h z3dlinerenderer.cpp
    z3dfontrenderer.h z3dfontrenderer.cpp
    z3dellipsoidrenderer.h z3dellipsoidrenderer.cpp
    z3dconerenderer.h z3dconerenderer.cpp
    z3dbackgroundrenderer.h z3dbackgroundrenderer.cpp
    z3darrowrenderer.h z3darrowrenderer.cpp
    z3drendererbase.h z3drendererbase.cpp
    z3drendererbackend.h z3drendererglbackend.cpp
    z3drenderervulkanbackend.h z3drenderervulkanbackend.cpp
    z3drenderglobalstate.h z3drenderglobalstate.cpp
    z3dperfcollector.h z3dperfcollector.cpp
    z3dprimitiverenderer.h z3dprimitiverenderer.cpp
    z3dcanvaspainter.h z3dcanvaspainter.cpp
    z3dcanvas.h z3dcanvas.cpp
    z3dscene.h z3dscene.cpp
    z3dshadergroup.h z3dshadergroup.cpp
    z3dglobalparameters.h z3dglobalparameters.cpp
    z3dscratchresourcepool.h z3dscratchresourcepool.cpp
    z3dshaderprogram.h z3dshaderprogram.cpp
    z3dtransferfunction.h z3dtransferfunction.cpp
    z3dtransferfunctioneditor.h z3dtransferfunctioneditor.cpp
    z3dtransferfunctionwidgetwitheditorwindow.h z3dtransferfunctionwidgetwitheditorwindow.cpp
    zclickablelabel.h zclickablelabel.cpp
    zcolormap.h zcolormap.cpp
    zcolormapeditor.h zcolormapeditor.cpp
    zcolormapwidgetwitheditorwindow.h zcolormapwidgetwitheditorwindow.cpp
    z3dinstancedarrays.h z3dinstancedarrays.cpp
    z3dvertexarrayobject.h z3dvertexarrayobject.cpp
    z3dvertexbufferobject.h z3dvertexbufferobject.cpp
    z3dpickingmanager.h z3dpickingmanager.cpp
    z3dfilterview.h
    zfilterview.h
    zboostgeometryadaptor.h
    z3dcanvaseventlistener.h
    zimgvoxelcolormap.h
    zimgqtutils.h zimgqtutils.cpp
    zlogcache.h zlogcache.cpp
    zlogqtgui.h zlogqtgui.cpp
    zmasktoroioptions.h
    zmasktoroiimportdialog.h zmasktoroiimportdialog.cpp
    zroi.h zroi.cpp
    zroitypes.h zroitypes.cpp
    zroiutils.h zroiutils.cpp
    zroidoc.h zroidoc.cpp
    zroiview.h zroiview.cpp
    zroifilter.h zroifilter.cpp
    zquatparameter.h zquatparameter.cpp
    z3dshadermanager.h z3dshadermanager.cpp
    zanimationexportwidget.h zanimationexportwidget.cpp
    zvideoencoder.h zvideoencoder.cpp
    zswcfilter.h zswcfilter.cpp
    zswcview.h zswcview.cpp
    zpunctafilter.h zpunctafilter.cpp
    zpunctaview.h zpunctaview.cpp
    znumericparameter.h znumericparameter.cpp
    zcutspanparameter.h zcutspanparameter.cpp
    zoptionparameter.h zoptionparameter.cpp
    zparameter.h zparameter.cpp
    zcombobox.h zcombobox.cpp
    zselectfilewidget.h zselectfilewidget.cpp
    zloadimagesequencedialog.h zloadimagesequencedialog.cpp
    zspinbox.h zspinbox.cpp
    zspinboxwithslider.h zspinboxwithslider.cpp
    zwidgetsgroup.h zwidgetsgroup.cpp
    z3dcamera.h z3dcamera.cpp
    z3dcameraparameter.h z3dcameraparameter.cpp
    z3drendertarget.h z3drendertarget.cpp
    z3dinteractionhandler.h z3dinteractionhandler.cpp
    zeventlistenerparameter.h zeventlistenerparameter.cpp
    z3dtexture.h z3dtexture.cpp
    z3dtransformparameter.h z3dtransformparameter.cpp
    z3dgpuinfo.h z3dgpuinfo.cpp
    ${ATLAS_GPU_SYSTEM_INFO_SOURCES}
    zstringparameter.h zstringparameter.cpp
    z3dsdfont.h z3dsdfont.cpp
    zspanslider.h zspanslider.cpp
    ztakescreenshotwidget.h ztakescreenshotwidget.cpp
    z3dshader.h z3dshader.cpp
    z3dcontext.h z3dcontext.cpp
    z3dgl.h z3dgl.cpp
    zimgreadstats.h
    zimgreadstatsscope.h zimgreadstatsscope.cpp
    zimgpack.h zimgpack.cpp
    zimgpackvoxelvolume.h
    zimgpackdisplay.h zimgpackdisplay.cpp
    zneuroglancerprecomputed.h zneuroglancerprecomputed.cpp
    zneuroglancerurl.h zneuroglancerurl.cpp
    zneuroglancershardedreader.h zneuroglancershardedreader.cpp
    zneuroglancerremotecontext.h zneuroglancerremotecontext.cpp
    zneuroglancerexternalsource.h zneuroglancerexternalsource.cpp
    zneuroglancerstate.h zneuroglancerstate.cpp
    zneuroglancerprecomputedannotations.h zneuroglancerprecomputedannotations.cpp
    zneuroglancerprecomputedmesh.h zneuroglancerprecomputedmesh.cpp
    zneuroglancerprecomputedskeleton.h zneuroglancerprecomputedskeleton.cpp
    zneuroglancerprecomputedsegmentproperties.h zneuroglancerprecomputedsegmentproperties.cpp
    zneuroglancersegmentpropertiesdialog.h zneuroglancersegmentpropertiesdialog.cpp
    zneuroglancersegmentpropertiesmodel.h zneuroglancersegmentpropertiesmodel.cpp
    zneuroglancerprecomputedchunkdecoder.h zneuroglancerprecomputedchunkdecoder.cpp
    zneuroglanceruint64sharding.h zneuroglanceruint64sharding.cpp
    zhttpdiskcache.h zhttpdiskcache.cpp
    zhttpclient.h zhttpclient.cpp
    zremoteobjectstore.h zremoteobjectstore.cpp
    zcloudobjectstore.h zcloudobjectstore.cpp
    zremoteobjectreader.h zremoteobjectreader.cpp
    zhttpsystemproxy.h zhttpsystemproxy.cpp
    zhttpretrypolicy.h zhttpretrypolicy.cpp
    zhttptruststore.h zhttptruststore.cpp
    zcurlhttpclient.h zcurlhttpclient.cpp
    zsqlitelrucache.h zsqlitelrucache.cpp
    zdiskcacheutils.h zdiskcacheutils.cpp
    zproxygenhttpclient.h zproxygenhttpclient.cpp
    zimgcache.h zimgcache.cpp
    zsysteminfo.h zsysteminfo.cpp
    zfileutils.h zfileutils.cpp
    zregionannotation.h zregionannotation.cpp
    zregionannotationdoc.h zregionannotationdoc.cpp
    z3dregionannotationview.h z3dregionannotationview.cpp
    zregionannotationview.h zregionannotationview.cpp
    zregionannotationfilter.h zregionannotationfilter.cpp
    z3dregionannotationfilter.h z3dregionannotationfilter.cpp
    zregionannotationwidget.h zregionannotationwidget.cpp
    zregionannotationtreemodel.h zregionannotationtreemodel.cpp
    zregionannotationtreeview.h zregionannotationtreeview.cpp
    zbuttoncolumndelegate.h zbuttoncolumndelegate.cpp
    zchooseobjdialog.h zchooseobjdialog.cpp
    zgraphicsscene.h zgraphicsscene.cpp
    z3dfilter.h z3dfilter.cpp
    z3dtextureglowrenderer.h z3dtextureglowrenderer.cpp
    z3dcameracontrolwidget.h z3dcameracontrolwidget.cpp
    z3dtextureandeyecoordinaterenderer.h z3dtextureandeyecoordinaterenderer.cpp
    z3dblockidcollector.h z3dblockidcollector.cpp
    z3draysetup.h z3draysetup.cpp z3dvolumeprojection.h z3dtraceview.h
    z3dimgraycasterrenderer.h z3dimgraycasterrenderer.cpp
    z3dvolumerefinement.h
    z3dimg.h z3dimg.cpp z3dpagedinterpolation.h z3dpagedshader.h z3dexportcapacityerror.h
    z3dpagingcachebudget.h z3dpagingcachebudget.cpp
    z3dimgpagingstats.h z3dimgpagingstats.cpp
    z3dimgfilter.h z3dimgfilter.cpp
    z3dimgslicerenderer.h z3dimgslicerenderer.cpp
    zregionontology.h zregionontology.cpp
    zobjdetailedinfowidget.h zobjdetailedinfowidget.cpp
    main.cpp
    z3dblockcache.h
    zapplication.cpp zapplication.h
    zsvgdoc.cpp zsvgdoc.h
    zsvgfilter.cpp zsvgfilter.h
    zsvgview.cpp zsvgview.h
    zgraphicsitemtype.h
    zparametereditdialog.cpp zparametereditdialog.h
    z2dtransformparameter.cpp z2dtransformparameter.h
    zspinboxdelegate.cpp zspinboxdelegate.h
    z3dopenglwidget.cpp z3dopenglwidget.h
    zchromaticshiftcorrectiondialog.cpp zchromaticshiftcorrectiondialog.h
    zlogwidget.cpp zlogwidget.h
    zimgprocessdialog.cpp zimgprocessdialog.h
    zservicemanager.cpp zservicemanager.h
    zrpcservice.cpp zrpcservice.h
    zrpctraceservice.cpp zrpctraceservice.h
    ztraceinspectionplane.h
    zrpcuidispatcher.cpp zrpcuidispatcher.h
    zrpctaskmanager.cpp zrpctaskmanager.h
    zscenejsonio.cpp zscenejsonio.h
    z3dcameraplanner.cpp z3dcameraplanner.h
    z3dviewsettingparamops.cpp z3dviewsettingparamops.h
    zqobjectthreadinvoker.h
    ztheme.cpp ztheme.h
    zserializationutils.h
    zroiwidget.cpp zroiwidget.h
    zgraphicsitemgroup.cpp zgraphicsitemgroup.h
    zchooseregiondialog.cpp zchooseregiondialog.h
    zregionannotationviewsettingtreemodel.h zregionannotationviewsettingtreemodel.cpp
    zregionannotationviewsettingtreeview.h zregionannotationviewsettingtreeview.cpp
    zregionannotationviewsettingcolumndelegate.h zregionannotationviewsettingcolumndelegate.cpp
    zregionviewsettingwitheditorwindow.h zregionviewsettingwitheditorwindow.cpp
    zpunctawidget.cpp zpunctawidget.h
    zpunctatablemodel.h zpunctatablemodel.cpp
    zpunctatableview.cpp zpunctatableview.h
    zpunctapack.cpp zpunctapack.h
    zswcpack.cpp zswcpack.h
    zswcwidget.cpp zswcwidget.h
    zswctreeview.cpp zswctreeview.h
    zswctreemodel.cpp zswctreemodel.h
    zobjpack.cpp zobjpack.h
    zroipack.cpp zroipack.h
    zregionannotationpack.cpp zregionannotationpack.h
    zswccolorparameters.cpp zswccolorparameters.h
    zimgdiskcacheentry.cpp zimgdiskcacheentry.h
    zimgregioncache.cpp zimgregioncache.h
    zimgpreviewdiskcache.cpp zimgpreviewdiskcache.h
    zsqlitereadonlypool.cpp zsqlitereadonlypool.h
    zsqlitediskcachebucket.cpp zsqlitediskcachebucket.h
    zsqliteasyncwritequeue.cpp zsqliteasyncwritequeue.h
    zcheckbox.cpp zcheckbox.h
    zapprestartcontroller.cpp zapprestartcontroller.h
    zrunexport3danimation.cpp zrunexport3danimation.h
    zrunexport3dscene.cpp zrunexport3dscene.h
    zrunpagedsamplingprobe.cpp zrunpagedsamplingprobe.h
    z3dpagedprobe.cpp z3dpagedprobe.h z3dpagedprobe_p.h
    zvulkanpagedprobe.cpp zvulkanpagedprobe.h
    zrundumpanimation3dschema.cpp zrundumpanimation3dschema.h
    zprocess.cpp zprocess.h
    zvulkan.h
    zvulkanmemoryutils.h
    zvulkandevicesupport.h
    zvulkanblockidplan.h
    zvulkanblockidpipelines.h zvulkanblockidpipelines.cpp
    zvulkanppllstorage.h
    zvulkancontext.h
    zvulkancontext.cpp
    zvulkandevice.h
    zvulkandevice.cpp
    zvulkanresidencymanager.h
    zvulkanresidencymanager.cpp
    zvulkanframeexecutor.h
    zvulkanframeexecutor.cpp
    zvulkanbuffer.h
    zvulkanbuffer.cpp
    zvulkantexture.h
    zvulkantexture.cpp
    zvulkanpackedvolumeupdater.h zvulkanpackedvolumeupdater.cpp
    zvulkandescriptorpool.h
    zvulkandescriptorpool.cpp
    zvulkandescriptorset.h
    zvulkandescriptorset.cpp
    zvulkanbindlessdescriptorset.h
    zvulkanbindlessdescriptorset.cpp
    zvulkan.cpp
    zvulkan_vma.cpp
    zvulkanshader.h
    zvulkanshader.cpp
    zvulkanpipeline.h
    zvulkanpipeline.cpp
    zvulkanpipelinecontext_raii.h
    zvulkanpipelinecontext_raii.cpp
    zvulkanbindings.h
    zvulkanrenderconversions.h
    zvulkanrenderconversions.cpp
    zvulkanpushconstants.h
    zvulkanuniforms.h
    zvulkanuniforms.cpp
    z3dtypes.h
    zvulkanshaderstate.h
    zvulkanlinearscript.h
    zvulkanlinearscript.cpp
    zvulkansubmissionrequirements.h
    zvulkanlinepipelinecontext.h
    zvulkanlinepipelinecontext.cpp
    zvulkanmeshpipelinecontext.h
    zvulkanmeshpipelinecontext.cpp
    zvulkanstreamcachecoordinator.h
    zvulkanmeshstreamcoordinator.h
    zvulkanmeshstreamcoordinator.cpp
    zvulkanellipsoidpipelinecontext.h
    zvulkanellipsoidpipelinecontext.cpp
    zvulkanquadgroup.h
    zvulkanproxyvertexinput.h
    zvulkanspherepipelinecontext.h
    zvulkanspherepipelinecontext.cpp
    zvulkanbackgroundpipelinecontext.h
    zvulkanbackgroundpipelinecontext.cpp
    zvulkantexturecopypipelinecontext.h
    zvulkantexturecopypipelinecontext.cpp
    zvulkantextureblendpipelinecontext.h
    zvulkantextureblendpipelinecontext.cpp
    zvulkantexturedualpeelpipelinecontext.h
    zvulkantexturedualpeelpipelinecontext.cpp
    zvulkantextureweightedaveragepipelinecontext.h
    zvulkantextureweightedaveragepipelinecontext.cpp
    zvulkantextureweightedblendedpipelinecontext.h
    zvulkantextureweightedblendedpipelinecontext.cpp
    zvulkantextureppllpipelinecontext.h
    zvulkantextureppllpipelinecontext.cpp
    zvulkantextureglowpipelinecontext.h
    zvulkantextureglowpipelinecontext.cpp
    zvulkanimgslicepipelinecontext.h
    zvulkanimgslicepipelinecontext.cpp
    zvulkanimgraycasterpipelinecontext.h
    zvulkanimgraycasterpipelinecontext.cpp
    zvulkanfontpipelinecontext.h
    zvulkanfontpipelinecontext.cpp
    zvulkanimageblockuploader.cpp
    zvulkanpagedimageblockuploader.h
    zvulkanpagedimageblockuploader.cpp
    zvulkanconepipelinecontext.h
    zvulkanconepipelinecontext.cpp
)

if (ATLAS_ENABLE_CUSTOM_COMMAND)
  list(APPEND SOURCES zcustomcommand.h zcustomcommand.cpp)
endif ()

# our target
set(APP_NAME Atlas)

set(ATLAS_SOURCES_NO_MAIN ${SOURCES})
list(REMOVE_ITEM ATLAS_SOURCES_NO_MAIN main.cpp)

###
# Keep the normal Atlas build simple: one static `atlas_lib` containing all
# non-entry-point sources. The only exception is the classic MSVC toolchain,
# where `/GL` + `/LTCG` Release builds can hit the Windows COFF archive size
# limit. That toolchain keeps the existing split-library workaround.
###

set(ATLAS_USE_MSVC_LIBRARY_SPLIT OFF)
if (MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set(ATLAS_USE_MSVC_LIBRARY_SPLIT ON)
endif ()

if (ATLAS_USE_MSVC_LIBRARY_SPLIT)
  # The split-library workaround is only needed for the classic MSVC toolchain,
  # where lib.exe can hit the COFF archive size limit with Release /GL + /LTCG builds.
  # clang-cl uses the MSVC frontend but should stay on the simpler single-library path.
  #
  # Classic MSVC split layout:
  # atlas_core    — core/shared support code outside the renderer-specific source sets
  # atlas_z3d     — Z3D shared/OpenGL renderer code (z3d*)
  # atlas_vulkan  — Vulkan-only renderer code (zvulkan*)
  # atlas_lib     — INTERFACE target that pulls in the three concrete libraries

  # Partition sources from the full set (minus main.cpp).
  #  - Vulkan-only (zvulkan*)
  #  - Z3D shared/GL (z3d*)
  #  - Core (everything else)

  # Vulkan-only sources
  set(ATLAS_VULKAN_SOURCES ${ATLAS_SOURCES_NO_MAIN})
  list(FILTER ATLAS_VULKAN_SOURCES INCLUDE REGEX "(^|/)zvulkan[^/]*\\.(h|hpp|c|cpp|mm|cxx)$")

  # Z3D sources
  set(ATLAS_Z3D_SOURCES ${ATLAS_SOURCES_NO_MAIN})
  list(FILTER ATLAS_Z3D_SOURCES INCLUDE REGEX "(^|/)z3d[^/]*\\.(h|hpp|c|cpp|mm|cxx)$")

  # Core: exclude Vulkan-only and Z3D sources
  set(ATLAS_CORE_SOURCES ${ATLAS_SOURCES_NO_MAIN})
  list(FILTER ATLAS_CORE_SOURCES EXCLUDE REGEX "(^|/)zvulkan[^/]*\\.(h|hpp|c|cpp|mm|cxx)$")
  list(FILTER ATLAS_CORE_SOURCES EXCLUDE REGEX "(^|/)z3d[^/]*\\.(h|hpp|c|cpp|mm|cxx)$")

  add_library(atlas_core_deps INTERFACE)
  target_include_directories(atlas_core_deps
    INTERFACE
      ${CMAKE_CURRENT_SOURCE_DIR}
      ${CMAKE_CURRENT_BINARY_DIR})
  # Vulkan headers are required transitively by some core sources/headers (e.g. zvulkan*.h
  # included from renderer base). Ensure the SDK include path is visible to consumers too.
  if (WIN32)
    target_include_directories(atlas_core_deps INTERFACE ${ATLAS_VULKAN_SDK}/Include)
  else ()
    # Do not use Vulkan::Headers, which might point to /usr/include
    target_include_directories(atlas_core_deps INTERFACE ${ATLAS_VULKAN_SDK}/include)
  endif ()
  target_compile_definitions(atlas_core_deps INTERFACE
    ATLAS_USE_CORE_PROFILE
    ATLAS_ENABLE_CUSTOM_COMMAND=$<BOOL:${ATLAS_ENABLE_CUSTOM_COMMAND}>)

  target_link_libraries(atlas_core_deps INTERFACE
    img
    glbinding::glbinding-aux glbinding::glbinding
    ${OpenCV_LIBS}
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Svg Qt6::SvgWidgets
    Qt6::CorePrivate
    Brotli::brotlidec
    CURL::libcurl
    proxygen::proxygen
    VTK::sqlite
    assimp::draco
    gRPC::grpc++ protobuf::libprotobuf
    absl::flat_hash_set)
  if (WIN32)
    # Required for importing the Windows system certificate store for HTTPS.
    target_link_libraries(atlas_core_deps INTERFACE crypt32 dxgi psapi)
  endif ()
  if (APPLE)
    target_link_libraries(atlas_core_deps INTERFACE "-framework Foundation" "-framework Metal")
  endif ()
  if (UNIX AND NOT APPLE)
    target_link_libraries(atlas_core_deps INTERFACE OpenGL::OpenGL OpenGL::EGL)
  endif ()
  if (ATLAS_USE_OPENGLWIDGET)
    target_link_libraries(atlas_core_deps INTERFACE Qt6::OpenGLWidgets)
  endif ()

  # Build-only include paths for bundled third-party sources (not part of the public interface).
  add_library(atlas_core_private_includes INTERFACE)
  target_include_directories(atlas_core_private_includes
    SYSTEM INTERFACE
      ${CSVPARSERDIR}/include)

  # Support code (generated RPC stubs + small bundled sources).
  add_library(atlas_core_support STATIC
              ${CSVPARSER_SOURCES}
              ${PROTO_SRCS} ${GRPC_SRCS})
  add_dependencies(atlas_core_support atlas_rpc_protos)
  target_link_libraries(atlas_core_support PRIVATE atlas_core_deps atlas_core_private_includes)

  # Partition internal core sources by the 2nd character of the basename (`z*`) to keep
  # header/implementation pairs together while distributing object size across archives.
  set(ATLAS_CORE_SOURCES_0_9_A_H ${ATLAS_CORE_SOURCES})
  list(FILTER ATLAS_CORE_SOURCES_0_9_A_H INCLUDE REGEX "(^|/)z[0-9a-h][^/]*\\.(h|hpp|c|cpp|mm|cxx)$")
  set(ATLAS_CORE_SOURCES_I_M ${ATLAS_CORE_SOURCES})
  list(FILTER ATLAS_CORE_SOURCES_I_M INCLUDE REGEX "(^|/)z[i-m][^/]*\\.(h|hpp|c|cpp|mm|cxx)$")
  set(ATLAS_CORE_SOURCES_N_P ${ATLAS_CORE_SOURCES})
  list(FILTER ATLAS_CORE_SOURCES_N_P INCLUDE REGEX "(^|/)z[n-p][^/]*\\.(h|hpp|c|cpp|mm|cxx)$")
  set(ATLAS_CORE_SOURCES_Q_R ${ATLAS_CORE_SOURCES})
  list(FILTER ATLAS_CORE_SOURCES_Q_R INCLUDE REGEX "(^|/)z[q-r][^/]*\\.(h|hpp|c|cpp|mm|cxx)$")
  set(ATLAS_CORE_SOURCES_S_Z ${ATLAS_CORE_SOURCES})
  list(FILTER ATLAS_CORE_SOURCES_S_Z INCLUDE REGEX "(^|/)z[s-z][^/]*\\.(h|hpp|c|cpp|mm|cxx)$")

  add_library(atlas_core_0_9_a_h STATIC ${ATLAS_CORE_SOURCES_0_9_A_H})
  target_link_libraries(atlas_core_0_9_a_h PRIVATE atlas_core_deps atlas_core_private_includes)
  add_library(atlas_core_i_m STATIC ${ATLAS_CORE_SOURCES_I_M})
  target_link_libraries(atlas_core_i_m PRIVATE atlas_core_deps atlas_core_private_includes)
  add_library(atlas_core_n_p STATIC ${ATLAS_CORE_SOURCES_N_P})
  target_link_libraries(atlas_core_n_p PRIVATE atlas_core_deps atlas_core_private_includes)
  add_library(atlas_core_q_r STATIC ${ATLAS_CORE_SOURCES_Q_R})
  add_dependencies(atlas_core_q_r atlas_rpc_protos)
  target_link_libraries(atlas_core_q_r PRIVATE atlas_core_deps atlas_core_private_includes)
  add_library(atlas_core_s_z STATIC ${ATLAS_CORE_SOURCES_S_Z})
  target_link_libraries(atlas_core_s_z PRIVATE atlas_core_deps atlas_core_private_includes)

  # Umbrella target preserves the original consumer name without producing a huge .lib.
  add_library(atlas_core INTERFACE)
  target_link_libraries(atlas_core INTERFACE
    atlas_core_deps
    atlas_core_support
    atlas_core_0_9_a_h
    atlas_core_i_m
    atlas_core_n_p
    atlas_core_q_r
    atlas_core_s_z)
  # Z3D static library (OpenGL/shared renderer code). Keep it simple: inherit everything from atlas_core.
  add_library(atlas_z3d STATIC ${ATLAS_Z3D_SOURCES})
  target_link_libraries(atlas_z3d PRIVATE atlas_core)

  # Vulkan static library. Keep it simple: inherit everything from atlas_core.
  add_library(atlas_vulkan STATIC ${ATLAS_VULKAN_SOURCES})

  # Shader build dependency for Vulkan code
  add_dependencies(atlas_vulkan vulkan_shaders)

  # Inherit usage requirements via atlas_core
  target_link_libraries(atlas_vulkan PRIVATE atlas_core)

  # Umbrella target preserves the original consumer name without producing a giant .lib
  add_library(atlas_lib INTERFACE)
  # Order keeps providers after dependents for linkers that care about library order
  target_link_libraries(atlas_lib INTERFACE atlas_core atlas_z3d atlas_vulkan)
else ()
  # Toolchains that do not need the classic MSVC archive-size workaround, including
  # clang-cl, keep the original single-library Atlas layout.
  add_library(atlas_lib STATIC
              ${CSVPARSER_SOURCES}
              ${ATLAS_SOURCES_NO_MAIN}
              ${PROTO_SRCS} ${GRPC_SRCS})

  add_dependencies(atlas_lib atlas_rpc_protos)
  target_include_directories(atlas_lib
    PUBLIC
      ${CMAKE_CURRENT_SOURCE_DIR}
      ${CMAKE_CURRENT_BINARY_DIR})

  target_include_directories(atlas_lib
    SYSTEM PRIVATE
      ${CSVPARSERDIR}/include)
  # Vulkan headers are required transitively by some Atlas sources/headers (e.g. zvulkan*.h
  # included from renderer base). Ensure the SDK include path is visible to atlas_lib too.
  if (WIN32)
    target_include_directories(atlas_lib PUBLIC ${ATLAS_VULKAN_SDK}/Include)
  else ()
    # Do not use Vulkan::Headers, which might point to /usr/include
    target_include_directories(atlas_lib PUBLIC ${ATLAS_VULKAN_SDK}/include)
  endif ()
  target_compile_definitions(atlas_lib PUBLIC
    ATLAS_USE_CORE_PROFILE
    ATLAS_ENABLE_CUSTOM_COMMAND=$<BOOL:${ATLAS_ENABLE_CUSTOM_COMMAND}>)

  target_link_libraries(atlas_lib PUBLIC
    img
    glbinding::glbinding-aux glbinding::glbinding
    ${OpenCV_LIBS}
    Qt6::Core Qt6::Widgets Qt6::Network Qt6::Svg Qt6::SvgWidgets
    Qt6::CorePrivate
    Brotli::brotlidec
    CURL::libcurl
    proxygen::proxygen
    VTK::sqlite
    assimp::draco
    gRPC::grpc++ protobuf::libprotobuf
    absl::flat_hash_set)
  if (WIN32)
    # Required for importing the Windows system certificate store for HTTPS.
    target_link_libraries(atlas_lib PUBLIC crypt32 dxgi psapi)
  endif ()
  if (APPLE)
    target_link_libraries(atlas_lib PUBLIC "-framework Foundation" "-framework Metal")
  endif ()
  if (UNIX AND NOT APPLE)
    target_link_libraries(atlas_lib PUBLIC OpenGL::OpenGL OpenGL::EGL)
  endif ()
  if (ATLAS_USE_OPENGLWIDGET)
    target_link_libraries(atlas_lib PUBLIC Qt6::OpenGLWidgets)
  endif ()

  # Keep the Vulkan shader generation dependency on the monolithic library so
  # building atlas_lib directly still materializes shader artifacts.
  add_dependencies(atlas_lib vulkan_shaders)

endif ()

# Enable IPO/LTCG for Release where supported
if (ATLAS_USE_MSVC_LIBRARY_SPLIT)
  set_property(TARGET
    atlas_core_support
    atlas_core_0_9_a_h
    atlas_core_i_m
    atlas_core_n_p
    atlas_core_q_r
    atlas_core_s_z
    PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ${ATLAS_ENABLE_RELEASE_IPO})
    set_property(TARGET atlas_z3d PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ${ATLAS_ENABLE_RELEASE_IPO})
    set_property(TARGET atlas_vulkan PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ${ATLAS_ENABLE_RELEASE_IPO})
else ()
  set_property(TARGET atlas_lib
    PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ${ATLAS_ENABLE_RELEASE_IPO})
endif ()

# Final application links the object files plus the entry point and assets.
add_executable(${APP_NAME} WIN32 MACOSX_BUNDLE
               main.cpp
               ${FORMS} ${RESOURCES} ${ASSETS})
add_dependencies(${APP_NAME} vulkan_shaders)
# Shader-only builds must rerun the app's POST_BUILD resource copy and macOS
# signing. Target ordering alone leaves the previous SPIR-V in the bundle.
set_property(TARGET ${APP_NAME} APPEND PROPERTY LINK_DEPENDS ${ATLAS_VK_SPV_OUTPUTS})
# The core libraries enable IPO for Release. Ensure the final link step also
# participates so Release builds actually perform LTO (important for both MSVC
# and clang-cl + lld-link).
set_property(TARGET ${APP_NAME} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ${ATLAS_ENABLE_RELEASE_IPO})
if (WIN32)
  set_source_files_properties(${GRPC_SRCS} PROPERTIES COMPILE_FLAGS "/wd4946") # reinterpret_cast used between related classes: 'class1' and 'class2'
  set_source_files_properties(${PROTO_SRCS} PROPERTIES COMPILE_FLAGS "/wd4946") # reinterpret_cast used between related classes: 'class1' and 'class2'
  if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set_property(SOURCE ${PROTO_SRCS} APPEND PROPERTY COMPILE_OPTIONS -Wno-invalid-offsetof)
  endif ()

  if (ATLAS_ENABLE_RELEASE_DEBUG_INFO)
    # Release debug info is configured centrally in the top-level CMakeLists.
    # Keep Atlas-specific Windows linker knobs here without overriding the
    # chosen /DEBUG mode for ATLAS_DEBUG_VERSION or --release-pdb builds.
    target_link_options(${APP_NAME} PUBLIC /VERBOSE:LIB /NODEFAULTLIB:msvcrtd.lib)
  elseif (NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Keep the default Release build free of linker debug info unless the
    # dedicated optimized Release+PDB option is requested.
    target_link_options(${APP_NAME} PUBLIC /DEBUG:NONE /VERBOSE:LIB /NODEFAULTLIB:msvcrtd.lib)
  endif ()

  # add manifest
  target_sources(${APP_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Resources/app.manifest")

  # post process
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${APP_NAME}>/Resources")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/shader/vulkan/spv"
                     COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/vulkan/spv"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/shader/vulkan/spv")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/ffmpeg.exe"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_atlas_curl_dll}"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_atlas_curl_ca_bundle}"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/neuroglancer_precomputed_examples.json"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jre"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/jre")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jars"
                     "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/jars")
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/Resources/ontology
                     $<TARGET_FILE_DIR:${APP_NAME}>/Resources/ontology)
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_directory
                             "${CMAKE_CURRENT_SOURCE_DIR}/Resources/json"
                             "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/json")
  add_custom_command(TARGET ${APP_NAME} POST_BUILD
                     # Copy Vulkan resources
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                     ${ATLAS_VULKAN_SDK}/Bin/VkLayer_khronos_profiles.dll
                     $<TARGET_FILE_DIR:${APP_NAME}>/vulkan/VkLayer_khronos_profiles.dll

                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                     ${ATLAS_VULKAN_SDK}/Bin/VkLayer_khronos_profiles.json
                     $<TARGET_FILE_DIR:${APP_NAME}>/vulkan/VkLayer_khronos_profiles.json

                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                     ${ATLAS_VULKAN_SDK}/Bin/VkLayer_khronos_validation.dll
                     $<TARGET_FILE_DIR:${APP_NAME}>/vulkan/VkLayer_khronos_validation.dll

                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                     ${ATLAS_VULKAN_SDK}/Bin/VkLayer_khronos_validation.json
                     $<TARGET_FILE_DIR:${APP_NAME}>/vulkan/VkLayer_khronos_validation.json
  )
  # Copy Markdown docs into bundle for in-app help
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_directory
                             "${CMAKE_CURRENT_SOURCE_DIR}/../../docs"
                             "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/docs"
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                             "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE"
                             "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/docs/LICENSE"
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                             "${CMAKE_CURRENT_SOURCE_DIR}/../../NOTICE"
                             "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/docs/NOTICE")
  # Copy RPC protos into bundle so external agents can compile stubs against the
  # exact running Atlas version (single source of truth).
  add_custom_command(TARGET ${APP_NAME}
                     POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E make_directory
                             "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/protos"
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                             "${CMAKE_CURRENT_SOURCE_DIR}/../protos/scene.proto"
                             "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/protos/scene.proto")
else (WIN32)
  if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(${APP_NAME} PRIVATE -Wundefined-reinterpret-cast)
  elseif (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(${APP_NAME} PUBLIC -Wl,--allow-multiple-definition)
  endif ()

  if (ATLAS_SANITIZE_ADDRESS)
    if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
      target_compile_options(${APP_NAME} PUBLIC -fsanitize=address,undefined,integer,nullability -fno-omit-frame-pointer -fno-sanitize=unsigned-integer-overflow)
      target_link_options(${APP_NAME} PUBLIC -fsanitize=address,undefined,integer,nullability -fno-omit-frame-pointer -fno-sanitize=unsigned-integer-overflow)
    else ()
      target_compile_options(${APP_NAME} PUBLIC -fsanitize=address,undefined,integer,nullability -fno-omit-frame-pointer -fno-sanitize=unsigned-integer-overflow)
      target_link_options(${APP_NAME} PUBLIC -fsanitize=address,undefined,integer,nullability -fno-omit-frame-pointer -fno-sanitize=unsigned-integer-overflow)
    endif ()
  endif ()

  # for some files
  set_source_files_properties(${GRPC_SRCS} PROPERTIES COMPILE_FLAGS "-Wno-unused-parameter")
  set_source_files_properties(zvulkan_vma.cpp PROPERTIES COMPILE_FLAGS "-Wno-nullability-completeness -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-variable -Wno-unused-private-field")

  if (APPLE)
    message(STATUS "Qt6Core_INCLUDE_DIRS: ${Qt6Core_INCLUDE_DIRS}")
    list(GET Qt6Core_INCLUDE_DIRS 0 Qt6Core_INCLUDE_DIRS0)
    message(STATUS "Qt6Core_INCLUDE_DIRS0: ${Qt6Core_INCLUDE_DIRS0}")
    set_source_files_properties(ztheme.cpp PROPERTIES COMPILE_FLAGS "-isystem ${Qt6Core_INCLUDE_DIRS0}/Headers/${QT_VERSION}/QtCore -isystem ${Qt6Core_INCLUDE_DIRS0}/Headers/${QT_VERSION}")

    set(copyright_line "Copyright (c) 2011 Linqing Feng and contributors")
    set_target_properties(${APP_NAME} PROPERTIES
                          BUILD_RPATH "@executable_path/../Frameworks;@executable_path/../lib"
                          INSTALL_RPATH "@executable_path/../Frameworks;@executable_path/../lib"
                          OUTPUT_NAME "${APP_NAME}"
                          MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Resources/Info.plist.in"
                          MACOSX_BUNDLE_INFO_STRING "${APP_NAME} ${ATLAS_VERSION_FULL}"
                          MACOSX_BUNDLE_LONG_VERSION_STRING "${ATLAS_VERSION_FULL}"
                          MACOSX_BUNDLE_SHORT_VERSION_STRING "${ATLAS_VERSION_MARKETING}"
                          MACOSX_BUNDLE_BUNDLE_NAME "${APP_NAME}"
                          MACOSX_BUNDLE_BUNDLE_VERSION "${ATLAS_VERSION_NUMERIC}"
                          MACOSX_BUNDLE_COPYRIGHT "${copyright_line}"
                          MACOSX_BUNDLE_GUI_IDENTIFIER "fenglab.${APP_NAME}"
                          RESOURCE "${ASSETS}"
    )
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/shader/vulkan/spv
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/vulkan/spv
                       $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/shader/vulkan/spv
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jre/Contents/Home
                       $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/jre)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jre-arm/Contents/Home
                       $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/jre-arm)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jars
                       $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/jars)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/Resources/ontology
                       $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/ontology)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory
                               "${CMAKE_CURRENT_SOURCE_DIR}/Resources/json"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/../Resources/json")
    add_custom_command(TARGET ${APP_NAME} POST_BUILD
                       # Copy Vulkan resources
                       COMMAND ${CMAKE_COMMAND} -E copy_directory
                       ${ATLAS_VULKAN_SDK}/share/vulkan
                       $<TARGET_FILE_DIR:${APP_NAME}>/../Resources/vulkan

                       # Copy libvulkan.1.dylib if it exists
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       ${ATLAS_VULKAN_SDK}/lib/libvulkan.1.dylib
                       $<TARGET_FILE_DIR:${APP_NAME}>/../lib/libvulkan.1.dylib

                       # Create symlink for libvulkan.dylib if libvulkan.1.dylib exists
                       COMMAND ${CMAKE_COMMAND} -E create_symlink
                       libvulkan.1.dylib
                       $<TARGET_FILE_DIR:${APP_NAME}>/../lib/libvulkan.dylib

                       # Copy libMoltenVK.dylib if it exists
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       ${ATLAS_VULKAN_SDK}/lib/libMoltenVK.dylib
                       $<TARGET_FILE_DIR:${APP_NAME}>/../lib/libMoltenVK.dylib

                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       ${ATLAS_VULKAN_SDK}/lib/libVkLayer_khronos_profiles.dylib
                       $<TARGET_FILE_DIR:${APP_NAME}>/../lib/libVkLayer_khronos_profiles.dylib

                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       ${ATLAS_VULKAN_SDK}/lib/libVkLayer_khronos_validation.dylib
                       $<TARGET_FILE_DIR:${APP_NAME}>/../lib/libVkLayer_khronos_validation.dylib
    )
    if(EXISTS "${ATLAS_VULKAN_SDK}/lib/libvulkan_kosmickrisp.dylib")
      add_custom_command(TARGET ${APP_NAME} POST_BUILD
                         COMMAND ${CMAKE_COMMAND} -E copy_if_different
                                 "${ATLAS_VULKAN_SDK}/lib/libvulkan_kosmickrisp.dylib"
                                 "$<TARGET_FILE_DIR:${APP_NAME}>/../lib/libvulkan_kosmickrisp.dylib")
    endif()
    # Copy Markdown docs into .app bundle
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory
                               "${CMAKE_CURRENT_SOURCE_DIR}/../../docs"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/../Resources/docs"
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                               "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/../Resources/docs/LICENSE"
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                               "${CMAKE_CURRENT_SOURCE_DIR}/../../NOTICE"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/../Resources/docs/NOTICE")
    # Copy RPC protos into bundle so external agents can compile stubs against
    # the exact running Atlas version (single source of truth).
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E make_directory
                               "$<TARGET_FILE_DIR:${APP_NAME}>/../Resources/protos"
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                               "${CMAKE_CURRENT_SOURCE_DIR}/../protos/scene.proto"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/../Resources/protos/scene.proto")
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND codesign --force --deep --sign - $<TARGET_BUNDLE_DIR:${APP_NAME}>)
  else ()
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${APP_NAME}>/Resources/shader/vulkan/spv
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/Resources/shader/vulkan/spv
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/shader/vulkan/spv
                       COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/Resources/Atlas.png
                       $<TARGET_FILE_DIR:${APP_NAME}>)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${APP_NAME}>/Resources/)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/ffmpeg
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/neuroglancer_precomputed_examples.json
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jre
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/jre)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/build/jars
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/jars)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/Resources/ontology
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/ontology)
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory
                               "${CMAKE_CURRENT_SOURCE_DIR}/Resources/json"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/json")
    add_custom_command(TARGET ${APP_NAME} POST_BUILD
                       # Copy Vulkan resources
                       COMMAND ${CMAKE_COMMAND} -E copy_directory
                       ${ATLAS_VULKAN_SDK}/share/vulkan
                       $<TARGET_FILE_DIR:${APP_NAME}>/Resources/vulkan

                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       ${ATLAS_VULKAN_SDK}/lib/libVkLayer_khronos_profiles.so
                       $<TARGET_FILE_DIR:${APP_NAME}>/lib/libVkLayer_khronos_profiles.so

                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       ${ATLAS_VULKAN_SDK}/lib/libVkLayer_khronos_validation.so
                       $<TARGET_FILE_DIR:${APP_NAME}>/lib/libVkLayer_khronos_validation.so
    )
    # Copy Markdown docs into bundle
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E copy_directory
                               "${CMAKE_CURRENT_SOURCE_DIR}/../../docs"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/docs"
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                               "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/docs/LICENSE"
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                               "${CMAKE_CURRENT_SOURCE_DIR}/../../NOTICE"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/docs/NOTICE")
    # Copy RPC protos into bundle so external agents can compile stubs against
    # the exact running Atlas version (single source of truth).
    add_custom_command(TARGET ${APP_NAME}
                       POST_BUILD
                       COMMAND ${CMAKE_COMMAND} -E make_directory
                               "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/protos"
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different
                               "${CMAKE_CURRENT_SOURCE_DIR}/../protos/scene.proto"
                               "$<TARGET_FILE_DIR:${APP_NAME}>/Resources/protos/scene.proto")
  endif ()
endif (WIN32)

# The app consumes the static library (keeps link dependencies centralized).
target_link_libraries(${APP_NAME} PUBLIC atlas_lib)
