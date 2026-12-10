cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

if(NOT DEFINED GAMEOS_BUILD_DIR)
  get_filename_component(GAMEOS_BUILD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build" ABSOLUTE)
endif()

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wl,-q -Wall -Wextra -O2 -fno-inline")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -nostdlib")

add_executable(gameos gameos.c overlay.c crash.c)
target_link_libraries(gameos
  ${GAMEOS_BUILD_DIR}/kernel/stubs/stubs/libGameosStubsForKernel_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceProcessmgrForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceModulemgrForKernel_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceSysmemForKernel_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceSysmemForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libScePowerForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceThreadmgrForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceRtcForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceRegMgrForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceCtrlForDriver_365_stub.a
  ${GAMEOS_BUILD_DIR}/stubs_365/libSceDisplayForDriver_365_stub.a
  taihenForKernel_stub
  SceAppMgrForDriver_stub
  SceProcessmgrForDriver_stub
  SceThreadmgrForDriver_stub
  SceIofilemgrForDriver_stub
  ScePowerForDriver_stub
  SceSysclibForDriver_stub
)

vita_create_self(gameos.skprx gameos
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)
