cmake_minimum_required(VERSION 3.24)
project(
    concentrate
    VERSION 0.1.0
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(SPDLOG_BUILD_SHARED OFF)

find_package(SQLite3 REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(LibXml2 REQUIRED)
pkg_check_modules(ICAL REQUIRED IMPORTED_TARGET libical>=3.0)
find_package(OpenSSL 3 REQUIRED)

pkg_check_modules(PC_DBUS REQUIRED dbus-1)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(IDLE_PROTOCOL "${WAYLAND_PROTOCOLS_DIR}/staging/ext-idle-notify/ext-idle-notify-v1.xml")
if(NOT EXISTS "${IDLE_PROTOCOL}")
    message(FATAL_ERROR "wayland-protocols with ext-idle-notify-v1 is required")
endif()
set(IDLE_PROTOCOL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/ext-idle-notify-v1-client.h")
set(IDLE_PROTOCOL_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/ext-idle-notify-v1.c")
add_custom_command(
    OUTPUT "${IDLE_PROTOCOL_HEADER}" "${IDLE_PROTOCOL_SOURCE}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${IDLE_PROTOCOL}" "${IDLE_PROTOCOL_HEADER}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${IDLE_PROTOCOL}" "${IDLE_PROTOCOL_SOURCE}"
    DEPENDS "${IDLE_PROTOCOL}"
    VERBATIM)
# Standalone application dependencies. The optional model worker is a separate target.
find_package(Threads REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
add_library(cpp-httplib STATIC vendor/cpp-httplib/httplib.cpp)
target_include_directories(cpp-httplib SYSTEM PUBLIC vendor/cpp-httplib)
target_compile_definitions(cpp-httplib PUBLIC CPPHTTPLIB_OPENSSL_SUPPORT)
target_link_libraries(cpp-httplib PUBLIC Threads::Threads OpenSSL::SSL OpenSSL::Crypto)
set(markdown_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/markdown-it")
set(MARKDOWN_JS "${markdown_SOURCE_DIR}/markdown-it.umd.min.js")
include(CTest)
include(ExternalProject)
option(CONCENTRATE_QWEN_FAST "Build the local Qwen worker" ON)

include(FetchContent)

FetchContent_Declare(
    qwen_fast
    GIT_REPOSITORY https://github.com/charlesneimog/ai-intel-arc.git
    GIT_TAG main
    GIT_PROGRESS TRUE
    SOURCE_SUBDIR _fetch_only)

FetchContent_MakeAvailable(qwen_fast)

set(QWEN_UPSTREAM "${qwen_fast_SOURCE_DIR}")

add_subdirectory(src/tools)

set(QWEN_UPSTREAM "${qwen_fast_SOURCE_DIR}")


if(CONCENTRATE_QWEN_FAST)
    set(CONCENTRATE_MODEL_DIR
        "${CMAKE_BINARY_DIR}/models"
        CACHE PATH "Local model directory")
    set(CONCENTRATE_MODEL_URL
        ""
        CACHE STRING "GGUF model download URL")
    set(CONCENTRATE_MODEL_NAME
        "model.gguf"
        CACHE STRING "GGUF model filename")
    set(CONCENTRATE_MODEL_SHA256
        ""
        CACHE STRING "Optional SHA256 checksum")

    if(CONCENTRATE_MODEL_URL)
        set(model_hash_args)
        if(CONCENTRATE_MODEL_SHA256)
            list(APPEND model_hash_args URL_HASH "SHA256=${CONCENTRATE_MODEL_SHA256}")
        endif()
        ExternalProject_Add(
            concentrate-model
            URL "${CONCENTRATE_MODEL_URL}" ${model_hash_args}
            DOWNLOAD_DIR "${CONCENTRATE_MODEL_DIR}"
            DOWNLOAD_NAME "${CONCENTRATE_MODEL_NAME}"
            DOWNLOAD_NO_EXTRACT TRUE
            TLS_VERIFY TRUE
            UPDATE_COMMAND ""
            PATCH_COMMAND ""
            CONFIGURE_COMMAND ""
            BUILD_COMMAND ""
            INSTALL_COMMAND ""
            LOG_DOWNLOAD TRUE)
    endif()

    add_subdirectory(src/worker/engine)
    add_subdirectory(src/worker)
endif()

# ╭──────────────────────────────────────╮
# │            get libsecret             │
# ╰──────────────────────────────────────╯
pkg_check_modules(PC_LIBSECRET REQUIRED libsecret-1)
include_directories(${PC_LIBSECRET_INCLUDE_DIRS})
link_directories(${PC_LIBSECRET_LIBRARY_DIRS})
add_definitions(${PC_LIBSECRET_CFLAGS_OTHER})

# ╭──────────────────────────────────────╮
# │       concentrate executable        │
# ╰──────────────────────────────────────╯
add_library(
    concentrate_core STATIC
    src/agent.cpp
    src/caldav.cpp
    src/ical.cpp
    src/calendar.cpp
    src/calendar_plan.cpp
    src/anytype_tools.cpp
    src/web.cpp
    src/http.cpp
    src/embedded.cpp
    src/attached_tools.cpp
    src/context_analyzer.cpp
    src/behavior.cpp
    src/behavior_store.cpp
    src/assistant_store.cpp
    src/assistant.cpp
    src/assistant_tools.cpp
    src/studio.cpp
    src/focus_rules.cpp
    src/schedule.cpp
    src/markov.cpp
    src/semimarkov.cpp
    src/decision.cpp
    src/adaptive.cpp
    src/idle.cpp
    ${IDLE_PROTOCOL_HEADER}
    ${IDLE_PROTOCOL_SOURCE}
    src/secrets.cpp
    src/notification.cpp
    src/window.cpp
    src/niri.cpp
    src/hyprland.cpp
    src/anytype.cpp
    src/json.cpp
    src/sqlite.cpp)

add_executable(concentrate src/main.cpp src/concentrate.cpp src/server.cpp src/live_updates.cpp src/hydration.cpp
                           src/tray.cpp)

# Find tailwindcss executable
find_program(TAILWINDCSS_EXECUTABLE tailwindcss)
if(NOT TAILWINDCSS_EXECUTABLE)
    message(FATAL_ERROR "tailwindcss is not installed or not in PATH")
endif()

# Web UI source locations
set(WEBUI_DIR ${CMAKE_SOURCE_DIR}/webui)

# JS/module assets live in webui/ (preferred). Fall back to repo root for older layouts.
set(WEBUI_ASSETS_DIR ${WEBUI_DIR})
if(NOT EXISTS "${WEBUI_ASSETS_DIR}/main.js")
    set(WEBUI_ASSETS_DIR ${CMAKE_SOURCE_DIR})
endif()

set(WEBUI_INDEX ${CMAKE_SOURCE_DIR}/webui/index.html)
if(EXISTS "${WEBUI_DIR}/index.html")
    set(WEBUI_INDEX ${WEBUI_DIR}/index.html)
endif()

set(TAILWIND_INPUT ${CMAKE_SOURCE_DIR}/webui/input.css)
if(EXISTS "${WEBUI_DIR}/input.css")
    set(TAILWIND_INPUT ${WEBUI_DIR}/input.css)
endif()

add_custom_target(
    tailwindcss ALL
    COMMAND ${TAILWINDCSS_EXECUTABLE} -i ${TAILWIND_INPUT} -o ${CMAKE_BINARY_DIR}/style.css > /dev/null 2>&1
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/style.css $<TARGET_FILE_DIR:concentrate>/style.css
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${WEBUI_INDEX} $<TARGET_FILE_DIR:concentrate>/index.html
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Building Tailwind CSS")

add_custom_target(
    webfiles
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${WEBUI_INDEX} $<TARGET_FILE_DIR:concentrate>/index.html
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${WEBUI_ASSETS_DIR}/main.js $<TARGET_FILE_DIR:concentrate>/main.js
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/resources/favicon.svg
            $<TARGET_FILE_DIR:concentrate>/favicon.svg
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${WEBUI_ASSETS_DIR}/core $<TARGET_FILE_DIR:concentrate>/core
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${WEBUI_ASSETS_DIR}/modules $<TARGET_FILE_DIR:concentrate>/modules
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${WEBUI_ASSETS_DIR}/views $<TARGET_FILE_DIR:concentrate>/views
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${WEBUI_ASSETS_DIR}/utils $<TARGET_FILE_DIR:concentrate>/utils
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${WEBUI_ASSETS_DIR}/api $<TARGET_FILE_DIR:concentrate>/api
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/resources/searxng.png
            $<TARGET_FILE_DIR:concentrate>/searxng.png
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/vendor/render $<TARGET_FILE_DIR:concentrate>/render
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${MARKDOWN_JS} $<TARGET_FILE_DIR:concentrate>/markdown.js
    COMMENT "Copying webfiles")

add_dependencies(concentrate webfiles tailwindcss)

target_include_directories(
    concentrate_core
    PUBLIC src ${PC_DBUS_INCLUDE_DIRS}
    PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_directories(concentrate_core PUBLIC ${PC_DBUS_LIBRARY_DIRS})
target_compile_options(concentrate_core PRIVATE ${PC_DBUS_CFLAGS_OTHER})
if(TARGET SQLite3::SQLite3)
    set(CONCENTRATE_SQLITE_TARGET SQLite3::SQLite3)
else()
    set(CONCENTRATE_SQLITE_TARGET SQLite::SQLite3)
endif()
target_link_libraries(
    concentrate_core
    PRIVATE concentrate_tools LibXml2::LibXml2 PkgConfig::ICAL
    PUBLIC cpp-httplib
           nlohmann_json::nlohmann_json
           ${CONCENTRATE_SQLITE_TARGET}
           PkgConfig::WAYLAND_CLIENT
           spdlog::spdlog
           ${PC_LIBSECRET_LIBRARIES}
           ${PC_DBUS_LIBRARIES})
target_link_libraries(concentrate PRIVATE concentrate_core)
target_compile_definitions(concentrate PRIVATE CONCENTRATE_VERSION="v${PROJECT_VERSION}")

if(TARGET concentrate-qwen)
    add_dependencies(concentrate concentrate-qwen)
    target_compile_definitions(concentrate_core PRIVATE CONCENTRATE_QWEN_FAST)
    if(TARGET concentrate-model)
        add_dependencies(concentrate-qwen concentrate-model)
        target_compile_definitions(concentrate_core
                                   PRIVATE CONCENTRATE_MODEL_PATH="${CONCENTRATE_MODEL_DIR}/${CONCENTRATE_MODEL_NAME}")
    endif()
    if(EXISTS "${QWEN_UPSTREAM}/src/minicpm.h")
        target_compile_definitions(concentrate_core PRIVATE CONCENTRATE_MINICPM5)
    endif()
endif()
if(BUILD_TESTING)
    add_executable(calendar-tests tests/calendar_test.cpp)
    target_link_libraries(calendar-tests PRIVATE concentrate_core)
    add_test(NAME concentrate-calendar COMMAND calendar-tests)
    find_program(NODE_EXECUTABLE node)
    if(NODE_EXECUTABLE)
        add_test(NAME concentrate-agenda COMMAND ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/tests/agenda.test.mjs)
        add_test(NAME concentrate-studio COMMAND ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/tests/studio.test.mjs)
        add_test(NAME concentrate-task-selection COMMAND ${NODE_EXECUTABLE} --test
                                                         ${CMAKE_SOURCE_DIR}/tests/task-selection.test.mjs)
    endif()
    add_executable(web-turn-tests tests/web_turn_test.cpp)
    target_link_libraries(web-turn-tests PRIVATE concentrate_core)
    target_compile_options(web-turn-tests PRIVATE -UNDEBUG)
    add_test(NAME concentrate-web-turn COMMAND web-turn-tests)
    add_executable(assistant-tests tests/assistant_test.cpp)
    target_link_libraries(assistant-tests PRIVATE concentrate_core)
    if(TARGET concentrate-qwen)
        add_dependencies(assistant-tests concentrate-qwen)
    endif()
    add_test(NAME concentrate-assistant COMMAND assistant-tests)
    add_executable(concentrate-tests tests/behavior_test.cpp tests/anytype_test.cpp tests/semimarkov_test.cpp)
    target_link_libraries(concentrate-tests PRIVATE concentrate_core)
    add_test(NAME concentrate-unit COMMAND concentrate-tests)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME concentrate-service COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/service_test.py
                                                  $<TARGET_FILE:concentrate>)
        set_tests_properties(concentrate-service PROPERTIES TIMEOUT 60)
    endif()
endif()

install(TARGETS concentrate RUNTIME DESTINATION bin)
install(
    FILES ${MARKDOWN_JS}
    DESTINATION share/concentrate
    RENAME markdown.js)
install(
    FILES ${markdown_SOURCE_DIR}/LICENSE
    DESTINATION share/concentrate
    RENAME markdown.LICENSE)

install(FILES ${WEBUI_INDEX} ${WEBUI_ASSETS_DIR}/main.js ${CMAKE_SOURCE_DIR}/resources/favicon.svg
              ${CMAKE_SOURCE_DIR}/resources/searxng.png ${CMAKE_BINARY_DIR}/style.css DESTINATION share/concentrate)

install(DIRECTORY ${CMAKE_SOURCE_DIR}/vendor/render DESTINATION share/concentrate)
install(DIRECTORY ${WEBUI_ASSETS_DIR}/core ${WEBUI_ASSETS_DIR}/modules ${WEBUI_ASSETS_DIR}/views
                  ${WEBUI_ASSETS_DIR}/utils ${WEBUI_ASSETS_DIR}/api DESTINATION share/concentrate)

# Linux desktop integration
install(FILES ${CMAKE_SOURCE_DIR}/resources/concentrate.desktop DESTINATION share/applications)
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/favicon.svg
    DESTINATION share/icons/hicolor/scalable/apps
    RENAME concentrate.svg)
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/focused.svg
    DESTINATION share/icons/hicolor/scalable/apps
    RENAME concentrate-focused.svg)
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/unfocused.svg
    DESTINATION share/icons/hicolor/scalable/apps
    RENAME concentrate-unfocused.svg)
install(
    FILES ${CMAKE_SOURCE_DIR}/resources/disable.svg
    DESTINATION share/icons/hicolor/scalable/apps
    RENAME concentrate-off.svg)
