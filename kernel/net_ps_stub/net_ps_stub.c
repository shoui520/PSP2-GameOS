// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Offline SceNetPsForSyscalls stub module for non-networking GameOS profiles.
 *
 * Copyright (C) 2026 shoui520
 *
 * Allows vs0:sys/external/libnet.suprx (SceNet) and dependent sysmodules
 * (HTTP, HTTPS, SSL, PspnetAdhoc) to link and load cleanly without SceNetPs
 * (~2 MiB KD + ~25 MiB PHYCONT savings). Every syscall returns -ENETDOWN,
 * which SceNet translates into SCE_NET_ERROR_ENETDOWN (0x80410132).
 */

#include <psp2kern/kernel/modulemgr.h>

enum {
	NET_PS_ERR_ENETDOWN = -50,	/* -SCE_NET_ENETDOWN -> 0x80410132 in SceNet */
};

int gameos_netps_enetdown(void)
{
	return NET_PS_ERR_ENETDOWN;
}

#define STUB_ENETDOWN(name) int name(void) __attribute__((alias("gameos_netps_enetdown")))

/* SceNetPsForSyscalls (0x2cbed2c6, 34 syscalls) */
STUB_ENETDOWN(stub_netps_10de34ea);
STUB_ENETDOWN(stub_netps_144c9758);
STUB_ENETDOWN(stub_netps_14a4de52);
STUB_ENETDOWN(stub_netps_1ebc2e28);
STUB_ENETDOWN(stub_netps_263e52fd);
STUB_ENETDOWN(stub_netps_267f1ef9);
STUB_ENETDOWN(stub_netps_310f0725);
STUB_ENETDOWN(stub_netps_32c1ae45);
STUB_ENETDOWN(stub_netps_39796c01);
STUB_ENETDOWN(stub_netps_3cbe7071);
STUB_ENETDOWN(stub_netps_3d7495b0);
STUB_ENETDOWN(stub_netps_3fc34171);
STUB_ENETDOWN(stub_netps_45eaad89);
STUB_ENETDOWN(stub_netps_5cd20b54);
STUB_ENETDOWN(stub_netps_6aa945d9);
STUB_ENETDOWN(stub_netps_75e82300);
STUB_ENETDOWN(stub_netps_81a120be);
STUB_ENETDOWN(stub_netps_854afb6f);
STUB_ENETDOWN(stub_netps_878274ce);
STUB_ENETDOWN(stub_netps_8c3fbc87);
STUB_ENETDOWN(stub_netps_94c3ae47);
STUB_ENETDOWN(stub_netps_a4014519);
STUB_ENETDOWN(stub_netps_a7064c2c);
STUB_ENETDOWN(stub_netps_a98aef04);
STUB_ENETDOWN(stub_netps_aec6be5d);
STUB_ENETDOWN(stub_netps_aeeb7ca0);
STUB_ENETDOWN(stub_netps_b518a2de);
STUB_ENETDOWN(stub_netps_bc472dc5);
STUB_ENETDOWN(stub_netps_bd7b0213);
STUB_ENETDOWN(stub_netps_df30be68);
STUB_ENETDOWN(stub_netps_ea0c1b71);
STUB_ENETDOWN(stub_netps_f7748e56);
STUB_ENETDOWN(stub_netps_f9203b48);
STUB_ENETDOWN(stub_netps_f933d6fc);

static volatile int g_netps_stub_started = 0;

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));

int module_start(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	g_netps_stub_started = 1;
	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	g_netps_stub_started = 0;
	return SCE_KERNEL_STOP_SUCCESS;
}
