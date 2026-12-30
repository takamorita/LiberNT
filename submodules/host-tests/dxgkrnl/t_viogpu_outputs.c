/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Each output of the VirtIO GPU scans out the source committed to it, after another source had it too
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/viogpu/viogpu.c"
#include <hostrt.h>

static VIOGPU_ADAPTER Adapter;
static ULONG Scanouts[2], ScanoutCalls, NextResource, Frames;

NTSTATUS
ViogpuCreateFrame(PVIOGPU_ADAPTER a, ULONG Width, ULONG Height, PUCHAR *Frame, PULONG ResourceId)
{
    *Frame = ExAllocatePoolZero(NonPagedPool, (SIZE_T)Width * Height * VIOGPU_BYTES_PER_PIXEL, VIOGPU_POOL_TAG);
    *ResourceId = ++NextResource;
    Frames++;
    return STATUS_SUCCESS;
}

VOID
ViogpuDestroyFrame(PVIOGPU_ADAPTER a, PUCHAR Frame, ULONG ResourceId)
{
    HOST_CHECK_MSG(Scanouts[0] != ResourceId && Scanouts[1] != ResourceId, "a picture is freed while an output shows it");
    ExFreePoolWithTag(Frame, VIOGPU_POOL_TAG);
    Frames--;
}

NTSTATUS
ViogpuSetScanout(PVIOGPU_ADAPTER a, ULONG Index, ULONG ResourceId, ULONG Width, ULONG Height)
{
    HOST_CHECK(Index < RTL_NUMBER_OF(Scanouts));
    Scanouts[Index] = ResourceId;
    ScanoutCalls++;
    return STATUS_SUCCESS;
}

NTSTATUS ViogpuTransfer(PVIOGPU_ADAPTER a, ULONG ResourceId, ULONG Pitch, const RECT *Rect) { return STATUS_SUCCESS; }
NTSTATUS ViogpuFlush(PVIOGPU_ADAPTER a, ULONG ResourceId, const RECT *Rect) { return STATUS_SUCCESS; }

static VOID
Apply(ULONG Source, ULONG Targets)
{
    HOST_CHECK(ViogpuApplySource(&Adapter, Source, Targets, Targets != 0 ? 640 : 0, Targets != 0 ? 480 : 0) == STATUS_SUCCESS);
}

static VOID
Check(PCSTR Case, ULONG First, ULONG Second)
{
    HOST_CHECK_MSG(Scanouts[0] == First && Scanouts[1] == Second, "%s: the outputs show %u and %u, not %u and %u", Case, Scanouts[0],
                   Scanouts[1], First, Second);
}

int
main(void)
{
    ULONG First, Second, i;

    Adapter.OutputCount = RTL_NUMBER_OF(Scanouts);
    for (i = 0; i < Adapter.OutputCount; i++)
    {
        KeInitializeMutex(&Adapter.Sources[i].Lock, 0);
        Adapter.Outputs[i].SourceId = VIOGPU_NO_SOURCE;
    }

    Apply(0, 1);
    Apply(1, 2);
    First = Adapter.Sources[0].ResourceId;
    Second = Adapter.Sources[1].ResourceId;
    HOST_CHECK(First != 0 && Second != 0 && First != Second);
    Check("two monitors", First, Second);
    ScanoutCalls = 0;
    Apply(0, 1);
    Apply(1, 2);
    HOST_CHECK_MSG(ScanoutCalls == 0, "the same commit sets %u outputs again", ScanoutCalls);

    /* The first monitor leaves, and its source takes the output of the other one without a commit for that source */
    Apply(0, 2);
    Check("the first monitor has left", 0, First);

    /* It returns, and each source goes back to its own output */
    Apply(0, 1);
    Apply(1, 2);
    Check("the first monitor has returned", First, Second);

    Apply(0, 0);
    Apply(1, 0);
    Check("no source", 0, 0);
    HOST_CHECK_MSG(Frames == 0, "%u pictures are left", Frames);
    return HOST_CHECK_DONE();
}
