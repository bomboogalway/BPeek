cmake_minimum_required(VERSION 3.20)
project(BPeek VERSION 2.0.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /EHsc /O2 /MT)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX)
else()
    add_compile_options(-Wall -Wextra -O2)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX)
endif()

set(COMMON_SOURCES
    src/common/inflate.cpp
    src/common/xmp_preview.cpp
    src/common/psd_decoder.cpp
    src/common/tiff_decoder.cpp
    src/common/creative_decoders.cpp
    src/common/svg_decoder.cpp
    src/common/image_decoder.cpp
    src/common/registry_helper.cpp
)

# 1. Native Explorer Thumbnail & Preview Handler COM DLL
add_library(PSDThumbnailHandler SHARED
    ${COMMON_SOURCES}
    src/handler/preview_window.cpp
    src/handler/thumbnail_provider.cpp
    src/handler/preview_handler.cpp
    src/handler/dllmain.cpp
    src/handler/handler.def
    src/handler/handler.rc
)
set_target_properties(PSDThumbnailHandler PROPERTIES
    PREFIX ""
    OUTPUT_NAME "PSDThumbnailHandler"
)
target_link_libraries(PSDThumbnailHandler PRIVATE
    gdiplus ole32 shell32 shlwapi gdi32 user32 advapi32 msimg32 dwmapi windowscodecs uuid
)
if(NOT MSVC)
    target_link_options(PSDThumbnailHandler PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# 2. Self-contained Setup, Control Center & Standalone Quick-Viewer EXE (embeds the DLL)
add_executable(BPeek WIN32
    ${COMMON_SOURCES}
    src/handler/preview_window.cpp
    src/setup/main.cpp
    src/setup/setup.rc
)
add_dependencies(BPeek PSDThumbnailHandler)
target_compile_definitions(BPeek PRIVATE
    BPEEK_EMBEDDED_DLL_PATH="$<TARGET_FILE:PSDThumbnailHandler>"
)
target_link_libraries(BPeek PRIVATE
    comctl32 comdlg32 gdiplus ole32 shell32 shlwapi gdi32 user32 advapi32 msimg32 dwmapi windowscodecs uuid
)
if(NOT MSVC)
    target_link_options(BPeek PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

# 3. Automated Decoder Test Suite
add_executable(bpeek_tests
    src/common/inflate.cpp
    src/common/xmp_preview.cpp
    src/common/psd_decoder.cpp
    src/common/tiff_decoder.cpp
    src/common/creative_decoders.cpp
    src/common/svg_decoder.cpp
    src/common/image_decoder.cpp
    tests/test_decoders.cpp
)
target_link_libraries(bpeek_tests PRIVATE gdiplus ole32 windowscodecs uuid)
if(NOT MSVC)
    target_link_options(bpeek_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
