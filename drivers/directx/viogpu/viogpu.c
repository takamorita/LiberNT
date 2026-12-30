/*
 * PROJECT:     LiberNT VirtIO GPU Miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WDDM display-only miniport with one source per output of the VirtIO GPU
 * COPYRIGHT:   Copyright 2026 mikuta0407 <mikuta0407@mikuta0407.net>
 *              Copyright 2026 LiberNT
 */

#include "viogpu.h"

#define NDEBUG
#include <debug.h>

#define VIOGPU_MAX_TRANSFERS 8

static const D3DKMDT_2DREGION ViogpuStandardModes[] =
{
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1280, 1024 }, { 1366, 768 },
    { 1440, 900 }, { 1600, 900 }, { 1680, 1050 }, { 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 }, { 3840, 2160 },
};

static
BOOLEAN
ViogpuIsSupportedSourceMode(
    _In_ const D3DKMDT_VIDPN_SOURCE_MODE *Mode)
{
    if (Mode->Type != D3DKMDT_RMT_GRAPHICS)
        return FALSE;
    if (Mode->Format.Graphics.PixelFormat != D3DDDIFMT_A8R8G8B8)
        return FALSE;
    if (Mode->Format.Graphics.ColorBasis != D3DKMDT_CB_SRGB &&
        Mode->Format.Graphics.ColorBasis != D3DKMDT_CB_SCRGB &&
        Mode->Format.Graphics.ColorBasis != D3DKMDT_CB_UNINITIALIZED)
        return FALSE;
    if (Mode->Format.Graphics.PixelValueAccessMode != D3DKMDT_PVAM_DIRECT)
        return FALSE;
    return Mode->Format.Graphics.PrimSurfSize.cx >= VIOGPU_MIN_WIDTH &&
           Mode->Format.Graphics.PrimSurfSize.cx <= VIOGPU_MAX_WIDTH &&
           Mode->Format.Graphics.PrimSurfSize.cy >= VIOGPU_MIN_HEIGHT &&
           Mode->Format.Graphics.PrimSurfSize.cy <= VIOGPU_MAX_HEIGHT;
}

static
NTSTATUS
ViogpuValidatePath(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ const D3DKMDT_VIDPN_PRESENT_PATH *Path)
{
    if (Path->VidPnSourceId >= Adapter->OutputCount)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    if (Path->VidPnTargetId >= Adapter->OutputCount)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    if (Path->GammaRamp.Type != D3DDDI_GAMMARAMP_DEFAULT)
        return STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED;
    if (Path->ContentTransformation.Scaling != D3DKMDT_VPPS_IDENTITY &&
        Path->ContentTransformation.Scaling != D3DKMDT_VPPS_NOTSPECIFIED &&
        Path->ContentTransformation.Scaling != D3DKMDT_VPPS_UNPINNED &&
        Path->ContentTransformation.Scaling != D3DKMDT_VPPS_UNINITIALIZED)
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (Path->ContentTransformation.Rotation != D3DKMDT_VPPR_IDENTITY &&
        Path->ContentTransformation.Rotation != D3DKMDT_VPPR_NOTSPECIFIED &&
        Path->ContentTransformation.Rotation != D3DKMDT_VPPR_UNPINNED &&
        Path->ContentTransformation.Rotation != D3DKMDT_VPPR_UNINITIALIZED)
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

static
VOID
ViogpuShowSource(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ PVIOGPU_SOURCE Source)
{
    RECT Rect = { 0, 0, (LONG)Source->Width, (LONG)Source->Height };

    ASSERT(Source->ResourceId != 0);
    if (NT_SUCCESS(ViogpuTransfer(Adapter, Source->ResourceId, Source->Pitch, &Rect)))
        (VOID)ViogpuFlush(Adapter, Source->ResourceId, &Rect);
}

static
BOOLEAN
ViogpuClipRect(
    _In_ PVIOGPU_SOURCE Source,
    _In_ const RECT *Rect,
    _Out_ RECT *Clipped)
{
    Clipped->left = max(Rect->left, 0);
    Clipped->top = max(Rect->top, 0);
    Clipped->right = min(Rect->right, (LONG)Source->Width);
    Clipped->bottom = min(Rect->bottom, (LONG)Source->Height);
    return Clipped->left < Clipped->right && Clipped->top < Clipped->bottom;
}

static
VOID
ViogpuUniteRect(
    _Inout_ RECT *Bounds,
    _In_ const RECT *Rect)
{
    if (Bounds->left >= Bounds->right)
    {
        *Bounds = *Rect;
        return;
    }
    Bounds->left = min(Bounds->left, Rect->left);
    Bounds->top = min(Bounds->top, Rect->top);
    Bounds->right = max(Bounds->right, Rect->right);
    Bounds->bottom = max(Bounds->bottom, Rect->bottom);
}

static
NTSTATUS
APIENTRY
ViogpuDdiAddDevice(
    _In_ PDEVICE_OBJECT PhysicalDeviceObject,
    _Out_ PVOID *MiniportDeviceContext)
{
    PVIOGPU_ADAPTER Adapter;
    ULONG Index;

    if (PhysicalDeviceObject == NULL || MiniportDeviceContext == NULL)
        return STATUS_INVALID_PARAMETER;
    *MiniportDeviceContext = NULL;

    Adapter = ExAllocatePoolZero(NonPagedPool, sizeof(*Adapter), VIOGPU_POOL_TAG);
    if (Adapter == NULL)
        return STATUS_NO_MEMORY;
    KeInitializeMutex(&Adapter->CommandLock, 0);
    KeInitializeEvent(&Adapter->QueueEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Adapter->ConfigEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Adapter->StopEvent, NotificationEvent, FALSE);
    for (Index = 0; Index < RTL_NUMBER_OF(Adapter->Sources); Index++)
    {
        KeInitializeMutex(&Adapter->Sources[Index].Lock, 0);
        Adapter->Outputs[Index].SourceId = VIOGPU_NO_SOURCE;
    }
    *MiniportDeviceContext = Adapter;
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiStartDevice(
    _In_ PVOID MiniportDeviceContext,
    _In_ PDXGK_START_INFO DxgkStartInfo,
    _In_ PDXGK_INTERFACE DxgkInterface,
    _Out_ PULONG NumberOfVideoPresentSources,
    _Out_ PULONG NumberOfChildren)
{
    PVIOGPU_ADAPTER Adapter = MiniportDeviceContext;
    NTSTATUS Status;

    if (Adapter == NULL || DxgkStartInfo == NULL || DxgkInterface == NULL ||
        NumberOfVideoPresentSources == NULL || NumberOfChildren == NULL)
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(&Adapter->DxgkInterface, DxgkInterface, sizeof(Adapter->DxgkInterface));
    Status = ViogpuDeviceStart(Adapter);
    if (!NT_SUCCESS(Status))
        return Status;
    *NumberOfVideoPresentSources = Adapter->OutputCount;
    *NumberOfChildren = Adapter->OutputCount;
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiStopDevice(
    _In_ PVOID MiniportDeviceContext)
{
    ViogpuDeviceStop(MiniportDeviceContext);
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiRemoveDevice(
    _In_ PVOID MiniportDeviceContext)
{
    PVIOGPU_ADAPTER Adapter = MiniportDeviceContext;

    if (Adapter != NULL)
    {
        ASSERT(!Adapter->DeviceInitialized);
        ASSERT(Adapter->WorkerThread == NULL);
        ExFreePoolWithTag(Adapter, VIOGPU_POOL_TAG);
    }
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiDispatchIoRequest(
    _In_ PVOID MiniportDeviceContext,
    _In_ ULONG VidPnSourceId,
    _In_ PVIDEO_REQUEST_PACKET VideoRequestPacket)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(VidPnSourceId);
    UNREFERENCED_PARAMETER(VideoRequestPacket);
    return STATUS_NOT_IMPLEMENTED;
}

static
BOOLEAN
APIENTRY
ViogpuDdiInterruptRoutine(
    _In_ PVOID MiniportDeviceContext,
    _In_ ULONG MessageNumber)
{
    UNREFERENCED_PARAMETER(MessageNumber);
    return MiniportDeviceContext != NULL && ViogpuDeviceInterrupt(MiniportDeviceContext);
}

static
VOID
APIENTRY
ViogpuDdiDpcRoutine(
    _In_ PVOID MiniportDeviceContext)
{
    ViogpuDeviceDpc(MiniportDeviceContext);
}

static
NTSTATUS
APIENTRY
ViogpuDdiQueryChildRelations(
    _In_ PVOID MiniportDeviceContext,
    _Out_ PDXGK_CHILD_DESCRIPTOR ChildRelations,
    _In_ ULONG ChildRelationsSize)
{
    PVIOGPU_ADAPTER Adapter = MiniportDeviceContext;
    ULONG Count;
    ULONG Index;

    if (ChildRelations == NULL || ChildRelationsSize < sizeof(DXGK_CHILD_DESCRIPTOR))
        return STATUS_BUFFER_TOO_SMALL;

    Count = min(ChildRelationsSize / sizeof(DXGK_CHILD_DESCRIPTOR) - 1, Adapter->OutputCount);
    for (Index = 0; Index < Count; Index++)
    {
        RtlZeroMemory(&ChildRelations[Index], sizeof(ChildRelations[Index]));
        ChildRelations[Index].ChildDeviceType = TypeVideoOutput;
        ChildRelations[Index].ChildCapabilities.HpdAwareness = HpdAwarenessInterruptible;
        ChildRelations[Index].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_OTHER;
        ChildRelations[Index].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        ChildRelations[Index].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
        ChildRelations[Index].ChildUid = Index;
    }
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiQueryChildStatus(
    _In_ PVOID MiniportDeviceContext,
    _Inout_ PDXGK_CHILD_STATUS ChildStatus,
    _In_ BOOLEAN NonDestructiveOnly)
{
    PVIOGPU_ADAPTER Adapter = MiniportDeviceContext;

    UNREFERENCED_PARAMETER(NonDestructiveOnly);

    if (ChildStatus == NULL || ChildStatus->ChildUid >= Adapter->OutputCount)
        return STATUS_INVALID_PARAMETER;

    switch (ChildStatus->Type)
    {
        case StatusConnection:
            ChildStatus->HotPlug.Connected = Adapter->Outputs[ChildStatus->ChildUid].Connected;
            return STATUS_SUCCESS;

        case StatusRotation:
            return STATUS_INVALID_PARAMETER;

        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static
NTSTATUS
APIENTRY
ViogpuDdiQueryDeviceDescriptor(
    _In_ PVOID MiniportDeviceContext,
    _In_ ULONG ChildUid,
    _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{
    PVIOGPU_ADAPTER Adapter = MiniportDeviceContext;
    PVIOGPU_OUTPUT Output;
    ULONG Length;

    if (ChildUid >= Adapter->OutputCount || DeviceDescriptor == NULL)
        return STATUS_INVALID_PARAMETER;
    Output = &Adapter->Outputs[ChildUid];
    if (Output->EdidLength == 0)
        return STATUS_MONITOR_NO_DESCRIPTOR;
    if (DeviceDescriptor->DescriptorOffset >= Output->EdidLength)
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    if (DeviceDescriptor->DescriptorBuffer == NULL)
        return STATUS_INVALID_PARAMETER;

    Length = min(DeviceDescriptor->DescriptorLength, Output->EdidLength - DeviceDescriptor->DescriptorOffset);
    RtlCopyMemory(DeviceDescriptor->DescriptorBuffer, Output->Edid + DeviceDescriptor->DescriptorOffset, Length);
    DeviceDescriptor->DescriptorLength = Length;
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiSetPowerState(
    _In_ PVOID MiniportDeviceContext,
    _In_ ULONG DeviceUid,
    _In_ DEVICE_POWER_STATE DevicePowerState,
    _In_ POWER_ACTION ActionType)
{
    PVIOGPU_ADAPTER Adapter = MiniportDeviceContext;

    UNREFERENCED_PARAMETER(DevicePowerState);
    UNREFERENCED_PARAMETER(ActionType);

    /* TODO: bring the device and its resources back after a sleep that reset it */
    if (DeviceUid != DISPLAY_ADAPTER_HW_ID && DeviceUid >= Adapter->OutputCount)
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static
VOID
APIENTRY
ViogpuDdiResetDevice(
    _In_ PVOID MiniportDeviceContext)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
}

static
VOID
APIENTRY
ViogpuDdiUnload(VOID)
{
}

static
NTSTATUS
APIENTRY
ViogpuDdiQueryAdapterInfo(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_QUERYADAPTERINFO pQueryAdapterInfo)
{
    UNREFERENCED_PARAMETER(hAdapter);

    switch (pQueryAdapterInfo->Type)
    {
        case DXGKQAITYPE_DRIVERCAPS:
        {
            DXGK_DRIVERCAPS *Caps = pQueryAdapterInfo->pOutputData;

            if (Caps == NULL ||
                pQueryAdapterInfo->OutputDataSize < RTL_SIZEOF_THROUGH_FIELD(DXGK_DRIVERCAPS, SupportSurpriseRemoval))
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Caps, pQueryAdapterInfo->OutputDataSize);
            Caps->WDDMVersion = DXGKDDI_WDDMv2;
            Caps->HighestAcceptableAddress.QuadPart = -1;
            Caps->SupportNonVGA = TRUE;
            /* TODO: report the hardware pointer of the cursor queue */
            return STATUS_SUCCESS;
        }

        case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        {
            if (pQueryAdapterInfo->pOutputData == NULL ||
                pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION))
                return STATUS_INVALID_PARAMETER;
            RtlZeroMemory(pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize);
            return STATUS_SUCCESS;
        }

        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static
NTSTATUS
APIENTRY
ViogpuDdiSetPointerPosition(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SETPOINTERPOSITION pSetPointerPosition)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;

    if (pSetPointerPosition->VidPnSourceId >= Adapter->OutputCount)
        return STATUS_INVALID_PARAMETER;
    return pSetPointerPosition->Flags.Visible ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiSetPointerShape(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SETPOINTERSHAPE pSetPointerShape)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pSetPointerShape);
    return STATUS_NOT_IMPLEMENTED;
}

static
NTSTATUS
APIENTRY
ViogpuDdiEscape(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_ESCAPE pEscape)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pEscape);
    return STATUS_NOT_SUPPORTED;
}

static
NTSTATUS
ViogpuGetPinnedSource(
    _In_ D3DKMDT_HVIDPN hVidPn,
    _In_ const DXGK_VIDPN_INTERFACE *VidPnInterface,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _Out_ PBOOLEAN Pinned,
    _Out_ D3DKMDT_VIDPN_SOURCE_MODE *Mode)
{
    D3DKMDT_HVIDPNSOURCEMODESET hSourceModeSet;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *SourceModeSetInterface;
    const D3DKMDT_VIDPN_SOURCE_MODE *PinnedMode = NULL;
    NTSTATUS Status;

    *Pinned = FALSE;
    RtlZeroMemory(Mode, sizeof(*Mode));
    Status = VidPnInterface->pfnAcquireSourceModeSet(hVidPn, SourceId, &hSourceModeSet, &SourceModeSetInterface);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = SourceModeSetInterface->pfnAcquirePinnedModeInfo(hSourceModeSet, &PinnedMode);
    if (NT_SUCCESS(Status) && PinnedMode != NULL)
    {
        *Mode = *PinnedMode;
        *Pinned = TRUE;
        (VOID)SourceModeSetInterface->pfnReleaseModeInfo(hSourceModeSet, PinnedMode);
    }
    (VOID)VidPnInterface->pfnReleaseSourceModeSet(hVidPn, hSourceModeSet);
    return NT_SUCCESS(Status) ? STATUS_SUCCESS : Status;
}

static
NTSTATUS
ViogpuGetPinnedTarget(
    _In_ D3DKMDT_HVIDPN hVidPn,
    _In_ const DXGK_VIDPN_INTERFACE *VidPnInterface,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    _Out_ PBOOLEAN Pinned,
    _Out_ D3DKMDT_2DREGION *Size)
{
    D3DKMDT_HVIDPNTARGETMODESET hTargetModeSet;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *TargetModeSetInterface;
    const D3DKMDT_VIDPN_TARGET_MODE *PinnedMode = NULL;
    NTSTATUS Status;

    *Pinned = FALSE;
    Size->cx = Size->cy = 0;
    Status = VidPnInterface->pfnAcquireTargetModeSet(hVidPn, TargetId, &hTargetModeSet, &TargetModeSetInterface);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = TargetModeSetInterface->pfnAcquirePinnedModeInfo(hTargetModeSet, &PinnedMode);
    if (NT_SUCCESS(Status) && PinnedMode != NULL)
    {
        *Size = PinnedMode->VideoSignalInfo.ActiveSize;
        *Pinned = TRUE;
        (VOID)TargetModeSetInterface->pfnReleaseModeInfo(hTargetModeSet, PinnedMode);
    }
    (VOID)VidPnInterface->pfnReleaseTargetModeSet(hVidPn, hTargetModeSet);
    return NT_SUCCESS(Status) ? STATUS_SUCCESS : Status;
}

static
NTSTATUS
ViogpuIsPathSupported(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ D3DKMDT_HVIDPN hVidPn,
    _In_ const DXGK_VIDPN_INTERFACE *VidPnInterface,
    _In_ const D3DKMDT_VIDPN_PRESENT_PATH *Path,
    _Out_ PBOOLEAN Supported)
{
    D3DKMDT_VIDPN_SOURCE_MODE SourceMode;
    D3DKMDT_2DREGION TargetSize;
    BOOLEAN SourcePinned, TargetPinned;
    NTSTATUS Status;

    *Supported = FALSE;
    if (!NT_SUCCESS(ViogpuValidatePath(Adapter, Path)))
        return STATUS_SUCCESS;
    Status = ViogpuGetPinnedSource(hVidPn, VidPnInterface, Path->VidPnSourceId, &SourcePinned, &SourceMode);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ViogpuGetPinnedTarget(hVidPn, VidPnInterface, Path->VidPnTargetId, &TargetPinned, &TargetSize);
    if (!NT_SUCCESS(Status))
        return Status;
    if (SourcePinned && !ViogpuIsSupportedSourceMode(&SourceMode))
        return STATUS_SUCCESS;
    *Supported = !SourcePinned || !TargetPinned ||
                 (SourceMode.Format.Graphics.PrimSurfSize.cx == TargetSize.cx &&
                  SourceMode.Format.Graphics.PrimSurfSize.cy == TargetSize.cy);
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiIsSupportedVidPn(
    IN_CONST_HANDLE hAdapter,
    INOUT_PDXGKARG_ISSUPPORTEDVIDPN pIsSupportedVidPn)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;
    const DXGK_VIDPN_INTERFACE *VidPnInterface;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface;
    D3DKMDT_HVIDPNTOPOLOGY hTopology;
    const D3DKMDT_VIDPN_PRESENT_PATH *Path;
    const D3DKMDT_VIDPN_PRESENT_PATH *NextPath;
    BOOLEAN Supported;
    NTSTATUS Status, PathStatus;

    if (pIsSupportedVidPn->hDesiredVidPn == 0)
    {
        pIsSupportedVidPn->IsVidPnSupported = TRUE;
        return STATUS_SUCCESS;
    }
    pIsSupportedVidPn->IsVidPnSupported = FALSE;

    Status = Adapter->DxgkInterface.DxgkCbQueryVidPnInterface(pIsSupportedVidPn->hDesiredVidPn,
                                                              DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                              &VidPnInterface);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = VidPnInterface->pfnGetTopology(pIsSupportedVidPn->hDesiredVidPn, &hTopology, &TopologyInterface);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = TopologyInterface->pfnAcquireFirstPathInfo(hTopology, &Path);
    if (Status == STATUS_GRAPHICS_DATASET_IS_EMPTY)
    {
        pIsSupportedVidPn->IsVidPnSupported = TRUE;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(Status))
        return Status;

    while (Status == STATUS_SUCCESS)
    {
        PathStatus = ViogpuIsPathSupported(Adapter, pIsSupportedVidPn->hDesiredVidPn, VidPnInterface, Path, &Supported);
        if (!NT_SUCCESS(PathStatus) || !Supported)
        {
            (VOID)TopologyInterface->pfnReleasePathInfo(hTopology, Path);
            return PathStatus;
        }
        Status = TopologyInterface->pfnAcquireNextPathInfo(hTopology, Path, &NextPath);
        (VOID)TopologyInterface->pfnReleasePathInfo(hTopology, Path);
        Path = NextPath;
    }
    if (Status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET)
        return Status;
    pIsSupportedVidPn->IsVidPnSupported = TRUE;
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiRecommendFunctionalVidPn(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST pRecommendFunctionalVidPn)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pRecommendFunctionalVidPn);
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

static
BOOLEAN
ViogpuGetMode(
    _In_ PVIOGPU_OUTPUT Output,
    _In_opt_ const D3DKMDT_2DREGION *Only,
    _In_ ULONG Index,
    _Out_ D3DKMDT_2DREGION *Size,
    _Out_ PBOOLEAN Skip)
{
    *Skip = FALSE;
    if (Only != NULL)
    {
        *Size = *Only;
        return Index == 0;
    }
    Size->cx = Output->PreferredWidth;
    Size->cy = Output->PreferredHeight;
    if (Size->cx == 0 || Size->cy == 0)
    {
        Size->cx = VIOGPU_DEFAULT_WIDTH;
        Size->cy = VIOGPU_DEFAULT_HEIGHT;
    }
    if (Index == 0)
        return TRUE;
    if (Index > RTL_NUMBER_OF(ViogpuStandardModes))
        return FALSE;
    *Skip = ViogpuStandardModes[Index - 1].cx == Size->cx && ViogpuStandardModes[Index - 1].cy == Size->cy;
    *Size = ViogpuStandardModes[Index - 1];
    return TRUE;
}

static
VOID
ViogpuFillSignal(
    _Out_ D3DKMDT_VIDEO_SIGNAL_INFO *Signal,
    _In_ const D3DKMDT_2DREGION *Size)
{
    Signal->VideoStandard = D3DKMDT_VSS_OTHER;
    Signal->TotalSize = *Size;
    Signal->ActiveSize = *Size;
    Signal->VSyncFreq.Numerator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    Signal->VSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    Signal->HSyncFreq.Numerator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    Signal->HSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    Signal->PixelRate = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    Signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

static
NTSTATUS
ViogpuAddSourceModes(
    _In_ D3DKMDT_HVIDPN hVidPn,
    _In_ const DXGK_VIDPN_INTERFACE *VidPnInterface,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _In_ PVIOGPU_OUTPUT Output,
    _In_opt_ const D3DKMDT_2DREGION *Only)
{
    D3DKMDT_HVIDPNSOURCEMODESET hSourceModeSet;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *SourceModeSetInterface;
    D3DKMDT_VIDPN_SOURCE_MODE *Mode;
    D3DKMDT_2DREGION Size;
    BOOLEAN Skip;
    ULONG Index;
    NTSTATUS Status;

    Status = VidPnInterface->pfnCreateNewSourceModeSet(hVidPn, SourceId, &hSourceModeSet, &SourceModeSetInterface);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Index = 0; NT_SUCCESS(Status) && ViogpuGetMode(Output, Only, Index, &Size, &Skip); Index++)
    {
        if (Skip)
            continue;
        Status = SourceModeSetInterface->pfnCreateNewModeInfo(hSourceModeSet, &Mode);
        if (!NT_SUCCESS(Status))
            break;
        Mode->Type = D3DKMDT_RMT_GRAPHICS;
        Mode->Format.Graphics.PrimSurfSize = Size;
        Mode->Format.Graphics.VisibleRegionSize = Size;
        Mode->Format.Graphics.Stride = Size.cx * VIOGPU_BYTES_PER_PIXEL;
        Mode->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        Mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
        Mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
        Status = SourceModeSetInterface->pfnAddMode(hSourceModeSet, Mode);
        if (!NT_SUCCESS(Status))
            (VOID)SourceModeSetInterface->pfnReleaseModeInfo(hSourceModeSet, Mode);
        if (Status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            Status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(Status))
        Status = VidPnInterface->pfnAssignSourceModeSet(hVidPn, SourceId, hSourceModeSet);
    if (!NT_SUCCESS(Status))
        (VOID)VidPnInterface->pfnReleaseSourceModeSet(hVidPn, hSourceModeSet);
    return Status;
}

static
NTSTATUS
ViogpuAddTargetModes(
    _In_ D3DKMDT_HVIDPN hVidPn,
    _In_ const DXGK_VIDPN_INTERFACE *VidPnInterface,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    _In_ PVIOGPU_OUTPUT Output,
    _In_opt_ const D3DKMDT_2DREGION *Only)
{
    D3DKMDT_HVIDPNTARGETMODESET hTargetModeSet;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *TargetModeSetInterface;
    D3DKMDT_VIDPN_TARGET_MODE *Mode;
    D3DKMDT_2DREGION Size;
    BOOLEAN Skip;
    ULONG Index;
    NTSTATUS Status;

    Status = VidPnInterface->pfnCreateNewTargetModeSet(hVidPn, TargetId, &hTargetModeSet, &TargetModeSetInterface);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Index = 0; NT_SUCCESS(Status) && ViogpuGetMode(Output, Only, Index, &Size, &Skip); Index++)
    {
        if (Skip)
            continue;
        Status = TargetModeSetInterface->pfnCreateNewModeInfo(hTargetModeSet, &Mode);
        if (!NT_SUCCESS(Status))
            break;
        ViogpuFillSignal(&Mode->VideoSignalInfo, &Size);
        Mode->Preference = Index == 0 ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
        Status = TargetModeSetInterface->pfnAddMode(hTargetModeSet, Mode);
        if (!NT_SUCCESS(Status))
            (VOID)TargetModeSetInterface->pfnReleaseModeInfo(hTargetModeSet, Mode);
        if (Status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            Status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(Status))
        Status = VidPnInterface->pfnAssignTargetModeSet(hVidPn, TargetId, hTargetModeSet);
    if (!NT_SUCCESS(Status))
        (VOID)VidPnInterface->pfnReleaseTargetModeSet(hVidPn, hTargetModeSet);
    return Status;
}

static
NTSTATUS
ViogpuEnumPathCofuncModality(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ const DXGKARG_ENUMVIDPNCOFUNCMODALITY *Enum,
    _In_ const DXGK_VIDPN_INTERFACE *VidPnInterface,
    _In_ D3DKMDT_HVIDPNTOPOLOGY hTopology,
    _In_ const DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
    _In_ const D3DKMDT_VIDPN_PRESENT_PATH *Path)
{
    D3DKMDT_VIDPN_SOURCE_MODE SourceMode;
    D3DKMDT_2DREGION SourceSize, TargetSize;
    D3DKMDT_VIDPN_PRESENT_PATH LocalPath;
    BOOLEAN SourcePinned, TargetPinned, UpdateSupport = FALSE;
    PVIOGPU_OUTPUT Output;
    NTSTATUS Status;

    if (Path->VidPnSourceId >= Adapter->OutputCount)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    if (Path->VidPnTargetId >= Adapter->OutputCount)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    Output = &Adapter->Outputs[Path->VidPnTargetId];

    Status = ViogpuGetPinnedSource(Enum->hConstrainingVidPn, VidPnInterface, Path->VidPnSourceId,
                                   &SourcePinned, &SourceMode);
    if (!NT_SUCCESS(Status))
        return Status;
    SourceSize = SourceMode.Format.Graphics.PrimSurfSize;
    Status = ViogpuGetPinnedTarget(Enum->hConstrainingVidPn, VidPnInterface, Path->VidPnTargetId,
                                   &TargetPinned, &TargetSize);
    if (!NT_SUCCESS(Status))
        return Status;

    if (!SourcePinned &&
        !(Enum->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && Enum->EnumPivot.VidPnSourceId == Path->VidPnSourceId))
    {
        Status = ViogpuAddSourceModes(Enum->hConstrainingVidPn, VidPnInterface, Path->VidPnSourceId, Output,
                                      TargetPinned ? &TargetSize : NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (!TargetPinned &&
        !(Enum->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && Enum->EnumPivot.VidPnTargetId == Path->VidPnTargetId))
    {
        Status = ViogpuAddTargetModes(Enum->hConstrainingVidPn, VidPnInterface, Path->VidPnTargetId, Output,
                                      SourcePinned ? &SourceSize : NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    LocalPath = *Path;
    if (!(Enum->EnumPivotType == D3DKMDT_EPT_SCALING &&
          Enum->EnumPivot.VidPnSourceId == Path->VidPnSourceId &&
          Enum->EnumPivot.VidPnTargetId == Path->VidPnTargetId) &&
        Path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED)
    {
        RtlZeroMemory(&LocalPath.ContentTransformation.ScalingSupport, sizeof(LocalPath.ContentTransformation.ScalingSupport));
        LocalPath.ContentTransformation.ScalingSupport.Identity = 1;
        UpdateSupport = TRUE;
    }
    if (!(Enum->EnumPivotType == D3DKMDT_EPT_ROTATION &&
          Enum->EnumPivot.VidPnSourceId == Path->VidPnSourceId &&
          Enum->EnumPivot.VidPnTargetId == Path->VidPnTargetId) &&
        Path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED)
    {
        RtlZeroMemory(&LocalPath.ContentTransformation.RotationSupport, sizeof(LocalPath.ContentTransformation.RotationSupport));
        LocalPath.ContentTransformation.RotationSupport.Identity = 1;
        LocalPath.ContentTransformation.RotationSupport.Offset0 = 1;
        UpdateSupport = TRUE;
    }
    if (UpdateSupport)
        return TopologyInterface->pfnUpdatePathSupportInfo(hTopology, &LocalPath);
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiEnumVidPnCofuncModality(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST pEnumCofuncModality)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;
    const DXGK_VIDPN_INTERFACE *VidPnInterface;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface;
    D3DKMDT_HVIDPNTOPOLOGY hTopology;
    const D3DKMDT_VIDPN_PRESENT_PATH *Path;
    const D3DKMDT_VIDPN_PRESENT_PATH *NextPath;
    NTSTATUS Status, PathStatus;

    Status = Adapter->DxgkInterface.DxgkCbQueryVidPnInterface(pEnumCofuncModality->hConstrainingVidPn,
                                                              DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                              &VidPnInterface);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = VidPnInterface->pfnGetTopology(pEnumCofuncModality->hConstrainingVidPn, &hTopology, &TopologyInterface);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = TopologyInterface->pfnAcquireFirstPathInfo(hTopology, &Path);
    if (Status == STATUS_GRAPHICS_DATASET_IS_EMPTY)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(Status))
        return Status;

    while (Status == STATUS_SUCCESS)
    {
        PathStatus = ViogpuEnumPathCofuncModality(Adapter, pEnumCofuncModality, VidPnInterface,
                                                  hTopology, TopologyInterface, Path);
        if (!NT_SUCCESS(PathStatus))
        {
            (VOID)TopologyInterface->pfnReleasePathInfo(hTopology, Path);
            return PathStatus;
        }
        Status = TopologyInterface->pfnAcquireNextPathInfo(hTopology, Path, &NextPath);
        (VOID)TopologyInterface->pfnReleasePathInfo(hTopology, Path);
        Path = NextPath;
    }
    return Status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET ? STATUS_SUCCESS : Status;
}

static
NTSTATUS
APIENTRY
ViogpuDdiSetVidPnSourceVisibility(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY pSetVidPnSourceVisibility)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;
    PVIOGPU_SOURCE Source;
    ULONG Index;

    if (pSetVidPnSourceVisibility->VidPnSourceId >= Adapter->OutputCount &&
        pSetVidPnSourceVisibility->VidPnSourceId != D3DDDI_ID_ALL)
        return STATUS_INVALID_PARAMETER;

    for (Index = 0; Index < Adapter->OutputCount; Index++)
    {
        if (pSetVidPnSourceVisibility->VidPnSourceId != D3DDDI_ID_ALL &&
            pSetVidPnSourceVisibility->VidPnSourceId != Index)
            continue;
        Source = &Adapter->Sources[Index];
        ViogpuAcquireMutex(&Source->Lock);
        if (!pSetVidPnSourceVisibility->Visible && Source->Active)
        {
            RtlZeroMemory(Source->Frame, Source->FrameSize);
            ViogpuShowSource(Adapter, Source);
        }
        Source->Visible = pSetVidPnSourceVisibility->Visible;
        ViogpuReleaseMutex(&Source->Lock);
    }
    return STATUS_SUCCESS;
}

static
NTSTATUS
ViogpuGetSourceTargets(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
    _In_ D3DKMDT_HVIDPNTOPOLOGY hTopology,
    _In_ const DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface,
    _Out_ PULONG TargetMask)
{
    const D3DKMDT_VIDPN_PRESENT_PATH *Path;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    SIZE_T NumPaths;
    SIZE_T Index;
    NTSTATUS Status;

    *TargetMask = 0;
    Status = TopologyInterface->pfnGetNumPathsFromSource(hTopology, SourceId, &NumPaths);
    if (!NT_SUCCESS(Status))
        return Status;
    for (Index = 0; Index < NumPaths; Index++)
    {
        Status = TopologyInterface->pfnEnumPathTargetsFromSource(hTopology, SourceId, Index, &TargetId);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = TopologyInterface->pfnAcquirePathInfo(hTopology, SourceId, TargetId, &Path);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = ViogpuValidatePath(Adapter, Path);
        (VOID)TopologyInterface->pfnReleasePathInfo(hTopology, Path);
        if (!NT_SUCCESS(Status))
            return Status;
        *TargetMask |= 1UL << TargetId;
    }
    return STATUS_SUCCESS;
}

static
BOOLEAN
ViogpuSourceHasOutputs(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG SourceId,
    _In_ ULONG TargetMask)
{
    ULONG Index;

    for (Index = 0; Index < Adapter->OutputCount; Index++)
    {
        if ((TargetMask & (1UL << Index)) && Adapter->Outputs[Index].SourceId != SourceId)
            return FALSE;
    }
    return TRUE;
}

static
NTSTATUS
ViogpuApplySource(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG SourceId,
    _In_ ULONG TargetMask,
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    PVIOGPU_SOURCE Source = &Adapter->Sources[SourceId];
    PUCHAR Frame = NULL, OldFrame = NULL;
    ULONG ResourceId = 0, OldResourceId = 0, Index;
    NTSTATUS Status = STATUS_SUCCESS;

    ViogpuAcquireMutex(&Source->Lock);
    ASSERT(Source->Active == (Source->Frame != NULL));
    ASSERT(Source->Active == (Source->TargetMask != 0));
    /* Another source can have taken an output since, without a commit for this one */
    if (Source->Active && Source->TargetMask == TargetMask && Source->Width == Width && Source->Height == Height &&
        ViogpuSourceHasOutputs(Adapter, SourceId, TargetMask))
    {
        ViogpuReleaseMutex(&Source->Lock);
        return STATUS_SUCCESS;
    }

    if (TargetMask != 0 && (!Source->Active || Source->Width != Width || Source->Height != Height))
    {
        Status = ViogpuCreateFrame(Adapter, Width, Height, &Frame, &ResourceId);
        if (!NT_SUCCESS(Status))
        {
            ViogpuReleaseMutex(&Source->Lock);
            return Status;
        }
    }
    if (Frame != NULL || TargetMask == 0)
    {
        OldFrame = Source->Frame;
        OldResourceId = Source->ResourceId;
        Source->Frame = Frame;
        Source->ResourceId = ResourceId;
        Source->Width = Width;
        Source->Height = Height;
        Source->Pitch = Width * VIOGPU_BYTES_PER_PIXEL;
        Source->FrameSize = (SIZE_T)Source->Pitch * Height;
    }
    Source->TargetMask = TargetMask;
    Source->Active = TargetMask != 0;

    for (Index = 0; Index < Adapter->OutputCount; Index++)
    {
        if (TargetMask & (1UL << Index))
        {
            Adapter->Outputs[Index].SourceId = SourceId;
            Status = ViogpuSetScanout(Adapter, Index, Source->ResourceId, Width, Height);
            if (!NT_SUCCESS(Status))
            {
                /* The next commit must not take this one for done */
                Adapter->Outputs[Index].SourceId = VIOGPU_NO_SOURCE;
                break;
            }
        }
        else if (Adapter->Outputs[Index].SourceId == SourceId)
        {
            Adapter->Outputs[Index].SourceId = VIOGPU_NO_SOURCE;
            (VOID)ViogpuSetScanout(Adapter, Index, 0, 0, 0);
        }
    }
    if (Source->Active)
        ViogpuShowSource(Adapter, Source);
    if (OldFrame != NULL)
        ViogpuDestroyFrame(Adapter, OldFrame, OldResourceId);
    DPRINT1("VIOGPU: source %lu shows %lux%lu on outputs 0x%lx, 0x%08lx\n", SourceId, Width, Height, TargetMask, Status);
    ViogpuReleaseMutex(&Source->Lock);
    return Status;
}

static
NTSTATUS
APIENTRY
ViogpuDdiCommitVidPn(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_COMMITVIDPN_CONST pCommitVidPn)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;
    const DXGK_VIDPN_INTERFACE *VidPnInterface;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *TopologyInterface;
    D3DKMDT_HVIDPNTOPOLOGY hTopology;
    D3DKMDT_VIDPN_SOURCE_MODE Mode;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId;
    BOOLEAN Pinned;
    ULONG TargetMask;
    NTSTATUS Status;

    if (pCommitVidPn->Flags.PathPoweredOff)
        return STATUS_SUCCESS;
    if (pCommitVidPn->AffectedVidPnSourceId != D3DDDI_ID_ALL &&
        pCommitVidPn->AffectedVidPnSourceId >= Adapter->OutputCount)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;

    Status = Adapter->DxgkInterface.DxgkCbQueryVidPnInterface(pCommitVidPn->hFunctionalVidPn,
                                                              DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                              &VidPnInterface);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = VidPnInterface->pfnGetTopology(pCommitVidPn->hFunctionalVidPn, &hTopology, &TopologyInterface);
    if (!NT_SUCCESS(Status))
        return Status;

    for (SourceId = 0; SourceId < Adapter->OutputCount; SourceId++)
    {
        if (pCommitVidPn->AffectedVidPnSourceId != D3DDDI_ID_ALL && pCommitVidPn->AffectedVidPnSourceId != SourceId)
            continue;
        Status = ViogpuGetSourceTargets(Adapter, SourceId, hTopology, TopologyInterface, &TargetMask);
        if (!NT_SUCCESS(Status))
            return Status;
        RtlZeroMemory(&Mode, sizeof(Mode));
        if (TargetMask != 0)
        {
            Status = ViogpuGetPinnedSource(pCommitVidPn->hFunctionalVidPn, VidPnInterface, SourceId, &Pinned, &Mode);
            if (!NT_SUCCESS(Status))
                return Status;
            if (!Pinned)
                TargetMask = 0;
            else if (!ViogpuIsSupportedSourceMode(&Mode))
                return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
        }
        Status = ViogpuApplySource(Adapter, SourceId, TargetMask, Mode.Format.Graphics.PrimSurfSize.cx,
                                   Mode.Format.Graphics.PrimSurfSize.cy);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiUpdateActiveVidPnPresentPath(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST pUpdateActiveVidPnPresentPath)
{
    return ViogpuValidatePath((PVIOGPU_ADAPTER)hAdapter, &pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo);
}

static
NTSTATUS
APIENTRY
ViogpuDdiRecommendMonitorModes(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST pRecommendMonitorModes)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;
    const DXGK_MONITORSOURCEMODESET_INTERFACE *Interface = pRecommendMonitorModes->pMonitorSourceModeSetInterface;
    D3DKMDT_MONITOR_SOURCE_MODE *Mode;
    D3DKMDT_2DREGION Size;
    BOOLEAN Skip;
    ULONG Index;
    NTSTATUS Status = STATUS_SUCCESS;

    if (pRecommendMonitorModes->VideoPresentTargetId >= Adapter->OutputCount)
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    for (Index = 0;
         ViogpuGetMode(&Adapter->Outputs[pRecommendMonitorModes->VideoPresentTargetId], NULL, Index, &Size, &Skip);
         Index++)
    {
        if (Skip)
            continue;
        Status = Interface->pfnCreateNewModeInfo(pRecommendMonitorModes->hMonitorSourceModeSet, &Mode);
        if (!NT_SUCCESS(Status))
            return Status;
        ViogpuFillSignal(&Mode->VideoSignalInfo, &Size);
        Mode->Origin = D3DKMDT_MCO_DRIVER;
        Mode->Preference = Index == 0 ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
        Mode->ColorBasis = D3DKMDT_CB_SRGB;
        Mode->ColorCoeffDynamicRanges.FirstChannel = 8;
        Mode->ColorCoeffDynamicRanges.SecondChannel = 8;
        Mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
        Mode->ColorCoeffDynamicRanges.FourthChannel = 8;
        Status = Interface->pfnAddMode(pRecommendMonitorModes->hMonitorSourceModeSet, Mode);
        if (!NT_SUCCESS(Status))
            (VOID)Interface->pfnReleaseModeInfo(pRecommendMonitorModes->hMonitorSourceModeSet, Mode);
        if (Status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            Status = STATUS_SUCCESS;
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return Status;
}

static
NTSTATUS
APIENTRY
ViogpuDdiQueryVidPnHWCapability(
    IN_CONST_HANDLE hAdapter,
    INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY pVidPnHWCaps)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;

    if (pVidPnHWCaps->SourceId >= Adapter->OutputCount || pVidPnHWCaps->TargetId >= Adapter->OutputCount)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&pVidPnHWCaps->VidPnHWCaps, sizeof(pVidPnHWCaps->VidPnHWCaps));
    return STATUS_SUCCESS;
}

static
VOID
ViogpuCopyRect(
    _In_ PVIOGPU_SOURCE Source,
    _In_ const DXGKARG_PRESENT_DISPLAYONLY *Present,
    _In_ const RECT *Rect)
{
    SIZE_T Offset = (SIZE_T)Rect->left * VIOGPU_BYTES_PER_PIXEL;
    SIZE_T RowBytes = (SIZE_T)(Rect->right - Rect->left) * VIOGPU_BYTES_PER_PIXEL;
    LONG Y;

    for (Y = Rect->top; Y < Rect->bottom; Y++)
    {
        RtlCopyMemory(Source->Frame + (SIZE_T)Y * Source->Pitch + Offset,
                      (const UCHAR *)Present->pSource + (LONG_PTR)Y * Present->Pitch + Offset,
                      RowBytes);
    }
}

static
NTSTATUS
APIENTRY
ViogpuDdiPresentDisplayOnly(
    IN_CONST_HANDLE hAdapter,
    IN_CONST_PDXGKARG_PRESENT_DISPLAYONLY pPresentDisplayOnly)
{
    PVIOGPU_ADAPTER Adapter = (PVIOGPU_ADAPTER)hAdapter;
    PVIOGPU_SOURCE Source;
    RECT Bounds = { 0, 0, 0, 0 };
    RECT Clipped;
    const RECT *Rect;
    ULONG Index, Count;
    BOOLEAN Single;
    NTSTATUS Status = STATUS_SUCCESS;

    if (pPresentDisplayOnly->VidPnSourceId >= Adapter->OutputCount)
        return STATUS_INVALID_PARAMETER;
    if (pPresentDisplayOnly->BytesPerPixel != VIOGPU_BYTES_PER_PIXEL || pPresentDisplayOnly->pSource == NULL)
        return STATUS_INVALID_PARAMETER;

    Source = &Adapter->Sources[pPresentDisplayOnly->VidPnSourceId];
    ViogpuAcquireMutex(&Source->Lock);
    if (!Source->Active || !Source->Visible)
    {
        ViogpuReleaseMutex(&Source->Lock);
        return STATUS_SUCCESS;
    }

    Count = pPresentDisplayOnly->NumMoves + pPresentDisplayOnly->NumDirtyRects;
    Single = Count > VIOGPU_MAX_TRANSFERS;
    for (Index = 0; NT_SUCCESS(Status) && Index < Count; Index++)
    {
        Rect = Index < pPresentDisplayOnly->NumMoves ?
               &pPresentDisplayOnly->pMoves[Index].DestRect :
               &pPresentDisplayOnly->pDirtyRect[Index - pPresentDisplayOnly->NumMoves];
        if (!ViogpuClipRect(Source, Rect, &Clipped))
            continue;
        ViogpuCopyRect(Source, pPresentDisplayOnly, &Clipped);
        ViogpuUniteRect(&Bounds, &Clipped);
        if (!Single)
            Status = ViogpuTransfer(Adapter, Source->ResourceId, Source->Pitch, &Clipped);
    }
    if (NT_SUCCESS(Status) && Bounds.left < Bounds.right)
    {
        if (Single)
            Status = ViogpuTransfer(Adapter, Source->ResourceId, Source->Pitch, &Bounds);
        if (NT_SUCCESS(Status))
            Status = ViogpuFlush(Adapter, Source->ResourceId, &Bounds);
    }
    ViogpuReleaseMutex(&Source->Lock);
    return Status;
}

static
NTSTATUS
APIENTRY
ViogpuDdiStopDeviceAndReleasePostDisplayOwnership(
    _In_ PVOID MiniportDeviceContext,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    _Out_ PDXGK_DISPLAY_INFORMATION DisplayInfo)
{
    UNREFERENCED_PARAMETER(TargetId);

    RtlZeroMemory(DisplayInfo, sizeof(*DisplayInfo));
    ViogpuDeviceStop(MiniportDeviceContext);
    return STATUS_SUCCESS;
}

static
NTSTATUS
APIENTRY
ViogpuDdiSystemDisplayEnable(
    _In_ PVOID MiniportDeviceContext,
    _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    _In_ PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
    _Out_ PUINT Width,
    _Out_ PUINT Height,
    _Out_ D3DDDIFORMAT *ColorFormat)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(TargetId);
    UNREFERENCED_PARAMETER(Flags);

    /* TODO: show the bugcheck screen, which needs commands without locks or waits */
    *Width = 0;
    *Height = 0;
    *ColorFormat = D3DDDIFMT_UNKNOWN;
    return STATUS_NOT_SUPPORTED;
}

static
VOID
APIENTRY
ViogpuDdiSystemDisplayWrite(
    _In_ PVOID MiniportDeviceContext,
    _In_ PVOID Source,
    _In_ UINT SourceWidth,
    _In_ UINT SourceHeight,
    _In_ UINT SourceStride,
    _In_ UINT PositionX,
    _In_ UINT PositionY)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(Source);
    UNREFERENCED_PARAMETER(SourceWidth);
    UNREFERENCED_PARAMETER(SourceHeight);
    UNREFERENCED_PARAMETER(SourceStride);
    UNREFERENCED_PARAMETER(PositionX);
    UNREFERENCED_PARAMETER(PositionY);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    KMDDOD_INITIALIZATION_DATA InitData;

    RtlZeroMemory(&InitData, sizeof(InitData));
    InitData.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    InitData.DxgkDdiAddDevice = ViogpuDdiAddDevice;
    InitData.DxgkDdiStartDevice = ViogpuDdiStartDevice;
    InitData.DxgkDdiStopDevice = ViogpuDdiStopDevice;
    InitData.DxgkDdiRemoveDevice = ViogpuDdiRemoveDevice;
    InitData.DxgkDdiDispatchIoRequest = ViogpuDdiDispatchIoRequest;
    InitData.DxgkDdiInterruptRoutine = ViogpuDdiInterruptRoutine;
    InitData.DxgkDdiDpcRoutine = ViogpuDdiDpcRoutine;
    InitData.DxgkDdiQueryChildRelations = ViogpuDdiQueryChildRelations;
    InitData.DxgkDdiQueryChildStatus = ViogpuDdiQueryChildStatus;
    InitData.DxgkDdiQueryDeviceDescriptor = ViogpuDdiQueryDeviceDescriptor;
    InitData.DxgkDdiSetPowerState = ViogpuDdiSetPowerState;
    InitData.DxgkDdiResetDevice = ViogpuDdiResetDevice;
    InitData.DxgkDdiUnload = ViogpuDdiUnload;
    InitData.DxgkDdiQueryAdapterInfo = ViogpuDdiQueryAdapterInfo;
    InitData.DxgkDdiSetPointerPosition = ViogpuDdiSetPointerPosition;
    InitData.DxgkDdiSetPointerShape = ViogpuDdiSetPointerShape;
    InitData.DxgkDdiEscape = ViogpuDdiEscape;
    InitData.DxgkDdiIsSupportedVidPn = ViogpuDdiIsSupportedVidPn;
    InitData.DxgkDdiRecommendFunctionalVidPn = ViogpuDdiRecommendFunctionalVidPn;
    InitData.DxgkDdiEnumVidPnCofuncModality = ViogpuDdiEnumVidPnCofuncModality;
    InitData.DxgkDdiSetVidPnSourceVisibility = ViogpuDdiSetVidPnSourceVisibility;
    InitData.DxgkDdiCommitVidPn = ViogpuDdiCommitVidPn;
    InitData.DxgkDdiUpdateActiveVidPnPresentPath = ViogpuDdiUpdateActiveVidPnPresentPath;
    InitData.DxgkDdiRecommendMonitorModes = ViogpuDdiRecommendMonitorModes;
    InitData.DxgkDdiQueryVidPnHWCapability = ViogpuDdiQueryVidPnHWCapability;
    InitData.DxgkDdiPresentDisplayOnly = ViogpuDdiPresentDisplayOnly;
    InitData.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = ViogpuDdiStopDeviceAndReleasePostDisplayOwnership;
    InitData.DxgkDdiSystemDisplayEnable = ViogpuDdiSystemDisplayEnable;
    InitData.DxgkDdiSystemDisplayWrite = ViogpuDdiSystemDisplayWrite;

    return DxgkInitializeDisplayOnlyDriver(DriverObject, RegistryPath, &InitData);
}
