cmake_minimum_required(VERSION 3.20)

project(concentrate_engine LANGUAGES C)

set(QWEN_UPSTREAM
    "${CMAKE_CURRENT_SOURCE_DIR}/../../qwen-fast"
    CACHE PATH "qwen-intel-arc checkout")

cmake_path(NORMAL_PATH QWEN_UPSTREAM)

if(NOT EXISTS "${QWEN_UPSTREAM}/src/qwen_fast.c")
    message(FATAL_ERROR "Run git submodule update --init --recursive to obtain qwen-intel-arc.")
endif()

# Build the upstream inference library directly.
set(QWEN_LIBRARY_ONLY ON)

add_subdirectory("${QWEN_UPSTREAM}" "${CMAKE_CURRENT_BINARY_DIR}/library")

install(FILES "${QWEN_UPSTREAM}/src/quantization/LICENSE-grids" DESTINATION share/licenses/qwen-fast)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CTest)
endif()
