set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
find_package(CURL REQUIRED)
find_package(OpenMP REQUIRED COMPONENTS C)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(UTF8PROC REQUIRED IMPORTED_TARGET libutf8proc)

set(arc "${QWEN_UPSTREAM}/src")
if(NOT EXISTS "${arc}/tools/registry.h")
    message(FATAL_ERROR "qwen-fast tools not found at ${arc}")
endif()

if(NOT EXISTS "${arc}/tools/registry.h")
    message(
        FATAL_ERROR
            "qwen-fast source not found. Check FetchContent configuration."
    )
endif()
include(../worker/engine/prepare.cmake)
set(host "${CMAKE_CURRENT_BINARY_DIR}/host")
qwen_prepare("${arc}/tools" "${host}" "${CMAKE_CURRENT_SOURCE_DIR}/host.patch" tools.c mcp.c registry.h)
configure_file("${arc}/tools/tools.h" "${CMAKE_CURRENT_BINARY_DIR}/qwen/tools.h" COPYONLY)
add_library(tool_support STATIC "${arc}/tools/article.c" "${arc}/tools/filesystem.c" "${arc}/server/events.c")
target_link_libraries(tool_support PUBLIC CURL::libcurl LibXml2::LibXml2 PkgConfig::JSONC PkgConfig::UTF8PROC
                                          OpenMP::OpenMP_C ${CMAKE_DL_LIBS})
target_include_directories(
    tool_support
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
    PRIVATE "${arc}/tools" "${arc}/server")
set(sources "${host}/tools.c" "${host}/mcp.c")
add_library(concentrate_tools STATIC ${sources} tools.h loader.h)
target_link_libraries(concentrate_tools PUBLIC tool_support)
add_executable(concentrate-tools ${sources})
foreach(target concentrate_tools concentrate-tools)
    target_include_directories(${target} PRIVATE "${host}" "${CMAKE_CURRENT_SOURCE_DIR}" "${arc}/tools" "${arc}/server")
endforeach()
target_compile_definitions(concentrate-tools PRIVATE TOOLS_CLI)
target_link_libraries(concentrate-tools PRIVATE tool_support)
install(TARGETS concentrate-tools RUNTIME DESTINATION bin)
file(GLOB PLUGINS CONFIGURE_DEPENDS plugins/*.c)
file(GLOB ARC_PLUGINS CONFIGURE_DEPENDS "${arc}/tools/plugins/*.c")
foreach(source IN LISTS ARC_PLUGINS PLUGINS)
    get_filename_component(name "${source}" NAME_WE)
    add_library(ct_${name} MODULE "${source}")
    if(source IN_LIST ARC_PLUGINS)
        target_sources(ct_${name} PRIVATE qwen_plugin.c)
        target_compile_definitions(ct_${name} PRIVATE QWEN_DESCRIPTOR=tool_${name})
    endif()
    target_include_directories(ct_${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ct_${name} PRIVATE PkgConfig::JSONC)
    set_target_properties(
        ct_${name}
        PROPERTIES PREFIX ""
                   OUTPUT_NAME "${name}"
                   LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/tools")
    add_dependencies(concentrate_tools ct_${name})
    add_dependencies(concentrate-tools ct_${name})
    install(TARGETS ct_${name} LIBRARY DESTINATION lib/concentrate/tools)
endforeach()
install(FILES tools.h DESTINATION include/concentrate)
install(FILES "${arc}/tools/tools.h" DESTINATION include/concentrate/qwen)
if(BUILD_TESTING)
    add_executable(concentrate-tool-tests test_tools.c)
    target_link_libraries(concentrate-tool-tests PRIVATE tool_support)
    target_include_directories(concentrate-tool-tests PRIVATE "${host}" "${CMAKE_CURRENT_SOURCE_DIR}" "${arc}/tools"
                                                              "${arc}/server")
    target_compile_options(concentrate-tool-tests PRIVATE -UNDEBUG)
    add_dependencies(concentrate-tool-tests concentrate_tools)
    add_test(NAME concentrate-tools COMMAND concentrate-tool-tests)
    find_program(JQ_CLIENT jq)
    if(JQ_CLIENT AND TARGET ct_time)
        add_test(NAME concentrate-native-plugins COMMAND bash "${PROJECT_SOURCE_DIR}/tests/native_tools.sh"
                                                         $<TARGET_FILE:concentrate-tools> $<TARGET_FILE:ct_time>)
    endif()
endif()
