cmake_minimum_required(VERSION 3.20)
project(qwen_fast LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE
        Release
        CACHE STRING "Build type" FORCE)
endif()

# Options
option(QWEN_NATIVE "Enable native CPU optimizations" ON)
option(QWEN_LTO "Enable link-time optimization" ON)

# Dependencies
find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PkgConfig REQUIRED)

pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)

find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)

find_package(OpenMP REQUIRED COMPONENTS C)

# Directories
include(prepare.cmake)
set(SHADER_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}")

file(MAKE_DIRECTORY "${SHADER_BINARY_DIR}")

# Compiler options
add_library(qwen_options INTERFACE)
target_compile_options(qwen_options INTERFACE -Wall -Wextra $<$<CONFIG:Release>:-O3>)

if(QWEN_NATIVE)
    target_compile_options(qwen_options INTERFACE -march=native -mtune=native)
endif()

if(QWEN_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT IPO_SUPPORTED OUTPUT IPO_ERROR)
    if(IPO_SUPPORTED)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    else()
        message(WARNING "LTO unavailable: ${IPO_ERROR}")
    endif()
endif()

target_include_directories(qwen_options INTERFACE "${SRC_DIR}" "${SRC_DIR}/gpu" "${SRC_DIR}/quantization"
                                                  "${SRC_DIR}/moe" "${SRC_DIR}/diagnostics")
target_link_libraries(qwen_options INTERFACE Vulkan::Vulkan Threads::Threads PkgConfig::PCRE2 ZLIB::ZLIB m)

target_link_libraries(qwen_options INTERFACE OpenMP::OpenMP_C)

# Shader compilation
function(qwen_shader SOURCE OUTPUT VULKAN_VERSION)
    if(SOURCE STREQUAL "attention.comp" OR SOURCE STREQUAL "layer.comp")
        set(INPUT "${prepared}/shaders/${SOURCE}")
    else()
        set(INPUT "${SHADER_SOURCE_DIR}/${SOURCE}")
    endif()
    set(SHADER_INPUTS ${SHADER_INPUTS} "${INPUT}" PARENT_SCOPE)
    set(OUTPUT_FILE "${SHADER_BINARY_DIR}/${OUTPUT}.spv")

    add_custom_command(
        OUTPUT "${OUTPUT_FILE}"
        COMMAND "${GLSLANG_VALIDATOR}" -V --target-env "${VULKAN_VERSION}" -I${SRC_DIR}/gpu -I${SRC_DIR}/quantization
                -I${SHADER_SOURCE_DIR} ${ARGN} "${INPUT}" -o "${OUTPUT_FILE}"
        DEPENDS "${INPUT}" "${SRC_DIR}/gpu/slots.h" "${SHADER_SOURCE_DIR}/iq4.glsl"
        COMMENT "Compiling ${OUTPUT}.spv"
        VERBATIM)

    set(SHADER_OUTPUTS
        ${SHADER_OUTPUTS} "${OUTPUT_FILE}"
        PARENT_SCOPE)
endfunction()

# Layer operations
set(LAYER_OPS
    NORM
    BETA
    CONV
    L2
    DELTA
    GATE
    ROPE
    ATT)

foreach(OP IN LISTS LAYER_OPS)
    qwen_shader(layer.comp ${OP} vulkan1.1 -D${OP}_OP)
endforeach()

# Matrix-vector operations
qwen_shader(matvec.comp sg vulkan1.1 -DSUBGROUP)
qwen_shader(matvec.comp shared vulkan1.1)
qwen_shader(matvec.comp dp-sg vulkan1.2 -DDP4A -DSUBGROUP)
qwen_shader(matvec.comp dp-shared vulkan1.2 -DDP4A)

# Tiled matrix-vector operations
qwen_shader(matvec.comp tile-sg vulkan1.1 -DTILE=4 -DSUBGROUP)
qwen_shader(matvec.comp tile-shared vulkan1.1 -DTILE=4)
qwen_shader(matvec.comp tile-dp-sg vulkan1.2 -DDP4A -DTILE=4 -DSUBGROUP)
qwen_shader(matvec.comp tile-dp-shared vulkan1.2 -DDP4A -DTILE=4)

# Mixture of Experts
set(MOE_OPS ROUTER TOP UP DOWN MIX)

foreach(OP IN LISTS MOE_OPS)
    qwen_shader(moe.comp ${OP} vulkan1.1 -D${OP})
endforeach()

# Quantized expert operations
qwen_shader(iq.comp iq-up vulkan1.2)
foreach(FMT 22 18 23)
    qwen_shader(iq.comp fused-down-${FMT} vulkan1.2 -DDOWN -DFUSED_DOWN -DIQ_DOWN_FORMAT=${FMT})
    qwen_shader(iq.comp iq-down-${FMT} vulkan1.2 -DDOWN -DIQ_DOWN_FORMAT=${FMT})
endforeach()
qwen_shader(group.comp group vulkan1.1)
qwen_shader(iq.comp grouped-up vulkan1.2 -DGROUPED)
qwen_shader(iq.comp grouped-down vulkan1.2 -DGROUPED -DDOWN)

# GEMM
qwen_shader(gemm.comp gemm vulkan1.1)
qwen_shader(gemm.comp gemm-dp vulkan1.2 -DDP4A)

foreach(OP TRANSPOSE SCORES SOFTMAX VALUES)
    qwen_shader(attention.comp att-${OP} vulkan1.1 -D${OP})
endforeach()

# Fast Delta
qwen_shader(layer.comp fastdelta vulkan1.1 -DDELTA_OP -DFAST_DELTA)
qwen_shader(layer.comp delta-prefill vulkan1.1 -DDELTA_OP -DFAST_DELTA -DPREFILL_DELTA)

# Additional shaders
qwen_shader(pair.comp pair vulkan1.1)
qwen_shader(stream.comp stream vulkan1.1)
qwen_shader(swiglu.comp swiglu vulkan1.1)
qwen_shader(quant.comp quant vulkan1.1)
qwen_shader(argmax.comp argmax vulkan1.1)

list(REMOVE_DUPLICATES SHADER_INPUTS)
add_custom_target(qwen_shaders ALL DEPENDS ${SHADER_OUTPUTS}
    SOURCES ${SHADER_INPUTS} "${SHADER_SOURCE_DIR}/iq4.glsl")
source_group("Shaders" FILES ${SHADER_INPUTS} "${SHADER_SOURCE_DIR}/iq4.glsl")
set(EMBEDDED_SHADER_HEADER "${CMAKE_CURRENT_BINARY_DIR}/embedded_shaders.h")
add_custom_command(
    OUTPUT "${EMBEDDED_SHADER_HEADER}"
    COMMAND ${CMAKE_COMMAND} "-DOUTPUT=${EMBEDDED_SHADER_HEADER}" "-DSHADERS=${SHADER_OUTPUTS}" -P
            "${QWEN_UPSTREAM}/cmake/embed_shaders.cmake"
    DEPENDS ${SHADER_OUTPUTS} "${QWEN_UPSTREAM}/cmake/embed_shaders.cmake"
    COMMENT "Embedding SPIR-V shaders"
    VERBATIM)

add_custom_target(qwen_embedded_shaders DEPENDS "${EMBEDDED_SHADER_HEADER}")
add_dependencies(qwen_embedded_shaders qwen_shaders)
add_dependencies(qwen_options qwen_embedded_shaders)
target_include_directories(qwen_options INTERFACE "${CMAKE_CURRENT_BINARY_DIR}")

# The embedding target never links tools, HTTP, JSON or the standalone server.
add_library(qwen_fast STATIC
    include/qwen_fast.h src/qwen_fast.c
    src/generation.h ${headers})
target_include_directories(qwen_fast PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(qwen_fast PRIVATE qwen_options)
target_compile_options(qwen_fast PRIVATE -Wno-unused-function)
add_dependencies(qwen_fast qwen_embedded_shaders)
install(TARGETS qwen_fast ARCHIVE DESTINATION lib)
install(FILES include/qwen_fast.h DESTINATION include)
install(FILES "${QWEN_UPSTREAM}/src/quantization/LICENSE-grids" DESTINATION share/licenses/qwen-fast)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CTest)
endif()
if(BUILD_TESTING)
    add_executable(qwen-cache-test tests/test_expert_cache.c)
    target_include_directories(qwen-cache-test PRIVATE "${SRC_DIR}/moe")
    add_test(NAME qwen-expert-cache COMMAND qwen-cache-test)
endif()
