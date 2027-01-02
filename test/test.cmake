include(CTest)

include(FetchContent)
FetchContent_Declare(
  googletest
  SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/googletest
)
# For Windows: Prevent overriding the parent project's compiler/linker settings
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(GTEST_HAS_ABSL ON CACHE BOOL "Enable GoogleTest AbslStringify support." FORCE)
if (NOT TARGET absl::base)
  find_package(absl REQUIRED
               PATHS ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build NO_DEFAULT_PATH)
endif ()
if (NOT TARGET re2::re2)
  find_package(re2 CONFIG REQUIRED
               PATHS ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build NO_DEFAULT_PATH)
endif ()
FetchContent_MakeAvailable(googletest)

enable_testing()
include(GoogleTest)

set(ATLAS_TEST_DATA_DIR "${CMAKE_CURRENT_LIST_DIR}/../atlas_test_data")
set(ATLAS_THIRDPARTY_BUILD_DIR "${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build")

message(STATUS "ATLAS_TEST_DATA_DIR is set to ${ATLAS_TEST_DATA_DIR}")

add_library(atlas_test_paths INTERFACE)
target_compile_definitions(
  atlas_test_paths
  INTERFACE
    ATLAS_TEST_DATA_DIR="${ATLAS_TEST_DATA_DIR}"
    ATLAS_THIRDPARTY_BUILD_DIR="${ATLAS_THIRDPARTY_BUILD_DIR}")

add_library(atlas_test_main STATIC ${CMAKE_CURRENT_LIST_DIR}/ztestmain.cpp)
target_link_libraries(atlas_test_main PUBLIC atlas_test_paths GTest::gtest img)

macro(add_gtest_executable test_name)
  add_executable(${test_name} ${CMAKE_CURRENT_LIST_DIR}/${test_name}.cpp)
  target_link_libraries(${test_name} PRIVATE atlas_test_main)
  gtest_discover_tests(${test_name} DISCOVERY_TIMEOUT 600)
endmacro()


# Atlas-aware test: links against the public Atlas library target, exporting
# all required include dirs and link dependencies (Qt, glbinding, etc.).
macro(add_atlas_gtest_executable test_name)
  add_executable(${test_name} ${CMAKE_CURRENT_LIST_DIR}/${test_name}.cpp)
  target_link_libraries(${test_name} PRIVATE atlas_test_main atlas_lib)
  gtest_discover_tests(${test_name} DISCOVERY_TIMEOUT 600)
endmacro()

option(ATLAS_ENABLE_THIRD_PARTY_LIFETIME_TEST
       "Build vendored Fizz/Proxygen lifetime regression coverage"
       OFF)

# Targeted third-party regression coverage for vendored Fizz/Proxygen lifetime
# patches. This uses the shipped libraries plus selected vendored test headers
# instead of importing entire upstream test suites into the default Atlas build.
if (ATLAS_ENABLE_THIRD_PARTY_LIFETIME_TEST)
  find_package(fizz CONFIG REQUIRED
               PATHS ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build NO_DEFAULT_PATH)
  find_package(proxygen CONFIG REQUIRED
               PATHS ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build NO_DEFAULT_PATH)
  add_executable(zthirdpartylifetimetest
    ${CMAKE_CURRENT_LIST_DIR}/zthirdpartylifetimetest.cpp)
  target_include_directories(
    zthirdpartylifetimetest
    PRIVATE
      ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build/include)
  # Match the vendored Folly universal build's x86 feature level so the
  # generated object file references the same F14LinkCheck symbol variant.
  if (APPLE)
    target_compile_options(
      zthirdpartylifetimetest
      PRIVATE
        -mcpu=apple-m1
        -mavx)
  endif ()
  target_link_libraries(
    zthirdpartylifetimetest
    PRIVATE
      GTest::gtest_main
      GTest::gmock
      fizz::fizz
      proxygen::proxygen)
  gtest_discover_tests(zthirdpartylifetimetest DISCOVERY_TIMEOUT 600)
endif ()


add_gtest_executable(zclustertest)
add_gtest_executable(zfilereadtest)
add_gtest_executable(zimageaffinetransformtest)
add_gtest_executable(zimagetoimagemetrictest)
add_gtest_executable(zimageutilstest)
add_gtest_executable(zimgautothresholdtest)
add_gtest_executable(zimgconnectedcomponentstest)
add_gtest_executable(zimggraphtest)
add_gtest_executable(zimgiteratortest)
add_gtest_executable(zimgnccmkltest)
add_gtest_executable(zimgnccpocketffttest)
add_gtest_executable(zimgncctest)
add_gtest_executable(zimgometifftest)
add_gtest_executable(zimgtifftest)
add_gtest_executable(zimgv3dpbdtest)
add_gtest_executable(zimgjpegtest)
add_gtest_executable(zimgopenimageiotest)
add_gtest_executable(zimgcompressiontest)
add_gtest_executable(zlinearassignmenttest)
add_gtest_executable(zimgregionalextrematest)
add_gtest_executable(zimgsigneddistancemaptest)
add_gtest_executable(zimgtest)
add_gtest_executable(zconcurrentlrucachetest)
add_gtest_executable(zbioformatstest)
add_gtest_executable(zimgpngtest)
add_gtest_executable(zswceditlegacytest)
add_gtest_executable(zneutubetraceswclabelstacktest)
add_gtest_executable(zswcpostprocesstest)
add_gtest_executable(zblockedautotraceboundstest)
add_gtest_executable(zblockedautotracesessiontest)
add_gtest_executable(zswcspatialindextest)
add_gtest_executable(zneutubelocsegchaincircletest)
add_gtest_executable(zsaturateoperationtest)
add_gtest_executable(ztreetest)
add_gtest_executable(zstatisticsutilstest)
add_gtest_executable(zstructutilstest)
add_gtest_executable(zenumtest)
add_gtest_executable(zstringutilstest)
add_gtest_executable(ztupleliketest)
# Atlas-side tests

add_atlas_gtest_executable(zcurlruntimetest)
add_atlas_gtest_executable(z3drenderglobalstatetest)
add_atlas_gtest_executable(z3dtiledescriptortest)
add_atlas_gtest_executable(ztraceinspectionplanetest)
find_package(Qt6 ${QT_VERSION} REQUIRED COMPONENTS Test
             PATHS ${QT_HOST_PATH} NO_DEFAULT_PATH)

# The shared camera-return smoke loads the same OpenGL shaders as the application.
add_executable(zvulkantileworkerpooltest
               ${CMAKE_CURRENT_LIST_DIR}/zvulkantileworkerpooltest.cpp
               ${CMAKE_CURRENT_LIST_DIR}/../src/atlas/atlas.qrc)
set_property(TARGET zvulkantileworkerpooltest PROPERTY AUTORCC ON)
target_link_libraries(zvulkantileworkerpooltest
                      PRIVATE atlas_test_main atlas_lib Qt6::Test)
if (APPLE)
  set(_atlas_tile_test_resources "$<TARGET_FILE_DIR:zvulkantileworkerpooltest>/../Resources")
else ()
  set(_atlas_tile_test_resources "$<TARGET_FILE_DIR:zvulkantileworkerpooltest>/Resources")
endif ()
add_custom_target(
  zvulkantileworkerpooltest_resources
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_atlas_tile_test_resources}/shader/vulkan/spv"
  COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
          "${CMAKE_CURRENT_LIST_DIR}/../src/atlas/Resources/shader/vulkan/spv"
          "${_atlas_tile_test_resources}/shader/vulkan/spv"
  # The region annotation constructor loads the application ontology.
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_atlas_tile_test_resources}/ontology"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_LIST_DIR}/../src/atlas/Resources/ontology/lemur_atlas_ontology_v5.json"
          "${_atlas_tile_test_resources}/ontology"
  VERBATIM)
add_dependencies(zvulkantileworkerpooltest_resources vulkan_shaders)
add_dependencies(zvulkantileworkerpooltest
                 zvulkantileworkerpooltest_resources)
unset(_atlas_tile_test_resources)

# Reflect exactly the shader targets built by Atlas, including the native
# offsets of the host types. No Vulkan instance or ICD is required.
get_directory_property(_atlas_shaders DIRECTORY src/atlas DEFINITION ATLAS_VK_SHADER_SOURCES)
get_directory_property(_atlas_shader_dir DIRECTORY src/atlas DEFINITION ATLAS_VULKAN_SHADER_DIR)
get_directory_property(_atlas_glslc DIRECTORY src/atlas DEFINITION _GLSLC_EXE)
get_filename_component(_atlas_sdk_bin "${_atlas_glslc}" DIRECTORY)
find_program(ATLAS_SPIRV_CROSS NAMES spirv-cross HINTS "${_atlas_sdk_bin}" REQUIRED)
get_directory_property(_atlas_unclipped DIRECTORY src/atlas DEFINITION ATLAS_VK_UNCLIPPED_SHADERS)
list(JOIN _atlas_unclipped "," _atlas_unclipped_manifest)
list(REMOVE_DUPLICATES _atlas_shaders)
list(JOIN _atlas_shaders "\n" _atlas_shader_manifest)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/atlas_shaders.txt" CONTENT "${_atlas_shader_manifest}")
add_atlas_gtest_executable(zvulkanshaderlayouttest)
add_dependencies(zvulkanshaderlayouttest vulkan_shaders)
target_compile_definitions(zvulkanshaderlayouttest PRIVATE
    ATLAS_UNCLIPPED_SHADERS="${_atlas_unclipped_manifest}"
    ATLAS_SHADER_MANIFEST="${CMAKE_CURRENT_BINARY_DIR}/atlas_shaders.txt"
    ATLAS_VULKAN_SHADER_DIR="${_atlas_shader_dir}"
    ATLAS_GLSLC="${_atlas_glslc}"
    ATLAS_SPIRV_CROSS="${ATLAS_SPIRV_CROSS}")

# Vulkan RAII pipeline recorder debug checks (debug-only assertions in code)
# This test only exercises header + a few .cpp symbols; there is no GPU work.
add_atlas_gtest_executable(zvulkanpipelinecontexttest)
add_atlas_gtest_executable(zvulkanreadbackretirementtest)
add_atlas_gtest_executable(zvulkandevicesupporttest)
add_atlas_gtest_executable(zimgometiffpacktest)
add_atlas_gtest_executable(zimgczioverlaptest)
add_atlas_gtest_executable(zvaa3dprojecttest)

# Consolidate the heaviest Atlas-linked tests into a single executable to avoid paying
# the large atlas_lib link cost multiple times. This currently includes:
# - Block-ID collector generated-input regression coverage
# - Picking-query override routing and lifetime tests
# - Neuroglancer precomputed integration tests
# - Neuroglancer state/share-link parsing tests
# - ROI mask rasterization integration tests (historically `zroimaskrastertest`)
# - SQLite-backed HTTP disk cache tests (historically `zhttpdiskcachetest`)
add_gtest_executable(zneutubeswcsignalfittertest)
if (ATLAS_HAS_INTERNAL_NEUROLABI)
  add_gtest_executable(zneutubecommand2paritytest)
  target_link_libraries(zneutubecommand2paritytest PRIVATE neutu)
endif ()
# skip for now
# add_atlas_gtest_executable(zswcpackundomergetest)
add_executable(
  zatlasheavytest
  ${CMAKE_CURRENT_LIST_DIR}/z3dglobalparameterstest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3dpickingmanagertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3dperfcollectortest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3dblockidcollectortest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3dpagedprobetest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3dpagingcachebudgettest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3dvolumerefinementtest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zroimaskrastertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zcameraparameteranimationtest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/z3danimationtiletest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zrunexport3danimationtest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zvideoencodertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zcutspanparametertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerprecomputedchunkdecodertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerprecomputedannotationstest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerprecomputedsegmentpropertiestest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerprecomputedskeletontest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerprecomputede2etest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerstatetest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerurltest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zremoteobjectreadertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zcloudobjectstoretest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancershardedreadertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglancerprecomputedmeshtest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zneuroglanceruint64shardingtest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zhttpretrypolicytest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zhttpsystemproxytest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zhttptruststoretest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zimgdiskcacheentrytest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zmarkdownbrowsertest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zflagfiledocumenttest.cpp
  ${CMAKE_CURRENT_LIST_DIR}/zhttpdiskcachetest.cpp)
target_link_libraries(zatlasheavytest PRIVATE atlas_test_main atlas_lib)
gtest_discover_tests(zatlasheavytest DISCOVERY_TIMEOUT 600)


find_package(benchmark REQUIRED
             PATHS ${CMAKE_CURRENT_LIST_DIR}/../src/3rdparty/build NO_DEFAULT_PATH)
print_target_properties(benchmark::benchmark)

add_executable(zbenchmark ${CMAKE_CURRENT_LIST_DIR}/zbenchmark.cpp)
target_link_libraries(zbenchmark PRIVATE atlas_test_paths atlas_lib benchmark::benchmark absl::int128)

add_executable(zimgcompressionbenchmark EXCLUDE_FROM_ALL ${CMAKE_CURRENT_LIST_DIR}/zimgcompressionbenchmark.cpp)
target_link_libraries(zimgcompressionbenchmark PRIVATE img)
