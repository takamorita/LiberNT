/*
 * PROJECT:     LiberNT VirtIO GPU Miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Device protocol and adapter state of the VirtIO GPU display-only miniport
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntifs.h>
#include <windef.h>
#include <dispmprt.h>

#include "osdep.h"
#include "virtio_pci.h"
#include "VirtIO.h"
#include "linux/virtio_config.h"

#define VIOGPU_POOL_TAG             'pGoV'
#define VIOGPU_BYTES_PER_PIXEL      4
#define VIOGPU_MIN_WIDTH            640
#define VIOGPU_MIN_HEIGHT           480
#define VIOGPU_MAX_WIDTH            3840
#define VIOGPU_MAX_HEIGHT           2160
#define VIOGPU_DEFAULT_WIDTH        1024
#define VIOGPU_DEFAULT_HEIGHT       768
#define VIOGPU_NO_SOURCE            MAXULONG

/* VirtIO 1.2, section 5.7 "GPU Device" */
#define VIRTIO_GPU_F_EDID                       1
#define VIRTIO_GPU_EVENT_DISPLAY                0x00000001
#define VIRTIO_GPU_MAX_SCANOUTS                 16

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO         0x0100
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D       0x0101
#define VIRTIO_GPU_CMD_RESOURCE_UNREF           0x0102
#define VIRTIO_GPU_CMD_SET_SCANOUT              0x0103
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH           0x0104
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D      0x0105
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING  0x0106
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING  0x0107
#define VIRTIO_GPU_CMD_GET_EDID                 0x010A

#define VIRTIO_GPU_RESP_OK_NODATA               0x1100
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO         0x1101
#define VIRTIO_GPU_RESP_OK_EDID                 0x1104

#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM        2

typedef struct _VIRTIO_GPU_CONFIG
{
    ULONG EventsRead;
    ULONG EventsClear;
    ULONG NumScanouts;
    ULONG NumCapsets;
} VIRTIO_GPU_CONFIG;

typedef struct _VIRTIO_GPU_CTRL_HDR
{
    ULONG Type;
    ULONG Flags;
    ULONG64 FenceId;
    ULONG CtxId;
    UCHAR RingIdx;
    UCHAR Padding[3];
} VIRTIO_GPU_CTRL_HDR;
C_ASSERT(sizeof(VIRTIO_GPU_CTRL_HDR) == 24);

typedef struct _VIRTIO_GPU_RECT
{
    ULONG X;
    ULONG Y;
    ULONG Width;
    ULONG Height;
} VIRTIO_GPU_RECT;

typedef struct _VIRTIO_GPU_DISPLAY_ONE
{
    VIRTIO_GPU_RECT Rect;
    ULONG Enabled;
    ULONG Flags;
} VIRTIO_GPU_DISPLAY_ONE;

typedef struct _VIRTIO_GPU_RESP_DISPLAY_INFO
{
    VIRTIO_GPU_CTRL_HDR Header;
    VIRTIO_GPU_DISPLAY_ONE Modes[VIRTIO_GPU_MAX_SCANOUTS];
} VIRTIO_GPU_RESP_DISPLAY_INFO;
C_ASSERT(sizeof(VIRTIO_GPU_RESP_DISPLAY_INFO) == 408);

typedef struct _VIRTIO_GPU_GET_EDID
{
    VIRTIO_GPU_CTRL_HDR Header;
    ULONG Scanout;
    ULONG Padding;
} VIRTIO_GPU_GET_EDID;

typedef struct _VIRTIO_GPU_RESP_EDID
{
    VIRTIO_GPU_CTRL_HDR Header;
    ULONG Size;
    ULONG Padding;
    UCHAR Edid[1024];
} VIRTIO_GPU_RESP_EDID;
C_ASSERT(sizeof(VIRTIO_GPU_RESP_EDID) == 1056);

typedef struct _VIRTIO_GPU_RESOURCE_CREATE_2D
{
    VIRTIO_GPU_CTRL_HDR Header;
    ULONG ResourceId;
    ULONG Format;
    ULONG Width;
    ULONG Height;
} VIRTIO_GPU_RESOURCE_CREATE_2D;

typedef struct _VIRTIO_GPU_RESOURCE_ID
{
    VIRTIO_GPU_CTRL_HDR Header;
    ULONG ResourceId;
    ULONG Padding;
} VIRTIO_GPU_RESOURCE_ID;

typedef struct _VIRTIO_GPU_SET_SCANOUT
{
    VIRTIO_GPU_CTRL_HDR Header;
    VIRTIO_GPU_RECT Rect;
    ULONG ScanoutId;
    ULONG ResourceId;
} VIRTIO_GPU_SET_SCANOUT;

typedef struct _VIRTIO_GPU_RESOURCE_FLUSH
{
    VIRTIO_GPU_CTRL_HDR Header;
    VIRTIO_GPU_RECT Rect;
    ULONG ResourceId;
    ULONG Padding;
} VIRTIO_GPU_RESOURCE_FLUSH;

typedef struct _VIRTIO_GPU_TRANSFER_TO_HOST_2D
{
    VIRTIO_GPU_CTRL_HDR Header;
    VIRTIO_GPU_RECT Rect;
    ULONG64 Offset;
    ULONG ResourceId;
    ULONG Padding;
} VIRTIO_GPU_TRANSFER_TO_HOST_2D;
C_ASSERT(sizeof(VIRTIO_GPU_TRANSFER_TO_HOST_2D) == 56);

typedef struct _VIRTIO_GPU_ATTACH_BACKING
{
    VIRTIO_GPU_CTRL_HDR Header;
    ULONG ResourceId;
    ULONG EntryCount;
} VIRTIO_GPU_ATTACH_BACKING;

typedef struct _VIRTIO_GPU_MEM_ENTRY
{
    ULONG64 Address;
    ULONG Length;
    ULONG Padding;
} VIRTIO_GPU_MEM_ENTRY;
C_ASSERT(sizeof(VIRTIO_GPU_MEM_ENTRY) == 16);

#define VIOGPU_MAX_ENTRY_PAGES \
    (ADDRESS_AND_SIZE_TO_SPAN_PAGES((PAGE_SIZE - 1), \
        (VIOGPU_MAX_WIDTH * VIOGPU_MAX_HEIGHT * VIOGPU_BYTES_PER_PIXEL / PAGE_SIZE + 1) * sizeof(VIRTIO_GPU_MEM_ENTRY)))
#define VIOGPU_RESPONSE_OFFSET      1024

typedef struct _VIOGPU_BAR
{
    PHYSICAL_ADDRESS Address;
    ULONG Length;
    BOOLEAN Port;
    PVOID Mapping;
} VIOGPU_BAR;

typedef struct _VIOGPU_OUTPUT
{
    BOOLEAN Connected;
    ULONG PreferredWidth;
    ULONG PreferredHeight;
    ULONG EdidLength;
    UCHAR Edid[1024];
    ULONG SourceId;
} VIOGPU_OUTPUT, *PVIOGPU_OUTPUT;

typedef struct _VIOGPU_SOURCE
{
    KMUTEX Lock;
    BOOLEAN Active;
    BOOLEAN Visible;
    ULONG TargetMask;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    PUCHAR Frame;
    SIZE_T FrameSize;
    ULONG ResourceId;
} VIOGPU_SOURCE, *PVIOGPU_SOURCE;

typedef struct _VIOGPU_ADAPTER
{
    DXGKRNL_INTERFACE DxgkInterface;
    VirtIODevice Device;
    struct virtqueue *ControlQueue;
    VIOGPU_BAR Bars[PCI_TYPE0_ADDRESSES];
    BOOLEAN DeviceInitialized;
    BOOLEAN MessageInterrupt;
    BOOLEAN EdidSupported;
    BOOLEAN DeviceFailed;
    volatile LONG InterruptEnabled;
    volatile LONG PendingInterrupts;
    KEVENT QueueEvent;
    KEVENT ConfigEvent;
    KEVENT StopEvent;
    PETHREAD WorkerThread;
    KMUTEX CommandLock;
    PUCHAR CommandPage;
    ULONG NextResourceId;
    ULONG OutputCount;
    VIOGPU_OUTPUT Outputs[VIRTIO_GPU_MAX_SCANOUTS];
    VIOGPU_SOURCE Sources[VIRTIO_GPU_MAX_SCANOUTS];
} VIOGPU_ADAPTER, *PVIOGPU_ADAPTER;

NTSTATUS
ViogpuDeviceStart(
    _Inout_ PVIOGPU_ADAPTER Adapter);

VOID
ViogpuDeviceStop(
    _Inout_ PVIOGPU_ADAPTER Adapter);

BOOLEAN
ViogpuDeviceInterrupt(
    _Inout_ PVIOGPU_ADAPTER Adapter);

VOID
ViogpuDeviceDpc(
    _Inout_ PVIOGPU_ADAPTER Adapter);

NTSTATUS
ViogpuCreateFrame(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _Outptr_ PUCHAR *Frame,
    _Out_ PULONG ResourceId);

VOID
ViogpuDestroyFrame(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ PUCHAR Frame,
    _In_ ULONG ResourceId);

NTSTATUS
ViogpuSetScanout(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG ScanoutId,
    _In_ ULONG ResourceId,
    _In_ ULONG Width,
    _In_ ULONG Height);

NTSTATUS
ViogpuTransfer(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG ResourceId,
    _In_ ULONG Pitch,
    _In_ const RECT *Rect);

NTSTATUS
ViogpuFlush(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG ResourceId,
    _In_ const RECT *Rect);

FORCEINLINE
VOID
ViogpuAcquireMutex(
    _Inout_ PKMUTEX Mutex)
{
    ASSERT(KeGetCurrentIrql() <= APC_LEVEL);
    (VOID)KeWaitForSingleObject(Mutex, Executive, KernelMode, FALSE, NULL);
}

FORCEINLINE
VOID
ViogpuReleaseMutex(
    _Inout_ PKMUTEX Mutex)
{
    (VOID)KeReleaseMutex(Mutex, FALSE);
}
