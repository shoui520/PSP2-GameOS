// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS kernel crash handler and on-screen diagnostic dump
 *
 * Copyright (C) 2026 shoui520
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <psp2kern/ctrl.h>
#include <psp2kern/display.h>
#include <psp2kern/io/fcntl.h>
#include <psp2kern/io/stat.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/sysclib.h>
#include <psp2kern/kernel/threadmgr.h>

#include "../../include/gameos_365_api.h"
#include "../../include/gameos_coredump.h"
#include "crash.h"
#include "overlay.h"

#define UR0_CRASH_PATH			"ur0:gameos/gameos_crash.txt"
#define UX0_CRASH_PATH			"ux0:data/gameos_crash.txt"

#define KMEM_TYPE_ROOT_NC_RW	0x10208006u	/* SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_NC_RW */

#define RGBA(r, g, b, a) \
	((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))

#define COL_BG					RGBA(  0,   0,   0, 255)
#define COL_DIVIDER				RGBA( 56,  56,  56, 255)
#define COL_TEXT				RGBA(238, 244, 255, 255)
#define COL_MUTED				RGBA(146, 162, 188, 255)
#define COL_RED					RGBA(250, 104, 112, 255)
#define COL_GREEN				RGBA( 74, 222, 128, 255)
#define COL_AMBER				RGBA(250, 206,  86, 255)
#define COL_CYAN				RGBA(116, 206, 255, 255)
#define COL_MINT				RGBA(126, 224, 168, 255)
#define COL_VIOLET				RGBA(192, 162, 255, 255)

typedef enum {
	CRASH_OK         =  0,
	CRASH_ERR_BAD_FB = -1,
} CrashErr;

enum {
	CRASH_TASK_ID           = 1,
	INVALID_UID             = -1,

	MODLIST_ALL             = 0xFF,
	MAX_PROC_MODS           = 64,
	MAX_PROC_THREADS        = 64,
	MAX_MOD_SEGS            = 4,
	SEG_PERM_EXEC           = 0x1,

	STACK_CHUNKS            = 8,
	STACK_CHUNK_WORDS       = 4,
	STACK_MAX_WORDS         = STACK_CHUNKS * STACK_CHUNK_WORDS,
	MAX_BT_FRAMES           = 6,

	CPSR_MODE_MASK          = 0x1F,
	CPSR_MODE_USR           = 0x10,
	CPSR_THUMB_BIT          = 0x20,

	TRIGGER_REASON_GPU      = 1,
	TRIGGER_REASON_FORCED   = 3,

	SUSPEND_MASK_EXCP       = ~3,
	SUSPEND_VFP             = 0x00000010,
	SUSPEND_PREFETCH_ABORT  = 0x00000100,
	SUSPEND_DATA_ABORT      = 0x00000200,
	SUSPEND_UNDEF_INSN      = 0x00000400,
	SUSPEND_DEBUG_ABORT     = 0x00000800,
	SUSPEND_BREAKPOINT      = 0x00001000,
	SUSPEND_WATCHPOINT      = 0x00002000,
	SUSPEND_USER_STACK      = 0x00010000,
	SUSPEND_EXIT_CALLBACK   = 0x00020000,
	SUSPEND_CRITICAL_ERROR  = 0x00040000,

	FONT_W                  = 8,
	FONT_H                  = 14,
	LINE_STEP_Y             = 16,

	SCREEN_NATIVE_W         = 960,
	SCREEN_NATIVE_H         = 544,
	SCREEN_FALLBACK_W       = 480,
	SCREEN_FALLBACK_H       = 272,
	SCREEN_MIN_REUSE_W      = 800,
	SCREEN_MIN_REUSE_H      = 480,

	HEADER_H                = 52,
	HEADER_LINE1_Y          = 10,
	HEADER_LINE2_Y          = 28,
	HEADER_TITLE_CHARS      = 6,
	FOOTER_H                = 42,
	FOOTER_LINE1_OFF        = 6,
	FOOTER_LINE2_OFF        = 22,
	BODY_X                  = 16,
	BODY_Y                  = 60,
	MAX_SCREEN_LINES        = 27,
	SCREEN_LINE_CHARS       = 116,
	ASCII_PRINTABLE_MIN     = 0x20,

	DISMISS_DEBOUNCE_US     = 400 * 1000,
	DISMISS_POLL_US         =  50 * 1000,
	POST_FINISH_SETTLE_US   = 200 * 1000,
};

typedef struct CrashJob {
	SceUID                 pid;
	GameosCoredumpUpdateCb update_cb;
	GameosCoredumpFinishCb finish_cb;
	int                    trigger_reason;
	SceUID                 crash_thid;
	uint32_t               trigger_flags;
	char                   titleid[16];
	char                   app_name[64];
} CrashJob;

typedef struct CrashModuleEntry {
	char     name[28];
	uint32_t seg_vaddr[MAX_MOD_SEGS];
	uint32_t seg_memsz[MAX_MOD_SEGS];
	uint32_t seg_perms[MAX_MOD_SEGS];
} CrashModuleEntry;

typedef struct CrashAddrLoc {
	int      resolved;
	char     mod_name[28];
	int      seg_idx;
	uint32_t offset;
} CrashAddrLoc;

typedef struct CrashBtFrame {
	uint32_t     addr;
	CrashAddrLoc loc;
} CrashBtFrame;

typedef struct CrashReport {
	SceUID                pid;
	SceUID                thid;
	int                   trigger_reason;
	uint32_t              suspend_reason;
	const char           *excp_name;
	char                  titleid[16];
	char                  app_name[64];
	char                  thread_name[32];

	int                   have_regs;
	GameosThreadDebugRegs regs;
	int                   have_fault_ctx;
	uint32_t              dfsr;
	uint32_t              dfar;
	uint32_t              ifsr;
	uint32_t              ifar;
	uint32_t              tpidrurw;

	CrashAddrLoc          pc_loc;
	CrashAddrLoc          lr_loc;

	uint32_t              stack_base;
	uint32_t              stack_words[STACK_MAX_WORDS];
	int                   stack_count;

	CrashBtFrame          bt[MAX_BT_FRAMES];
	int                   bt_count;

	int                   saved_ur0;
	int                   saved_ux0;
} CrashReport;

typedef struct ScreenLine {
	uint32_t color;
	char     text[SCREEN_LINE_CHARS];
} ScreenLine;

static volatile int     g_crash_pending = 0;
static CrashJob         g_crash_job;
static CrashReport      g_report;
static CrashModuleEntry g_mods[MAX_PROC_MODS];
static int              g_mod_count = 0;
static char             g_dump_text[4096];
static int              g_dump_len  = 0;
static ScreenLine       g_lines[MAX_SCREEN_LINES];
static int              g_line_count = 0;
static uint32_t         g_scanline[SCREEN_NATIVE_W];

/* helpers */

static void copy_bounded_str(char *dst, size_t dst_sz, const char *src, SceSize src_len)
{
	if (!dst || dst_sz == 0)
		return;

	dst[0] = '\0';
	if (!src)
		return;

	size_t lim = dst_sz - 1u;
	if (src_len > 0 && src_len < lim)
		lim = src_len;

	size_t i = 0;
	while (i < lim && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static const char *decode_exception_name(int trigger_reason, uint32_t suspend_reason)
{
	if (trigger_reason == TRIGGER_REASON_GPU)
		return "GPU CRASH";

	uint32_t bits = suspend_reason & (uint32_t)SUSPEND_MASK_EXCP;
	if (bits & SUSPEND_DATA_ABORT)
		return "DATA ABORT";
	if (bits & SUSPEND_PREFETCH_ABORT)
		return "PREFETCH ABORT";
	if (bits & SUSPEND_UNDEF_INSN)
		return "UNDEFINED INSTRUCTION";
	if (bits & SUSPEND_VFP)
		return "VFP / FLOATING-POINT EXCEPTION";
	if (bits & SUSPEND_USER_STACK)
		return "USER STACK OVERFLOW";
	if (bits & SUSPEND_BREAKPOINT)
		return "BREAKPOINT / DEBUG TRAP";
	if (bits & SUSPEND_WATCHPOINT)
		return "WATCHPOINT EXCEPTION";
	if (bits & SUSPEND_DEBUG_ABORT)
		return "DEBUG ABORT";
	if (bits & SUSPEND_CRITICAL_ERROR)
		return "CRITICAL ERROR";
	if (bits & SUSPEND_EXIT_CALLBACK)
		return "CALLBACK EXIT ABORT";
	if (trigger_reason == TRIGGER_REASON_FORCED)
		return "FORCED ABORT";

	return "APPLICATION EXCEPTION";
}

/* SceCoredump trigger callback (runs on SceAppMgrAbortHandler thread) */

static int on_coredump_trigger(
	SceUID pid,
	GameosCoredumpUpdateCb update_cb,
	GameosCoredumpFinishCb finish_cb,
	const GameosCoredumpTriggerParam *param)
{
	if (g_crash_pending)
		return CRASH_TASK_ID;

	memset(&g_crash_job, 0, sizeof(g_crash_job));
	g_crash_job.pid       = pid;
	g_crash_job.update_cb = update_cb;
	g_crash_job.finish_cb = finish_cb;
	g_crash_job.crash_thid = INVALID_UID;

	if (param) {
		g_crash_job.trigger_reason = param->trigger_reason;
		g_crash_job.crash_thid     = param->crash_thid;
		g_crash_job.trigger_flags  = param->trigger_flags;
		copy_bounded_str(
			g_crash_job.titleid, sizeof(g_crash_job.titleid),
			param->titleid, param->titleid_len);
		copy_bounded_str(
			g_crash_job.app_name, sizeof(g_crash_job.app_name),
			param->app_name, param->app_name_len);
	}

	__sync_synchronize();
	g_crash_pending = 1;
	__sync_synchronize();

	/* return task id >= 0 so SceAppMgrAbortHandler waits on coredump completion */
	return CRASH_TASK_ID;
}

/* process, thread, module, and stack inspection */

static void collect_modules(SceUID pid)
{
	g_mod_count = 0;

	SceUID modids[MAX_PROC_MODS];
	SceSize num = MAX_PROC_MODS;
	if (gameosGetModuleList(pid, MODLIST_ALL, 1, modids, &num) < 0)
		return;

	if (num > MAX_PROC_MODS)
		num = MAX_PROC_MODS;

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo mi;
		memset(&mi, 0, sizeof(mi));
		mi.size = sizeof(mi);

		if (gameosGetModuleInfo(pid, modids[i], &mi) != 0)
			continue;

		CrashModuleEntry *e = &g_mods[g_mod_count++];
		memset(e, 0, sizeof(*e));
		copy_bounded_str(e->name, sizeof(e->name), mi.module_name, sizeof(mi.module_name));

		for (int s = 0; s < MAX_MOD_SEGS; s++) {
			e->seg_vaddr[s] = (uint32_t)(uintptr_t)mi.segments[s].vaddr;
			e->seg_memsz[s] = (uint32_t)mi.segments[s].memsz;
			e->seg_perms[s] = (uint32_t)mi.segments[s].perms;
		}
	}
}

static void resolve_address(uint32_t addr, int exec_only, CrashAddrLoc *out)
{
	memset(out, 0, sizeof(*out));
	uint32_t clean = addr & ~1u;
	if (clean == 0)
		return;

	for (int i = 0; i < g_mod_count; i++) {
		const CrashModuleEntry *m = &g_mods[i];

		for (int s = 0; s < MAX_MOD_SEGS; s++) {
			if (m->seg_memsz[s] == 0)
				continue;
			if (exec_only && (m->seg_perms[s] & SEG_PERM_EXEC) == 0)
				continue;

			uint32_t start = m->seg_vaddr[s];
			uint32_t end   = start + m->seg_memsz[s];
			if (clean < start || clean >= end)
				continue;

			out->resolved = 1;
			out->seg_idx  = s;
			out->offset   = clean - start;
			copy_bounded_str(out->mod_name, sizeof(out->mod_name), m->name, sizeof(m->name));
			return;
		}
	}
}

static SceUID find_faulting_thread(SceUID pid, SceUID hint_thid)
{
	GameosThreadInfoForDebugger ti;

	if (hint_thid > 0) {
		memset(&ti, 0, sizeof(ti));
		ti.size = sizeof(ti);
		if (gameosGetThreadInfoForDebugger(hint_thid, 0, &ti) == 0)
			return hint_thid;
	}

	SceUID tids[MAX_PROC_THREADS];
	uint32_t count = 0;
	if (gameosGetThreadIdList(pid, tids, sizeof(tids), &count) < 0 || count == 0)
		return hint_thid;

	if (count > MAX_PROC_THREADS)
		count = MAX_PROC_THREADS;

	SceUID fallback = tids[0];
	for (uint32_t i = 0; i < count; i++) {
		int susp = gameosIsThreadDebugSuspended(tids[i]);
		if (susp > 0 && ((uint32_t)susp & (uint32_t)SUSPEND_MASK_EXCP) != 0)
			return tids[i];
	}

	return fallback;
}

static void collect_stack_and_bt(CrashReport *rep)
{
	if (!rep->have_regs)
		return;

	uint32_t sp = rep->regs.sp & ~3u;
	if (sp == 0)
		return;

	rep->stack_base = sp;

	for (int chunk = 0; chunk < STACK_CHUNKS; chunk++) {
		uint32_t words[STACK_CHUNK_WORDS];
		uintptr_t src = (uintptr_t)sp + (uintptr_t)(chunk * STACK_CHUNK_WORDS * sizeof(uint32_t));

		if (gameosKernelCopyFromUserProc(rep->pid, words, (const void *)src, sizeof(words)) < 0)
			break;

		for (int w = 0; w < STACK_CHUNK_WORDS; w++) {
			uint32_t val = words[w];
			rep->stack_words[rep->stack_count++] = val;

			if (rep->bt_count >= MAX_BT_FRAMES)
				continue;

			CrashAddrLoc loc;
			resolve_address(val, 1, &loc);
			if (!loc.resolved)
				continue;

			CrashBtFrame *f = &rep->bt[rep->bt_count++];
			f->addr = val;
			f->loc  = loc;
		}
	}
}

static void collect_crash_report(CrashReport *rep)
{
	memset(rep, 0, sizeof(*rep));
	rep->pid            = g_crash_job.pid;
	rep->trigger_reason = g_crash_job.trigger_reason;
	copy_bounded_str(rep->titleid, sizeof(rep->titleid), g_crash_job.titleid, sizeof(g_crash_job.titleid));
	copy_bounded_str(rep->app_name, sizeof(rep->app_name), g_crash_job.app_name, sizeof(g_crash_job.app_name));

	if (rep->titleid[0] == '\0')
		snprintf(rep->titleid, sizeof(rep->titleid), "UNKNOWN");

	/* flatten control characters (e.g. multi-line param.sfo titles) and trim trailing spaces */
	size_t name_len = 0;
	for (size_t i = 0; rep->app_name[i] != '\0'; i++) {
		if ((unsigned char)rep->app_name[i] < (unsigned char)ASCII_PRINTABLE_MIN)
			rep->app_name[i] = ' ';
		name_len = i + 1u;
	}
	while (name_len > 0 && rep->app_name[name_len - 1u] == ' ')
		rep->app_name[--name_len] = '\0';

	if (rep->app_name[0] == '\0')
		snprintf(rep->app_name, sizeof(rep->app_name), "%s", rep->titleid);

	collect_modules(rep->pid);
	rep->thid = find_faulting_thread(rep->pid, g_crash_job.crash_thid);

	if (rep->thid > 0) {
		int susp = gameosIsThreadDebugSuspended(rep->thid);
		if (susp > 0)
			rep->suspend_reason = (uint32_t)susp;

		GameosThreadInfoForDebugger ti;
		memset(&ti, 0, sizeof(ti));
		ti.size = sizeof(ti);
		if (gameosGetThreadInfoForDebugger(rep->thid, 0, &ti) == 0) {
			copy_bounded_str(rep->thread_name, sizeof(rep->thread_name), ti.name, sizeof(ti.name));
			if (rep->suspend_reason == 0)
				rep->suspend_reason = ti.debug_suspend_reason;

			const GameosThreadRegContext *ctx =
				(ti.registers != 0 && (ti.registers & 3u) == 0)
					? (const GameosThreadRegContext *)(uintptr_t)ti.registers
					: NULL;
			if (ctx) {
				rep->have_fault_ctx = 1;
				rep->dfsr           = ctx->dfsr;
				rep->dfar           = ctx->dfar;
				rep->ifsr           = ctx->ifsr;
				rep->ifar           = ctx->ifar;
				rep->tpidrurw       = ctx->tpidrurw;
			}
		}

		GameosThreadDebugRegs dbg_regs[2];
		memset(dbg_regs, 0, sizeof(dbg_regs));
		if (gameosGetThreadDebugRegs(rep->thid, dbg_regs) == 0) {
			int idx = ((dbg_regs[0].cpsr & CPSR_MODE_MASK) == CPSR_MODE_USR) ? 0 : 1;
			rep->regs        = dbg_regs[idx];
			rep->regs.fpscr  = dbg_regs[0].fpscr;
			rep->have_regs   = 1;
		}
	}

	if (rep->thread_name[0] == '\0')
		snprintf(rep->thread_name, sizeof(rep->thread_name), "(unknown)");

	rep->excp_name = decode_exception_name(rep->trigger_reason, rep->suspend_reason);

	if (rep->have_regs) {
		resolve_address(rep->regs.pc, 0, &rep->pc_loc);
		resolve_address(rep->regs.lr, 0, &rep->lr_loc);
	}

	collect_stack_and_bt(rep);
}

/* text crashdump formatting and persistence */

static void dump_printf(const char *fmt, ...)
{
	if (g_dump_len >= (int)sizeof(g_dump_text) - 1)
		return;

	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(
		g_dump_text + g_dump_len,
		sizeof(g_dump_text) - (size_t)g_dump_len,
		fmt, ap);
	va_end(ap);

	if (n <= 0)
		return;

	g_dump_len += n;
	if (g_dump_len >= (int)sizeof(g_dump_text))
		g_dump_len = (int)sizeof(g_dump_text) - 1;
}

static void format_addr_loc(const CrashAddrLoc *loc, char *out, size_t out_sz)
{
	if (loc->resolved)
		snprintf(out, out_sz, "%s seg%d + 0x%06x", loc->mod_name, loc->seg_idx, loc->offset);
	else
		snprintf(out, out_sz, "unresolved");
}

static void format_crash_dump_text(const CrashReport *rep)
{
	char pc_str[64];
	char lr_str[64];

	g_dump_len = 0;
	g_dump_text[0] = '\0';

	format_addr_loc(&rep->pc_loc, pc_str, sizeof(pc_str));
	format_addr_loc(&rep->lr_loc, lr_str, sizeof(lr_str));

	dump_printf("=== PS Vita GameOS Crashdump ===\n");
	dump_printf("Exception : %s\n", rep->excp_name);
	dump_printf("App       : %s (%s)\n", rep->titleid, rep->app_name);
	dump_printf("Process   : pid=0x%08x  triggerReason=0x%x\n", rep->pid, rep->trigger_reason);
	dump_printf("Thread    : thid=0x%08x  name=%s  suspend=0x%08x\n",
		rep->thid, rep->thread_name, rep->suspend_reason);

	if (rep->have_fault_ctx) {
		dump_printf("Fault     : DFSR=0x%08x DFAR=0x%08x IFSR=0x%08x IFAR=0x%08x TPIDR=0x%08x\n",
			rep->dfsr, rep->dfar, rep->ifsr, rep->ifar, rep->tpidrurw);
	}

	if (rep->have_regs) {
		const char *isa = (rep->regs.cpsr & CPSR_THUMB_BIT) ? "Thumb" : "ARM";
		dump_printf("PC        : 0x%08x  (%s) [%s]\n", rep->regs.pc, pc_str, isa);
		dump_printf("LR        : 0x%08x  (%s)\n", rep->regs.lr, lr_str);
		dump_printf("\nRegisters:\n");
		dump_printf("  R0  = 0x%08x  R1  = 0x%08x  R2  = 0x%08x  R3  = 0x%08x\n",
			rep->regs.r[0], rep->regs.r[1], rep->regs.r[2], rep->regs.r[3]);
		dump_printf("  R4  = 0x%08x  R5  = 0x%08x  R6  = 0x%08x  R7  = 0x%08x\n",
			rep->regs.r[4], rep->regs.r[5], rep->regs.r[6], rep->regs.r[7]);
		dump_printf("  R8  = 0x%08x  R9  = 0x%08x  R10 = 0x%08x  R11 = 0x%08x\n",
			rep->regs.r[8], rep->regs.r[9], rep->regs.r[10], rep->regs.r[11]);
		dump_printf("  R12 = 0x%08x  SP  = 0x%08x  LR  = 0x%08x  PC  = 0x%08x\n",
			rep->regs.r[12], rep->regs.sp, rep->regs.lr, rep->regs.pc);
		dump_printf("  CPSR= 0x%08x  FPSCR=0x%08x\n", rep->regs.cpsr, rep->regs.fpscr);
	}

	if (rep->stack_count > 0) {
		dump_printf("\nStack (SP = 0x%08x):\n", rep->stack_base);
		for (int i = 0; i < rep->stack_count; i += STACK_CHUNK_WORDS) {
			dump_printf("  +%02x:", (unsigned)(i * sizeof(uint32_t)));
			for (int j = 0; j < STACK_CHUNK_WORDS && i + j < rep->stack_count; j++)
				dump_printf(" 0x%08x", rep->stack_words[i + j]);
			dump_printf("\n");
		}
	}

	if (rep->bt_count > 0) {
		dump_printf("\nBacktrace candidates:\n");
		for (int i = 0; i < rep->bt_count; i++) {
			char loc_str[64];
			format_addr_loc(&rep->bt[i].loc, loc_str, sizeof(loc_str));
			dump_printf("  #%d  0x%08x  %s\n", i, rep->bt[i].addr, loc_str);
		}
	}

	if (g_mod_count > 0) {
		dump_printf("\nLoaded modules (%d):\n", g_mod_count);
		for (int i = 0; i < g_mod_count; i++) {
			dump_printf("  %-26s seg0=0x%08x (0x%06x) seg1=0x%08x (0x%06x)\n",
				g_mods[i].name,
				g_mods[i].seg_vaddr[0], g_mods[i].seg_memsz[0],
				g_mods[i].seg_vaddr[1], g_mods[i].seg_memsz[1]);
		}
	}
}

static int write_dump_file(const char *path, const char *sync_dev)
{
	SceUID fd = ksceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return 0;

	int w = ksceIoWrite(fd, g_dump_text, (SceSize)g_dump_len);
	ksceIoClose(fd);
	ksceIoSync(sync_dev, 0);

	return (w == g_dump_len) ? 1 : 0;
}

static void save_crash_dump_files(CrashReport *rep, int ux0_ready)
{
	rep->saved_ur0 = write_dump_file(UR0_CRASH_PATH, "ur0:");

	if (ux0_ready) {
		ksceIoMkdir("ux0:data", 0777);
		rep->saved_ux0 = write_dump_file(UX0_CRASH_PATH, "ux0:");
	}
}

/* on-screen crash report layout and scanline blitter */

static void screen_add_line(uint32_t color, const char *fmt, ...)
{
	if (g_line_count >= MAX_SCREEN_LINES)
		return;

	ScreenLine *ln = &g_lines[g_line_count++];
	ln->color = color;

	va_list ap;
	va_start(ap, fmt);
	vsnprintf(ln->text, sizeof(ln->text), fmt, ap);
	va_end(ap);
}

static void build_screen_lines(const CrashReport *rep)
{
	char pc_str[64];
	char lr_str[64];

	g_line_count = 0;
	format_addr_loc(&rep->pc_loc, pc_str, sizeof(pc_str));
	format_addr_loc(&rep->lr_loc, lr_str, sizeof(lr_str));

	screen_add_line(COL_TEXT,
		"App     : %s  %s  (pid=0x%08x)",
		rep->titleid, rep->app_name, rep->pid);
	screen_add_line(COL_TEXT,
		"Thread  : %-24s  thid=0x%08x  susp=0x%08x  reason=0x%x",
		rep->thread_name, rep->thid, rep->suspend_reason, rep->trigger_reason);

	if (rep->have_fault_ctx) {
		screen_add_line(COL_AMBER,
			"Fault   : DFSR=0x%08x  DFAR=0x%08x  IFSR=0x%08x  IFAR=0x%08x",
			rep->dfsr, rep->dfar, rep->ifsr, rep->ifar);
	}

	if (rep->have_regs) {
		const char *isa = (rep->regs.cpsr & CPSR_THUMB_BIT) ? "Thumb" : "ARM";
		screen_add_line(COL_RED,
			"PC      : 0x%08x  (%s)  [%s]", rep->regs.pc, pc_str, isa);
		screen_add_line(COL_CYAN,
			"LR      : 0x%08x  (%s)", rep->regs.lr, lr_str);
		screen_add_line(COL_MUTED, "");
		screen_add_line(COL_CYAN, "ARM Registers:");
		screen_add_line(COL_TEXT,
			"  R0  = 0x%08x   R1  = 0x%08x   R2  = 0x%08x   R3  = 0x%08x",
			rep->regs.r[0], rep->regs.r[1], rep->regs.r[2], rep->regs.r[3]);
		screen_add_line(COL_TEXT,
			"  R4  = 0x%08x   R5  = 0x%08x   R6  = 0x%08x   R7  = 0x%08x",
			rep->regs.r[4], rep->regs.r[5], rep->regs.r[6], rep->regs.r[7]);
		screen_add_line(COL_TEXT,
			"  R8  = 0x%08x   R9  = 0x%08x   R10 = 0x%08x   R11 = 0x%08x",
			rep->regs.r[8], rep->regs.r[9], rep->regs.r[10], rep->regs.r[11]);
		screen_add_line(COL_TEXT,
			"  R12 = 0x%08x   SP  = 0x%08x   LR  = 0x%08x   PC  = 0x%08x",
			rep->regs.r[12], rep->regs.sp, rep->regs.lr, rep->regs.pc);
		screen_add_line(COL_MUTED,
			"  CPSR= 0x%08x   FPSCR=0x%08x   TPIDR=0x%08x",
			rep->regs.cpsr, rep->regs.fpscr, rep->tpidrurw);
	}

	if (rep->stack_count > 0) {
		screen_add_line(COL_MUTED, "");
		screen_add_line(COL_MINT, "User Stack (SP = 0x%08x):", rep->stack_base);

		int rows = (rep->stack_count + STACK_CHUNK_WORDS - 1) / STACK_CHUNK_WORDS;
		if (rows > 6)
			rows = 6;

		for (int r = 0; r < rows; r++) {
			int base = r * STACK_CHUNK_WORDS;
			uint32_t w0 = (base + 0 < rep->stack_count) ? rep->stack_words[base + 0] : 0u;
			uint32_t w1 = (base + 1 < rep->stack_count) ? rep->stack_words[base + 1] : 0u;
			uint32_t w2 = (base + 2 < rep->stack_count) ? rep->stack_words[base + 2] : 0u;
			uint32_t w3 = (base + 3 < rep->stack_count) ? rep->stack_words[base + 3] : 0u;
			screen_add_line(COL_TEXT,
				"  +%02x:  0x%08x  0x%08x  0x%08x  0x%08x",
				(unsigned)(base * sizeof(uint32_t)), w0, w1, w2, w3);
		}
	}

	if (rep->bt_count > 0) {
		screen_add_line(COL_MUTED, "");
		screen_add_line(COL_VIOLET, "Backtrace Candidates:");
		for (int i = 0; i < rep->bt_count && g_line_count < MAX_SCREEN_LINES; i++) {
			char loc_str[64];
			format_addr_loc(&rep->bt[i].loc, loc_str, sizeof(loc_str));
			screen_add_line(COL_TEXT, "  #%d  0x%08x  %s", i, rep->bt[i].addr, loc_str);
		}
	}
}

static void draw_str_to_scanline(
	uint32_t *row,
	int width,
	int x0,
	int glyph_row,
	uint32_t fg,
	const char *text)
{
	if ((unsigned)glyph_row >= FONT_H || !text)
		return;

	int x = x0;
	for (const char *p = text; *p && x < width; p++, x += FONT_W) {
		if (*p == ' ')
			continue;

		const uint8_t *glyph = gameos_overlay_font_glyph(*p);
		uint8_t bits = glyph[glyph_row];
		if (!bits)
			continue;

		for (int col = 0; col < FONT_W; col++) {
			if ((bits & (0x80u >> col)) == 0)
				continue;

			int px = x + col;
			if ((unsigned)px < (unsigned)width)
				row[px] = fg;
		}
	}
}

static void render_crash_scanline(
	const CrashReport *rep,
	int y,
	int width,
	int height,
	uint32_t *row)
{
	int foot_top = height - FOOTER_H;
	uint32_t bg  = (y == HEADER_H - 1 || y == foot_top) ? COL_DIVIDER : COL_BG;

	for (int x = 0; x < width; x++)
		row[x] = bg;

	/* header section: GameOS + exception label on row 1, crash notice on row 2 above divider */
	if (y >= HEADER_LINE1_Y && y < HEADER_LINE1_Y + FONT_H) {
		int glyph_row = y - HEADER_LINE1_Y;
		draw_str_to_scanline(row, width, BODY_X, glyph_row, COL_TEXT, "GameOS");

		char excp[SCREEN_LINE_CHARS];
		snprintf(excp, sizeof(excp), "  -  %s", rep->excp_name);
		draw_str_to_scanline(
			row, width, BODY_X + HEADER_TITLE_CHARS * FONT_W,
			glyph_row, COL_RED, excp);
		return;
	}
	if (y >= HEADER_LINE2_Y && y < HEADER_LINE2_Y + FONT_H) {
		char notice[SCREEN_LINE_CHARS];
		snprintf(notice, sizeof(notice), "The application (%s) has crashed.", rep->app_name);
		draw_str_to_scanline(row, width, BODY_X, y - HEADER_LINE2_Y, COL_TEXT, notice);
		return;
	}

	/* footer lines */
	if (y >= foot_top + FOOTER_LINE1_OFF && y < foot_top + FOOTER_LINE1_OFF + FONT_H) {
		char saved[SCREEN_LINE_CHARS];
		snprintf(saved, sizeof(saved),
			"Crashdump: %s%s%s",
			rep->saved_ux0 ? UX0_CRASH_PATH : "",
			(rep->saved_ux0 && rep->saved_ur0) ? "  |  " : "",
			rep->saved_ur0 ? UR0_CRASH_PATH : (rep->saved_ux0 ? "" : "(write failed)"));
		draw_str_to_scanline(row, width, BODY_X, y - (foot_top + FOOTER_LINE1_OFF), COL_AMBER, saved);
		return;
	}
	if (y >= foot_top + FOOTER_LINE2_OFF && y < foot_top + FOOTER_LINE2_OFF + FONT_H) {
		draw_str_to_scanline(
			row, width, BODY_X, y - (foot_top + FOOTER_LINE2_OFF), COL_GREEN,
			"Press [X], [START], or [POWER] to reboot to stock Enso");
		return;
	}

	/* body lines */
	if (y < BODY_Y || y >= foot_top)
		return;

	int rel = y - BODY_Y;
	int idx = rel / LINE_STEP_Y;
	int sub = rel - idx * LINE_STEP_Y;
	if (idx < 0 || idx >= g_line_count || sub >= FONT_H)
		return;

	draw_str_to_scanline(row, width, BODY_X, sub, g_lines[idx].color, g_lines[idx].text);
}

static int clear_fb_black(
	const SceDisplayFrameBuf *fb,
	int width,
	int height,
	int is_kernel_fb,
	SceUID user_pid)
{
	uint32_t *base    = (uint32_t *)fb->base;
	SceSize row_bytes = (SceSize)width * sizeof(uint32_t);

	for (int x = 0; x < width; x++)
		g_scanline[x] = COL_BG;

	for (int y = 0; y < height; y++) {
		uint32_t *dst_row = base + (uint32_t)y * fb->pitch;
		if (is_kernel_fb) {
			memcpy(dst_row, g_scanline, row_bytes);
		} else {
			int r = gameosKernelCopyToUserProc(user_pid, dst_row, g_scanline, row_bytes);
			if (r < 0)
				return r;
		}
	}

	return CRASH_OK;
}

static int blit_crash_screen(
	const CrashReport *rep,
	const SceDisplayFrameBuf *fb,
	int is_kernel_fb,
	SceUID user_pid)
{
	int width  = (int)fb->width;
	int height = (int)fb->height;
	if (width > SCREEN_NATIVE_W)
		width = SCREEN_NATIVE_W;
	if (width <= 0 || height <= 0)
		return CRASH_ERR_BAD_FB;

	int clr = clear_fb_black(fb, width, height, is_kernel_fb, user_pid);
	if (clr < 0)
		return clr;

	uint32_t *base    = (uint32_t *)fb->base;
	SceSize row_bytes = (SceSize)width * sizeof(uint32_t);

	for (int y = 0; y < height; y++) {
		render_crash_scanline(rep, y, width, height, g_scanline);
		uint32_t *dst_row = base + (uint32_t)y * fb->pitch;

		if (is_kernel_fb) {
			memcpy(dst_row, g_scanline, row_bytes);
		} else {
			int r = gameosKernelCopyToUserProc(user_pid, dst_row, g_scanline, row_bytes);
			if (r < 0)
				return r;
		}
	}

	return CRASH_OK;
}

static SceUID alloc_transient_kd_fb(int primary_head, SceDisplayFrameBuf *out_fb)
{
	/* SceDisplay requires pitch to be a multiple of 64 pixels */
	static const struct {
		int      w;
		int      h;
		uint32_t pitch;
		uint32_t alloc_sz;
	} modes[2] = {
		{ SCREEN_NATIVE_W,   SCREEN_NATIVE_H,   960u, 0x200000u },
		{ SCREEN_FALLBACK_W, SCREEN_FALLBACK_H, 512u, 0x088000u },
	};

	for (int i = 0; i < 2; i++) {
		SceUID uid = gameosKernelAllocMemBlock(
			"SceGameOSCrashFb", KMEM_TYPE_ROOT_NC_RW, modes[i].alloc_sz, NULL);
		if (uid < 0)
			continue;

		void *base = NULL;
		if (gameosKernelGetMemBlockBase(uid, &base) != 0 || !base) {
			gameosKernelFreeMemBlock(uid);
			continue;
		}

		memset(base, 0, modes[i].alloc_sz);

		memset(out_fb, 0, sizeof(*out_fb));
		out_fb->size        = sizeof(*out_fb);
		out_fb->base        = base;
		out_fb->pitch       = modes[i].pitch;
		out_fb->pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
		out_fb->width       = (uint32_t)modes[i].w;
		out_fb->height      = (uint32_t)modes[i].h;

		gameosDisplaySetOwner(primary_head, 1, SCE_KERNEL_PROCESS_ID);
		gameosDisplaySetOwner(primary_head, 0, SCE_KERNEL_PROCESS_ID);
		if (gameosDisplaySetFrameBufInternal(primary_head, 0, out_fb, SCE_DISPLAY_SETBUF_IMMEDIATE) == 0)
			return uid;

		gameosKernelFreeMemBlock(uid);
	}

	return INVALID_UID;
}

static void wait_for_user_dismiss(volatile int *exit_requested_flag)
{
	const uint32_t dismiss_mask = SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START;

	/* debounce so buttons held during crash do not skip the screen */
	ksceKernelDelayThreadCB(DISMISS_DEBOUNCE_US);

	SceCtrlData pad;
	uint32_t prev = dismiss_mask;
	memset(&pad, 0, sizeof(pad));
	if (gameosCtrlPeekBufferPositive(0, &pad, 1) > 0)
		prev = pad.buttons;

	for (;;) {
		if (exit_requested_flag && *exit_requested_flag)
			return;

		memset(&pad, 0, sizeof(pad));
		if (gameosCtrlPeekBufferPositive(0, &pad, 1) > 0) {
			uint32_t newly = pad.buttons & ~prev;
			prev = pad.buttons;
			if (newly & dismiss_mask)
				return;
		}

		ksceKernelDelayThreadCB(DISMISS_POLL_US);
	}
}

static void notify_appmgr_complete(const CrashReport *rep)
{
	const char *path = rep->saved_ux0 ? UX0_CRASH_PATH : UR0_CRASH_PATH;
	SceSize path_len = (SceSize)strlen(path) + 1u;

	/*
	 * Call update_cb(0) first so SceAppMgr records g_appmgrCoredumpState.processId
	 * before finish_cb checks it; when appmgrGetShellApp() == NULL, finish_cb sets
	 * g_appmgrCoredumpEventFlag and lets SceAppMgrAbortHandler cleanly quit the app.
	 */
	if (g_crash_job.update_cb) {
		g_crash_job.update_cb(CRASH_TASK_ID, rep->pid, 0);
		g_crash_job.update_cb(CRASH_TASK_ID, rep->pid, 100);
	}

	if (g_crash_job.finish_cb)
		g_crash_job.finish_cb(CRASH_TASK_ID, rep->pid, 0, path, path_len, 0);
}

/* public API */

void gameos_crash_init(void)
{
	g_crash_pending = 0;
	gameosStubsRegisterCrashHandler(on_coredump_trigger);
}

void gameos_crash_shutdown(void)
{
	gameosStubsRegisterCrashHandler(NULL);
}

int gameos_crash_is_pending(void)
{
	__sync_synchronize();
	return g_crash_pending;
}

void gameos_crash_format_summary(char *out, size_t out_sz)
{
	char pc_str[64];
	format_addr_loc(&g_report.pc_loc, pc_str, sizeof(pc_str));

	snprintf(
		out, out_sz,
		"[crash] %s pid=0x%08x thid=0x%08x pc=0x%08x (%s) lr=0x%08x ur0=%d ux0=%d\n",
		g_report.excp_name ? g_report.excp_name : "?",
		g_report.pid, g_report.thid,
		g_report.regs.pc, pc_str, g_report.regs.lr,
		g_report.saved_ur0, g_report.saved_ux0);
}

void gameos_crash_handle(int ux0_ready, volatile int *exit_requested_flag)
{
	SceDisplayFrameBuf last_fb;
	int primary_head = 0;
	int have_last_fb = gameos_overlay_get_last_fb(&last_fb, &primary_head);

	/* release overlay display hook and free its 232 KiB KD buffer before rendering */
	gameos_overlay_stop();

	collect_crash_report(&g_report);
	format_crash_dump_text(&g_report);
	save_crash_dump_files(&g_report, ux0_ready);
	build_screen_lines(&g_report);

	int reuse_user_fb =
		have_last_fb &&
		g_report.trigger_reason != TRIGGER_REASON_GPU &&
		last_fb.pixelformat == SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 &&
		last_fb.width >= SCREEN_MIN_REUSE_W &&
		last_fb.height >= SCREEN_MIN_REUSE_H;

	SceUID kd_fb_uid = INVALID_UID;
	int blitted      = 0;

	if (reuse_user_fb)
		blitted = (blit_crash_screen(&g_report, &last_fb, 0, g_report.pid) == 0);

	if (!blitted) {
		SceDisplayFrameBuf kd_fb;
		kd_fb_uid = alloc_transient_kd_fb(primary_head, &kd_fb);
		if (kd_fb_uid >= 0)
			blit_crash_screen(&g_report, &kd_fb, 1, INVALID_UID);
		else if (have_last_fb)
			blit_crash_screen(&g_report, &last_fb, 0, g_report.pid);
	}

	wait_for_user_dismiss(exit_requested_flag);
	notify_appmgr_complete(&g_report);

	ksceKernelDelayThread(POST_FINISH_SETTLE_US);

	if (kd_fb_uid >= 0)
		gameosKernelFreeMemBlock(kd_fb_uid);
}
