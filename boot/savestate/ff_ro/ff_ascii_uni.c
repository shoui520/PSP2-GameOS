// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Minimal ASCII Unicode helpers for Read-Only FatFs (paths are ASCII only)
 *
 * Copyright (C) 2026 shoui520
 */

#include "ff.h"

WCHAR ff_oem2uni(WCHAR oem, WORD cp)
{
	(void)cp;
	return (oem < 0x80u) ? oem : 0u;
}

WCHAR ff_uni2oem(DWORD uni, WORD cp)
{
	(void)cp;
	return (uni < 0x80u) ? (WCHAR)uni : 0u;
}

DWORD ff_wtoupper(DWORD uni)
{
	if (uni >= 'a' && uni <= 'z')
		return uni - ('a' - 'A');
	return uni;
}
