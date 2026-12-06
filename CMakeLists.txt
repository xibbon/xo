cmake_minimum_required(VERSION 3.24)

option(XO_BUILD_CLI "Build the xo command line tool" ON)
option(XO_BUILD_EXTENSION "Build the Godot extension" ON)
option(XO_BUILD_TESTS "Build unit tests" ON)

# Tagged releases use the tag as the version. VERSION is the default for
# builds that do not have a release tag.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" XO_FULL_VERSION LIMIT_COUNT 1)
if(DEFINED ENV{XO_RELEASE_TAG} AND NOT "$ENV{XO_RELEASE_TAG}" STREQUAL "")
    if(NOT "$ENV{XO_RELEASE_TAG}" MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+)(-[0-9A-Za-z.-]+)?$")
        message(FATAL_ERROR "XO_RELEASE_TAG must have the form vX.Y.Z or vX.Y.Z-prerelease")
    endif()
    set(XO_CMAKE_VERSION "${CMAKE_MATCH_1}")
    set(XO_FULL_VERSION "${CMAKE_MATCH_1}${CMAKE_MATCH_2}")
else()
    if(NOT "${XO_FULL_VERSION}" MATCHES "^([0-9]+\\.[0-9]+\\.[0-9]+)(-[0-9A-Za-z.-]+)?$")
        message(FATAL_ERROR "VERSION must have the form X.Y.Z or X.Y.Z-prerelease")
    endif()
    set(XO_CMAKE_VERSION "${CMAKE_MATCH_1}")
endif()
project(xoplat VERSION ${XO_CMAKE_VERSION} LANGUAGES C CXX)

include(CheckCCompilerFlag)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# All targets use the static release C++ runtime on Windows (/MT), also in a
# Debug build, the same as godot-cpp (GODOTCPP_USE_STATIC_CPP). Libraries with
# other runtimes do not link together, and the CLI and the extension then need
# no Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

set(XO_THIRD_PARTY ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
set(XO_ADDON_DIR ${CMAKE_BINARY_DIR}/addon/xo)

# ---------------------------------------------------------------------------
# libxo: protocol, framing, sockets, registry. No Godot dependency.
add_library(xoproto STATIC
    libxo/config.cpp
    libxo/framing.cpp
    libxo/game_input.cpp
    libxo/mcp_config.cpp
    libxo/paths.cpp
    libxo/registry.cpp
    libxo/skills.cpp
    libxo/rpc_client.cpp
    libxo/socket.cpp
    libxo/variant_literal.cpp
    libxo/generated/xo_protocol.cpp
)
target_include_directories(xoproto PUBLIC libxo libxo/generated)
target_include_directories(xoproto PUBLIC ${XO_THIRD_PARTY})
set_target_properties(xoproto PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
if(MSVC)
    target_compile_options(xoproto PRIVATE /bigobj)
endif()
# The version of the CLI and the extension.
target_compile_definitions(xoproto PUBLIC XO_VERSION="${XO_FULL_VERSION}")
if(WIN32)
    # advapi32: the DACL of the runtime directory (libxo/registry.cpp).
    target_link_libraries(xoproto PUBLIC ws2_32 advapi32)
    target_compile_definitions(xoproto PUBLIC _CRT_SECURE_NO_WARNINGS)
endif()

# ---------------------------------------------------------------------------
# Embedded QuickJS-ng runtime (CLI & tests only; never linked into xo_extension)
if(XO_BUILD_CLI OR XO_BUILD_TESTS)
    find_package(Threads REQUIRED)
    add_library(quickjs STATIC
        ${XO_THIRD_PARTY}/quickjs-ng/dtoa.c
        ${XO_THIRD_PARTY}/quickjs-ng/libregexp.c
        ${XO_THIRD_PARTY}/quickjs-ng/libunicode.c
        ${XO_THIRD_PARTY}/quickjs-ng/quickjs.c
    )
    target_include_directories(quickjs SYSTEM PUBLIC ${XO_THIRD_PARTY}/quickjs-ng)
    set_target_properties(quickjs PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden
    )
    target_compile_definitions(quickjs PRIVATE QUICKJS_NG_BUILD _GNU_SOURCE)
    if(WIN32)
        target_compile_definitions(quickjs PRIVATE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0601 _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(quickjs PUBLIC m Threads::Threads)
    endif()
    if(MSVC)
        check_c_compiler_flag(/experimental:c11atomics XO_MSVC_C11_ATOMICS)
        if(XO_MSVC_C11_ATOMICS)
            target_compile_options(quickjs PRIVATE /experimental:c11atomics)
        endif()
        target_compile_options(quickjs PRIVATE /W0)
    else()
        target_compile_options(quickjs PRIVATE -funsigned-char -w)
    endif()

    add_library(xo_codemode STATIC
        libxo_codemode/catalog.cpp
        libxo_codemode/variant_codec.cpp
        libxo_codemode/tool_adapter.cpp
        libxo_codemode/instance_session.cpp
        libxo_codemode/js_runtime.cpp
        libxo_codemode/mcp_server.cpp
        libxo/generated/xo_tool_catalog.cpp
    )
    target_include_directories(xo_codemode PUBLIC libxo_codemode)
    set_target_properties(xo_codemode PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
    target_link_libraries(xo_codemode PUBLIC xoproto PRIVATE quickjs)
endif()

# ---------------------------------------------------------------------------
# xo command line tool
if(XO_BUILD_CLI)
    file(GLOB XO_CLI_SOURCES CONFIGURE_DEPENDS cli/*.cpp)
    add_executable(xo ${XO_CLI_SOURCES})
    target_include_directories(xo PRIVATE cli)
    target_include_directories(xo SYSTEM PRIVATE ${XO_THIRD_PARTY}/CLI11)
    target_link_libraries(xo PRIVATE xo_codemode)
    if(MSVC)
        # Windows default stack is 1 MiB, which matches the JS stack cap.
        target_link_options(xo PRIVATE /STACK:8388608)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL Linux)
        target_link_options(xo PRIVATE -static-libstdc++ -static-libgcc)
    endif()

    # Stage xo inside the addon tree (addons/xo/cli/<platform>/xo[.exe]) so
    # local dev builds and `xo addon install` match the unified release addon.
    if(APPLE)
        set(XO_CLI_PLATFORM "macos-universal")
    elseif(WIN32)
        if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64|arm64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
            set(XO_CLI_PLATFORM "windows-arm64")
        else()
            set(XO_CLI_PLATFORM "windows-x86_64")
        endif()
    else()
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
            set(XO_CLI_PLATFORM "linux-arm64")
        else()
            set(XO_CLI_PLATFORM "linux-x86_64")
        endif()
    endif()
    add_custom_command(TARGET xo POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${XO_ADDON_DIR}/cli/${XO_CLI_PLATFORM}"
        COMMAND ${CMAKE_COMMAND} -E touch "${XO_ADDON_DIR}/cli/.gdignore"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:xo>"
                "${XO_ADDON_DIR}/cli/${XO_CLI_PLATFORM}/$<TARGET_FILE_NAME:xo>"
        COMMENT "Staging xo CLI into ${XO_ADDON_DIR}/cli/${XO_CLI_PLATFORM}")
endif()

# ---------------------------------------------------------------------------
# GDExtension
if(XO_BUILD_EXTENSION)
    # Our code and nlohmann/json use exceptions.
    set(GODOTCPP_DISABLE_EXCEPTIONS OFF CACHE BOOL "" FORCE)
    # godot-cpp names the build after CMAKE_SYSTEM_PROCESSOR, which is the host
    # (AMD64) in a Visual Studio cross build (-A ARM64). The compiler knows the
    # target, so the library is named arm64 and Godot finds it.
    if(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
        set(CMAKE_SYSTEM_PROCESSOR arm64)
    endif()
    add_subdirectory(${XO_THIRD_PARTY}/godot-cpp godot-cpp EXCLUDE_FROM_ALL)

    file(GLOB_RECURSE XO_EXTENSION_SOURCES CONFIGURE_DEPENDS extension/*.cpp)
    add_library(xo_extension SHARED ${XO_EXTENSION_SOURCES})
    target_include_directories(xo_extension PRIVATE extension)
    target_link_libraries(xo_extension PRIVATE godot-cpp::template_debug xoproto)
    target_compile_definitions(xo_extension PRIVATE XO_EXTENSION)

    get_target_property(GODOTCPP_SUFFIX godot-cpp::template_debug GODOTCPP_SUFFIX)
    get_target_property(GODOTCPP_PLATFORM godot-cpp::template_debug GODOTCPP_PLATFORM)
    set_target_properties(xo_extension PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON
        PREFIX "lib"
        OUTPUT_NAME "xo${GODOTCPP_SUFFIX}"
        LIBRARY_OUTPUT_DIRECTORY "$<1:${XO_ADDON_DIR}/bin>"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${XO_ADDON_DIR}/bin>"
    )
    if(APPLE)
        set_target_properties(xo_extension PROPERTIES SUFFIX ".dylib")
        # godot-cpp links with "-undefined dynamic_lookup", so a function that
        # is declared but not defined links and then fails in dlopen, and the
        # editor starts without xo. The extension gets every Godot function
        # through pointers, so no xo:: or godot:: symbol may stay undefined.
        # (ld deprecates "-undefined error", so a check runs after the link.)
        add_custom_command(TARGET xo_extension POST_BUILD
            COMMAND sh -c "if nm -u \"$1\" | grep -E '^__ZN(2xo|5godot)'; then echo \"error: undefined symbols in $1\" >&2; exit 1; fi" check "$<TARGET_FILE:xo_extension>"
            VERBATIM)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL Linux)
        target_link_options(xo_extension PRIVATE -static-libstdc++ -static-libgcc)
    endif()

    configure_file(addon/xo/xo.gdextension ${XO_ADDON_DIR}/xo.gdextension COPYONLY)
endif()

# ---------------------------------------------------------------------------
# The agent skill ships inside the addon (addons/xo/skills/godot-xo), so the
# addon zip, the CLI tarball and `xo addon install` all carry it. Copy it on
# every build, so an edit to the Markdown shows without a new CMake run.
# Remove the old copy first: copy_directory keeps a file that the source no
# longer has, and `xo skill install` then installs it.
add_custom_target(xo_skills ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${XO_ADDON_DIR}
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${XO_ADDON_DIR}/skills
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/addon/xo/skills ${XO_ADDON_DIR}/skills
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE ${XO_ADDON_DIR}/LICENSE
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/addon-logo.png ${XO_ADDON_DIR}/addon-logo.png
    COMMENT "Copying the agent skill and addon assets into ${XO_ADDON_DIR}")
# `xo skill` reads the skill from there, so a build of only `xo` must have it.
if(XO_BUILD_CLI)
    add_dependencies(xo xo_skills)
endif()
if(XO_BUILD_EXTENSION)
    add_dependencies(xo_extension xo_skills)
endif()

# ---------------------------------------------------------------------------
if(XO_BUILD_TESTS)
    enable_testing()
    file(GLOB XO_UNIT_TESTS CONFIGURE_DEPENDS tests/unit/*.cpp)
    add_executable(xo_unit_tests ${XO_UNIT_TESTS} extension/xo_server.cpp)
    target_include_directories(xo_unit_tests PRIVATE extension)
    target_include_directories(xo_unit_tests SYSTEM PRIVATE ${XO_THIRD_PARTY}/doctest)
    target_compile_definitions(xo_unit_tests PRIVATE XO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(xo_unit_tests PRIVATE xo_codemode quickjs)
    if(MSVC)
        target_link_options(xo_unit_tests PRIVATE /STACK:8388608)
    endif()
    add_test(NAME unit COMMAND xo_unit_tests)
endif()
