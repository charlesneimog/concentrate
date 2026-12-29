cmake_minimum_required(VERSION 3.20)

project(concentrate_engine LANGUAGES C)

if(NOT EXISTS "${QWEN_UPSTREAM}/src/qwen_fast.c")
    message(FATAL_ERROR "qwen-fast source not found at ${QWEN_UPSTREAM}")
endif()

set(QWEN_LIBRARY_ONLY ON)

add_subdirectory("${QWEN_UPSTREAM}" "${CMAKE_CURRENT_BINARY_DIR}/library")

install(FILES "${QWEN_UPSTREAM}/src/quantization/LICENSE-grids" DESTINATION share/licenses/qwen-fast)
