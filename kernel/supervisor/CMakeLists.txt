cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos C ASM)
include("${VITASDK}/share/vita.cmake" REQUIRED)

if(NOT DEFINED GAMEOS_BUILD_DIR)
  get_filename_component(GAMEOS_BUILD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build" ABSOLUTE)
endif()
if(NOT DEFINED GAMEOS_FW)
  set(GAMEOS_FW "365")
endif()

set(STUBS_DIR "${GAMEOS_BUILD_DIR}/stubs_${GAMEOS_FW}")
if(GAMEOS_FW STREQUAL "360")
  set(STUB_SFX "")
else()
  set(STUB_SFX "_${GAMEOS_FW}")
endif()
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wl,-q -Wall -Wextra -O2 -fno-inline -DGAMEOS_BUILD_FW_${GAMEOS_FW}")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -nostdlib")

add_executable(gameos gameos.c overlay.c crash.c savestate.c savestate_resume.S)
target_link_libraries(gameos
  ${GAMEOS_BUILD_DIR}/kernel/stubs_${GAMEOS_FW}/stubs/libGameosStubsForKernel_stub.a
  ${STUBS_DIR}/libSceProcessmgrForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceModulemgrForKernel${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceSysmemForKernel${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceSysmemForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceCpuForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceSblAIMgrForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceSysrootForKernel${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceKernelSuspendForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceIofilemgrForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libScePowerForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceThreadmgrForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceRtcForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceRegMgrForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceCtrlForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceTouchForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceSysconForDriver${STUB_SFX}_stub.a
  ${STUBS_DIR}/libSceDisplayForDriver${STUB_SFX}_stub.a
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
