# PaperLite PDF preview handler for Outlook and File Explorer (Windows only).
#   cmake -S shell/PreviewHandler -B build/preview-x64 -A x64
#   cmake --build build/preview-x64 --config Release
# Build with -A Win32 as well: 32-bit Office looks for 32-bit previewers.
cmake_minimum_required(VERSION 3.21)
project(PaperLitePreview LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# static C++ runtime: no Visual C++ Redistributable needed on users' PCs
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(PaperLitePreview SHARED
    src/dllmain.cpp
    src/PdfPreviewHandler.cpp
    src/PaperLitePreview.def)
target_compile_definitions(PaperLitePreview PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(PaperLitePreview PRIVATE /W4 /EHsc /permissive- /bigobj /utf-8)
target_link_libraries(PaperLitePreview PRIVATE windowsapp shlwapi ole32 user32 gdi32 advapi32)

# Test program: loads the handler the way Outlook does and checks it renders.
add_executable(preview_smoke test/preview_smoke.cpp)
target_compile_definitions(preview_smoke PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(preview_smoke PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(preview_smoke PRIVATE ole32 shlwapi user32 gdi32)
