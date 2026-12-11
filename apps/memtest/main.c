// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS memory budget and allocator verification utility
 *
 * Copyright (C) 2026 shoui520
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

#include "../../include/fb_ui.h"
#include "../../include/gameos_shared.h"

extern int gameosRuntimeInspectMapping(const void *va, GameosMappingInfo *out);

#define REPORT_PATH				"ux0:data/gameos_memtest.txt"

enum {
	MEMTEST_STEPS           = 6,
	MAX_MAIN_CHUNKS         = 36,
	MAX_MAIN1_CHUNKS        = 32,
	MAX_CDRAM_CHUNKS        = 36,
	MAX_CDRAM1_CHUNKS       = 8,
	MAX_PHY_CHUNKS          = 32,
	MAX_UNCACHE16_CHUNKS    = 24,
	MAX_UNCACHE4_CHUNKS     = 8,

	INVALID_UID             = -1,
	STATUS_NOT_RUN          = -1,
};

#define ONE_MIB					(1u   * 1024u * 1024u)
#define FOUR_MIB				(4u   * ONE_MIB)
#define SIXTEEN_MIB				(16u  * ONE_MIB)
#define MAIN_CHUNK_SZ			(16u  * ONE_MIB)
#define CDRAM_CHUNK_SZ			(4u   * ONE_MIB)
#define CDRAM_BIG_SZ			(96u  * ONE_MIB)
#define UNCACHE_CHUNK_SZ		(16u  * ONE_MIB)
#define UNCACHE_FINE_SZ			(4u   * ONE_MIB)
#define SINGLE_MAIN_SLICE_SZ	(32u  * ONE_MIB)
#define CDRAM_BIG_SLICE_SZ		(16u  * ONE_MIB)
#define RING_BUF_SZ				(512u * 1024u)

#define ALIGN_PAGE_MASK			0x00000FFFu
#define ALIGN_CDRAM_MASK		0x0003FFFFu
#define ALIGN_MIB_MASK			0x000FFFFFu
#define SINGLE_MAIN_STEP_MB		4u

#define GPU_XFER_W				1024u
#define GPU_XFER_H				1024u
#define GPU_XFER_STRIDE			(GPU_XFER_W * 4u)
#define GPU_XFER_BYTES			(GPU_XFER_W * GPU_XFER_H * 4u)

/* PRNG seeds, poison words, and pass criteria */
#define WEYL_STEP				0x9E3779B9u
#define ITER_SALT_STEP			0xA5A55A5Au
#define SEED_SLOT_STRIDE		0x01010101u
#define SEED_MAIN16_BASE		0x11000001u
#define SEED_MAIN1_BASE			0x22000001u
#define SEED_CD4_BASE			0x33000001u
#define SEED_CD1_BASE			0x44000001u
#define SEED_PHY_BASE			0x55000001u
#define SEED_GPU_BASE			0x6D700001u
#define SEED_SINGLE_MAIN_BASE	0x77AA0001u
#define SEED_CD_BIG_BASE		0x88BB0001u
#define SEED_UNC16_BASE			0x99CC0001u
#define SEED_UNC4_BASE			0xAADD0001u
#define SEED_UNC_GPU_BASE		0xBBEE0001u

#define POISON_CDRAM			0xDEADBEEFu
#define POISON_MAIN				0xCAFEBABEu

#define UNCACHE_RECLAIMED_BASE	0x69000000u
#define UNCACHE_RECLAIMED_CEIL	0x70000000u
#define PASS_MAIN_MIN_MB		450u
#define PASS_SINGLE_MAIN_MIN_MB	440u
#define PASS_CDRAM_MIN_MB		128u
#define PASS_UNCACHE_MIN_MB		340u

/* Weak syscall stub check & SGX543 4 MiB PDE constants */
#define ARM_THUMB_BIT_MASK		((uintptr_t)1u)
#define ARM_MOVW_R12_MASK		0xFFF0F000u
#define ARM_MOVW_R12_OPCODE		0xE300C000u
#define GPU_PAGE_SHIFT_4M		22u
#define GPU_PDE_FLAG_MASK		0x0Fu
#define GPU_PDE_FLAG_4M			0x0Bu

/* 384 MiB L1-resident micro-TLB benchmark (384 x 1 MiB stride, 12 KiB total data) */
#define TLB_BENCH_SLOTS			384u
#define TLB_BENCH_SPAN_BYTES	(TLB_BENCH_SLOTS * ONE_MIB)
#define TLB_BENCH_WARMUP_ITERS	4u
#define TLB_BENCH_MEASURE_ITERS	10000u
#define TLB_BENCH_SET_MASK		0xFFu
#define TLB_BENCH_LINE_SHIFT	5u

#define COL_BAR_BG				0xFF342A20u
#define COL_BAR_FILL			0xFF58C848u
#define COL_PASS_HDR			0xFF1E5424u
#define COL_FAIL_HDR			0xFF202070u

/* keep newlib heap small so memtest allocates LPDDR2 directly */
unsigned int _newlib_heap_size_user = 2u * ONE_MIB;

typedef struct DisplayData {
	void *addr;
} DisplayData;

typedef struct GxmState {
	int               initialized;
	SceGxmContext    *ctx;
	SceUID            ctx_mem;
	SceUID            vdm_mem;
	SceUID            vtx_mem;
	SceUID            frag_mem;
	SceUID            usse_mem;
	SceGxmColorSurface surf[2];
	SceGxmSyncObject *sync[2];
	FbUi              fb;
	int               gxm_init_ret;
	int               gxm_ctx_ret;
	int               gxm_fb_map_ret;
	int               fb_alloc_ret;
	int               fb_in_cdram;
	uint32_t          fb_cdram_bytes;
} GxmState;

typedef struct ErrSample {
	uint32_t count;
	uint32_t first_addr;
	uint32_t first_exp;
	uint32_t first_got;
} ErrSample;

typedef struct BlockSlot {
	SceUID   uid;
	void    *base;
	uint32_t size;
	uint32_t seed;
} BlockSlot;

typedef struct MappingSummary {
	uint32_t cpu_super_cnt;
	uint32_t cpu_super_total;
	uint32_t gpu_4m_cnt;
	uint32_t gpu_pde_total;
	uint32_t sample_pa;
	uint32_t sample_par;
	uint32_t sample_gpu_pde;
	uint32_t sample_gpu_shift;
	uint32_t sample_gpu_entries;
} MappingSummary;

typedef struct TestResults {
	int                         free_ret;
	SceKernelFreeMemorySizeInfo free_before;

	uint32_t  main_mb;
	int       main_16m_cnt;
	int       main_1m_cnt;
	int       main_stop_err;
	uint32_t  main_w_mibs;
	uint32_t  main_r_mibs;
	ErrSample main_err;

	uint32_t  cd_alloc_mb;
	uint32_t  gxm_pb_mb;
	uint32_t  fb_cdram_mb;
	uint32_t  cd_total_mb;
	int       cd_4m_cnt;
	int       cd_1m_cnt;
	int       cd_stop_err;
	void     *cd_hi_va;
	uint32_t  cd_w_mibs;
	uint32_t  cd_r_mibs;
	ErrSample cd_err;

	int       gpu_map_main_ret;
	int       gpu_map_cd_ret;
	int       gpu_copy1_ret;
	int       gpu_copy2_ret;
	int       gpu_finish_ret;
	uint32_t  gpu_mibs;
	ErrSample gpu_cd_err;
	ErrSample gpu_main_err;

	uint32_t  phy_mb;
	int       phy_cnt;
	ErrSample phy_err;

	uint32_t  single_main_mb;
	void     *single_main_va;
	uint32_t  single_main_w_mibs;
	uint32_t  single_main_r_mibs;
	ErrSample single_main_err;
	MappingSummary single_main_map;
	uint32_t  tlb_384m_ns_x10;

	int       cd_big_alloc_ret;
	int       cd_big_map_ret;
	void     *cd_big_va;
	ErrSample cd_big_err;
	MappingSummary cd_big_map;

	uint32_t  unc_mb;
	int       unc_16m_cnt;
	int       unc_4m_cnt;
	int       unc_stop_err;
	void     *unc_lo_va;
	void     *unc_hi_va;
	int       unc_map_ret;
	int       unc_dma_ret;
	uint32_t  unc_w_mibs;
	uint32_t  unc_r_mibs;
	ErrSample unc_err;
	ErrSample unc_dma_err;
	MappingSummary unc_map;

	uint64_t  total_bytes_rw;
	uint64_t  total_elapsed_us;
	uint32_t  total_errors;
	int       all_pass;
	int       log_ok;
} TestResults;

/* GXM setup and presentation */

static void display_cb(const void *callback_data)
{
	const DisplayData *d = (const DisplayData *)callback_data;
	SceDisplayFrameBuf fb = {
		.size        = sizeof(fb),
		.base        = d->addr,
		.pitch       = FB_STRIDE,
		.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8,
		.width       = FB_W,
		.height      = FB_H,
	};

	sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
	sceDisplayWaitVblankStart();
}

static int gxm_alloc_and_map(
	const char *name,
	SceKernelMemBlockType type,
	uint32_t size,
	SceGxmMemoryAttribFlags attr,
	SceUID *uid_out,
	void **base_out)
{
	SceUID uid = sceKernelAllocMemBlock(name, type, size, NULL);
	if (uid < 0)
		return uid;

	void *base = NULL;
	int ret = sceKernelGetMemBlockBase(uid, &base);
	if (ret < 0) {
		sceKernelFreeMemBlock(uid);
		return ret;
	}

	ret = sceGxmMapMemory(base, size, attr);
	if (ret < 0) {
		sceKernelFreeMemBlock(uid);
		return ret;
	}

	*uid_out  = uid;
	*base_out = base;
	return 0;
}

static int alloc_fb_pair(FbUi *fb, const char *name, SceKernelMemBlockType type, uint32_t alloc_sz)
{
	for (int i = 0; i < 2; i++) {
		SceUID uid = sceKernelAllocMemBlock(name, type, alloc_sz, NULL);
		if (uid < 0) {
			fb_fini(fb);
			fb->fb[0] = fb->fb[1] = NULL;
			return uid;
		}

		fb->mem_id[i] = uid;
		sceKernelGetMemBlockBase(uid, (void **)&fb->fb[i]);
		memset(fb->fb[i], 0, FB_SIZE);
	}

	return 0;
}

static int init_gxm_context(GxmState *g)
{
	void *host_mem = NULL;
	void *vdm      = NULL;
	void *vtx      = NULL;
	void *frag     = NULL;
	void *usse     = NULL;

	uint32_t host_alloc = (SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE + ALIGN_PAGE_MASK) & ~ALIGN_PAGE_MASK;
	g->ctx_mem = sceKernelAllocMemBlock(
		"GxmCtxHost", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, host_alloc, NULL);
	if (g->ctx_mem < 0)
		return g->ctx_mem;
	sceKernelGetMemBlockBase(g->ctx_mem, &host_mem);

	int ret;

	ret = gxm_alloc_and_map(
		"GxmVDM", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
		RING_BUF_SZ, SCE_GXM_MEMORY_ATTRIB_READ, &g->vdm_mem, &vdm);
	if (ret < 0)
		return ret;

	ret = gxm_alloc_and_map(
		"GxmVTX", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
		RING_BUF_SZ, SCE_GXM_MEMORY_ATTRIB_READ, &g->vtx_mem, &vtx);
	if (ret < 0)
		return ret;

	ret = gxm_alloc_and_map(
		"GxmFRG", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
		RING_BUF_SZ, SCE_GXM_MEMORY_ATTRIB_READ, &g->frag_mem, &frag);
	if (ret < 0)
		return ret;

	g->usse_mem = sceKernelAllocMemBlock(
		"GxmUSSE", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, RING_BUF_SZ, NULL);
	if (g->usse_mem < 0)
		return g->usse_mem;

	uint32_t usse_off = 0;
	sceKernelGetMemBlockBase(g->usse_mem, &usse);
	ret = sceGxmMapFragmentUsseMemory(usse, RING_BUF_SZ, &usse_off);
	if (ret < 0)
		return ret;

	SceGxmContextParams cp = {
		.hostMem                      = host_mem,
		.hostMemSize                  = host_alloc,
		.vdmRingBufferMem             = vdm,
		.vdmRingBufferMemSize         = RING_BUF_SZ,
		.vertexRingBufferMem          = vtx,
		.vertexRingBufferMemSize      = RING_BUF_SZ,
		.fragmentRingBufferMem        = frag,
		.fragmentRingBufferMemSize    = RING_BUF_SZ,
		.fragmentUsseRingBufferMem    = usse,
		.fragmentUsseRingBufferMemSize = RING_BUF_SZ,
		.fragmentUsseRingBufferOffset = usse_off,
	};

	return sceGxmCreateContext(&cp, &g->ctx);
}

static int gxm_setup(GxmState *g)
{
	memset(g, 0, sizeof(*g));
	g->ctx_mem      = INVALID_UID;
	g->vdm_mem      = INVALID_UID;
	g->vtx_mem      = INVALID_UID;
	g->frag_mem     = INVALID_UID;
	g->usse_mem     = INVALID_UID;
	g->fb.mem_id[0] = INVALID_UID;
	g->fb.mem_id[1] = INVALID_UID;

	SceGxmInitializeParams initp = {
		.flags                        = 0,
		.displayQueueMaxPendingCount  = 2,
		.displayQueueCallback         = display_cb,
		.displayQueueCallbackDataSize = sizeof(DisplayData),
		.parameterBufferSize          = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE,
	};
	g->gxm_init_ret = sceGxmInitialize(&initp);

	uint32_t fb_alloc = (FB_SIZE + ALIGN_CDRAM_MASK) & ~ALIGN_CDRAM_MASK;
	int fb_ret = alloc_fb_pair(&g->fb, "GxmFB", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, fb_alloc);

	if (fb_ret < 0) {
		g->fb_alloc_ret   = fb_ret;
		g->fb_in_cdram    = 0;
		g->fb_cdram_bytes = 0;
		return alloc_fb_pair(&g->fb, "FbFallback", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, fb_alloc);
	}

	g->fb_in_cdram    = 1;
	g->fb_cdram_bytes = fb_alloc * 2u;

	if (g->gxm_init_ret < 0)
		return 0;

	for (int i = 0; i < 2; i++) {
		int r = sceGxmMapMemory(
			g->fb.fb[i], fb_alloc,
			SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
		if (r < 0) {
			g->gxm_fb_map_ret = r;
			return 0;
		}

		sceGxmColorSurfaceInit(
			&g->surf[i],
			SCE_GXM_COLOR_FORMAT_A8B8G8R8,
			SCE_GXM_COLOR_SURFACE_LINEAR,
			SCE_GXM_COLOR_SURFACE_SCALE_NONE,
			SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
			FB_W, FB_H, FB_STRIDE, g->fb.fb[i]);
		sceGxmSyncObjectCreate(&g->sync[i]);
	}

	g->gxm_ctx_ret = init_gxm_context(g);
	if (g->gxm_ctx_ret == 0)
		g->initialized = 1;

	return 0;
}

static void gxm_teardown(GxmState *g)
{
	if (g->ctx)
		sceGxmDestroyContext(g->ctx);

	for (int i = 0; i < 2; i++) {
		if (g->sync[i])
			sceGxmSyncObjectDestroy(g->sync[i]);
	}

	if (g->gxm_init_ret == 0)
		sceGxmTerminate();

	if (g->vdm_mem  >= 0) sceKernelFreeMemBlock(g->vdm_mem);
	if (g->vtx_mem  >= 0) sceKernelFreeMemBlock(g->vtx_mem);
	if (g->frag_mem >= 0) sceKernelFreeMemBlock(g->frag_mem);
	if (g->usse_mem >= 0) sceKernelFreeMemBlock(g->usse_mem);
	if (g->ctx_mem  >= 0) sceKernelFreeMemBlock(g->ctx_mem);

	fb_fini(&g->fb);
}

static void gxm_present(GxmState *g)
{
	if (!g->fb.fb[0] || !g->fb.fb[1])
		return;

	if (g->initialized && g->sync[0] && g->sync[1]) {
		int cur  = g->fb.back;
		int prev = cur ^ 1;
		DisplayData dd = { .addr = g->fb.fb[cur] };

		if (sceGxmDisplayQueueAddEntry(g->sync[prev], g->sync[cur], &dd) == 0) {
			sceGxmDisplayQueueFinish();
			g->fb.back = prev;
			return;
		}
	}

	fb_present(&g->fb);
}

/* memory pattern write and verify kernels */

static inline void record_err(ErrSample *err, const uint32_t *addr, uint32_t exp, uint32_t got)
{
	if (err->count == 0) {
		err->first_addr = (uint32_t)(uintptr_t)addr;
		err->first_exp  = exp;
		err->first_got  = got;
	}
	err->count++;
}

static __attribute__((noinline)) void mem_write_pattern(
	void *base, uint32_t bytes, uint32_t seed)
{
	uint32_t *__restrict__ p = (uint32_t *)base;
	uint32_t n = bytes >> 2;
	uint32_t s = seed;
	uint32_t i = 0;

	for (; i + 4u <= n; i += 4u) {
		uint32_t w0 = s ^ (s >> 16); s += WEYL_STEP;
		uint32_t w1 = s ^ (s >> 16); s += WEYL_STEP;
		uint32_t w2 = s ^ (s >> 16); s += WEYL_STEP;
		uint32_t w3 = s ^ (s >> 16); s += WEYL_STEP;

		p[i + 0] = w0;
		p[i + 1] = w1;
		p[i + 2] = w2;
		p[i + 3] = w3;
	}

	for (; i < n; i++) {
		p[i] = s ^ (s >> 16);
		s   += WEYL_STEP;
	}

	__asm__ volatile("" ::: "memory");
}

static __attribute__((noinline)) void mem_verify_and_invert(
	void *base, uint32_t bytes, uint32_t seed, ErrSample *err)
{
	__asm__ volatile("" ::: "memory");

	uint32_t *__restrict__ p = (uint32_t *)base;
	uint32_t n = bytes >> 2;
	uint32_t s = seed;
	uint32_t i = 0;

	for (; i + 4u <= n; i += 4u) {
		uint32_t w0 = s ^ (s >> 16); s += WEYL_STEP;
		uint32_t w1 = s ^ (s >> 16); s += WEYL_STEP;
		uint32_t w2 = s ^ (s >> 16); s += WEYL_STEP;
		uint32_t w3 = s ^ (s >> 16); s += WEYL_STEP;

		uint32_t r0 = p[i + 0];
		uint32_t r1 = p[i + 1];
		uint32_t r2 = p[i + 2];
		uint32_t r3 = p[i + 3];

		if (__builtin_expect((r0 ^ w0) | (r1 ^ w1) | (r2 ^ w2) | (r3 ^ w3), 0)) {
			if (r0 != w0) record_err(err, &p[i + 0], w0, r0);
			if (r1 != w1) record_err(err, &p[i + 1], w1, r1);
			if (r2 != w2) record_err(err, &p[i + 2], w2, r2);
			if (r3 != w3) record_err(err, &p[i + 3], w3, r3);
		}

		p[i + 0] = ~w0;
		p[i + 1] = ~w1;
		p[i + 2] = ~w2;
		p[i + 3] = ~w3;
	}

	for (; i < n; i++) {
		uint32_t w = s ^ (s >> 16);
		s += WEYL_STEP;

		uint32_t r = p[i];
		if (__builtin_expect(r != w, 0))
			record_err(err, &p[i], w, r);
		p[i] = ~w;
	}

	__asm__ volatile("" ::: "memory");
}

static __attribute__((noinline)) void mem_verify_pattern(
	const void *base, uint32_t bytes, uint32_t seed, int invert, ErrSample *err)
{
	__asm__ volatile("" ::: "memory");

	const uint32_t *__restrict__ p = (const uint32_t *)base;
	uint32_t n    = bytes >> 2;
	uint32_t s    = seed;
	uint32_t mask = invert ? 0xFFFFFFFFu : 0u;
	uint32_t i    = 0;

	for (; i + 4u <= n; i += 4u) {
		uint32_t w0 = (s ^ (s >> 16)) ^ mask; s += WEYL_STEP;
		uint32_t w1 = (s ^ (s >> 16)) ^ mask; s += WEYL_STEP;
		uint32_t w2 = (s ^ (s >> 16)) ^ mask; s += WEYL_STEP;
		uint32_t w3 = (s ^ (s >> 16)) ^ mask; s += WEYL_STEP;

		uint32_t r0 = p[i + 0];
		uint32_t r1 = p[i + 1];
		uint32_t r2 = p[i + 2];
		uint32_t r3 = p[i + 3];

		if (__builtin_expect((r0 ^ w0) | (r1 ^ w1) | (r2 ^ w2) | (r3 ^ w3), 0)) {
			if (r0 != w0) record_err(err, &p[i + 0], w0, r0);
			if (r1 != w1) record_err(err, &p[i + 1], w1, r1);
			if (r2 != w2) record_err(err, &p[i + 2], w2, r2);
			if (r3 != w3) record_err(err, &p[i + 3], w3, r3);
		}
	}

	for (; i < n; i++) {
		uint32_t w = (s ^ (s >> 16)) ^ mask;
		s += WEYL_STEP;

		uint32_t r = p[i];
		if (__builtin_expect(r != w, 0))
			record_err(err, &p[i], w, r);
	}

	__asm__ volatile("" ::: "memory");
}

static __attribute__((noinline)) void mem_fill_const(
	void *base, uint32_t bytes, uint32_t val)
{
	uint32_t *__restrict__ p = (uint32_t *)base;
	uint32_t n = bytes >> 2;
	uint32_t i = 0;

	for (; i + 4u <= n; i += 4u) {
		p[i + 0] = val;
		p[i + 1] = val;
		p[i + 2] = val;
		p[i + 3] = val;
	}

	for (; i < n; i++)
		p[i] = val;

	__asm__ volatile("" ::: "memory");
}

static uint32_t calc_mibs(uint64_t bytes, uint64_t elapsed_us)
{
	if (elapsed_us == 0)
		return 0;

	return (uint32_t)((bytes * 1000000ull) / (elapsed_us * (uint64_t)ONE_MIB));
}

static int is_weak_syscall_resolved(const void *fn_ptr)
{
	uintptr_t addr = (uintptr_t)fn_ptr & ~ARM_THUMB_BIT_MASK;
	if (addr == 0)
		return 0;

	uint32_t insn = *(const volatile uint32_t *)addr;
	return (insn & ARM_MOVW_R12_MASK) == ARM_MOVW_R12_OPCODE;
}

static int inspect_mapping(const void *va, GameosMappingInfo *out)
{
	memset(out, 0, sizeof(*out));
	if (!is_weak_syscall_resolved((const void *)&gameosRuntimeInspectMapping))
		return STATUS_NOT_RUN;

	return gameosRuntimeInspectMapping(va, out);
}

static void inspect_range_pages(const void *base, uint32_t size, MappingSummary *sum)
{
	const uint8_t *p = (const uint8_t *)base;

	for (uint32_t off = 0; off + FOUR_MIB <= size; off += FOUR_MIB) {
		GameosMappingInfo mi;
		if (inspect_mapping(p + off, &mi) < 0)
			continue;

		if (sum->gpu_pde_total == 0) {
			sum->sample_pa          = mi.pa;
			sum->sample_par         = mi.cpu_par;
			sum->sample_gpu_pde     = mi.gpu_pde;
			sum->sample_gpu_shift   = mi.gpu_page_shift;
			sum->sample_gpu_entries = mi.gpu_pt_entries;
		}

		sum->gpu_pde_total++;
		if (mi.gpu_page_shift == GPU_PAGE_SHIFT_4M &&
		    (mi.gpu_pde & GPU_PDE_FLAG_MASK) == GPU_PDE_FLAG_4M &&
		    mi.gpu_pt_entries == 1u) {
			sum->gpu_4m_cnt++;
		}

		if ((off & (SIXTEEN_MIB - 1u)) == 0u && off + SIXTEEN_MIB <= size) {
			sum->cpu_super_total++;
			if (mi.cpu_supersection != 0u)
				sum->cpu_super_cnt++;
		}
	}
}

/*
 * Measures pure Cortex-A9 TLB latency across 384 distinct 1 MiB-spaced cache
 * lines (12 KiB total working set, 100% resident in 32 KiB 4-way L1D cache):
 *   - 1 MiB sections:       384 pages > 128-entry main TLB -> heavy TLB walks
 *   - 16 MiB supersections: 24 supersections < 32-entry micro-TLB -> L1+uTLB hit
 * Returns tenths of a nanosecond per access.
 */
static __attribute__((noinline)) uint32_t bench_tlb_384m(const void *base, uint32_t size_bytes)
{
	if (size_bytes < TLB_BENCH_SPAN_BYTES)
		return 0;

	const uint8_t *p   = (const uint8_t *)base;
	uint32_t       acc = 0;

	for (uint32_t it = 0; it < TLB_BENCH_WARMUP_ITERS; it++) {
		for (uint32_t s = 0; s < TLB_BENCH_SLOTS; s++) {
			uint32_t off = (s << 20) + ((s & TLB_BENCH_SET_MASK) << TLB_BENCH_LINE_SHIFT);
			acc ^= *(const volatile uint32_t *)(p + off);
		}
	}

	uint64_t t0 = sceKernelGetProcessTimeWide();
	for (uint32_t it = 0; it < TLB_BENCH_MEASURE_ITERS; it++) {
		for (uint32_t s = 0; s < TLB_BENCH_SLOTS; s++) {
			uint32_t off = (s << 20) + ((s & TLB_BENCH_SET_MASK) << TLB_BENCH_LINE_SHIFT);
			acc += *(const volatile uint32_t *)(p + off);
		}
	}
	uint64_t elapsed_us = sceKernelGetProcessTimeWide() - t0;

	__asm__ volatile("" : "+r"(acc) :: "memory");
	if (elapsed_us == 0)
		return 0;

	uint64_t total_accesses = (uint64_t)TLB_BENCH_MEASURE_ITERS * (uint64_t)TLB_BENCH_SLOTS;
	return (uint32_t)((elapsed_us * 10000ull) / total_accesses);
}

static uint32_t make_slot_seed(const void *base, uint32_t seed_base, int index, uint32_t salt)
{
	return (uint32_t)(uintptr_t)base ^ (seed_base + (uint32_t)index * SEED_SLOT_STRIDE) ^ salt;
}

static int is_gpu_ok(const GxmState *gxm, const TestResults *res)
{
	return gxm->initialized &&
	       res->gpu_map_main_ret == 0 && res->gpu_map_cd_ret == 0 &&
	       res->gpu_copy1_ret    == 0 && res->gpu_copy2_ret  == 0 &&
	       res->gpu_finish_ret   == 0 &&
	       res->gpu_cd_err.count == 0 && res->gpu_main_err.count == 0;
}

static int alloc_chunk_series(
	const char *name,
	SceKernelMemBlockType type,
	uint32_t chunk_sz,
	int max_chunks,
	uint32_t seed_base,
	uint32_t salt,
	BlockSlot *slots,
	int *slot_cnt,
	int *stop_err_out,
	void **last_va_out)
{
	int added = 0;

	for (int i = 0; i < max_chunks; i++) {
		SceUID uid = sceKernelAllocMemBlock(name, type, chunk_sz, NULL);
		if (uid < 0) {
			if (stop_err_out)
				*stop_err_out = uid;
			break;
		}

		void *base = NULL;
		sceKernelGetMemBlockBase(uid, &base);

		BlockSlot *slot = &slots[*slot_cnt];
		slot->uid  = uid;
		slot->base = base;
		slot->size = chunk_sz;
		slot->seed = make_slot_seed(base, seed_base, i, salt);

		if (last_va_out)
			*last_va_out = base;

		(*slot_cnt)++;
		added++;
	}

	return added;
}

static void free_block_slots(const BlockSlot *slots, int count)
{
	for (int i = 0; i < count; i++)
		sceKernelFreeMemBlock(slots[i].uid);
}

/* progress screen and report output */

static void draw_progress(
	GxmState *g,
	int step,
	const char *step_title,
	const char *detail,
	uint32_t done_mb,
	uint32_t total_mb,
	uint64_t total_bytes_rw,
	uint32_t total_errs)
{
	if (!g->fb.fb[0] || !g->fb.fb[1])
		return;

	fb_clear(&g->fb, COL_BG);
	fb_rect(&g->fb, 0, 0, FB_W, 56, COL_BAR);
	fb_printf(
		&g->fb, 24, 16, COL_CYAN, 2,
		"GameOS Full Read/Write Memory Test (%d/%d)", step, MEMTEST_STEPS);

	fb_puts(&g->fb, 24, 96,  COL_WHITE,  2, step_title);
	fb_puts(&g->fb, 24, 136, COL_YELLOW, 2, detail);

	const int bx = 24;
	const int by = 188;
	const int bw = FB_W - 48;
	const int bh = 32;

	fb_rect(&g->fb, bx, by, bw, bh, COL_BAR_BG);

	uint32_t pct = (total_mb > 0) ? (done_mb * 100u) / total_mb : 100u;
	if (pct > 100u)
		pct = 100u;

	int fill_w = (int)((uint64_t)(bw - 4) * pct / 100u);
	if (fill_w > 0)
		fb_rect(&g->fb, bx + 2, by + 2, fill_w, bh - 4, total_errs == 0 ? COL_BAR_FILL : COL_RED);

	uint32_t rw_mb = (uint32_t)(total_bytes_rw >> 20);
	fb_printf(&g->fb, 24, 240, COL_WHITE, 2, "Progress : %3u%%  (%u / %u MiB)", pct, done_mb, total_mb);
	fb_printf(&g->fb, 24, 280, COL_CYAN,  2, "Real I/O : %u MiB written & verified so far", rw_mb);
	fb_printf(&g->fb, 24, 320, total_errs == 0 ? COL_GREEN : COL_RED, 2, "Bit Errs : %u", total_errs);

	fb_rect(&g->fb, 0, FB_H - 52, FB_W, 52, COL_BAR);
	fb_puts(&g->fb, 24, FB_H - 36, COL_GRAY, 2, "Testing 100% of every allocated word - please wait...");
	gxm_present(g);
}

static int write_report_file(const char *path, const char *s, int len)
{
	sceIoMkdir("ux0:data", 0777);

	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return 0;

	sceIoWrite(fd, s, len);
	sceIoClose(fd);
	return 1;
}

/* test phases */

static void test_main_ram(
	GxmState *gxm,
	uint32_t salt,
	BlockSlot *blks,
	int *blk_cnt,
	TestResults *res)
{
	draw_progress(
		gxm, 1, "LPDDR2 Main RAM (USER_RW)",
		"Allocating all available LPDDR2 blocks...",
		0, 1, 0, 0);

	res->main_16m_cnt = alloc_chunk_series(
		"MTMain16", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, MAIN_CHUNK_SZ,
		MAX_MAIN_CHUNKS, SEED_MAIN16_BASE, salt,
		blks, blk_cnt, &res->main_stop_err, NULL);

	res->main_1m_cnt = alloc_chunk_series(
		"MTMain1", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, ONE_MIB,
		MAX_MAIN1_CHUNKS, SEED_MAIN1_BASE, salt,
		blks, blk_cnt, NULL, NULL);

	res->main_mb = (uint32_t)res->main_16m_cnt * 16u + (uint32_t)res->main_1m_cnt;

	uint64_t write_us = 0;
	uint32_t done_mb  = 0;

	for (int i = 0; i < *blk_cnt; i++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_write_pattern(blks[i].base, blks[i].size, blks[i].seed);
		write_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += blks[i].size;
		done_mb             += blks[i].size >> 20;

		if (blks[i].size >= MAIN_CHUNK_SZ || i == *blk_cnt - 1) {
			draw_progress(
				gxm, 1, "LPDDR2 Main RAM (USER_RW)",
				"Pass 1/3: Writing unique pattern to 100% of RAM...",
				done_mb, res->main_mb, res->total_bytes_rw, res->main_err.count);
		}
	}
	res->main_w_mibs = calc_mibs((uint64_t)res->main_mb << 20, write_us);

	done_mb = 0;
	for (int i = 0; i < *blk_cnt; i++) {
		mem_verify_and_invert(blks[i].base, blks[i].size, blks[i].seed, &res->main_err);

		res->total_bytes_rw += (uint64_t)blks[i].size * 2ull;
		done_mb             += blks[i].size >> 20;

		if (blks[i].size >= MAIN_CHUNK_SZ || i == *blk_cnt - 1) {
			draw_progress(
				gxm, 1, "LPDDR2 Main RAM (USER_RW)",
				"Pass 2/3: Verifying 100% & inverting every bit...",
				done_mb, res->main_mb, res->total_bytes_rw, res->main_err.count);
		}
	}

	uint64_t read_us = 0;
	done_mb = 0;

	for (int i = 0; i < *blk_cnt; i++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_verify_pattern(blks[i].base, blks[i].size, blks[i].seed, 1, &res->main_err);
		read_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += blks[i].size;
		done_mb             += blks[i].size >> 20;

		if (blks[i].size >= MAIN_CHUNK_SZ || i == *blk_cnt - 1) {
			draw_progress(
				gxm, 1, "LPDDR2 Main RAM (USER_RW)",
				"Pass 3/3: Verifying 100% complement readback...",
				done_mb, res->main_mb, res->total_bytes_rw, res->main_err.count);
		}
	}
	res->main_r_mibs = calc_mibs((uint64_t)res->main_mb << 20, read_us);
}

static void test_cdram(
	GxmState *gxm,
	uint32_t salt,
	BlockSlot *blks,
	int *blk_cnt,
	TestResults *res)
{
	draw_progress(
		gxm, 2, "CDRAM VRAM (USER_CDRAM_RW)",
		"Allocating all available CDRAM while LPDDR2 stays held...",
		0, 1, res->total_bytes_rw, res->main_err.count);

	res->cd_4m_cnt = alloc_chunk_series(
		"MTCD4", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, CDRAM_CHUNK_SZ,
		MAX_CDRAM_CHUNKS, SEED_CD4_BASE, salt,
		blks, blk_cnt, &res->cd_stop_err, &res->cd_hi_va);

	res->cd_1m_cnt = alloc_chunk_series(
		"MTCD1", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ONE_MIB,
		MAX_CDRAM1_CHUNKS, SEED_CD1_BASE, salt,
		blks, blk_cnt, NULL, NULL);

	res->cd_alloc_mb = (uint32_t)res->cd_4m_cnt * 4u + (uint32_t)res->cd_1m_cnt;
	res->cd_total_mb = res->cd_alloc_mb + res->gxm_pb_mb + res->fb_cdram_mb;

	uint64_t write_us = 0;
	uint32_t done_mb  = 0;

	for (int i = 0; i < *blk_cnt; i++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_write_pattern(blks[i].base, blks[i].size, blks[i].seed);
		write_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += blks[i].size;
		done_mb             += blks[i].size >> 20;

		if ((i & 1) == 1 || i == *blk_cnt - 1) {
			draw_progress(
				gxm, 2, "CDRAM VRAM (USER_CDRAM_RW)",
				"Pass 1/2: Writing unique pattern to 100% of CDRAM...",
				done_mb, res->cd_alloc_mb, res->total_bytes_rw,
				res->main_err.count + res->cd_err.count);
		}
	}
	res->cd_w_mibs = calc_mibs((uint64_t)res->cd_alloc_mb << 20, write_us);

	uint64_t read_us = 0;
	done_mb = 0;

	for (int i = 0; i < *blk_cnt; i++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_verify_pattern(blks[i].base, blks[i].size, blks[i].seed, 0, &res->cd_err);
		read_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += blks[i].size;
		done_mb             += blks[i].size >> 20;

		if ((i & 1) == 1 || i == *blk_cnt - 1) {
			draw_progress(
				gxm, 2, "CDRAM VRAM (USER_CDRAM_RW)",
				"Pass 2/2: Reading & verifying 100% of CDRAM...",
				done_mb, res->cd_alloc_mb, res->total_bytes_rw,
				res->main_err.count + res->cd_err.count);
		}
	}
	res->cd_r_mibs = calc_mibs((uint64_t)res->cd_alloc_mb << 20, read_us);
}

static int gpu_transfer_copy_4m(const void *src, void *dst)
{
	return sceGxmTransferCopy(
		GPU_XFER_W, GPU_XFER_H,
		0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
		SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR,
		src, 0, 0, (int32_t)GPU_XFER_STRIDE,
		SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR,
		dst, 0, 0, (int32_t)GPU_XFER_STRIDE,
		NULL, 0, NULL);
}

static void test_sgx_dma(
	GxmState *gxm,
	uint32_t salt,
	void *hi_main,
	void *hi_cd,
	TestResults *res)
{
	draw_progress(
		gxm, 3, "SGX543 GPU Hardware Transfer",
		"Mapping highest LPDDR2 + reclaimed top CDRAM into SGX MMU...",
		0, 8, res->total_bytes_rw, res->main_err.count + res->cd_err.count);

	if (!gxm->initialized || !hi_main || !hi_cd)
		return;

	const SceGxmMemoryAttribFlags rw = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;
	res->gpu_map_main_ret = sceGxmMapMemory(hi_main, MAIN_CHUNK_SZ,  rw);
	res->gpu_map_cd_ret   = sceGxmMapMemory(hi_cd,   CDRAM_CHUNK_SZ, rw);

	if (res->gpu_map_main_ret != 0 || res->gpu_map_cd_ret != 0)
		goto unmap;

	uint8_t *src_main = (uint8_t *)hi_main;
	uint8_t *dst_main = (uint8_t *)hi_main + GPU_XFER_BYTES;
	uint32_t gpu_seed = SEED_GPU_BASE ^ salt;

	mem_write_pattern(src_main, GPU_XFER_BYTES, gpu_seed);
	mem_fill_const(hi_cd,    GPU_XFER_BYTES, POISON_CDRAM);
	mem_fill_const(dst_main, GPU_XFER_BYTES, POISON_MAIN);

	draw_progress(
		gxm, 3, "SGX543 GPU Hardware Transfer",
		"Running 4 MiB GPU DMA: Hi-Main -> Hi-CDRAM -> Hi-Main...",
		4, 8, res->total_bytes_rw, res->main_err.count + res->cd_err.count);

	uint64_t t0 = sceKernelGetProcessTimeWide();

	res->gpu_copy1_ret = gpu_transfer_copy_4m(src_main, hi_cd);
	int fin1 = (res->gpu_copy1_ret == 0) ? sceGxmTransferFinish() : res->gpu_copy1_ret;

	res->gpu_copy2_ret  = (fin1 == 0) ? gpu_transfer_copy_4m(hi_cd, dst_main) : fin1;
	res->gpu_finish_ret = (res->gpu_copy2_ret == 0) ? sceGxmTransferFinish() : res->gpu_copy2_ret;

	uint64_t gpu_us = sceKernelGetProcessTimeWide() - t0;
	res->gpu_mibs   = calc_mibs((uint64_t)GPU_XFER_BYTES * 2ull, gpu_us);

	mem_verify_pattern(hi_cd,    GPU_XFER_BYTES, gpu_seed, 0, &res->gpu_cd_err);
	mem_verify_pattern(dst_main, GPU_XFER_BYTES, gpu_seed, 0, &res->gpu_main_err);
	res->total_bytes_rw += (uint64_t)GPU_XFER_BYTES * 4ull;

unmap:
	if (res->gpu_map_cd_ret == 0)
		sceGxmUnmapMemory(hi_cd);
	if (res->gpu_map_main_ret == 0)
		sceGxmUnmapMemory(hi_main);
}

static void test_phycont(GxmState *gxm, uint32_t salt, TestResults *res)
{
	uint32_t errs_so_far =
		res->main_err.count + res->cd_err.count +
		res->gpu_cd_err.count + res->gpu_main_err.count;

	draw_progress(
		gxm, 4, "PhyCont RAM (USER_MAIN_PHYCONT_RW)",
		"Testing 100% of all physically contiguous RAM blocks...",
		0, 1, res->total_bytes_rw, errs_so_far);

	BlockSlot blks[MAX_PHY_CHUNKS];
	int total = 0;

	res->phy_cnt = alloc_chunk_series(
		"MTPhy1", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, ONE_MIB,
		MAX_PHY_CHUNKS, SEED_PHY_BASE, salt,
		blks, &total, NULL, NULL);
	res->phy_mb = (uint32_t)res->phy_cnt;

	for (int i = 0; i < total; i++) {
		mem_write_pattern(blks[i].base, blks[i].size, blks[i].seed);
		res->total_bytes_rw += blks[i].size;
	}

	for (int i = 0; i < total; i++) {
		mem_verify_and_invert(blks[i].base, blks[i].size, blks[i].seed, &res->phy_err);
		res->total_bytes_rw += (uint64_t)blks[i].size * 2ull;
	}

	for (int i = 0; i < total; i++) {
		mem_verify_pattern(blks[i].base, blks[i].size, blks[i].seed, 1, &res->phy_err);
		res->total_bytes_rw += blks[i].size;
	}

	free_block_slots(blks, total);
}

static void test_contiguous_main(GxmState *gxm, uint32_t salt, TestResults *res)
{
	uint32_t try_mb = (res->main_mb > SINGLE_MAIN_STEP_MB)
	                ? (res->main_mb & ~(SINGLE_MAIN_STEP_MB - 1u))
	                : SINGLE_MAIN_STEP_MB;

	SceUID uid = INVALID_UID;
	while (try_mb >= SINGLE_MAIN_STEP_MB) {
		uid = sceKernelAllocMemBlock(
			"MTSingleMain", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, try_mb * ONE_MIB, NULL);
		if (uid >= 0)
			break;
		try_mb -= SINGLE_MAIN_STEP_MB;
	}

	if (uid < 0)
		return;

	res->single_main_mb = try_mb;
	sceKernelGetMemBlockBase(uid, &res->single_main_va);

	uint32_t base_seed = (uint32_t)(uintptr_t)res->single_main_va ^ SEED_SINGLE_MAIN_BASE ^ salt;
	uint32_t total_sz  = try_mb * ONE_MIB;
	uint64_t write_us  = 0;
	uint64_t read_us   = 0;

	for (uint32_t off = 0; off < total_sz; off += SINGLE_MAIN_SLICE_SZ) {
		uint32_t seg      = (total_sz - off > SINGLE_MAIN_SLICE_SZ) ? SINGLE_MAIN_SLICE_SZ : (total_sz - off);
		uint32_t seg_seed = base_seed + (off >> 2) * WEYL_STEP;

		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_write_pattern((uint8_t *)res->single_main_va + off, seg, seg_seed);
		write_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += seg;
		draw_progress(
			gxm, 5, "Single Contiguous Arena Proof",
			"Writing 100% of single contiguous USER_RW heap...",
			(off + seg) >> 20, try_mb, res->total_bytes_rw,
			res->main_err.count + res->cd_err.count + res->single_main_err.count);
	}

	for (uint32_t off = 0; off < total_sz; off += SINGLE_MAIN_SLICE_SZ) {
		uint32_t seg      = (total_sz - off > SINGLE_MAIN_SLICE_SZ) ? SINGLE_MAIN_SLICE_SZ : (total_sz - off);
		uint32_t seg_seed = base_seed + (off >> 2) * WEYL_STEP;

		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_verify_pattern((uint8_t *)res->single_main_va + off, seg, seg_seed, 0, &res->single_main_err);
		read_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += seg;
		draw_progress(
			gxm, 5, "Single Contiguous Arena Proof",
			"Verifying 100% of single contiguous USER_RW heap...",
			(off + seg) >> 20, try_mb, res->total_bytes_rw,
			res->main_err.count + res->cd_err.count + res->single_main_err.count);
	}

	res->single_main_w_mibs = calc_mibs(total_sz, write_us);
	res->single_main_r_mibs = calc_mibs(total_sz, read_us);

	inspect_range_pages(res->single_main_va, total_sz, &res->single_main_map);
	res->tlb_384m_ns_x10 = bench_tlb_384m(res->single_main_va, total_sz);

	sceKernelFreeMemBlock(uid);
}

static void test_contiguous_cdram(GxmState *gxm, uint32_t salt, TestResults *res)
{
	SceUID uid = sceKernelAllocMemBlock(
		"MTCDRAM96M", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, CDRAM_BIG_SZ, NULL);
	if (uid < 0) {
		res->cd_big_alloc_ret = uid;
		return;
	}

	res->cd_big_alloc_ret = 0;
	sceKernelGetMemBlockBase(uid, &res->cd_big_va);

	uint32_t base_seed = (uint32_t)(uintptr_t)res->cd_big_va ^ SEED_CD_BIG_BASE ^ salt;
	uint32_t total_mb  = CDRAM_BIG_SZ >> 20;

	for (uint32_t off = 0; off < CDRAM_BIG_SZ; off += CDRAM_BIG_SLICE_SZ) {
		uint32_t seg_seed = base_seed + (off >> 2) * WEYL_STEP;
		mem_write_pattern((uint8_t *)res->cd_big_va + off, CDRAM_BIG_SLICE_SZ, seg_seed);
		res->total_bytes_rw += CDRAM_BIG_SLICE_SZ;

		draw_progress(
			gxm, 5, "96 MiB Linear CDRAM Proof",
			"Writing 100% of single contiguous 96 MiB CDRAM...",
			(off + CDRAM_BIG_SLICE_SZ) >> 20, total_mb, res->total_bytes_rw,
			res->main_err.count + res->cd_err.count + res->cd_big_err.count);
	}

	for (uint32_t off = 0; off < CDRAM_BIG_SZ; off += CDRAM_BIG_SLICE_SZ) {
		uint32_t seg_seed = base_seed + (off >> 2) * WEYL_STEP;
		mem_verify_pattern((uint8_t *)res->cd_big_va + off, CDRAM_BIG_SLICE_SZ, seg_seed, 0, &res->cd_big_err);
		res->total_bytes_rw += CDRAM_BIG_SLICE_SZ;

		draw_progress(
			gxm, 5, "96 MiB Linear CDRAM Proof",
			"Verifying 100% of single contiguous 96 MiB CDRAM...",
			(off + CDRAM_BIG_SLICE_SZ) >> 20, total_mb, res->total_bytes_rw,
			res->main_err.count + res->cd_err.count + res->cd_big_err.count);
	}

	if (gxm->initialized) {
		res->cd_big_map_ret = sceGxmMapMemory(
			res->cd_big_va, CDRAM_BIG_SZ,
			SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
		if (res->cd_big_map_ret == 0) {
			inspect_range_pages(res->cd_big_va, CDRAM_BIG_SZ, &res->cd_big_map);
			sceGxmUnmapMemory(res->cd_big_va);
		}
	}

	sceKernelFreeMemBlock(uid);
}

static void test_uncache_arena(GxmState *gxm, uint32_t salt, TestResults *res)
{
	uint32_t errs_so_far =
		res->main_err.count + res->cd_err.count +
		res->gpu_cd_err.count + res->gpu_main_err.count +
		res->phy_err.count + res->single_main_err.count +
		res->cd_big_err.count;

	draw_progress(
		gxm, 6, "Uncached GPU Arena (USER_RW_UNCACHE)",
		"Allocating >256 MiB uncached LPDDR2 across 0x69000000..0x7FFFFFFF...",
		0, 1, res->total_bytes_rw, errs_so_far);

	BlockSlot blks[MAX_UNCACHE16_CHUNKS + MAX_UNCACHE4_CHUNKS];
	int total = 0;

	res->unc_16m_cnt = alloc_chunk_series(
		"MTUnc16", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, UNCACHE_CHUNK_SZ,
		MAX_UNCACHE16_CHUNKS, SEED_UNC16_BASE, salt,
		blks, &total, &res->unc_stop_err, NULL);

	res->unc_4m_cnt = alloc_chunk_series(
		"MTUnc4", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, UNCACHE_FINE_SZ,
		MAX_UNCACHE4_CHUNKS, SEED_UNC4_BASE, salt,
		blks, &total, NULL, NULL);

	res->unc_mb = (uint32_t)res->unc_16m_cnt * 16u + (uint32_t)res->unc_4m_cnt * 4u;
	if (total == 0)
		return;

	int lo_idx = 0;
	int hi_idx = 0;
	for (int i = 1; i < total; i++) {
		if ((uintptr_t)blks[i].base < (uintptr_t)blks[lo_idx].base)
			lo_idx = i;
		if ((uintptr_t)blks[i].base > (uintptr_t)blks[hi_idx].base)
			hi_idx = i;
	}
	res->unc_lo_va = blks[lo_idx].base;
	res->unc_hi_va = blks[hi_idx].base;

	int mapped_cnt = 0;
	if (gxm->initialized) {
		const SceGxmMemoryAttribFlags rw = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;
		res->unc_map_ret = 0;
		for (int i = 0; i < total; i++) {
			int r = sceGxmMapMemory(blks[i].base, blks[i].size, rw);
			if (r < 0) {
				res->unc_map_ret = r;
				break;
			}
			mapped_cnt++;
		}
	}

	uint64_t write_us = 0;
	uint32_t done_mb  = 0;

	for (int i = 0; i < total; i++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_write_pattern(blks[i].base, blks[i].size, blks[i].seed);
		write_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += blks[i].size;
		done_mb             += blks[i].size >> 20;

		draw_progress(
			gxm, 6, "Uncached GPU Arena (USER_RW_UNCACHE)",
			"Pass 1/2: Writing 100% of simultaneous SGX-mapped uncached RAM...",
			done_mb, res->unc_mb, res->total_bytes_rw, errs_so_far + res->unc_err.count);
	}
	res->unc_w_mibs = calc_mibs((uint64_t)res->unc_mb << 20, write_us);

	uint64_t read_us = 0;
	done_mb = 0;

	for (int i = 0; i < total; i++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		mem_verify_pattern(blks[i].base, blks[i].size, blks[i].seed, 0, &res->unc_err);
		read_us += sceKernelGetProcessTimeWide() - t0;

		res->total_bytes_rw += blks[i].size;
		done_mb             += blks[i].size >> 20;

		draw_progress(
			gxm, 6, "Uncached GPU Arena (USER_RW_UNCACHE)",
			"Pass 2/2: Verifying 100% of simultaneous SGX-mapped uncached RAM...",
			done_mb, res->unc_mb, res->total_bytes_rw, errs_so_far + res->unc_err.count);
	}
	res->unc_r_mibs = calc_mibs((uint64_t)res->unc_mb << 20, read_us);

	if (gxm->initialized && res->unc_map_ret == 0) {
		for (int i = 0; i < total; i++)
			inspect_range_pages(blks[i].base, blks[i].size, &res->unc_map);
	}

	/* Prove SGX543 DMA operates directly on the lowest reclaimed 0x69xxxxxx uncached block */
	if (gxm->initialized && res->unc_map_ret == 0) {
		SceUID cd_uid = INVALID_UID;
		void  *cd_buf = NULL;
		const SceGxmMemoryAttribFlags rw = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;

		int r = gxm_alloc_and_map(
			"MTUncDmaCD", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
			GPU_XFER_BYTES, rw, &cd_uid, &cd_buf);
		if (r == 0) {
			void    *unc_buf  = blks[lo_idx].base;
			uint32_t dma_seed = SEED_UNC_GPU_BASE ^ salt;

			mem_write_pattern(unc_buf, GPU_XFER_BYTES, dma_seed);
			mem_fill_const(cd_buf, GPU_XFER_BYTES, POISON_CDRAM);

			r = gpu_transfer_copy_4m(unc_buf, cd_buf);
			if (r == 0)
				r = sceGxmTransferFinish();
			if (r == 0) {
				mem_fill_const(unc_buf, GPU_XFER_BYTES, POISON_MAIN);
				r = gpu_transfer_copy_4m(cd_buf, unc_buf);
			}
			if (r == 0)
				r = sceGxmTransferFinish();

			res->unc_dma_ret = r;
			if (r == 0) {
				mem_verify_pattern(unc_buf, GPU_XFER_BYTES, dma_seed, 0, &res->unc_dma_err);
				res->total_bytes_rw += (uint64_t)GPU_XFER_BYTES * 3ull;
			}

			sceGxmUnmapMemory(cd_buf);
			sceKernelFreeMemBlock(cd_uid);
		} else {
			res->unc_dma_ret = r;
		}
	}

	for (int i = 0; i < mapped_cnt; i++)
		sceGxmUnmapMemory(blks[i].base);

	free_block_slots(blks, total);
}

static void write_memtest_report(const GxmState *gxm, int setup_ret, TestResults *res)
{
	uint32_t rw_mib     = (uint32_t)(res->total_bytes_rw >> 20);
	uint32_t sec_tenths = (uint32_t)(res->total_elapsed_us / 100000ull);
	char report[4096];

	int rlen = snprintf(
		report, sizeof(report),
		"=== PS Vita GameOS Full Read/Write Memory Test Report ===\n"
		"Verdict: %s\n"
		"Total Data Written & Verified: %u MiB (%u.%02u GiB) in %u.%us\n"
		"Total Bit Errors: %u\n\n"
		"sceKernelGetFreeMemorySize (ret=0x%08x):\n"
		"  size_user    = %u KiB (%u MiB)\n"
		"  size_cdram   = %u KiB (%u MiB) (+%u MiB GXM PB + %u MiB FBs)\n"
		"  size_phycont = %u KiB (%u MiB)\n\n"
		"1. LPDDR2 Main RAM (100%% Write + Verify/Invert + Complement Verify):\n"
		"  Allocated    = %u MiB (%dx16M + %dx1M, stop=0x%08x)\n"
		"  Throughput   = Write %u MiB/s | Read %u MiB/s\n"
		"  Errors       = %u (first: addr=0x%08x exp=0x%08x got=0x%08x)\n\n"
		"2. CDRAM VRAM (100%% Write + Verify while LPDDR2 held):\n"
		"  Allocated    = %u MiB (%dx4M + %dx1M) + %u PB + %u FB = %u MiB total (hi=%p, stop=0x%08x)\n"
		"  Throughput   = Write %u MiB/s | Read %u MiB/s\n"
		"  Errors       = %u (first: addr=0x%08x exp=0x%08x got=0x%08x)\n\n"
		"3. SGX543 GPU Hardware DMA Round-Trip (4 MiB Hi-Main -> Hi-CDRAM -> Hi-Main):\n"
		"  Map/Copy     = mapM=0x%x mapC=0x%x copy1=0x%x copy2=0x%x fin=0x%x (%u MiB/s)\n"
		"  Errors       = cdram=%u main=%u\n\n"
		"4. PhyCont RAM (100%% Write + Verify/Invert + Complement Verify):\n"
		"  Allocated    = %u MiB (%dx1M) | Errors = %u\n\n"
		"5. Single Contiguous Arena Proofs:\n"
		"  Single Main  = %u MiB contiguous USER_RW @ %p (W=%u R=%u MiB/s, err=%u)\n"
		"  Single CDRAM = 96 MiB linear USER_CDRAM_RW @ %p (alloc=0x%x map=0x%x, err=%u)\n\n"
		"6. Expanded Uncached GPU Arena (368 MiB SceKernelUserUncache, 0x69000000..0x7FFFFFFF):\n"
		"  Allocated    = %u MiB (%dx16M + %dx4M, lo=%p hi=%p, stop=0x%08x)\n"
		"  SGX543       = mapAll=0x%x dma4M=0x%x | W=%u R=%u MiB/s | err=%u dma_err=%u\n\n"
		"7. Hardware MMU Superpages (ARMv7 16 MiB Supersections + SGX543 4 MiB GPU Pages):\n"
		"  Main Arena   = ARMv7 16M %u/%u (pa=0x%08x par=0x%08x) | TLB 384M=%u.%u ns/acc\n"
		"  CDRAM 96 MiB = ARMv7 16M %u/%u (pa=0x%08x) | SGX 4M %u/%u (pde=0x%08x shift=%u ent=%u)\n"
		"  Uncache 364M = ARMv7 16M %u/%u (pa=0x%08x) | SGX 4M %u/%u (pde=0x%08x shift=%u ent=%u)\n\n"
		"libSceGxm:\n"
		"  setup=0x%08x fb_alloc=0x%08x init=0x%08x ctx=0x%08x fb_map=0x%08x\n",
		res->all_pass ? "PASS" : "PARTIAL / ERROR",
		rw_mib, rw_mib / 1024u, ((rw_mib % 1024u) * 100u) / 1024u,
		sec_tenths / 10u, sec_tenths % 10u,
		res->total_errors,
		res->free_ret,
		(unsigned)(res->free_before.size_user    >> 10), (unsigned)(res->free_before.size_user    >> 20),
		(unsigned)(res->free_before.size_cdram   >> 10), (unsigned)(res->free_before.size_cdram   >> 20),
		(unsigned)res->gxm_pb_mb, (unsigned)res->fb_cdram_mb,
		(unsigned)(res->free_before.size_phycont >> 10), (unsigned)(res->free_before.size_phycont >> 20),
		res->main_mb, res->main_16m_cnt, res->main_1m_cnt, res->main_stop_err,
		res->main_w_mibs, res->main_r_mibs,
		res->main_err.count, res->main_err.first_addr, res->main_err.first_exp, res->main_err.first_got,
		res->cd_alloc_mb, res->cd_4m_cnt, res->cd_1m_cnt, res->gxm_pb_mb, res->fb_cdram_mb,
		res->cd_total_mb, res->cd_hi_va, res->cd_stop_err,
		res->cd_w_mibs, res->cd_r_mibs,
		res->cd_err.count, res->cd_err.first_addr, res->cd_err.first_exp, res->cd_err.first_got,
		res->gpu_map_main_ret, res->gpu_map_cd_ret, res->gpu_copy1_ret, res->gpu_copy2_ret,
		res->gpu_finish_ret, res->gpu_mibs,
		res->gpu_cd_err.count, res->gpu_main_err.count,
		res->phy_mb, res->phy_cnt, res->phy_err.count,
		res->single_main_mb, res->single_main_va, res->single_main_w_mibs, res->single_main_r_mibs,
		res->single_main_err.count,
		res->cd_big_va, res->cd_big_alloc_ret, res->cd_big_map_ret, res->cd_big_err.count,
		res->unc_mb, res->unc_16m_cnt, res->unc_4m_cnt, res->unc_lo_va, res->unc_hi_va, res->unc_stop_err,
		res->unc_map_ret, res->unc_dma_ret, res->unc_w_mibs, res->unc_r_mibs,
		res->unc_err.count, res->unc_dma_err.count,
		res->single_main_map.cpu_super_cnt, res->single_main_map.cpu_super_total,
		res->single_main_map.sample_pa, res->single_main_map.sample_par,
		res->tlb_384m_ns_x10 / 10u, res->tlb_384m_ns_x10 % 10u,
		res->cd_big_map.cpu_super_cnt, res->cd_big_map.cpu_super_total,
		res->cd_big_map.sample_pa,
		res->cd_big_map.gpu_4m_cnt, res->cd_big_map.gpu_pde_total,
		res->cd_big_map.sample_gpu_pde, res->cd_big_map.sample_gpu_shift, res->cd_big_map.sample_gpu_entries,
		res->unc_map.cpu_super_cnt, res->unc_map.cpu_super_total,
		res->unc_map.sample_pa,
		res->unc_map.gpu_4m_cnt, res->unc_map.gpu_pde_total,
		res->unc_map.sample_gpu_pde, res->unc_map.sample_gpu_shift, res->unc_map.sample_gpu_entries,
		setup_ret, gxm->fb_alloc_ret, gxm->gxm_init_ret, gxm->gxm_ctx_ret, gxm->gxm_fb_map_ret);

	res->log_ok = write_report_file(REPORT_PATH, report, rlen);
}

static void run_full_memtest(GxmState *gxm, int setup_ret, uint32_t run_iter, TestResults *res)
{
	memset(res, 0, sizeof(*res));
	res->gpu_map_main_ret = STATUS_NOT_RUN;
	res->gpu_map_cd_ret   = STATUS_NOT_RUN;
	res->gpu_copy1_ret    = STATUS_NOT_RUN;
	res->gpu_copy2_ret    = STATUS_NOT_RUN;
	res->gpu_finish_ret   = STATUS_NOT_RUN;
	res->cd_big_alloc_ret = STATUS_NOT_RUN;
	res->cd_big_map_ret   = STATUS_NOT_RUN;
	res->unc_map_ret      = STATUS_NOT_RUN;
	res->unc_dma_ret      = STATUS_NOT_RUN;

	uint64_t t_start = sceKernelGetProcessTimeWide();

	res->free_before.size = sizeof(res->free_before);
	res->free_ret         = sceKernelGetFreeMemorySize(&res->free_before);
	res->gxm_pb_mb        = (gxm->gxm_init_ret == 0) ? (SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE >> 20) : 0u;
	res->fb_cdram_mb      = (gxm->fb_cdram_bytes + ALIGN_MIB_MASK) >> 20;

	BlockSlot main_blks[MAX_MAIN_CHUNKS + MAX_MAIN1_CHUNKS];
	BlockSlot cd_blks[MAX_CDRAM_CHUNKS + MAX_CDRAM1_CHUNKS];
	int main_cnt = 0;
	int cd_cnt   = 0;

	uint32_t salt = run_iter * ITER_SALT_STEP;

	/* hold LPDDR2 and CDRAM simultaneously through SGX DMA */
	test_main_ram(gxm, salt, main_blks, &main_cnt, res);
	test_cdram(gxm, salt, cd_blks, &cd_cnt, res);

	void *hi_main = (res->main_16m_cnt > 0) ? main_blks[res->main_16m_cnt - 1].base : NULL;
	void *hi_cd   = (res->cd_4m_cnt    > 0) ? cd_blks[res->cd_4m_cnt - 1].base      : NULL;
	test_sgx_dma(gxm, salt, hi_main, hi_cd, res);

	free_block_slots(cd_blks,   cd_cnt);
	free_block_slots(main_blks, main_cnt);

	test_phycont(gxm, salt, res);
	test_contiguous_main(gxm, salt, res);
	test_contiguous_cdram(gxm, salt, res);
	test_uncache_arena(gxm, salt, res);

	res->total_elapsed_us = sceKernelGetProcessTimeWide() - t_start;
	res->total_errors =
		res->main_err.count + res->cd_err.count +
		res->gpu_cd_err.count + res->gpu_main_err.count +
		res->phy_err.count + res->single_main_err.count +
		res->cd_big_err.count + res->unc_err.count +
		res->unc_dma_err.count;

	int unc_ok =
		res->unc_mb >= PASS_UNCACHE_MIN_MB &&
		(uintptr_t)res->unc_lo_va >= UNCACHE_RECLAIMED_BASE &&
		(uintptr_t)res->unc_lo_va < UNCACHE_RECLAIMED_CEIL &&
		res->unc_map_ret == 0 &&
		res->unc_dma_ret == 0 &&
		res->unc_err.count == 0 &&
		res->unc_dma_err.count == 0;

	res->all_pass =
		res->main_mb          >= PASS_MAIN_MIN_MB &&
		res->single_main_mb   >= PASS_SINGLE_MAIN_MIN_MB &&
		res->cd_total_mb      >= PASS_CDRAM_MIN_MB &&
		res->cd_big_alloc_ret == 0 &&
		res->cd_big_map_ret   == 0 &&
		unc_ok &&
		is_gpu_ok(gxm, res) &&
		res->total_errors     == 0;

	write_memtest_report(gxm, setup_ret, res);
}

static void draw_results(GxmState *gxm, const TestResults *res)
{
	if (!gxm->fb.fb[0] || !gxm->fb.fb[1]) {
		sceDisplayWaitVblankStart();
		return;
	}

	uint32_t rw_mib     = (uint32_t)(res->total_bytes_rw >> 20);
	uint32_t sec_tenths = (uint32_t)(res->total_elapsed_us / 100000ull);
	int      gpu_ok     = is_gpu_ok(gxm, res);
	uint32_t hdr_col    = res->all_pass ? COL_PASS_HDR : (res->total_errors ? COL_FAIL_HDR : COL_BAR);

	fb_clear(&gxm->fb, COL_BG);
	fb_rect(&gxm->fb, 0, 0, FB_W, 56, hdr_col);
	fb_puts(
		&gxm->fb, 24, 16, COL_WHITE, 2,
		res->all_pass ? "GameOS Full R/W Memory Test - PASS"
		              : "GameOS Full R/W Memory Test - Results");

	uint32_t main_col   = (res->main_mb >= PASS_MAIN_MIN_MB && res->main_err.count == 0) ? COL_GREEN : COL_YELLOW;
	uint32_t single_col = (res->single_main_mb >= PASS_SINGLE_MAIN_MIN_MB && res->single_main_err.count == 0) ? COL_GREEN : COL_YELLOW;
	uint32_t cd_col     = (res->cd_total_mb >= PASS_CDRAM_MIN_MB && res->cd_err.count == 0) ? COL_GREEN : COL_YELLOW;
	uint32_t cdbig_col  = (res->cd_big_alloc_ret == 0 && res->cd_big_map_ret == 0 && res->cd_big_err.count == 0) ? COL_GREEN : COL_RED;
	uint32_t unc_col    = (res->unc_mb >= PASS_UNCACHE_MIN_MB && res->unc_map_ret == 0 &&
	                       res->unc_dma_ret == 0 && res->unc_err.count == 0 && res->unc_dma_err.count == 0)
	                    ? COL_GREEN : COL_RED;

	int y = 68;

	fb_printf(&gxm->fb, 24, y, main_col, 2,
		"Main RAM : %u MiB R/W+Inv (W:%u R:%u MB/s)",
		res->main_mb, res->main_w_mibs, res->main_r_mibs);
	y += 30;

	fb_printf(&gxm->fb, 24, y, single_col, 2,
		"1x Heap  : %u MiB contig @ %p (Err:%u)",
		res->single_main_mb, res->single_main_va, res->single_main_err.count);
	y += 30;

	fb_printf(&gxm->fb, 24, y, cd_col, 2,
		"CDRAM    : %u+%uPB+%uFB=%uM (W:%u R:%u MB/s)",
		res->cd_alloc_mb, res->gxm_pb_mb, res->fb_cdram_mb,
		res->cd_total_mb, res->cd_w_mibs, res->cd_r_mibs);
	y += 30;

	fb_printf(&gxm->fb, 24, y, cdbig_col, 2,
		"CDRAM 96M: %s @ %p (GXM:%x Err:%u)",
		res->cd_big_alloc_ret == 0 ? "OK" : "FAIL",
		res->cd_big_va, res->cd_big_map_ret, res->cd_big_err.count);
	y += 30;

	fb_printf(&gxm->fb, 24, y, unc_col, 2,
		"Uncache  : %u MiB @ %p (GXM:%x DMA:%x)",
		res->unc_mb, res->unc_lo_va, res->unc_map_ret, res->unc_dma_ret);
	y += 30;

	fb_printf(&gxm->fb, 24, y, res->phy_err.count == 0 ? COL_CYAN : COL_RED, 2,
		"PhyCont  : %u MiB 100%% R/W+Inv (Err:%u)",
		res->phy_mb, res->phy_err.count);
	y += 32;

	fb_printf(&gxm->fb, 24, y, gpu_ok ? COL_GREEN : COL_RED, 2,
		"SGX543   : 4M HiMain->HiCD->HiMain %s (%u MB/s)",
		gpu_ok ? "PASS" : "FAIL", res->gpu_mibs);
	y += 30;

	uint32_t super_col = (res->single_main_map.cpu_super_cnt > 0 &&
	                      res->cd_big_map.cpu_super_cnt > 0 &&
	                      res->unc_map.cpu_super_cnt > 0) ? COL_GREEN : COL_YELLOW;
	uint32_t sgx4m_col = (res->cd_big_map.gpu_4m_cnt > 0 &&
	                      res->unc_map.gpu_4m_cnt > 0) ? COL_GREEN : COL_YELLOW;

	fb_printf(&gxm->fb, 24, y, super_col, 2,
		"ARM 16M  : Main %u/%u CD %u/%u Unc %u/%u",
		res->single_main_map.cpu_super_cnt, res->single_main_map.cpu_super_total,
		res->cd_big_map.cpu_super_cnt, res->cd_big_map.cpu_super_total,
		res->unc_map.cpu_super_cnt, res->unc_map.cpu_super_total);
	y += 30;

	fb_printf(&gxm->fb, 24, y, sgx4m_col, 2,
		"SGX 4M   : CD %u/%u Unc %u/%u | TLB:%u.%uns",
		res->cd_big_map.gpu_4m_cnt, res->cd_big_map.gpu_pde_total,
		res->unc_map.gpu_4m_cnt, res->unc_map.gpu_pde_total,
		res->tlb_384m_ns_x10 / 10u, res->tlb_384m_ns_x10 % 10u);
	y += 30;

	fb_printf(&gxm->fb, 24, y, res->total_errors == 0 ? COL_WHITE : COL_RED, 2,
		"Verified : %u.%02u GiB (%u MiB) in %u.%us | Err:%u",
		rw_mib / 1024u, ((rw_mib % 1024u) * 100u) / 1024u,
		rw_mib, sec_tenths / 10u, sec_tenths % 10u, res->total_errors);
	y += 28;

	fb_printf(&gxm->fb, 24, y, COL_WHITE, 2,
		"Combined : %u MiB Main+Phy + %u MiB CDRAM",
		res->main_mb + res->phy_mb, res->cd_total_mb);
	y += 28;

	fb_printf(&gxm->fb, 24, y, res->log_ok ? COL_GRAY : COL_RED, 2,
		"Report   : %s (%s)", REPORT_PATH, res->log_ok ? "SAVED" : "WRITE ERR");

	if (!gpu_ok) {
		y += 30;
		fb_printf(&gxm->fb, 24, y, COL_RED, 2,
			"GPU Diag : m=%x c=%x cp1=%x cp2=%x e=%u/%u",
			res->gpu_map_main_ret, res->gpu_map_cd_ret,
			res->gpu_copy1_ret, res->gpu_copy2_ret,
			res->gpu_cd_err.count, res->gpu_main_err.count);
	} else if (res->total_errors > 0) {
		const ErrSample *e = res->main_err.count        ? &res->main_err
		                   : res->single_main_err.count ? &res->single_main_err
		                   : res->cd_err.count          ? &res->cd_err
		                   : res->cd_big_err.count      ? &res->cd_big_err
		                   : res->unc_err.count         ? &res->unc_err
		                   : res->unc_dma_err.count     ? &res->unc_dma_err
		                   : &res->phy_err;
		y += 30;
		fb_printf(&gxm->fb, 24, y, COL_RED, 2,
			"1st Err  : @%08x exp=%08x got=%08x",
			e->first_addr, e->first_exp, e->first_got);
	}

	fb_rect(&gxm->fb, 0, FB_H - 52, FB_W, 52, COL_BAR);
	fb_puts(&gxm->fb, 24, FB_H - 36, COL_WHITE, 2, "[O] Re-run Test   [X] or [START] Exit to Enso");
	gxm_present(gxm);
}

int main(void)
{
	const char *early = "=== GameOS Full R/W MemTest: initializing GXM... ===\n";
	write_report_file(REPORT_PATH, early, (int)strlen(early));

	GxmState gxm;
	int setup_ret = gxm_setup(&gxm);

	TestResults res;
	uint32_t run_iter = 0;
	run_full_memtest(&gxm, setup_ret, run_iter, &res);

	SceCtrlData pad, prev;
	memset(&prev, 0, sizeof(prev));
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);

	for (;;) {
		draw_results(&gxm, &res);

		sceCtrlPeekBufferPositive(0, &pad, 1);
		uint32_t pressed = pad.buttons & ~prev.buttons;
		prev = pad;

		if (pressed & SCE_CTRL_CIRCLE) {
			run_iter++;
			run_full_memtest(&gxm, setup_ret, run_iter, &res);
			memset(&prev, 0, sizeof(prev));
		} else if (pressed & (SCE_CTRL_CROSS | SCE_CTRL_START)) {
			break;
		}
	}

	gxm_teardown(&gxm);
	sceKernelExitProcess(0);
	return 0;
}
