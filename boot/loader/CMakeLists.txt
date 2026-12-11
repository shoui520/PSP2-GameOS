cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos_loader C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wl,-q -Wall -Wextra -O2 -fno-inline")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -nostdlib")

add_executable(gameos_loader gameos_loader.c)

target_link_libraries(gameos_loader
  taihenForKernel_stub
  SceModulemgrForDriver_stub
  SceSblAIMgrForDriver_stub
  SceSysmemForDriver_stub
  SceSysrootForDriver_stub
  SceSysrootForKernel_stub
  SceSysclibForDriver_stub
  SceIofilemgrForDriver_stub
  ScePowerForDriver_stub
  SceCpuForDriver_stub
  SceThreadmgrForDriver_stub
)

vita_create_self(gameos_loader.skprx gameos_loader
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)

vita_create_stubs(stubs gameos_loader ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml KERNEL)
