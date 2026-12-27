cmake_minimum_required(VERSION 3.24)
project(foo_quark LANGUAGES C CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "Use an x64 MSVC toolchain.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(FOOBAR_SDK "${CMAKE_SOURCE_DIR}/.local/sdk-2026-12-03" CACHE PATH "Extracted foobar2000 SDK")
set(FOO_QUARK_DEPS "${CMAKE_SOURCE_DIR}/.local/deps" CACHE PATH "Prepared dependency directory")

foreach(required IN ITEMS
    "${FOOBAR_SDK}/foobar2000/SDK/foobar2000_SDK.vcxproj"
    "${FOO_QUARK_DEPS}/sqlite/sqlite3.c"
    "${FOO_QUARK_DEPS}/include/nlohmann/json.hpp"
)
    if(NOT EXISTS "${required}")
        message(FATAL_ERROR "Missing dependency ${required}. Run scripts/setup-dev.ps1.")
    endif()
endforeach()

add_compile_options(/utf-8 "$<$<COMPILE_LANGUAGE:CXX>:/permissive-;/Zc:__cplusplus;/EHsc>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS)

function(add_sdk_library target folder project_file)
    file(READ "${folder}/${project_file}" project_xml)
    string(REGEX MATCHALL "<ClCompile Include=\"[^\"]+\"" entries "${project_xml}")
    foreach(entry IN LISTS entries)
        string(REGEX REPLACE "<ClCompile Include=\"([^\"]+)\"" "\\1" source "${entry}")
        string(REPLACE "\\" "/" source "${source}")
        list(APPEND sources "${folder}/${source}")
    endforeach()
    add_library(${target} STATIC ${sources})
    target_include_directories(${target} PUBLIC "${FOOBAR_SDK}" "${FOOBAR_SDK}/foobar2000")
endfunction()

add_sdk_library(fb2k_pfc "${FOOBAR_SDK}/pfc" pfc.vcxproj)
add_sdk_library(fb2k_sdk "${FOOBAR_SDK}/foobar2000/SDK" foobar2000_SDK.vcxproj)
target_link_libraries(fb2k_sdk PUBLIC fb2k_pfc "${FOOBAR_SDK}/foobar2000/shared/shared-x64.lib")

add_library(quark_sqlite STATIC "${FOO_QUARK_DEPS}/sqlite/sqlite3.c")
target_include_directories(quark_sqlite PUBLIC "${FOO_QUARK_DEPS}/sqlite")
target_compile_definitions(quark_sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_THREADSAFE=1)

function(add_foobar_component target)
    add_library(${target} SHARED ${ARGN}
        "${FOOBAR_SDK}/foobar2000/foobar2000_component_client/component_client.cpp")
    target_link_libraries(${target} PRIVATE fb2k_sdk
        advapi32 bcrypt comctl32 comdlg32 crypt32 gdi32 ole32 shell32 shlwapi
        normaliz user32 uxtheme windowscodecs winhttp winmm ws2_32)
    set_target_properties(${target} PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endfunction()

file(GLOB_RECURSE component_sources CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
add_foobar_component(foo_quark ${component_sources})
target_include_directories(foo_quark PRIVATE "${CMAKE_SOURCE_DIR}/src" "${FOO_QUARK_DEPS}/include")
target_link_libraries(foo_quark PRIVATE quark_sqlite)

add_foobar_component(foo_quark_sdk_smoke EXCLUDE_FROM_ALL tests/phase1/component.cpp)

include(CTest)
if(BUILD_TESTING)
    set(FOO_QUARK_LEGACY_V4_SOURCE "" CACHE FILEPATH "Archived v4 library.cpp for isolated migration testing")
    if(FOO_QUARK_LEGACY_V4_SOURCE)
        add_executable(quark_schema_v4_probe tests/library_schema_probe.cpp "${FOO_QUARK_LEGACY_V4_SOURCE}")
        target_link_libraries(quark_schema_v4_probe PRIVATE quark_sqlite)
        add_executable(quark_schema_v5_probe tests/library_schema_probe.cpp src/library/library.cpp)
        target_include_directories(quark_schema_v5_probe PRIVATE "${FOO_QUARK_DEPS}/include")
        target_link_libraries(quark_schema_v5_probe PRIVATE quark_sqlite)
    endif()
    add_library(quark_transport_for_tests STATIC src/quark/client.cpp src/quark/vault.cpp src/quark/winhttp.cpp)
    target_include_directories(quark_transport_for_tests PUBLIC src "${FOO_QUARK_DEPS}/include")
    target_link_libraries(quark_transport_for_tests PUBLIC bcrypt crypt32 user32 winhttp)

    add_executable(quark_library_test tests/library_test.cpp src/library/library.cpp)
    target_include_directories(quark_library_test PRIVATE src "${FOO_QUARK_DEPS}/include")
    target_link_libraries(quark_library_test PRIVATE quark_sqlite)
    add_test(NAME library COMMAND quark_library_test)

    add_executable(quark_cache_test tests/audio_cache_test.cpp src/audio_cache.cpp)
    target_link_libraries(quark_cache_test PRIVATE quark_transport_for_tests)
    add_test(NAME audio_cache COMMAND quark_cache_test)

    add_executable(quark_transport_test tests/quark_client_test.cpp)
    target_link_libraries(quark_transport_test PRIVATE quark_transport_for_tests)
    add_test(NAME transport COMMAND quark_transport_test "${CMAKE_BINARY_DIR}/transport-test-profile")

    add_executable(quark_music_download_probe EXCLUDE_FROM_ALL tests/music_download_probe.cpp
        src/music_download.cpp src/audio_cache.cpp src/quark/client.cpp src/quark/vault.cpp src/quark/winhttp.cpp)
    target_include_directories(quark_music_download_probe PRIVATE src "${FOO_QUARK_DEPS}/include")
    target_compile_definitions(quark_music_download_probe PRIVATE FOO_QUARK_LOOPBACK_TEST)
    target_link_libraries(quark_music_download_probe PRIVATE bcrypt crypt32 user32 winhttp)

    add_executable(quark_cue_test tests/cue_text_test.cpp src/cue_text.cpp src/library/library.cpp)
    target_include_directories(quark_cue_test PRIVATE src "${FOO_QUARK_DEPS}/include")
    target_link_libraries(quark_cue_test PRIVATE quark_sqlite normaliz)
    add_test(NAME cue_text COMMAND quark_cue_test)

    add_executable(quark_catalog_test tests/catalog_repair_test.cpp src/catalog_repair.cpp)
    target_include_directories(quark_catalog_test PRIVATE src)
    add_test(NAME catalog_repair COMMAND quark_catalog_test)

    add_executable(quark_foobox_fixture EXCLUDE_FROM_ALL tests/foobox_fixture.cpp src/library/library.cpp)
    target_include_directories(quark_foobox_fixture PRIVATE src "${FOO_QUARK_DEPS}/include")
    target_link_libraries(quark_foobox_fixture PRIVATE quark_sqlite)

    add_foobar_component(foo_quark_cue_probe EXCLUDE_FROM_ALL tests/metadata/component.cpp src/metadata.cpp)
    target_include_directories(foo_quark_cue_probe PRIVATE src)

    add_foobar_component(foo_quark_integration EXCLUDE_FROM_ALL ${component_sources} tests/integration/component.cpp)
    target_include_directories(foo_quark_integration PRIVATE src "${FOO_QUARK_DEPS}/include")
    target_link_libraries(foo_quark_integration PRIVATE quark_sqlite)
    target_compile_definitions(foo_quark_integration PRIVATE FOO_QUARK_INTEGRATION_FIXTURE)
    set_target_properties(foo_quark_integration PROPERTIES OUTPUT_NAME foo_quark
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/integration"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/integration")
endif()
