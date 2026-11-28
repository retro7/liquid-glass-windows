cmake_minimum_required(VERSION 3.20)
project(liquidglass VERSION 1.2.0 LANGUAGES CXX)

# Liquid Glass for Windows - https://github.com/retro7/liquid-glass-windows - MIT License
#
# Targets:
#   liquidglass::liquidglass   static library (C++ API in liquidglass.h, C API in liquidglass_c.h)
#   liquidglass_shared         liquidglass.dll with the C API, for C#, Rust, Python...
#   liquidglass_demo           the demo app, LiquidGlass.exe          (LG_BUILD_DEMO, on when this is the top project)
#   minimal                    the smallest example   (LG_BUILD_EXAMPLES, same)
#
# Use it from your own CMake project:
#   add_subdirectory(liquid-glass-windows)          # or FetchContent
#   target_link_libraries(your_app PRIVATE liquidglass::liquidglass)

if(NOT WIN32)
    message(FATAL_ERROR "Liquid Glass needs Windows and Direct3D 11")
endif()

set(LG_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(LG_TOP_LEVEL ON)
endif()
option(LG_BUILD_DEMO "Build the LiquidGlass demo app" ${LG_TOP_LEVEL})
option(LG_BUILD_EXAMPLES "Build the C++ examples" ${LG_TOP_LEVEL})
option(LG_BUILD_SHARED "Build liquidglass.dll" ${LG_TOP_LEVEL})

set(LG_SOURCES
    lib/src/liquidglass.cpp
    lib/src/liquidglass_c.cpp
    lib/src/liquidglass_shaders.hlsl)  # embedded into liquidglass.cpp at compile time
set_source_files_properties(lib/src/liquidglass_shaders.hlsl PROPERTIES HEADER_FILE_ONLY ON)

function(lg_common target)
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    endif()
endfunction()

# --- static library
add_library(liquidglass STATIC ${LG_SOURCES})
add_library(liquidglass::liquidglass ALIAS liquidglass)
set_target_properties(liquidglass PROPERTIES OUTPUT_NAME liquidglass_static) # liquidglass.lib is the DLL's import library
target_include_directories(liquidglass PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/lib/include)
target_compile_definitions(liquidglass PUBLIC LG_STATIC)
target_link_libraries(liquidglass PUBLIC d3d11 dxgi d3dcompiler user32)
lg_common(liquidglass)

# --- DLL with the C API
if(LG_BUILD_SHARED)
    add_library(liquidglass_shared SHARED ${LG_SOURCES})
    set_target_properties(liquidglass_shared PROPERTIES OUTPUT_NAME liquidglass)
    target_include_directories(liquidglass_shared PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/lib/include)
    target_compile_definitions(liquidglass_shared PRIVATE LG_BUILD_DLL)
    target_link_libraries(liquidglass_shared PRIVATE d3d11 dxgi d3dcompiler user32)
    lg_common(liquidglass_shared)
endif()

# --- demo
if(LG_BUILD_DEMO)
    # (the target is not called LiquidGlass: build tools that ignore case would confuse it with liquidglass)
    add_executable(liquidglass_demo WIN32 demo/main.cpp demo/app.rc)
    set_target_properties(liquidglass_demo PROPERTIES OUTPUT_NAME LiquidGlass)
    set_source_files_properties(demo/app.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/demo/demo_shaders.hlsl)
    target_include_directories(liquidglass_demo PRIVATE demo)
    target_link_libraries(liquidglass_demo PRIVATE liquidglass d2d1 dwrite dcomp windowscodecs dwmapi dxguid shell32 ole32)
    target_compile_features(liquidglass_demo PRIVATE cxx_std_17)
    target_compile_definitions(liquidglass_demo PRIVATE UNICODE _UNICODE)
    if(MSVC)
        target_compile_options(liquidglass_demo PRIVATE /utf-8)
    endif()
endif()

# --- examples
if(LG_BUILD_EXAMPLES)
    add_executable(minimal WIN32 examples/cpp_minimal/main.cpp)
    target_link_libraries(minimal PRIVATE liquidglass)
    lg_common(minimal)
endif()
