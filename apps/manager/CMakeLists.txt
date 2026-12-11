cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK (PAF-enabled VitaSDK) or pass -DCMAKE_TOOLCHAIN_FILE=...")
  endif()
endif()

project(gameos_manager C CXX ASM)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "GameOS")
set(VITA_TITLEID  "GMOS00000")
set(VITA_VERSION  "01.00")

set(CMAKE_C_FLAGS   "${CMAKE_C_FLAGS} -Wl,-q -Wall -O2 -fno-builtin -fshort-wchar")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-rtti -fno-exceptions -Wl,-q -Wall -O2 -fno-builtin -fshort-wchar -Wno-unused-function -Wno-sign-compare")

# SceShell authid (0x2800000000000001) grants SCE_SYSMODULE_INTERNAL_PAF,
# SCE_SYSMODULE_INTERNAL_COMMON_GUI_DIALOG, and ux0:app/, ux0:appmeta/,
# ur0:gameos/, ur0:tai/ filesystem access.
set(VITA_MAKE_FSELF_FLAGS "${VITA_MAKE_FSELF_FLAGS} -a 0x2800000000000001")

if(NOT DEFINED GAMEOS_ROOT)
  get_filename_component(GAMEOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
endif()
if(NOT DEFINED GAMEOS_BUILD_DIR)
  set(GAMEOS_BUILD_DIR "${GAMEOS_ROOT}/build")
endif()
if(NOT DEFINED CXML_TOOL OR CXML_TOOL STREQUAL "")
  if(DEFINED ENV{CXML_TOOL} AND NOT "$ENV{CXML_TOOL}" STREQUAL "")
    set(CXML_TOOL "$ENV{CXML_TOOL}")
  else()
    find_program(CXML_TOOL psp2cxml-tool REQUIRED)
  endif()
endif()

set(SRC_RES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resource")
set(OUT_RES_DIR "${CMAKE_CURRENT_BINARY_DIR}/resource")
file(MAKE_DIRECTORY "${OUT_RES_DIR}")

# Extract and recolor NPXS10015 assets from FW_DIR, then compile gameos_plugin.rco
add_custom_command(
  OUTPUT
    ${OUT_RES_DIR}/gameos_plugin.rco
    ${OUT_RES_DIR}/livearea/icon0.png
    ${OUT_RES_DIR}/livearea/bg0.png
    ${OUT_RES_DIR}/livearea/default_gate.png
    ${OUT_RES_DIR}/livearea/template.xml
  COMMAND ${CMAKE_COMMAND} -E make_directory ${OUT_RES_DIR}
  COMMAND python3 ${SRC_RES_DIR}/gen_assets.py ${SRC_RES_DIR} ${OUT_RES_DIR}
  COMMAND ${CXML_TOOL} ./gameos_plugin.xml
  WORKING_DIRECTORY ${OUT_RES_DIR}
  DEPENDS
    ${SRC_RES_DIR}/gen_assets.py
    ${SRC_RES_DIR}/gameos_plugin.xml
    ${SRC_RES_DIR}/tex_bg.png
    ${SRC_RES_DIR}/bg0.png
  COMMENT "Generating GameOS UI assets and compiling gameos_plugin.rco"
)
add_custom_target(gameos_rco ALL DEPENDS ${OUT_RES_DIR}/gameos_plugin.rco)

# Content-hashed payload stamp (covers both 3.60-CEX and 3.65-CEX payloads)
set(STAMP_INPUTS
  ${GAMEOS_BUILD_DIR}/boot/loader/gameos_loader.skprx
  ${GAMEOS_ROOT}/config/psp2config.txt
  ${GAMEOS_ROOT}/config/psp2cfg_n.txt
  ${GAMEOS_BUILD_DIR}/kernel/net_ps_stub/net_ps_stub.skprx
)
foreach(FW 360 365)
  list(APPEND STAMP_INPUTS
    ${GAMEOS_BUILD_DIR}/patched_${FW}/nsbl.bin
    ${GAMEOS_BUILD_DIR}/patched_${FW}/nsbl_net.bin
    ${GAMEOS_BUILD_DIR}/patched_${FW}/boot_bundle.bin
    ${GAMEOS_BUILD_DIR}/patched_${FW}/boot_bundle_venezia.bin
    ${GAMEOS_BUILD_DIR}/patched_${FW}/boot_bundle_net.bin
    ${GAMEOS_BUILD_DIR}/patched_${FW}/boot_bundle_venezia_net.bin
    ${GAMEOS_BUILD_DIR}/patched_${FW}/appmgr.skprx
    ${GAMEOS_BUILD_DIR}/kernel/supervisor_${FW}/gameos.skprx
    ${GAMEOS_BUILD_DIR}/kernel/stubs_${FW}/gameos_stubs.skprx
    ${GAMEOS_BUILD_DIR}/patched_${FW}/kd/av_config.skprx
    ${GAMEOS_BUILD_DIR}/patched_${FW}/kd/power.skprx
    ${GAMEOS_BUILD_DIR}/patched_${FW}/kd/net_ps.skprx
    ${GAMEOS_BUILD_DIR}/patched_${FW}/kd/sysmodule_net.skprx
    ${GAMEOS_BUILD_DIR}/patched_${FW}/us/libnetctl.suprx
    ${GAMEOS_BUILD_DIR}/patched_${FW}/us/libshellsvc.suprx
  )
endforeach()

add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt
  COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/gen_stamp.py
    ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt
    ${STAMP_INPUTS}
  DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/gen_stamp.py
    ${STAMP_INPUTS}
  COMMENT "Computing GameOS dual-FW payload sync stamp"
)
add_custom_target(gameos_sync_stamp ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt)

# 3.65-CEX weak stubs for ScePafWidget and SceCommonGuiDialog
set(PAF_EXTRA_DIR "${CMAKE_CURRENT_BINARY_DIR}/paf_extra_stubs")
add_custom_command(
  OUTPUT
    ${PAF_EXTRA_DIR}/libScePaf_365_stub_weak.a
    ${PAF_EXTRA_DIR}/libSceCommonGuiDialog_365_stub_weak.a
  COMMAND ${CMAKE_COMMAND} -E rm -rf ${PAF_EXTRA_DIR}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${PAF_EXTRA_DIR}
  COMMAND ${VITASDK}/bin/vita-libs-gen ${CMAKE_CURRENT_SOURCE_DIR}/paf_extra_365.yml ${PAF_EXTRA_DIR}
  COMMAND make -C ${PAF_EXTRA_DIR} ARCH=${VITASDK}/bin/arm-vita-eabi
          libScePaf_365_stub_weak.a libSceCommonGuiDialog_365_stub_weak.a
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/paf_extra_365.yml
  COMMENT "Generating 3.65-CEX ScePafWidget + SceCommonGuiDialog weak stubs"
)
add_custom_target(paf_extra_stubs ALL DEPENDS
  ${PAF_EXTRA_DIR}/libScePaf_365_stub_weak.a
  ${PAF_EXTRA_DIR}/libSceCommonGuiDialog_365_stub_weak.a
)

add_executable(gameos_manager
  start.cpp
  app_scanner.cpp
  payload_sync.cpp
  savestate_mgr.cpp
  launcher_ui.cpp
)
add_dependencies(gameos_manager paf_extra_stubs gameos_rco gameos_sync_stamp)

set_target_properties(gameos_manager PROPERTIES
  LINK_FLAGS "-nostartfiles -nostdlib"
  COMPILE_FLAGS "'-D__declspec(__v__)=/**/'"
)

target_link_libraries(gameos_manager
  ${GAMEOS_BUILD_DIR}/boot/loader/stubs/libGameosLoader_stub_weak.a
  ${PAF_EXTRA_DIR}/libScePaf_365_stub_weak.a
  ${PAF_EXTRA_DIR}/libSceCommonGuiDialog_365_stub_weak.a
  ScePaf_stub_weak
  SceSysmodule_stub
  SceLibKernel_stub
  SceKernelModulemgr_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceProcessmgr_stub
  SceAppMgr_stub
  SceCtrl_stub
)

vita_create_self(eboot.bin gameos_manager
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
  STRIPPED
  REL_OPTIMIZE
)

set(VPK_FW_FILES "")
foreach(FW 360 365)
  set(P "${GAMEOS_BUILD_DIR}/patched_${FW}")
  set(D "data/fw${FW}")
  list(APPEND VPK_FW_FILES
    FILE ${P}/nsbl.bin                                      ${D}/nsbl.bin
    FILE ${P}/nsbl_net.bin                                  ${D}/nsbl_net.bin
    FILE ${P}/boot_bundle.bin                               ${D}/boot_bundle.bin
    FILE ${P}/boot_bundle_venezia.bin                       ${D}/boot_bundle_venezia.bin
    FILE ${P}/boot_bundle_net.bin                           ${D}/boot_bundle_net.bin
    FILE ${P}/boot_bundle_venezia_net.bin                   ${D}/boot_bundle_venezia_net.bin
    FILE ${P}/appmgr.skprx                                  ${D}/appmgr.skprx
    FILE ${GAMEOS_BUILD_DIR}/kernel/supervisor_${FW}/gameos.skprx ${D}/gameos.skprx
    FILE ${GAMEOS_BUILD_DIR}/kernel/stubs_${FW}/gameos_stubs.skprx ${D}/gameos_stubs.skprx
    FILE ${P}/kd/clockgen.skprx                             ${D}/kd/clockgen.skprx
    FILE ${P}/kd/idstorage.skprx                            ${D}/kd/idstorage.skprx
    FILE ${P}/kd/ctrl.skprx                                 ${D}/kd/ctrl.skprx
    FILE ${P}/kd/touch.skprx                                ${D}/kd/touch.skprx
    FILE ${P}/kd/motion.skprx                               ${D}/kd/motion.skprx
    FILE ${P}/kd/codec_cx.skprx                             ${D}/kd/codec_cx.skprx
    FILE ${P}/kd/codec.skprx                                ${D}/kd/codec.skprx
    FILE ${P}/kd/audio.skprx                                ${D}/kd/audio.skprx
    FILE ${P}/kd/hpremote.skprx                             ${D}/kd/hpremote.skprx
    FILE ${P}/kd/power.skprx                                ${D}/kd/power.skprx
    FILE ${P}/kd/post_ss_mgr.skprx                          ${D}/kd/post_ss_mgr.skprx
    FILE ${P}/kd/regmgr.skprx                               ${D}/kd/regmgr.skprx
    FILE ${P}/kd/vnz_wrapper.skprx                          ${D}/kd/vnz_wrapper.skprx
    FILE ${P}/kd/error.skprx                                ${D}/kd/error.skprx
    FILE ${P}/kd/npdrm.skprx                                ${D}/kd/npdrm.skprx
    FILE ${P}/kd/ulobjmgr.skprx                             ${D}/kd/ulobjmgr.skprx
    FILE ${P}/kd/avcodec.skprx                              ${D}/kd/avcodec.skprx
    FILE ${P}/kd/ngs.skprx                                  ${D}/kd/ngs.skprx
    FILE ${P}/kd/gpu_es4.skprx                              ${D}/kd/gpu_es4.skprx
    FILE ${P}/kd/gpuinit_es4.skprx                          ${D}/kd/gpuinit_es4.skprx
    FILE ${P}/kd/av_config.skprx                            ${D}/kd/av_config.skprx
    FILE ${P}/kd/fios2.skprx                                ${D}/kd/fios2.skprx
    FILE ${P}/kd/pfsmgr.skprx                               ${D}/kd/pfsmgr.skprx
    FILE ${P}/kd/net_ps.skprx                               ${D}/kd/net_ps.skprx
    FILE ${P}/kd/sysmodule.skprx                            ${D}/kd/sysmodule.skprx
    FILE ${P}/kd/sysmodule_net.skprx                        ${D}/kd/sysmodule_net.skprx
    FILE ${P}/kd/vshbridge.skprx                            ${D}/kd/vshbridge.skprx
    FILE ${P}/us/libnetctl.suprx                            ${D}/us/libnetctl.suprx
    FILE ${P}/us/libshellsvc.suprx                          ${D}/us/libshellsvc.suprx
  )
endforeach()

# Multi-eboot VPK: eboot.bin (GameOS Manager) + memtest.self + 3.60 & 3.65 payloads
vita_create_vpk(GameOS.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE ${GAMEOS_BUILD_DIR}/apps/memtest/memtest.self              memtest.self
  FILE ${OUT_RES_DIR}/gameos_plugin.rco                           gameos_plugin.rco
  FILE ${OUT_RES_DIR}/livearea/icon0.png                          sce_sys/icon0.png
  FILE ${OUT_RES_DIR}/livearea/bg0.png                            sce_sys/livearea/contents/bg0.png
  FILE ${OUT_RES_DIR}/livearea/default_gate.png                   sce_sys/livearea/contents/default_gate.png
  FILE ${OUT_RES_DIR}/livearea/template.xml                       sce_sys/livearea/contents/template.xml
  FILE ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt                 data/sync_stamp.txt
  FILE ${GAMEOS_BUILD_DIR}/boot/loader/gameos_loader.skprx        data/gameos_loader.skprx
  FILE ${GAMEOS_ROOT}/config/psp2config.txt                       data/psp2config.txt
  FILE ${GAMEOS_ROOT}/config/psp2cfg_n.txt                        data/psp2cfg_n.txt
  FILE ${GAMEOS_BUILD_DIR}/kernel/net_ps_stub/net_ps_stub.skprx   data/kd/net_ps_stub.skprx
  ${VPK_FW_FILES}
)
