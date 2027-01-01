cmake_minimum_required(VERSION 3.20)
project(hardwar_rt VERSION 0.3.0 LANGUAGES CXX RC)

# Two builds are made from this one file (build.ps1 runs both):
#   32-bit: what is loaded into the game (Hardwar is a 32-bit program) and the launcher;
#   64-bit: the render helper, which holds the renderer where graphics drivers offer what they
#           keep for 64-bit programs (see src/runtime/gfx/render_stream.h).
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(HWRT_X64 ON)
else()
    set(HWRT_X64 OFF)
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
    src/common/gamedata.cpp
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

if(HWRT_X64)

# ---- Vulkan shaders (64-bit only) --------------------------------------------
# The render helper's Vulkan renderer uses the same HLSL sources, compiled to SPIR-V by
# Microsoft's DirectX Shader Compiler. The dxc.exe that comes with the Windows SDK cannot write
# SPIR-V, so it is never looked for on the path: the compiler's own release is expected in
# local/tools/dxc (see README.md, Building). Without it the helper is built with the
# Direct3D 11 renderer only, unless HWRT_REQUIRE_VULKAN says that is an error.
set(HWRT_DXC "${CMAKE_SOURCE_DIR}/local/tools/dxc/dxc.exe" CACHE FILEPATH "DirectX Shader Compiler that can write SPIR-V")
option(HWRT_REQUIRE_VULKAN "Stop if the Vulkan renderer cannot be built" OFF)
set(HWRT_VK_SOURCES)
set(HWRT_VK_SHADER_HEADERS)
if(EXISTS "${HWRT_DXC}")
    set(HWRT_VULKAN ON)
    set(HWRT_VK_SHADER_OUT ${CMAKE_BINARY_DIR}/gen/shaders_vk)
    file(MAKE_DIRECTORY ${HWRT_VK_SHADER_OUT})
    # HLSL keeps constants, textures and samplers in separate lists (registers b, t, s); Vulkan has
    # one list of numbers. Vertex shaders' constants stay at 0, pixel shaders' go to 1 (the two
    # stages read different blocks when a rectangle is drawn), textures to 8 and up, samplers to 16.
    function(hwrt_vk_shader name profile constants_at)
        add_custom_command(
            OUTPUT ${HWRT_VK_SHADER_OUT}/${name}.h
            COMMAND ${HWRT_DXC} -nologo -spirv -fspv-target-env=vulkan1.1 -fvk-use-dx-layout
                    -fvk-b-shift ${constants_at} 0 -fvk-t-shift 8 0 -fvk-s-shift 16 0
                    -D HWRT_VULKAN=1 -T ${profile} -E main -O3 -Vn g_vk_${name} -Fh ${HWRT_VK_SHADER_OUT}/${name}.h ${HWRT_SHADER_DIR}/${name}.hlsl
            DEPENDS ${HWRT_SHADER_DIR}/${name}.hlsl ${HWRT_SHADER_DIR}/scene.hlsli ${HWRT_SHADER_DIR}/post.hlsli ${HWRT_SHADER_DIR}/lin_ps.hlsl
            COMMENT "Compiling shader ${name} for Vulkan"
            VERBATIM)
        set(HWRT_VK_SHADER_HEADERS ${HWRT_VK_SHADER_HEADERS} ${HWRT_VK_SHADER_OUT}/${name}.h PARENT_SCOPE)
    endfunction()
    hwrt_vk_shader(scene_vs vs_6_0 0)
    hwrt_vk_shader(quad_vs vs_6_0 0)
    foreach(ps scene_ps overlay_ps overlay_scaled_ps present_ps prep_ps lin_ps lin_ms_ps ao_ps ao_blur_ps bloom_ps final_ps)
        hwrt_vk_shader(${ps} ps_6_0 1)
    endforeach()
    # The ray-traced picture's shaders are the Vulkan renderer's own (src/render/vk/shaders). Those
    # that draw a rectangle from pictures follow the layout above; the two that trace rays name
    # their own places and need the newer SPIR-V that ray queries are part of.
    set(HWRT_VK_RAY_SHADER_DIR ${CMAKE_SOURCE_DIR}/src/render/vk/shaders)
    function(hwrt_vk_ray_shader name profile)
        if(ARGN)
            set(layout -fspv-target-env=vulkan1.1 -fvk-b-shift ${ARGN} 0 -fvk-t-shift 8 0 -fvk-s-shift 16 0)
        else()
            set(layout -fspv-target-env=vulkan1.2)
        endif()
        add_custom_command(
            OUTPUT ${HWRT_VK_SHADER_OUT}/${name}.h
            COMMAND ${HWRT_DXC} -nologo -spirv -fvk-use-dx-layout ${layout}
                    -D HWRT_VULKAN=1 -T ${profile} -E main -O3 -Vn g_vk_${name} -Fh ${HWRT_VK_SHADER_OUT}/${name}.h ${HWRT_VK_RAY_SHADER_DIR}/${name}.hlsl
            DEPENDS ${HWRT_VK_RAY_SHADER_DIR}/${name}.hlsl ${HWRT_VK_RAY_SHADER_DIR}/relight_common.hlsli ${HWRT_VK_RAY_SHADER_DIR}/relight_frame.hlsli
            COMMENT "Compiling shader ${name} for Vulkan"
            VERBATIM)
        set(HWRT_VK_SHADER_HEADERS ${HWRT_VK_SHADER_HEADERS} ${HWRT_VK_SHADER_OUT}/${name}.h PARENT_SCOPE)
    endfunction()
    hwrt_vk_ray_shader(rt_vs vs_6_0)
    hwrt_vk_ray_shader(relight_ps ps_6_5)
    hwrt_vk_ray_shader(relight_bounce_ps ps_6_5)
    hwrt_vk_ray_shader(relight_settle_ps ps_6_0)
    hwrt_vk_ray_shader(relight_smooth_ps ps_6_0)
    hwrt_vk_ray_shader(relight_join_ps ps_6_0)
    hwrt_vk_ray_shader(relight_air_ps ps_6_5)
    hwrt_vk_ray_shader(relight_out_ps ps_6_0)
    hwrt_vk_ray_shader(relight_meter_ps ps_6_0 1)
    hwrt_vk_ray_shader(relight_adapt_ps ps_6_0 1)
    set(HWRT_VK_SOURCES src/render/vk/vk_api.cpp src/render/vk/vk_api.h src/render/vk/vk_renderer.cpp src/render/vk/vk_renderer.h
        src/render/vk/vk_draw.cpp src/render/vk/vk_picture.cpp src/render/vk/vk_rays.cpp src/render/vk/cloud_pattern.cpp src/render/vk/cloud_pattern.h src/runtime/gfx/ray_scene.h)
elseif(HWRT_REQUIRE_VULKAN)
    message(FATAL_ERROR "The Vulkan renderer cannot be built: ${HWRT_DXC} is not there")
else()
    set(HWRT_VULKAN OFF)
    message(WARNING "No shader compiler for Vulkan at ${HWRT_DXC}: the render helper is built without its Vulkan renderer")
endif()

# ---- HardwarResetRender.exe (64-bit) ------------------------------------------
# The render helper: carries out the game's drawing, which the runtime sends it as commands.
# The Direct3D 11 renderer is the same source as in the runtime; the Vulkan one is the helper's own.
add_executable(hwrt_render src/render/main.cpp src/render/player.cpp src/render/player.h src/render/scene_view.cpp src/render/scene_view.h src/render/scene_relight.cpp
    src/runtime/gfx/d3d11_backend.cpp src/runtime/gfx/backend.h src/runtime/gfx/picture_shared.h src/runtime/gfx/render_stream.h ${HWRT_SHADER_HEADERS}
    ${HWRT_VK_SOURCES} ${HWRT_VK_SHADER_HEADERS})
set_target_properties(hwrt_render PROPERTIES OUTPUT_NAME HardwarResetRender)
target_include_directories(hwrt_render PRIVATE src src/runtime src/render ${CMAKE_BINARY_DIR}/gen)
if(HWRT_VULKAN)
    target_compile_definitions(hwrt_render PRIVATE HWRT_VULKAN)
    target_include_directories(hwrt_render PRIVATE third_party/vulkan)   # the Khronos headers; the functions come from the system at run time
endif()
target_link_libraries(hwrt_render PRIVATE hwrt_common dxguid d3d11 dxgi user32 gdi32 advapi32 ole32 windowscodecs)
hwrt_version_resource(hwrt_render HardwarResetRender.exe "Hardwar Reset: render helper" VFT_APP)

else()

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

endif()
