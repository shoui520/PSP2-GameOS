cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos_booter_example C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/gameos_sdk)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wl,-q -Wall -Wextra -O2")

add_executable(gameos_booter_example main.c)

target_link_libraries(gameos_booter_example
  GameOS::sdk
  SceCtrl_stub
  SceKernelThreadMgr_stub
  SceProcessmgr_stub
)

vita_create_self(eboot.bin gameos_booter_example UNSAFE)
