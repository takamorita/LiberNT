/*
 * PROJECT:     LiberNT Bluetooth USB transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     MediaTek controller initialization
 * COPYRIGHT:   Copyright 2026 goXXip
 */

#pragma once

BOOLEAN
BthUsbIsMediaTek(
    _In_ USHORT VendorId,
    _In_ USHORT ProductId);

/* STATUS_NOT_SUPPORTED for a chip that this has no way to load a firmware into */
NTSTATUS
BthUsbMediaTekInitialize(
    _In_ PBTHUSB_DEVICE Dev);

/* TRUE for an event that only the firmware and this driver know */
BOOLEAN
BthUsbMediaTekPrivateEvent(
    _In_reads_bytes_(Length) const UCHAR *Event,
    _In_ ULONG Length);
