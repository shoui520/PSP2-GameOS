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

# Content-hashed payload stamp
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt
  COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/gen_stamp.py
    ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt
    ${GAMEOS_BUILD_DIR}/boot/loader/gameos_loader.skprx
    ${GAMEOS_BUILD_DIR}/patched/nsbl.bin
    ${GAMEOS_BUILD_DIR}/patched/nsbl_net.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle_venezia.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle_net.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle_venezia_net.bin
    ${GAMEOS_BUILD_DIR}/patched/appmgr.skprx
    ${GAMEOS_BUILD_DIR}/kernel/supervisor/gameos.skprx
    ${GAMEOS_BUILD_DIR}/kernel/stubs/gameos_stubs.skprx
    ${GAMEOS_ROOT}/config/psp2config.txt
    ${GAMEOS_ROOT}/config/psp2cfg_n.txt
    ${GAMEOS_BUILD_DIR}/patched/kd/av_config.skprx
    ${GAMEOS_BUILD_DIR}/patched/kd/power.skprx
    ${GAMEOS_BUILD_DIR}/patched/kd/net_ps.skprx
    ${GAMEOS_BUILD_DIR}/kernel/net_ps_stub/net_ps_stub.skprx
    ${GAMEOS_BUILD_DIR}/patched/kd/sysmodule_net.skprx
    ${GAMEOS_BUILD_DIR}/patched/us/libnetctl.suprx
    ${GAMEOS_BUILD_DIR}/patched/us/libshellsvc.suprx
  DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/gen_stamp.py
    ${GAMEOS_BUILD_DIR}/boot/loader/gameos_loader.skprx
    ${GAMEOS_BUILD_DIR}/patched/nsbl.bin
    ${GAMEOS_BUILD_DIR}/patched/nsbl_net.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle_venezia.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle_net.bin
    ${GAMEOS_BUILD_DIR}/patched/boot_bundle_venezia_net.bin
    ${GAMEOS_BUILD_DIR}/patched/appmgr.skprx
    ${GAMEOS_BUILD_DIR}/kernel/supervisor/gameos.skprx
    ${GAMEOS_BUILD_DIR}/kernel/stubs/gameos_stubs.skprx
    ${GAMEOS_ROOT}/config/psp2config.txt
    ${GAMEOS_ROOT}/config/psp2cfg_n.txt
    ${GAMEOS_BUILD_DIR}/patched/kd/av_config.skprx
    ${GAMEOS_BUILD_DIR}/patched/kd/power.skprx
    ${GAMEOS_BUILD_DIR}/patched/kd/net_ps.skprx
    ${GAMEOS_BUILD_DIR}/kernel/net_ps_stub/net_ps_stub.skprx
    ${GAMEOS_BUILD_DIR}/patched/kd/sysmodule_net.skprx
    ${GAMEOS_BUILD_DIR}/patched/us/libnetctl.suprx
    ${GAMEOS_BUILD_DIR}/patched/us/libshellsvc.suprx
  COMMENT "Computing GameOS payload sync stamp"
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

# Multi-eboot VPK: eboot.bin (GameOS Manager) + memtest.self (Memory Test)
vita_create_vpk(GameOS.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE ${GAMEOS_BUILD_DIR}/apps/memtest/memtest.self         memtest.self
  FILE ${OUT_RES_DIR}/gameos_plugin.rco                      gameos_plugin.rco
  FILE ${OUT_RES_DIR}/livearea/icon0.png                     sce_sys/icon0.png
  FILE ${OUT_RES_DIR}/livearea/bg0.png                       sce_sys/livearea/contents/bg0.png
  FILE ${OUT_RES_DIR}/livearea/default_gate.png              sce_sys/livearea/contents/default_gate.png
  FILE ${OUT_RES_DIR}/livearea/template.xml                  sce_sys/livearea/contents/template.xml
  FILE ${CMAKE_CURRENT_BINARY_DIR}/sync_stamp.txt            data/sync_stamp.txt
  FILE ${GAMEOS_BUILD_DIR}/boot/loader/gameos_loader.skprx          data/gameos_loader.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/nsbl.bin                         data/nsbl.bin
  FILE ${GAMEOS_BUILD_DIR}/patched/nsbl_net.bin                     data/nsbl_net.bin
  FILE ${GAMEOS_BUILD_DIR}/patched/boot_bundle.bin                  data/boot_bundle.bin
  FILE ${GAMEOS_BUILD_DIR}/patched/boot_bundle_venezia.bin          data/boot_bundle_venezia.bin
  FILE ${GAMEOS_BUILD_DIR}/patched/boot_bundle_net.bin              data/boot_bundle_net.bin
  FILE ${GAMEOS_BUILD_DIR}/patched/boot_bundle_venezia_net.bin      data/boot_bundle_venezia_net.bin
  FILE ${GAMEOS_BUILD_DIR}/patched/appmgr.skprx                     data/appmgr.skprx
  FILE ${GAMEOS_BUILD_DIR}/kernel/supervisor/gameos.skprx           data/gameos.skprx
  FILE ${GAMEOS_BUILD_DIR}/kernel/stubs/gameos_stubs.skprx          data/gameos_stubs.skprx
  FILE ${GAMEOS_ROOT}/config/psp2config.txt                         data/psp2config.txt
  FILE ${GAMEOS_ROOT}/config/psp2cfg_n.txt                          data/psp2cfg_n.txt
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/clockgen.skprx                data/kd/clockgen.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/idstorage.skprx               data/kd/idstorage.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/ctrl.skprx                    data/kd/ctrl.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/touch.skprx                   data/kd/touch.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/motion.skprx                  data/kd/motion.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/codec_cx.skprx                data/kd/codec_cx.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/codec.skprx                   data/kd/codec.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/audio.skprx                   data/kd/audio.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/hpremote.skprx                data/kd/hpremote.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/power.skprx                   data/kd/power.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/post_ss_mgr.skprx             data/kd/post_ss_mgr.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/regmgr.skprx                  data/kd/regmgr.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/vnz_wrapper.skprx             data/kd/vnz_wrapper.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/error.skprx                   data/kd/error.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/npdrm.skprx                   data/kd/npdrm.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/ulobjmgr.skprx                data/kd/ulobjmgr.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/avcodec.skprx                 data/kd/avcodec.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/ngs.skprx                     data/kd/ngs.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/gpu_es4.skprx                 data/kd/gpu_es4.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/gpuinit_es4.skprx             data/kd/gpuinit_es4.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/av_config.skprx               data/kd/av_config.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/fios2.skprx                   data/kd/fios2.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/pfsmgr.skprx                  data/kd/pfsmgr.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/net_ps.skprx                  data/kd/net_ps.skprx
  FILE ${GAMEOS_BUILD_DIR}/kernel/net_ps_stub/net_ps_stub.skprx     data/kd/net_ps_stub.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/sysmodule.skprx               data/kd/sysmodule.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/sysmodule_net.skprx           data/kd/sysmodule_net.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/kd/vshbridge.skprx               data/kd/vshbridge.skprx
  FILE ${GAMEOS_BUILD_DIR}/patched/us/libnetctl.suprx               data/us/libnetctl.suprx
  FILE ${GAMEOS_BUILD_DIR}/patched/us/libshellsvc.suprx             data/us/libshellsvc.suprx
)
