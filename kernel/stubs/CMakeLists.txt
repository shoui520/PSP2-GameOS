cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos_stubs C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

if(NOT DEFINED GAMEOS_BUILD_DIR)
  get_filename_component(GAMEOS_BUILD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build" ABSOLUTE)
endif()

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wl,-q -Wall -Wextra -Os -fno-inline")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -nostdlib")

add_executable(gameos_stubs gameos_stubs.c)
target_link_libraries(gameos_stubs
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceSysrootForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceSysmemForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceModulemgrForKernel_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceThreadmgrForDriver_365_stub.a
)

set(VITA_ELF_CREATE_FLAGS "-n")

vita_create_self(gameos_stubs.skprx gameos_stubs
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)

vita_create_stubs(stubs gameos_stubs ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml KERNEL)
