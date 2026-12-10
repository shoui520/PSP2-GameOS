cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos_memtest C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wall -Wextra -O2")

add_executable(gameos_memtest main.c)
target_link_libraries(gameos_memtest
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  SceIofilemgr_stub
  SceSysmem_stub
  SceProcessmgr_stub
)

# Bundled directly under app0: inside GameOS.vpk (multi-eboot)
vita_create_self(memtest.self gameos_memtest UNSAFE)
