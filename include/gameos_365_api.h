/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * 3.60/3.65-CEX kernel ABI declarations for GameOS modules
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <psp2kern/types.h>
#include <psp2kern/kernel/modulemgr.h>

/* 3.65-CEX processmgr budget GUIDs */
#define GAMEOS_BUDGET_KERNEL			0x10059
#define GAMEOS_BUDGET_SHELL				0x1005B
#define GAMEOS_BUDGET_GAME				0x1005D

/* budget partition slot indices */
#define GAMEOS_BUDGET_PART_MAIN			0
#define GAMEOS_BUDGET_PART_CDIALOG		1
#define GAMEOS_BUDGET_PART_PHYCONT		2
#define GAMEOS_BUDGET_PART_CDRAM		5
#define GAMEOS_BUDGET_PART_KERNEL_EXTRA	7
#define GAMEOS_BUDGET_PART_MAX			8

typedef struct GameosPhyMemPartInfoCore {
	uint32_t pbase;
	uint32_t psize;
	uint32_t freeSize;
	uint32_t freeUnitCount;
} GameosPhyMemPartInfoCore;

typedef struct GameosBudgetInfo {
	uint32_t                 size;
	uint32_t                 count;
	GameosPhyMemPartInfoCore part[GAMEOS_BUDGET_PART_MAX];
} GameosBudgetInfo;

_Static_assert(sizeof(GameosBudgetInfo) == 0x88, "GameosBudgetInfo size");

/* SceIofilemgr VFS mount descriptors */
typedef struct GameosVfsMountData {
	const char *assignName;
	const char *fsName;
	const char *blockdevName;
	const char *blockdevNameNoPart;
	uint32_t    mntId;
} GameosVfsMountData;

_Static_assert(sizeof(GameosVfsMountData) == 0x14, "GameosVfsMountData size");

typedef struct GameosVfsMountParam {
	const char         *rootPath;
	const char         *blockdevName;
	uint8_t             fsType;
	uint8_t             pad0;
	uint16_t            opt;
	uint32_t            mntFlags;
	const char         *vfsName;
	void               *data;
	GameosVfsMountData *misc;
	void               *vops;
} GameosVfsMountParam;

_Static_assert(sizeof(GameosVfsMountParam) == 0x20, "GameosVfsMountParam size");

typedef struct GameosMountPoint {
	int                 id;
	GameosVfsMountParam param;
	GameosVfsMountData *mountData;
	void               *events;
	void               *children;
	void               *next;
	void               *parent;
} GameosMountPoint;

_Static_assert(sizeof(GameosMountPoint) == 0x38, "GameosMountPoint size");

/* SceIofilemgr seg0 mount-point offsets */
#ifdef GAMEOS_BUILD_FW_360
#define GAMEOS_IOFILEMGR_UX0_DATA_OFF		0x1D594u
#define GAMEOS_IOFILEMGR_UX0_INT_DATA_OFF	0x1D740u
#define GAMEOS_IOFILEMGR_UMA0_DATA_OFF		0x1D924u
#else
#define GAMEOS_IOFILEMGR_UX0_DATA_OFF		0x1D6ECu
#define GAMEOS_IOFILEMGR_UX0_INT_DATA_OFF	0x1D898u
#define GAMEOS_IOFILEMGR_UMA0_DATA_OFF		0x1DA7Cu
#endif

/* 3.60/3.65-CEX SceGpuEs4 seg1 processMemoryContexts head offset */
#define GAMEOS_GPU_ES4_PROC_CTX_LIST_OFF	0x1030u

typedef struct GameosKernelProcessOpt {
	uint32_t size;
	uint32_t flags;
	uint32_t reserved[14];
} GameosKernelProcessOpt;

_Static_assert(sizeof(GameosKernelProcessOpt) == 0x40, "GameosKernelProcessOpt size");

/* power switch modes (ScePowerForDriver_C1853BA7) */
#define GAMEOS_POWER_SW_MODE_HOLD_STANDBY	0x1u
#define GAMEOS_POWER_SW_MODE_PRESS_SUSPEND	0x2u
#define GAMEOS_POWER_SW_MODE_PRESS_DISP_OFF	0x4u
#define GAMEOS_POWER_SW_MODE_PRESS_STANDBY	0x8u

/* SceKernelSuspend system event IDs */
#define GAMEOS_SYSEVENT_SUSPEND_FLUSH		0x0000020Eu
#define GAMEOS_SYSEVENT_SUSPEND_COMMIT		0x00004000u
#define GAMEOS_SYSEVENT_RESUME_START		0x00010000u
#define GAMEOS_SYSEVENT_RESUME_DEVICE_BASE	0x00100000u
#define GAMEOS_SYSEVENT_RESUME_COMPLETE		0x00400000u

/* PS button raw mask in SceCtrl kernel samples */
#define GAMEOS_CTRL_PSBUTTON				0x00010000u

/* power callback event flags */
#define GAMEOS_POWER_CB_PS_START_PRESS		0x04000000u
#define GAMEOS_POWER_CB_PS_POWER_PRESS		0x08000000u
#define GAMEOS_POWER_CB_PS_HOLD				0x10000000u
#define GAMEOS_POWER_CB_PS_PRESS			0x20000000u
#define GAMEOS_POWER_CB_POWER_HOLD			0x40000000u
#define GAMEOS_POWER_CB_POWER_PRESS			0x80000000u

/* 3.65-CEX av_config seg0 Thumb entry offsets */
#define GAMEOS_AVCONFIG_SET_BRIGHTNESS_OFF	0x1985u
#define GAMEOS_AVCONFIG_SET_SYSTEM_VOL_OFF	0x1F61u
#define GAMEOS_AVCONFIG_WRITE_REG_VOL_OFF	0x2009u
#define GAMEOS_AVCONFIG_MUTE_ON_OFF			0x211Du
#define GAMEOS_AVCONFIG_DISPLAY_ON_OFF		0x214Du

typedef struct GameosKernelSystemInfo {
	SceSize  size;
	uint32_t activeCpuMask;
	struct {
		uint64_t idleClock;
		uint32_t comesOutOfIdleCount;
		uint32_t threadSwitchCount;
	} cpuInfo[4];
} GameosKernelSystemInfo;

_Static_assert(sizeof(GameosKernelSystemInfo) == 0x48, "GameosKernelSystemInfo size");

typedef struct GameosDateTime {
	uint16_t year;
	uint16_t month;
	uint16_t day;
	uint16_t hour;
	uint16_t minute;
	uint16_t second;
	uint32_t microsecond;
} GameosDateTime;

_Static_assert(sizeof(GameosDateTime) == 0x10, "GameosDateTime size");

#define GAMEOS_PROCESS_STATE_EXITED			4u

typedef struct GameosPhyMemPartInfo {
	uint32_t    size;
	SceUID      uid;
	const char *name;
	uint32_t    type;
	uint32_t    freeSize;
	uint32_t    freeSizeMin;
	uint32_t    cacheSize;
	uint32_t    freeUnitCount;
	uint32_t    segmentCount;
	struct {
		uint32_t pbase;
		uint32_t psize;
	} segments[16];
	uint32_t    freeBlockCount;
	uint32_t    freeBlockMax;
	void       *freeBlocks;
} GameosPhyMemPartInfo;

_Static_assert(offsetof(GameosPhyMemPartInfo, freeBlocks) == 0xAC, "GameosPhyMemPartInfo freeBlocks");
_Static_assert(sizeof(GameosPhyMemPartInfo) == 0xB0, "GameosPhyMemPartInfo size");

/* 3.65-CEX SceKernelThreadMgr debugger register and info structs */
typedef struct GameosThreadDebugRegs {
	uint32_t r[13];
	uint32_t sp;
	uint32_t lr;
	uint32_t pc;
	uint32_t cpsr;
	uint32_t fpscr;
} GameosThreadDebugRegs;

_Static_assert(sizeof(GameosThreadDebugRegs) == 0x48, "GameosThreadDebugRegs size");

typedef struct GameosThreadRegContext {
	uint32_t full;
	uint32_t r[15];
	uint32_t status;
	uint32_t user_dacr;
	uint32_t kernel_dacr;
	uint32_t cpacr;
	uint32_t tpidrurw;
	uint32_t tpidruro;
	uint8_t  pad0[0x50];
	uint32_t dfsr;
	uint32_t ifsr;
	uint32_t dfar;
	uint32_t ifar;
	uint32_t teehbr;
	uint32_t priority_mask;
	uint32_t pc;
	uint32_t cpsr;
	uint32_t dbgdscr;
} GameosThreadRegContext;

_Static_assert(offsetof(GameosThreadRegContext, tpidrurw) == 0x50, "tpidrurw offset");
_Static_assert(offsetof(GameosThreadRegContext, dfsr) == 0xA8, "dfsr offset");
_Static_assert(offsetof(GameosThreadRegContext, ifsr) == 0xAC, "ifsr offset");
_Static_assert(offsetof(GameosThreadRegContext, dfar) == 0xB0, "dfar offset");
_Static_assert(offsetof(GameosThreadRegContext, ifar) == 0xB4, "ifar offset");
_Static_assert(offsetof(GameosThreadRegContext, pc) == 0xC0, "pc offset");
_Static_assert(offsetof(GameosThreadRegContext, cpsr) == 0xC4, "cpsr offset");

typedef struct GameosThreadInfoForDebugger {
	SceSize  size;
	SceUID   thread_id;
	SceUID   process_id;
	char     name[32];
	uint32_t init_attr;
	uint32_t attr;
	uint32_t status;
	uint32_t entry;
	uint32_t user_stack_base;
	SceSize  user_stack_size;
	uint8_t  pad0[0x64];
	uint32_t debug_suspend_reason;
	uint8_t  pad1[0x14];
	uint32_t registers;
	uint32_t vfp_context;
	uint32_t user_frame;
	uint32_t reserved1;
	uint32_t tls;
	uint8_t  pad2[0x54];
} GameosThreadInfoForDebugger;

_Static_assert(offsetof(GameosThreadInfoForDebugger, user_stack_base) == 0x3C, "user_stack_base offset");
_Static_assert(offsetof(GameosThreadInfoForDebugger, debug_suspend_reason) == 0xA8, "debug_suspend_reason offset");
_Static_assert(offsetof(GameosThreadInfoForDebugger, registers) == 0xC0, "registers offset");
_Static_assert(offsetof(GameosThreadInfoForDebugger, tls) == 0xD0, "tls offset");
_Static_assert(sizeof(GameosThreadInfoForDebugger) == 0x128, "GameosThreadInfoForDebugger size");

/* 3.65-CEX kernel stubs generated from stubs_365.yml */
int      gameosGetBudgetInfo(SceUID budgetId, GameosBudgetInfo *info);
int      gameosGetModuleList(SceUID pid, int flags1, int flags2, SceUID *modids, SceSize *num);
int      gameosGetModuleInfo(SceUID pid, SceUID modid, SceKernelModuleInfo *info);
int      gameosGetPhyMemPartAll(uint32_t visibility, SceUID *vector, SceSize vectorSize, uint32_t *count);
int      gameosGetPhyMemPartInfoByID(SceUID uid, GameosPhyMemPartInfo *info);
int      gameosKernelFindClassByName(const char *name, void **cls);
int      gameosGUIDGetUIDVectorByClass(void *cls, int vis_level, SceUID *vector, int num, int *ret_num);

typedef struct GameosKernelProcessContext {
	uint32_t TTBR1;
	uint32_t DACR;
	uint32_t CONTEXTIDR;
} GameosKernelProcessContext;

int      gameosKernelCopyFromUserProc(SceUID pid, void *dst, const void *src, SceSize len);
int      gameosKernelCopyToUser(void *dst, const void *src, SceSize len);
int      gameosKernelCopyToUserProc(SceUID pid, void *dst, const void *src, SceSize len);
SceUID   gameosKernelAllocMemBlock(const char *name, uint32_t type, SceSize size, const void *opt);
int      gameosKernelGetMemBlockBase(SceUID uid, void **basep);
int      gameosKernelFreeMemBlock(SceUID uid);
int      gameosKernelProcessGetContext(SceUID pid, GameosKernelProcessContext **ctx);
int      gameosKernelVAtoPA(const void *va, uintptr_t *pa);
void     gameosKernelDcacheCleanInvalidateRange(void *start, unsigned int size);
int      gameosSblAimgrIsGenuineDolce(void);
int      gameosSysrootGetProcessTitleId(SceUID pid, char *titleid, SceSize len);

typedef int  (*GameosSysEventHandler)(int resume, int eventid, void *args, void *opt);
typedef void (*GameosCtrlButtonCb)(uint32_t buttons, uint32_t previous, void *arg);

SceUID   gameosKernelRegisterSysEventHandler(const char *name, GameosSysEventHandler handler, void *argp);
int      gameosKernelUnregisterSysEventHandler(SceUID uid);
int      gameosVfsNotifyDeviceStatus(int mntId);
int      gameosVopInactive(void *vp);
int      gameosVfsFreeVnode(void *vp);

int      gameosPowerSetPrimarySwMode(uint32_t mode);
int      gameosPowerSetSecondarySwMode(uint32_t mode);
int      gameosPowerSetStandbyPushTime(uint32_t usec);
int      gameosPowerSetIdleTimerInterval(uint32_t timerId, uint64_t intervalUsec);
int      gameosPowerGetBatteryLifePercent(void);
int      gameosPowerIsBatteryCharging(void);
int      gameosPowerGetArmClockFrequency(void);
int      gameosPowerGetBusClockFrequency(void);
int      gameosPowerGetGpuClockFrequencyInternal(uint32_t *core, uint32_t *mp);
int      gameosPowerGetGpuXbarClockFrequency(void);
uint32_t gameosPowerGetDisplayMaxBrightness(void);
int      gameosPowerRequestSuspend(void);
int      gameosPowerRequestSoftReset(void);

int      gameosGetSystemInfo(GameosKernelSystemInfo *info);
uint64_t gameosGetSystemTimeWide(void);
SceUID   gameosGetProcessId(void);
int      gameosGetThreadDebugRegs(SceUID threadId, GameosThreadDebugRegs *regs);
int      gameosGetThreadInfoForDebugger(SceUID threadId, uint32_t flags, GameosThreadInfoForDebugger *info);
int      gameosIsThreadDebugSuspended(SceUID threadId);
int      gameosGetThreadIdList(SceUID pid, SceUID *ids, SceSize size, uint32_t *count);
int      gameosKernelLockFastMutex(void *fast_mutex);
int      gameosKernelUnlockFastMutex(void *fast_mutex);

int      gameosRtcSetConf(unsigned int dateFormat, unsigned int timeFormat, int timezoneMin, unsigned int dstMin);
int      gameosRtcGetCurrentClockLocalTime(GameosDateTime *time);

int      gameosRegMgrGetKeyInt(const char *category, const char *name, int *buf);
int      gameosRegMgrSetKeyInt(const char *category, const char *name, int val);

int      gameosCtrlPeekBufferPositive(int port, void *pad_data, int count);
int      gameosCtrlGetActiveProcess(SceUID *pid);
int      gameosCtrlSetProcessBlock(SceUID pid, int mode);
int      gameosCtrlRegisterButtonCallback(uint32_t mask, GameosCtrlButtonCb cb, void *arg, uint32_t *buttons);
int      gameosCtrlUnregisterButtonCallback(unsigned int index);

int      gameosTouchSetEnable(unsigned int port, int enable);

int      gameosSysconResetDevice(void);
uint32_t gameosSysconGetHardwareInfo(void);
int      gameosSysconReadScratchPad(uint32_t offset, void *data, uint32_t size);
int      gameosSysconWriteScratchPad(uint32_t offset, const void *data, uint32_t size);

int      gameosDisplayGetPrimaryHead(void);
int      gameosDisplaySetFrameBufInternal(int head, int plane, const void *param, int sync);
int      gameosDisplaySetOwner(int head, int plane, SceUID pid);
