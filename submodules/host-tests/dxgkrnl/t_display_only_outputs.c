/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A further output of a display-only adapter shows what GDI drew, in the size of its own mode
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/vidpn.c"
#include "drivers/directx/dxgkrnl/display.c"
#include "drivers/directx/dxgkrnl/display_core.c"
#include <hostrt.h>

#define TARGET_BASE 4356
#define OUTPUTS 2

static const D3DKMDT_2DREGION Mode[OUTPUTS] = { { 1024, 768 }, { 1280, 800 } };
static ULONG Picture[1280 * 800], DesktopPicture[1024 * 768];
static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKP_SOURCE_DISPLAY Display;
static DXGKP_DISPLAY_BRIDGE Bridge;
static ULONG Presents, Allocations;
static LONG Snapshots, Callbacks;
static DXGKARG_PRESENT_DISPLAYONLY LastPresent;
static RECT LastRect;

/* The picture the test draws counts as kernel memory */
PVOID MmSystemRangeStart = NULL;

BOOLEAN DxgkpBootLogHoldsDisplay(VOID) { return FALSE; }
BOOLEAN DxgkAcquireMiniportCallback(PDXGKRNL_ADAPTER a) { Callbacks++; return TRUE; }
VOID DxgkReleaseMiniportCallback(PDXGKRNL_ADAPTER a) { Callbacks--; }
LONG DxgkPresentGetSourceEpoch(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source) { return 0; }
VOID DxgkPresentAccountFrame(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, LONG Epoch) { HOST_CHECK(Source == 1); }

NTSTATUS
DxgkVidMmCreateAllocation(PDXGKRNL_ADAPTER a, PDXGKRNL_DEVICE Device, DXGK_ALLOCATIONINFO *Info, CONST VOID *Private, UINT PrivateSize,
                          HANDLE Resource, DXGK_CREATEALLOCATIONFLAGS Flags, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source,
                          HANDLE *Allocation, HANDLE *MiniportResource)
{
    Allocations++;
    return STATUS_INSUFFICIENT_RESOURCES;
}

/* The surface of the adapter is the desktop's, in the size of the desktop source */
NTSTATUS
DxgkpAcquireSharedSurfaceSnapshot(PDXGKRNL_ADAPTER a, PDXGKRNL_SHARED_SURFACE_SNAPSHOT Snapshot)
{
    RtlZeroMemory(Snapshot, sizeof(*Snapshot));
    Snapshot->Adapter = a;
    Snapshot->ShadowFb = DesktopPicture;
    Snapshot->ShadowFbPitch = Mode[0].cx * 4;
    Snapshot->ShadowFbSize = sizeof(DesktopPicture);
    Snapshot->CommittedWidth = a->CommittedWidth;
    Snapshot->CommittedHeight = a->CommittedHeight;
    Snapshot->VidPnCommitted = a->VidPnCommitted;
    Snapshots++;
    return STATUS_SUCCESS;
}

VOID DxgkpReleaseSharedSurfaceSnapshot(PDXGKRNL_SHARED_SURFACE_SNAPSHOT Snapshot) { Snapshots--; }

static NTSTATUS APIENTRY
DriverPresents(CONST HANDLE Context, CONST DXGKARG_PRESENT_DISPLAYONLY *Args)
{
    HOST_CHECK_MSG(Snapshots == 1, "the driver reads the picture while the mode can change");
    HOST_CHECK(Args->NumDirtyRects == 1);
    LastPresent = *Args;
    LastRect = Args->pDirtyRect[0];
    Presents++;
    return STATUS_SUCCESS;
}

static VOID
Start(BOOLEAN DisplayOnly, ULONG Paths)
{
    PDXGKP_VIDPN v;
    ULONG i;

    RtlZeroMemory(&Adapter, sizeof(Adapter));
    RtlZeroMemory(&Miniport, sizeof(Miniport));
    RtlZeroMemory(&Display, sizeof(Display));
    KeInitializeMutex(&Adapter.VidPnMutex, 0);
    KeInitializeMutex(&Adapter.SharedPrimaryMutex, 0);
    KeInitializeMutex(&Display.Mutex, 0);
    InitializeListHead(&Adapter.ChildListHead);
    Miniport.IsDisplayOnlyDriver = Miniport.UseDodLayout = DisplayOnly;
    if (DisplayOnly)
    {
        Miniport.InitDataSize = sizeof(KMDDOD_INITIALIZATION_DATA);
        Miniport.InitData.dod.DxgkDdiPresentDisplayOnly = DriverPresents;
    }
    Adapter.MiniportContext = &Miniport;
    Adapter.DisplayBridge = &Bridge;
    Adapter.NumberOfVideoPresentSources = OUTPUTS;
    v = DxgkpAllocateVidPn(&Adapter, OUTPUTS);
    v->NumSources = v->NumTargets = OUTPUTS;
    v->NumPaths = Paths;
    for (i = 0; i < OUTPUTS; i++)
    {
        PDXGKP_VIDPN_SOURCE_MODESET Set = DxgkpAllocateSourceModeSet(v, i);

        Set->NumModes = Set->NextModeId = 1;
        Set->PinnedModeId = Set->Modes[0].Id = 0;
        Set->Modes[0].Type = D3DKMDT_RMT_GRAPHICS;
        Set->Modes[0].Format.Graphics.PrimSurfSize = Set->Modes[0].Format.Graphics.VisibleRegionSize = Mode[i];
        Set->Modes[0].Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        v->SourceModeSets[i] = Set;
        v->TargetModeSets[i] = DxgkpAllocateTargetModeSet(v, TARGET_BASE + i);
        v->MonitorModeSets[i] = DxgkpAllocateMonitorModeSet(v, TARGET_BASE + i);
        v->Paths[i].VidPnSourceId = i;
        v->Paths[i].VidPnTargetId = TARGET_BASE + i;
    }
    Adapter.VidPn = v;
    Adapter.VidPnCommitted = TRUE;
    Adapter.CommittedWidth = Mode[0].cx;
    Adapter.CommittedHeight = Mode[0].cy;
    Display.Signature = DXGKP_SOURCE_DISPLAY_SIGNATURE;
    Display.VidPnSourceId = 1;
    Display.Adapter = &Adapter;
    Presents = Allocations = 0;
}

static VOID
Stop(VOID)
{
    HOST_CHECK(Snapshots == 0 && Callbacks == 0);
    HOST_CHECK(KeReadStateMutex(&Adapter.VidPnMutex) == 1 && KeReadStateMutex(&Adapter.SharedPrimaryMutex) == 1);
    DxgkVidPnDestroy((D3DKMDT_HVIDPN)Adapter.VidPn);
}

static NTSTATUS
Draw(const RECTL *Rect)
{
    DXGK_PRESENT_DIRTY_RECTS_INPUT Input;
    ULONG_PTR Returned;

    RtlZeroMemory(&Input, sizeof(Input));
    Input.RectCount = Rect != NULL;
    Input.StructSize = FIELD_OFFSET(DXGK_PRESENT_DIRTY_RECTS_INPUT, Rects) + Input.RectCount * sizeof(RECTL);
    Input.Flags = DXGK_PRESENT_DIRTY_FLUSH;
    Input.Source = (ULONG_PTR)Picture;
    Input.SourcePitch = Mode[1].cx * 4;
    Input.SourceSize = sizeof(Picture);
    if (Rect != NULL)
        Input.Rects[0] = *Rect;
    return DxgkpSourceDisplayControl(&Display, IOCTL_VIDEO_DXGK_PRESENT_DIRTY_RECT, KernelMode, &Input, Input.StructSize, 0, &Returned);
}

static VOID
CheckPresent(PCSTR Case, LONG Left, LONG Top, LONG Right, LONG Bottom)
{
    HOST_CHECK_MSG(Presents == 1, "%s: the driver gets %u pictures", Case, Presents);
    HOST_CHECK_MSG(LastPresent.VidPnSourceId == 1, "%s: the picture goes to source %u", Case, LastPresent.VidPnSourceId);
    HOST_CHECK_MSG(LastPresent.pSource == Picture && LastPresent.Pitch == (LONG)Mode[1].cx * 4, "%s: another picture is shown", Case);
    HOST_CHECK_MSG(LastRect.left == Left && LastRect.top == Top && LastRect.right == Right && LastRect.bottom == Bottom,
                   "%s: (%d,%d)-(%d,%d) is shown", Case, LastRect.left, LastRect.top, LastRect.right, LastRect.bottom);
    Presents = 0;
}

/* The compositor of the output, which renders on another adapter, shows a frame */
static NTSTATUS
Compose(VOID)
{
    static DXGKP_COMPOSITOR_SOURCE_OWNER Owner;
    NTSTATUS Status;

    Owner.AdapterLuid = Adapter.AdapterLuid;
    Owner.SourceId = 1;
    Owner.Generation = 7;
    DxgkpEnsureSourceOwnerMutex();
    InsertTailList(&g_CompositorSourceOwnerList, &Owner.Entry);
    Status = DxgkDisplayPresentCrossAdapter(&Adapter, 1, Picture, Mode[1].cx * 4, sizeof(Picture), NULL, 0, NULL, 0, Owner.Generation);
    RemoveEntryList(&Owner.Entry);
    return Status;
}

int
main(void)
{
    const RECTL BeyondTheDesktop = { 1100, 700, 1400, 900 };
    ULONG Width, Height;

    Start(TRUE, OUTPUTS);
    KeWaitForSingleObject(&Adapter.SharedPrimaryMutex, Executive, KernelMode, FALSE, NULL);
    Adapter.SharedPrimaryMutex.OwnerThread = KeGetCurrentThread();
    DxgkpSyncSourcePrimariesLocked(&Adapter);
    KeReleaseMutex(&Adapter.SharedPrimaryMutex, FALSE);
    HOST_CHECK_MSG(Allocations == 0, "a display-only source is given an allocation");
    HOST_CHECK_MSG(DxgkVidPnGetSourceDesktopSize(&Adapter, 1, &Width, &Height), "a committed display-only output is not live");
    HOST_CHECK_MSG(Width == Mode[1].cx && Height == Mode[1].cy, "the output is %ux%u", Width, Height);
    HOST_CHECK(Draw(NULL) == STATUS_SUCCESS);
    CheckPresent("the whole output", 0, 0, 1280, 800);
    HOST_CHECK(Draw(&BeyondTheDesktop) == STATUS_SUCCESS);
    CheckPresent("a part beyond the size of the desktop source", 1100, 700, 1280, 800);
    HOST_CHECK(Compose() == STATUS_SUCCESS);
    CheckPresent("a frame of the compositor", 0, 0, 1280, 800);
    Stop();

    /* An output without a path has no size, whatever mode it had */
    Start(TRUE, 1);
    HOST_CHECK(!DxgkVidPnGetSourceDesktopSize(&Adapter, 1, &Width, &Height));
    HOST_CHECK(Draw(NULL) == STATUS_DEVICE_NOT_READY && Presents == 0);
    /* Any other failure makes the compositor create its device again, over and over until a monitor returns */
    HOST_CHECK_MSG(Compose() == STATUS_GRAPHICS_PRESENT_OCCLUDED && Presents == 0, "a frame for an output without a monitor is not occluded");
    Stop();

    /* A full miniport scans out a primary of the source's own, which this one has not got yet */
    Start(FALSE, OUTPUTS);
    HOST_CHECK(!DxgkVidPnGetSourceDesktopSize(&Adapter, 1, &Width, &Height));
    HOST_CHECK(Draw(NULL) == STATUS_DEVICE_NOT_READY && Presents == 0);
    Stop();
    return HOST_CHECK_DONE();
}
