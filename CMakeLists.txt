cmake_minimum_required(VERSION 3.20)
project(hardwar_rt VERSION 0.2.0 LANGUAGES CXX RC)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Hardwar is a 32-bit game: build with the x86 toolchain (see build.ps1).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# static CRT: the game folder gets no dependency on a Visual C++ redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

add_compile_options(/W3 /EHsc /utf-8 /Zc:__cplusplus)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS DIRECTINPUT_VERSION=0x0800 DIRECT3D_VERSION=0x0700)

# Every binary carries a version resource with ProductName "Hardwar Reset". The install and
# uninstall steps use it to tell our files from anything else in the game folder.
set(HWRT_VERSION ${PROJECT_VERSION})
string(REPLACE "." "," HWRT_VERSION_COMMA ${PROJECT_VERSION})
function(hwrt_version_resource target filename description filetype)
    set(HWRT_RC_NAME ${target})
    set(HWRT_RC_FILENAME ${filename})
    set(HWRT_RC_DESCRIPTION ${description})
    set(HWRT_RC_FILETYPE ${filetype})
    configure_file(${CMAKE_SOURCE_DIR}/src/common/version.rc.in ${CMAKE_BINARY_DIR}/gen/${target}_version.rc @ONLY)
    target_sources(${target} PRIVATE ${CMAKE_BINARY_DIR}/gen/${target}_version.rc)
endfunction()

# ---- common ------------------------------------------------------------------
add_library(hwrt_common STATIC
    src/common/log.cpp
    src/common/config.cpp
    src/common/png.cpp
)
target_include_directories(hwrt_common PUBLIC src)

# ---- shaders -------------------------------------------------------------------
# Compiled at build time with the Windows SDK shader compiler and embedded as byte arrays.
find_program(HWRT_FXC fxc REQUIRED)
set(HWRT_SHADER_DIR ${CMAKE_SOURCE_DIR}/src/runtime/gfx/shaders)
set(HWRT_SHADER_OUT ${CMAKE_BINARY_DIR}/gen/shaders)
file(MAKE_DIRECTORY ${HWRT_SHADER_OUT})
set(HWRT_SHADER_HEADERS)
function(hwrt_shader name profile)
    add_custom_command(
        OUTPUT ${HWRT_SHADER_OUT}/${name}.h
        COMMAND ${HWRT_FXC} /nologo /T ${profile} /E main /O3 /Vn g_${name} /Fh ${HWRT_SHADER_OUT}/${name}.h ${HWRT_SHADER_DIR}/${name}.hlsl
        DEPENDS ${HWRT_SHADER_DIR}/${name}.hlsl ${HWRT_SHADER_DIR}/scene.hlsli ${HWRT_SHADER_DIR}/post.hlsli ${HWRT_SHADER_DIR}/lin_ps.hlsl
        COMMENT "Compiling shader ${name}"
        VERBATIM)
    set(HWRT_SHADER_HEADERS ${HWRT_SHADER_HEADERS} ${HWRT_SHADER_OUT}/${name}.h PARENT_SCOPE)
endfunction()
hwrt_shader(scene_vs vs_4_0)
hwrt_shader(scene_ps ps_4_0)
hwrt_shader(quad_vs vs_4_0)
hwrt_shader(overlay_ps ps_4_0)
hwrt_shader(overlay_scaled_ps ps_4_0)
hwrt_shader(present_ps ps_4_0)
hwrt_shader(prep_ps ps_4_0)
hwrt_shader(lin_ps ps_4_0)
hwrt_shader(lin_ms_ps ps_4_1)   # reads a multisampled depth buffer, which takes Direct3D 10.1 hardware
hwrt_shader(ao_ps ps_4_0)
hwrt_shader(ao_blur_ps ps_4_0)
hwrt_shader(bloom_ps ps_4_0)
hwrt_shader(final_ps ps_4_0)

# ---- runtime: dinput8.dll ----------------------------------------------------
# One DLL holds everything. The game imports DINPUT8.dll, so it is loaded before WinMain;
# it then redirects the game's LoadLibrary("DDRAW.DLL") to itself (see runtime/boot/iat.cpp).
file(GLOB_RECURSE HWRT_RUNTIME_SOURCES CONFIGURE_DEPENDS src/runtime/*.cpp src/runtime/*.h)
add_library(hwrt SHARED ${HWRT_RUNTIME_SOURCES} ${HWRT_SHADER_HEADERS} src/runtime/exports.def)
set_target_properties(hwrt PROPERTIES OUTPUT_NAME dinput8 PREFIX "" ARCHIVE_OUTPUT_NAME hwrt_imp)
target_include_directories(hwrt PRIVATE src src/runtime ${CMAKE_BINARY_DIR}/gen)
target_link_libraries(hwrt PRIVATE hwrt_common dxguid d3d11 dxgi user32 gdi32 advapi32 ole32 windowscodecs winmm shcore)
target_link_options(hwrt PRIVATE /SAFESEH:NO)
hwrt_version_resource(hwrt dinput8.dll "Hardwar Reset: renderer, input and patches" VFT_DLL)

# ---- dplayx.dll ---------------------------------------------------------------
# Stands in for the DirectPlay import so the game starts when the Windows DirectPlay feature is
# not installed; passes through to the real one when it is (see src/dplaystub/dplayx.cpp).
add_library(hwrt_dplay SHARED src/dplaystub/dplayx.cpp src/dplaystub/dplayx.def)
set_target_properties(hwrt_dplay PROPERTIES OUTPUT_NAME dplayx PREFIX "" ARCHIVE_OUTPUT_NAME hwrt_dplay_imp)
hwrt_version_resource(hwrt_dplay dplayx.dll "Hardwar Reset: DirectPlay pass-through" VFT_DLL)

# ---- HardwarReset.exe -------------------------------------------------------
# Settings and Play, drawn with Direct2D; usable with mouse, keyboard or an Xbox controller.
add_executable(hwrt_launcher WIN32 src/launcher/app.cpp src/launcher/pages.cpp src/launcher/model.cpp
    src/launcher/app.h src/launcher/model.h src/launcher/resource.h src/common/padmap.h src/launcher/launcher.manifest
    src/launcher/launcher.rc)
set_source_files_properties(src/launcher/launcher.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/config/hardwar-reset.default.ini;${CMAKE_SOURCE_DIR}/src/launcher/app.ico")
set_target_properties(hwrt_launcher PROPERTIES OUTPUT_NAME HardwarReset)
target_include_directories(hwrt_launcher PRIVATE src)
target_compile_definitions(hwrt_launcher PRIVATE UNICODE _UNICODE)
target_link_libraries(hwrt_launcher PRIVATE hwrt_common d2d1 dwrite user32 gdi32 shell32 advapi32 version shlwapi ole32 windowscodecs)
hwrt_version_resource(hwrt_launcher HardwarReset.exe "Hardwar Reset" VFT_APP)
