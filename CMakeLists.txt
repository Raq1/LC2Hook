cmake_minimum_required(VERSION 3.25)
project(LC2Hook LANGUAGES C CXX)

# LC2Hook: a mod menu for Lara Croft and the Temple of Osiris (LC2.exe, 32-bit). Configure for Win32:
#   cmake -S . -B build -G "Visual Studio 18 2026" -A Win32
# The game loads faultrep.dll (an import of LC2.exe) from its own folder first: ours passes ReportFault on to Windows'
# own and loads LC2Hook.asi beside it.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "LC2Hook is 32-bit: configure with -A Win32")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Every library is in third_party\ (Dear ImGui 1.92.2b, MinHook 1.3.4: ROTTRFramework's copies): no network needed.
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
set(MINHOOK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook")
add_library(minhook STATIC
  ${MINHOOK_DIR}/src/buffer.c
  ${MINHOOK_DIR}/src/hook.c
  ${MINHOOK_DIR}/src/trampoline.c
  ${MINHOOK_DIR}/src/hde/hde32.c
)
target_include_directories(minhook PUBLIC ${MINHOOK_DIR}/include)
target_include_directories(minhook PRIVATE ${MINHOOK_DIR}/src ${MINHOOK_DIR}/src/hde)
if(MSVC)
  target_compile_options(minhook PRIVATE /W0)
endif()

# faultrep.dll: the loader
add_library(faultrep SHARED bootstrap/faultrep_proxy.cpp bootstrap/faultrep.def)
set_target_properties(faultrep PROPERTIES OUTPUT_NAME "faultrep" PREFIX "" SUFFIX ".dll")
target_compile_definitions(faultrep PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
add_custom_command(TARGET faultrep POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:faultrep> ${CMAKE_SOURCE_DIR}/package/faultrep.dll)

# LC2Hook.asi
add_library(lc2hook SHARED
  src/dllmain.cpp
  src/log.cpp
  src/game.cpp
  src/settings.cpp
  src/features.cpp
  src/zones.cpp
  src/draw.cpp
  src/outfits.cpp
  src/birth.cpp
  src/rings.cpp
  src/gear.cpp
  src/ragdoll.cpp
  src/render.cpp
  src/character.cpp
  src/farprobe.cpp
  src/behind_camera.cpp
  src/wireframe.cpp
  src/lightcapture.cpp
  src/probe.cpp
  src/overlay.cpp
  src/ui.cpp
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
  ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)
set_target_properties(lc2hook PROPERTIES OUTPUT_NAME "LC2Hook" PREFIX "" SUFFIX ".asi")
target_include_directories(lc2hook PRIVATE src ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(lc2hook PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  target_compile_options(lc2hook PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W3 /EHsc /permissive- /utf-8>)
endif()
target_link_libraries(lc2hook PRIVATE minhook d3d11 dxgi)
add_custom_command(TARGET lc2hook POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:lc2hook> ${CMAKE_SOURCE_DIR}/package/LC2Hook.asi)
