cmake_minimum_required(VERSION 3.20)
project(concentrate_engine LANGUAGES C)
set(QWEN_UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/../../qwen-fast" CACHE PATH "qwen-intel-arc checkout")
cmake_path(NORMAL_PATH QWEN_UPSTREAM)
if(NOT EXISTS "${QWEN_UPSTREAM}/src/qwen_fast.c")
    message(FATAL_ERROR "Run git submodule update --init --recursive to obtain qwen-intel-arc.")
endif()

include(prepare.cmake)
set(prepared "${CMAKE_CURRENT_BINARY_DIR}/inference")
file(GLOB inputs CONFIGURE_DEPENDS RELATIVE "${QWEN_UPSTREAM}"
    "${QWEN_UPSTREAM}/shaders/*.comp" "${QWEN_UPSTREAM}/shaders/*.glsl"
    "${QWEN_UPSTREAM}/src/*.h" "${QWEN_UPSTREAM}/src/gpu/*.h"
    "${QWEN_UPSTREAM}/src/moe/*.h" "${QWEN_UPSTREAM}/src/diagnostics/*.h"
    "${QWEN_UPSTREAM}/src/quantization/*.h")
qwen_prepare("${QWEN_UPSTREAM}" "${prepared}" "${CMAKE_CURRENT_SOURCE_DIR}/arc-cache.patch"
    CMakeLists.txt cmake/embed_shaders.cmake include/qwen_fast.h src/qwen_fast.c ${inputs})
set(QWEN_LIBRARY_ONLY ON)
add_subdirectory("${prepared}" library)
list(TRANSFORM inputs PREPEND "${QWEN_UPSTREAM}/")
target_sources(qwen_shaders PRIVATE ${inputs})
install(FILES "${QWEN_UPSTREAM}/src/quantization/LICENSE-grids" DESTINATION share/licenses/qwen-fast)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CTest)
endif()
if(BUILD_TESTING)
    add_executable(qwen-cache-test tests/test_expert_cache.c)
    target_include_directories(qwen-cache-test PRIVATE "${prepared}/src/moe")
    add_test(NAME qwen-expert-cache COMMAND qwen-cache-test)
endif()
