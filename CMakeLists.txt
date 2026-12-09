cmake_minimum_required(VERSION 3.20)
project(CppAutoPatcher VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # Static CRT (/MT) so AutoPatcher.exe runs standalone on any Windows PC without VC++ Redistributable
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/W4 /utf-8 /EHsc)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# Core shared library (hashing, manifest, JSON, WinHTTP, GitHub release resolver, patch engine)
add_library(patcher_core STATIC
    src/config.cpp
    src/crclist_builder.cpp
    src/diag_logger.cpp
    src/hash_utils.cpp
    src/i18n.cpp
    src/json_mini.cpp
    src/manifest.cpp
    src/http_client.cpp
    src/github_release.cpp
    src/patch_engine.cpp
)

target_include_directories(patcher_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(patcher_core PUBLIC
    winhttp
    bcrypt
    shlwapi
    dnsapi
    ws2_32
)

# WebView2 (varsa NuGet onbelleginden statik bagla -> tek .exe korunur)
set(WEBVIEW2_NATIVE_DIR "" CACHE PATH "Path to Microsoft.Web.WebView2 build/native directory")
if(NOT WEBVIEW2_NATIVE_DIR)
    file(GLOB _WV2_CANDIDATES "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*/build/native")
    if(_WV2_CANDIDATES)
        list(SORT _WV2_CANDIDATES)
        list(REVERSE _WV2_CANDIDATES)
        list(GET _WV2_CANDIDATES 0 WEBVIEW2_NATIVE_DIR)
    endif()
endif()

# Main GUI Autopatcher executable
add_executable(AutoPatcher WIN32
    src/main_gui.cpp
    src/gui_window.cpp
    src/news_webview.cpp
    src/settings_dialog.cpp
    src/app_manifest.xml
    src/resources.rc
)

target_link_libraries(AutoPatcher PRIVATE
    patcher_core
    gdiplus
    dwmapi
    comctl32
    ole32
    shell32
    shlwapi
    uxtheme
    version
)

if(WEBVIEW2_NATIVE_DIR AND EXISTS "${WEBVIEW2_NATIVE_DIR}/include/WebView2.h")
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(_WV2_ARCH "x64")
    else()
        set(_WV2_ARCH "x86")
    endif()
    set(_WV2_LIB "${WEBVIEW2_NATIVE_DIR}/${_WV2_ARCH}/WebView2LoaderStatic.lib")
    if(EXISTS "${_WV2_LIB}")
        message(STATUS "WebView2 static SDK found: ${WEBVIEW2_NATIVE_DIR}")
        target_include_directories(AutoPatcher PRIVATE "${WEBVIEW2_NATIVE_DIR}/include")
        target_compile_definitions(AutoPatcher PRIVATE PATCHER_HAS_WEBVIEW2=1)
        target_link_libraries(AutoPatcher PRIVATE "${_WV2_LIB}" advapi32)
    endif()
endif()

set_target_properties(AutoPatcher PROPERTIES
    OUTPUT_NAME "AutoPatcher"
)

# Companion CLI tool to generate crclist.txt from a directory
add_executable(CrclistGen
    src/crclist_gen_main.cpp
)

target_link_libraries(CrclistGen PRIVATE
    patcher_core
)

# Companion GUI tool to pick a folder and generate crclist.txt
add_executable(CrclistGenerator WIN32
    src/crclist_gen_gui.cpp
    src/app_manifest.xml
    src/resources.rc
)

target_link_libraries(CrclistGenerator PRIVATE
    patcher_core
    comctl32
    dwmapi
    ole32
    shell32
    uuid
    uxtheme
)

# Automated tests
enable_testing()
add_executable(PatcherTests
    tests/test_main.cpp
)

target_link_libraries(PatcherTests PRIVATE
    patcher_core
    ws2_32
)

add_test(NAME PatcherCoreTests COMMAND PatcherTests)
