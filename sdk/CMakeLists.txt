cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos_sdk C ASM)

add_library(gameos_sdk STATIC
  src/gameos_booter.c
  src/gameos_stubs.S
)

target_include_directories(gameos_sdk PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(gameos_sdk PRIVATE
  $<$<COMPILE_LANGUAGE:C>:-std=gnu11 -Wall -Wextra -O2>
)

target_link_libraries(gameos_sdk INTERFACE
  SceAppMgr_stub
  SceCommonDialog_stub_weak
  SceDisplay_stub
  SceGxm_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceSysmem_stub
)

add_library(GameOS::sdk ALIAS gameos_sdk)
