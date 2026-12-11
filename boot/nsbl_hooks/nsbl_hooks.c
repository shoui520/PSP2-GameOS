// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS NSKBL boot-time hook handlers and memory budget overrides
 *
 * Copyright (C) 2026 shoui520
 */

#include <stddef.h>
#include <stdint.h>

#include "../../include/gameos_shared.h"

#define ASM_STR_INNER(x)		#x
#define ASM_STR(x)				ASM_STR_INNER(x)

#ifdef GAMEOS_BUILD_FW_360
/* 3.60-CEX nsbl.bin addresses */
#define NSBL_MMC_READ_SECTOR	0x5101C5C8u
#define NSBL_OPEN_VOL_ADDR		0x510B051Cu
#define NSBL_OPEN_VOL_LO		0x051c
#define NSBL_OPEN_VOL_HI		0x510b
#define NSBL_IO_OPEN_R4_LO		0x637c
#define NSBL_IO_OPEN_CONT		0x510017da
#define NSBL_IO_LSEEK_CONT		0x510018ae
#define NSBL_IO_READ_CONT		0x510018e6
#define NSBL_IO_CLOSE_CONT		0x51001906
#define NSBL_AUTH_HDR_CONT		0x51016d6e
#define NSBL_SETUP_SEG_CONT		0x51016e5c
#define NSBL_AUTH_SEG_CONT		0x51016e9a
#else
/* 3.65-CEX nsbl.bin addresses */
#define NSBL_MMC_READ_SECTOR	0x5101C7D0u
#define NSBL_OPEN_VOL_ADDR		0x510B051Cu
#define NSBL_OPEN_VOL_LO		0x051c
#define NSBL_OPEN_VOL_HI		0x510b
#define NSBL_IO_OPEN_R4_LO		0x64f4
#define NSBL_IO_OPEN_CONT		0x510017da
#define NSBL_IO_LSEEK_CONT		0x510018ae
#define NSBL_IO_READ_CONT		0x510018e6
#define NSBL_IO_CLOSE_CONT		0x51001906
#define NSBL_AUTH_HDR_CONT		0x51016eaa
#define NSBL_SETUP_SEG_CONT		0x51016f98
#define NSBL_AUTH_SEG_CONT		0x51016fd6
#endif

#define MMC_SECTOR_SIZE			0x200u
#define OVERLAY_VOL_MAGIC		4u
#define OVERLAY_FD				0x4001

/* SCE MBR magic ("Sony Computer En") */
#define SCE_MBR_W0				0x796E6F53u
#define SCE_MBR_W1				0x6D6F4320u
#define SCE_MBR_W2				0x65747570u
#define SCE_MBR_W3				0x6E452072u

/* SELF / ELF / SelfAuthRequest offsets */
#define SELF_MIN_HEADER_SIZE	0xA0u
#define SELF_ATTR_FSELF			0x80u
#define SELF_OFF_APPINFO		0x38u
#define SELF_OFF_ELF			0x40u
#define SELF_OFF_SEG_INFO		0x58u
#define SELF_SEG_ENTRY_SIZE		0x20u
#define SELF_SEG_OFF_COMP		0x10u
#define ELF_OFF_PHNUM			0x2Cu
#define SELF_MAX_SEGMENTS		8u
#define SELF_HANDLE_KPRX		1
#define SELF_COMP_NONE			1u
#define SELF_COMP_ZLIB			2u

#define AUTH_OFF_MODULE			0x98u
#define AUTH_MODULE_SIZE		0x90u
#define AUTH_MOD_OFF_PROGID		0x00u
#define AUTH_MOD_OFF_CAP		0x10u
#define AUTH_MOD_OFF_ATTR		0x30u
#define AUTH_PROGID_SIZE		8u
#define AUTH_CAP_SIZE			32u
#define AUTH_ATTR_SIZE			32u

enum {
	NSBL_OK            =  0,
	NSBL_ERR_NOT_FOUND = -1,
	NSBL_ERR_EINVAL    = -0x7FFEFFEA,
};

enum {
	OVERLAY_SEEK_SET = 0,
	OVERLAY_SEEK_CUR = 1,
	OVERLAY_SEEK_END = 2,
};

enum {
	FSELF_HANDLED     = 0,
	FSELF_FALLTHROUGH = 1,
};

static const uint8_t *g_overlay_data = NULL;
static uint32_t       g_overlay_size = 0;
static uint32_t       g_overlay_pos  = 0;

static uint32_t __attribute__((used)) g_fself_active   = 0;
static uint32_t                       g_fself_cur_comp = SELF_COMP_NONE;
static uint8_t                        g_fself_comp[SELF_MAX_SEGMENTS] = {0};

static const uint64_t g_kernel_cap[4] = {
	0x00F000C000000080ULL, 0xFFFFFFFF00000000ULL, 0ULL, 0ULL,
};

static const uint64_t g_kernel_attr[4] = {
	0x00C3000003800980ULL, 0x0000008009800000ULL, 0ULL, 0xFFFFFFFF00000000ULL,
};

static int local_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}

	return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static void local_memcpy(void *dst, const void *src, uint32_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;

	while (n--)
		*d++ = *s++;
}

static void local_memset(void *dst, uint8_t v, uint32_t n)
{
	uint8_t *d = (uint8_t *)dst;

	while (n--)
		*d++ = v;
}

static int is_sce_mbr_sector(const void *buf)
{
	const uint32_t *w = (const uint32_t *)buf;

	return w[0] == SCE_MBR_W0 && w[1] == SCE_MBR_W1 &&
	       w[2] == SCE_MBR_W2 && w[3] == SCE_MBR_W3;
}

/* redirect eMMC sector 0 -> sector 1 for Enso MBR */
int hook_mmc_read_sector(void *dev, uint32_t sector, void *buf, uint32_t count)
{
	typedef int (*mmc_read_fn)(void *, uint32_t, void *, uint32_t);
	mmc_read_fn orig_read = (mmc_read_fn)(NSBL_MMC_READ_SECTOR | 1u);

	int ret = orig_read(dev, sector, buf, count);
	if (ret < 0 || sector != 0u)
		return ret;

	if (count >= 2u) {
		const uint8_t *sec1 = (const uint8_t *)buf + MMC_SECTOR_SIZE;
		if (is_sce_mbr_sector(sec1))
			local_memcpy(buf, sec1, MMC_SECTOR_SIZE);
		return ret;
	}

	if (count == 1u) {
		uint8_t tmp[MMC_SECTOR_SIZE];
		if (orig_read(dev, 1u, tmp, 1u) >= 0 && is_sce_mbr_sector(tmp))
			local_memcpy(buf, tmp, MMC_SECTOR_SIZE);
	}

	return ret;
}

/* in-RAM module overlay hooks for iofilemgr_if */

static int __attribute__((noinline, used)) overlay_try_open(const char *path)
{
	const GameosOverlayTable *tbl = (const GameosOverlayTable *)GAMEOS_PA_OVERLAY_TABLE;
	if (!path || tbl->magic != GAMEOS_OVERLAY_MAGIC)
		return NSBL_ERR_NOT_FOUND;

	uint32_t n = tbl->count;
	if (n > GAMEOS_OVERLAY_MAX_FILES)
		n = GAMEOS_OVERLAY_MAX_FILES;

	for (uint32_t i = 0; i < n; i++) {
		if (local_strcmp(path, tbl->entries[i].path) != 0)
			continue;

		g_overlay_data = (const uint8_t *)(GAMEOS_PA_OVERLAY_TABLE + tbl->entries[i].offset);
		g_overlay_size = tbl->entries[i].size;
		g_overlay_pos  = 0u;
		*(volatile uint32_t *)NSBL_OPEN_VOL_ADDR = OVERLAY_VOL_MAGIC;
		return OVERLAY_FD;
	}

	return NSBL_ERR_NOT_FOUND;
}

static int64_t __attribute__((noinline, used)) overlay_lseek(int32_t off_lo, int whence)
{
	int32_t pos;

	switch (whence) {
	case OVERLAY_SEEK_SET: pos = off_lo; break;
	case OVERLAY_SEEK_CUR: pos = (int32_t)g_overlay_pos + off_lo; break;
	case OVERLAY_SEEK_END: pos = (int32_t)g_overlay_size + off_lo; break;
	default:               return NSBL_ERR_EINVAL;
	}

	if (pos < 0)
		pos = 0;
	if ((uint32_t)pos > g_overlay_size)
		pos = (int32_t)g_overlay_size;

	g_overlay_pos = (uint32_t)pos;
	return (int64_t)pos;
}

static int __attribute__((noinline, used)) overlay_read(void *buf, uint32_t size)
{
	if (!g_overlay_data || g_overlay_pos >= g_overlay_size)
		return 0;

	uint32_t avail = g_overlay_size - g_overlay_pos;
	uint32_t n     = (size < avail) ? size : avail;

	local_memcpy(buf, g_overlay_data + g_overlay_pos, n);
	g_overlay_pos += n;
	return (int)n;
}

static int __attribute__((noinline, used)) overlay_close(void)
{
	g_overlay_data = NULL;
	g_overlay_size = 0;
	g_overlay_pos  = 0;
	*(volatile uint32_t *)NSBL_OPEN_VOL_ADDR = 0u;
	return NSBL_OK;
}

void __attribute__((naked)) hook_io_open(void)
{
	__asm__ volatile(
		"push   {r0-r3, r4, lr}\n"
		"bl     overlay_try_open\n"
		"cmp    r0, #0\n"
		"blt    1f\n"
		"add    sp, #16\n"
		"pop    {r4, pc}\n"
		"1:\n"
		"pop    {r0-r3, r4, lr}\n"
		"push   {r4, r5, lr}\n"
		"movw   r4, #" ASM_STR(NSBL_IO_OPEN_R4_LO) "\n"
		"b.w    " ASM_STR(NSBL_IO_OPEN_CONT) "\n"
	);
}

void __attribute__((naked)) hook_io_lseek(void)
{
	__asm__ volatile(
		"movw   r12, #" ASM_STR(NSBL_OPEN_VOL_LO) "\n"
		"movt   r12, #" ASM_STR(NSBL_OPEN_VOL_HI) "\n"
		"ldr    r12, [r12]\n"
		"cmp    r12, #4\n"
		"bne    1f\n"
		"push   {r4, lr}\n"
		"mov    r0, r2\n"
		"ldr    r1, [sp, #8]\n"
		"bl     overlay_lseek\n"
		"pop    {r4, pc}\n"
		"1:\n"
		"push   {r3, lr}\n"
		"movw   r3, #" ASM_STR(NSBL_OPEN_VOL_LO) "\n"
		"b.w    " ASM_STR(NSBL_IO_LSEEK_CONT) "\n"
	);
}

void __attribute__((naked)) hook_io_read(void)
{
	__asm__ volatile(
		"movw   r12, #" ASM_STR(NSBL_OPEN_VOL_LO) "\n"
		"movt   r12, #" ASM_STR(NSBL_OPEN_VOL_HI) "\n"
		"ldr    r12, [r12]\n"
		"cmp    r12, #4\n"
		"bne    1f\n"
		"push   {r3, lr}\n"
		"mov    r0, r1\n"
		"mov    r1, r2\n"
		"bl     overlay_read\n"
		"pop    {r3, pc}\n"
		"1:\n"
		"push   {r3, lr}\n"
		"movw   r3, #" ASM_STR(NSBL_OPEN_VOL_LO) "\n"
		"b.w    " ASM_STR(NSBL_IO_READ_CONT) "\n"
	);
}

void __attribute__((naked)) hook_io_close(void)
{
	__asm__ volatile(
		"movw   r12, #" ASM_STR(NSBL_OPEN_VOL_LO) "\n"
		"movt   r12, #" ASM_STR(NSBL_OPEN_VOL_HI) "\n"
		"ldr    r12, [r12]\n"
		"cmp    r12, #4\n"
		"bne    1f\n"
		"b      overlay_close\n"
		"1:\n"
		"push   {r4, lr}\n"
		"movw   r4, #" ASM_STR(NSBL_OPEN_VOL_LO) "\n"
		"b.w    " ASM_STR(NSBL_IO_CLOSE_CONT) "\n"
	);
}

/* NSKBL fSELF auth bypass */

static int __attribute__((noinline, used)) nsbl_try_fself_header(
	int handle,
	const uint8_t *hdr,
	uint32_t size,
	uint8_t *auth)
{
	if (handle != SELF_HANDLE_KPRX || !hdr || !auth || size < SELF_MIN_HEADER_SIZE) {
		g_fself_active = 0;
		return FSELF_FALLTHROUGH;
	}

	int is_fself = (hdr[0] == 'S' && hdr[1] == 'C' && hdr[2] == 'E' && hdr[3] == 0 &&
	                (hdr[8] & SELF_ATTR_FSELF) != 0u);
	if (!is_fself) {
		g_fself_active = 0;
		return FSELF_FALLTHROUGH;
	}

	uint32_t appinfo_off = *(const uint32_t *)(hdr + SELF_OFF_APPINFO);
	uint32_t elf_off     = *(const uint32_t *)(hdr + SELF_OFF_ELF);
	uint32_t seg_off     = *(const uint32_t *)(hdr + SELF_OFF_SEG_INFO);
	uint16_t phnum       = *(const uint16_t *)(hdr + elf_off + ELF_OFF_PHNUM);

	if (phnum > SELF_MAX_SEGMENTS)
		phnum = SELF_MAX_SEGMENTS;

	for (uint32_t i = 0; i < SELF_MAX_SEGMENTS; i++)
		g_fself_comp[i] = SELF_COMP_NONE;

	for (uint32_t i = 0; i < phnum; i++) {
		uint32_t comp = *(const uint32_t *)(hdr + seg_off + i * SELF_SEG_ENTRY_SIZE + SELF_SEG_OFF_COMP);
		g_fself_comp[i] = (uint8_t)((comp == SELF_COMP_ZLIB) ? SELF_COMP_ZLIB : SELF_COMP_NONE);
	}

	uint8_t *mod = auth + AUTH_OFF_MODULE;
	local_memset(mod, 0, AUTH_MODULE_SIZE);
	local_memcpy(mod + AUTH_MOD_OFF_PROGID, hdr + appinfo_off, AUTH_PROGID_SIZE);
	local_memcpy(mod + AUTH_MOD_OFF_CAP,    g_kernel_cap,      AUTH_CAP_SIZE);
	local_memcpy(mod + AUTH_MOD_OFF_ATTR,   g_kernel_attr,     AUTH_ATTR_SIZE);

	g_fself_active   = 1u;
	g_fself_cur_comp = SELF_COMP_NONE;
	return FSELF_HANDLED;
}

static int __attribute__((noinline, used)) nsbl_fself_setup_seg(uint32_t seg)
{
	uint32_t comp = (seg < SELF_MAX_SEGMENTS) ? g_fself_comp[seg] : SELF_COMP_NONE;
	g_fself_cur_comp = comp;
	return (int)comp;
}

static int __attribute__((noinline, used)) nsbl_fself_auth_seg(void)
{
	/* SelfDecrypterLoadSegment tests r0 == SELF_COMP_NONE for raw memcpy vs zlib */
	return (int)g_fself_cur_comp;
}

void __attribute__((naked)) hook_auth_header(void)
{
	__asm__ volatile(
		"push   {r0-r3, r4, lr}\n"
		"bl     nsbl_try_fself_header\n"
		"cmp    r0, #0\n"
		"bne    1f\n"
		"add    sp, #16\n"
		"pop    {r4, pc}\n"
		"1:\n"
		"pop    {r0-r3, r4, lr}\n"
		"cmp    r0, #1\n"
		"stmdb  sp!, {r4, r5, r6, r7, r8, lr}\n"
		"b.w    " ASM_STR(NSBL_AUTH_HDR_CONT) "\n"
	);
}

void __attribute__((naked)) hook_setup_segment(void)
{
	__asm__ volatile(
		"ldr    r12, =g_fself_active\n"
		"ldr    r12, [r12]\n"
		"cmp    r12, #0\n"
		"beq    1f\n"
		"mov    r0, r1\n"
		"b      nsbl_fself_setup_seg\n"
		"1:\n"
		"cmp    r0, #1\n"
		"push   {r3, r4, r5, lr}\n"
		"b.w    " ASM_STR(NSBL_SETUP_SEG_CONT) "\n"
	);
}

void __attribute__((naked)) hook_auth_segment(void)
{
	__asm__ volatile(
		"ldr    r12, =g_fself_active\n"
		"ldr    r12, [r12]\n"
		"cmp    r12, #0\n"
		"beq    1f\n"
		"b      nsbl_fself_auth_seg\n"
		"1:\n"
		"cmp    r0, #1\n"
		"stmdb  sp!, {r4, r5, r6, r7, r8, lr}\n"
		"b.w    " ASM_STR(NSBL_AUTH_SEG_CONT) "\n"
	);
}

/* fixed entry jump table at 0x51200000 for branch patches in nsbl.bin */
void __attribute__((naked, section(".text.entry"))) hooks_vector_table(void)
{
	__asm__ volatile(
		"b.w    hook_mmc_read_sector\n"		/* +0x00 */
		"b.w    hook_io_open\n"				/* +0x04 */
		"b.w    hook_io_lseek\n"			/* +0x08 */
		"b.w    hook_io_read\n"				/* +0x0C */
		"b.w    hook_io_close\n"			/* +0x10 */
		"b.w    hook_auth_header\n"			/* +0x14 */
		"b.w    hook_setup_segment\n"		/* +0x18 */
		"b.w    hook_auth_segment\n"		/* +0x1C */
	);
}
