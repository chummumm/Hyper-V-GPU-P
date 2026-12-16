/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DXG_QUERY_PROBES_H
#define DXG_QUERY_PROBES_H

#include <linux/unaligned.h>

/*
 * Return the one expected negative NTSTATUS for a known DXCore request.
 * Zero means that every failure must remain visible. The input is the
 * kernel copy of the WDDM wire buffer before it is reused for the reply.
 */
static inline int dxg_optional_probe_status(u32 type, const u8 *data, u32 size)
{
	/* KMTQAITYPE_UMDRIVERNAME: Version followed by WCHAR[260]. */
	if (type == 1 && size == 524 && get_unaligned_le32(data) < 3)
		return STATUS_INVALID_PARAMETER; /* DX9, DX10, DX11 only */

	/* D3DDDI_QUERYREGISTRY_INFO: adapter key, flags, UTF-16 name. */
	if (type == 48 && size == 552 && get_unaligned_le32(data) == 1) {
		static const u16 name[] = u"DXCoreWSLAttributes";

		if (!memcmp(data + 8, name, sizeof(name)))
			return STATUS_OBJECT_NAME_NOT_FOUND;
	}
	return 0;
}

#endif
