# The pinned upstream exports a CLI. Prepare its inference headers in the
# build tree, leaving the checked-out submodule untouched.
set(QWEN_UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/../../qwen-fast" CACHE PATH
    "Path to the pinned qwen-intel-arc checkout")
cmake_path(NORMAL_PATH QWEN_UPSTREAM)
if(NOT EXISTS "${QWEN_UPSTREAM}/src/engine.inc")
    message(FATAL_ERROR
        "Missing or incompatible qwen-intel-arc. Run git submodule update --init --recursive "
        "from the Concentrate root or set CONCENTRATE_QWEN_FAST=OFF.")
endif()
find_program(PATCH_PROGRAM patch REQUIRED)
set(work "${CMAKE_CURRENT_BINARY_DIR}/prepare")
set(prepared "${CMAKE_CURRENT_BINARY_DIR}/inference")
set(inputs
    src/engine.inc src/graph.inc src/prefix.inc src/session.inc src/tokenizer.inc
    src/gpu/context.h src/gpu/gpu.inc src/gpu/pipeline_cache.inc src/gpu/slots.h
    src/moe/expert_cache.h src/moe/moe.inc
    src/quantization/grids.h src/quantization/iq.inc src/quantization/iq3_grids.h
    src/diagnostics/check.inc src/diagnostics/profile.inc src/diagnostics/verify.inc
    shaders/attention.comp shaders/layer.comp)
set(headers "")
set(patch_file "${CMAKE_CURRENT_SOURCE_DIR}/arc-16k.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${patch_file}")
foreach(rel IN LISTS inputs)
    set(input "${QWEN_UPSTREAM}/${rel}")
    if(rel MATCHES "[.]inc$")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
        file(READ "${input}" content)
        string(REPLACE ".inc\"" ".h\"" content "${content}")
        string(REPLACE ".inc" ".h" rel "${rel}")
        file(WRITE "${work}/${rel}" "#pragma once\n${content}")
    else()
        configure_file("${input}" "${work}/${rel}" COPYONLY)
    endif()
    if(rel MATCHES "[.]h$")
        list(APPEND headers "${prepared}/${rel}")
    endif()
endforeach()
execute_process(COMMAND "${PATCH_PROGRAM}" --batch --forward --fuzz=0 -p1 -i "${patch_file}"
    WORKING_DIRECTORY "${work}" RESULT_VARIABLE status OUTPUT_VARIABLE log ERROR_VARIABLE errors)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "Cannot apply the 16K and Arc cache changes to qwen-intel-arc.\n${log}${errors}")
endif()
# Preserve timestamps on unchanged inputs to avoid rebuilding every shader.
foreach(rel IN LISTS inputs)
    string(REPLACE ".inc" ".h" rel "${rel}")
    configure_file("${work}/${rel}" "${prepared}/${rel}" COPYONLY)
endforeach()
set(SRC_DIR "${prepared}/src")
set(SHADER_SOURCE_DIR "${QWEN_UPSTREAM}/shaders")
