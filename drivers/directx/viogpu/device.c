/*
 * PROJECT:     LiberNT VirtIO GPU Miniport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     VirtIO transport and 2D commands of the VirtIO GPU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "viogpu.h"
#include "kdebugprint.h"

#define NDEBUG
#include <debug.h>

#define VIOGPU_COMMAND_TIMEOUT      (5 * 10000000ULL)
#define VIOGPU_WAIT_SLICE           (-10 * 10000LL)
#define VIOGPU_SPIN_COUNT           2000
#define VIOGPU_ISR_QUEUE            0x01
#define VIOGPU_ISR_CONFIG           0x02
#define VIOGPU_LAST_PORT            0xFFFF

static
VOID
ViogpuDebugPrint(
    _In_ const char *Format,
    ...)
{
    va_list Arguments;

    va_start(Arguments, Format);
    vDbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, Format, Arguments);
    va_end(Arguments);
}

int virtioDebugLevel = 0;
int bDebugPrint = 1;
tDebugPrintFunc VirtioDebugPrintProc = ViogpuDebugPrint;

static
u8
ViogpuReadByte(
    ULONG_PTR Register)
{
    return Register > VIOGPU_LAST_PORT ? READ_REGISTER_UCHAR((PUCHAR)Register) : READ_PORT_UCHAR((PUCHAR)Register);
}

static
u16
ViogpuReadWord(
    ULONG_PTR Register)
{
    return Register > VIOGPU_LAST_PORT ? READ_REGISTER_USHORT((PUSHORT)Register) : READ_PORT_USHORT((PUSHORT)Register);
}

static
u32
ViogpuReadDword(
    ULONG_PTR Register)
{
    return Register > VIOGPU_LAST_PORT ? READ_REGISTER_ULONG((PULONG)Register) : READ_PORT_ULONG((PULONG)Register);
}

static
void
ViogpuWriteByte(
    ULONG_PTR Register,
    u8 Value)
{
    if (Register > VIOGPU_LAST_PORT)
        WRITE_REGISTER_UCHAR((PUCHAR)Register, Value);
    else
        WRITE_PORT_UCHAR((PUCHAR)Register, Value);
}

static
void
ViogpuWriteWord(
    ULONG_PTR Register,
    u16 Value)
{
    if (Register > VIOGPU_LAST_PORT)
        WRITE_REGISTER_USHORT((PUSHORT)Register, Value);
    else
        WRITE_PORT_USHORT((PUSHORT)Register, Value);
}

static
void
ViogpuWriteDword(
    ULONG_PTR Register,
    u32 Value)
{
    if (Register > VIOGPU_LAST_PORT)
        WRITE_REGISTER_ULONG((PULONG)Register, Value);
    else
        WRITE_PORT_ULONG((PULONG)Register, Value);
}

static
void *
ViogpuAllocateContiguous(
    void *Context,
    size_t Size)
{
    PHYSICAL_ADDRESS Highest;
    PVOID Memory;

    UNREFERENCED_PARAMETER(Context);
    Highest.QuadPart = MAXLONGLONG;
    Memory = MmAllocateContiguousMemory(Size, Highest);
    if (Memory != NULL)
        RtlZeroMemory(Memory, Size);
    return Memory;
}

static
void
ViogpuFreeContiguous(
    void *Context,
    void *Memory)
{
    UNREFERENCED_PARAMETER(Context);
    MmFreeContiguousMemory(Memory);
}

static
ULONGLONG
ViogpuGetPhysicalAddress(
    void *Context,
    void *Memory)
{
    UNREFERENCED_PARAMETER(Context);
    return MmGetPhysicalAddress(Memory).QuadPart;
}

static
void *
ViogpuAllocateBlock(
    void *Context,
    size_t Size)
{
    UNREFERENCED_PARAMETER(Context);
    return ExAllocatePoolZero(NonPagedPool, Size, VIOGPU_POOL_TAG);
}

static
void
ViogpuFreeBlock(
    void *Context,
    void *Memory)
{
    UNREFERENCED_PARAMETER(Context);
    ExFreePoolWithTag(Memory, VIOGPU_POOL_TAG);
}

static
int
ViogpuReadConfig(
    _In_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    ULONG BytesRead = 0;
    NTSTATUS Status;

    Status = Adapter->DxgkInterface.DxgkCbReadDeviceSpace(Adapter->DxgkInterface.DeviceHandle, DXGK_WHICHSPACE_CONFIG,
                                                          Buffer, Offset, Length, &BytesRead);
    return NT_SUCCESS(Status) && BytesRead == Length ? 0 : -1;
}

static
int
ViogpuReadConfigByte(
    void *Context,
    int Offset,
    u8 *Value)
{
    return ViogpuReadConfig(Context, Offset, Value, sizeof(*Value));
}

static
int
ViogpuReadConfigWord(
    void *Context,
    int Offset,
    u16 *Value)
{
    return ViogpuReadConfig(Context, Offset, Value, sizeof(*Value));
}

static
int
ViogpuReadConfigDword(
    void *Context,
    int Offset,
    u32 *Value)
{
    return ViogpuReadConfig(Context, Offset, Value, sizeof(*Value));
}

static
size_t
ViogpuGetBarLength(
    void *Context,
    int Bar)
{
    PVIOGPU_ADAPTER Adapter = Context;

    return Bar >= 0 && Bar < RTL_NUMBER_OF(Adapter->Bars) ? Adapter->Bars[Bar].Length : 0;
}

static
void *
ViogpuMapBar(
    void *Context,
    int Index,
    size_t Offset,
    size_t MaximumLength)
{
    PVIOGPU_ADAPTER Adapter = Context;
    VIOGPU_BAR *Bar;

    UNREFERENCED_PARAMETER(MaximumLength);
    if (Index < 0 || Index >= RTL_NUMBER_OF(Adapter->Bars))
        return NULL;
    Bar = &Adapter->Bars[Index];
    if (Offset >= Bar->Length)
        return NULL;
    if (Bar->Port)
        return (PVOID)(ULONG_PTR)(Bar->Address.QuadPart + Offset);
    if (Bar->Mapping == NULL)
        Bar->Mapping = MmMapIoSpace(Bar->Address, Bar->Length, MmNonCached);
    return Bar->Mapping != NULL ? (PUCHAR)Bar->Mapping + Offset : NULL;
}

static
u16
ViogpuGetMessageVector(
    void *Context,
    int Queue)
{
    PVIOGPU_ADAPTER Adapter = Context;

    UNREFERENCED_PARAMETER(Queue);
    return Adapter->MessageInterrupt ? 0 : VIRTIO_MSI_NO_VECTOR;
}

static
void
ViogpuSleep(
    void *Context,
    unsigned int Milliseconds)
{
    LARGE_INTEGER Interval;

    UNREFERENCED_PARAMETER(Context);
    Interval.QuadPart = -10000LL * Milliseconds;
    (VOID)KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static const VirtIOSystemOps ViogpuSystemOps =
{
    ViogpuReadByte,
    ViogpuReadWord,
    ViogpuReadDword,
    ViogpuWriteByte,
    ViogpuWriteWord,
    ViogpuWriteDword,
    ViogpuAllocateContiguous,
    ViogpuFreeContiguous,
    ViogpuGetPhysicalAddress,
    ViogpuAllocateBlock,
    ViogpuFreeBlock,
    ViogpuReadConfigByte,
    ViogpuReadConfigWord,
    ViogpuReadConfigDword,
    ViogpuGetBarLength,
    ViogpuMapBar,
    ViogpuGetMessageVector,
    ViogpuSleep,
};

static
NTSTATUS
ViogpuFindResources(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    PCM_FULL_RESOURCE_DESCRIPTOR Full;
    PCI_COMMON_HEADER Header;
    DXGK_DEVICE_INFO DeviceInfo;
    ULONG FullIndex, Index;
    NTSTATUS Status;
    int Bar;

    RtlZeroMemory(&DeviceInfo, sizeof(DeviceInfo));
    Status = Adapter->DxgkInterface.DxgkCbGetDeviceInformation(Adapter->DxgkInterface.DeviceHandle, &DeviceInfo);
    if (!NT_SUCCESS(Status))
        return Status;
    if (DeviceInfo.TranslatedResourceList == NULL || ViogpuReadConfig(Adapter, 0, &Header, sizeof(Header)) != 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Full = DeviceInfo.TranslatedResourceList->List;
    for (FullIndex = 0; FullIndex < DeviceInfo.TranslatedResourceList->Count; FullIndex++)
    {
        for (Index = 0; Index < Full->PartialResourceList.Count; Index++)
        {
            Descriptor = &Full->PartialResourceList.PartialDescriptors[Index];
            if (Descriptor->Type == CmResourceTypeInterrupt)
            {
                Adapter->MessageInterrupt = (Descriptor->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) != 0;
                continue;
            }
            if (Descriptor->Type != CmResourceTypeMemory && Descriptor->Type != CmResourceTypePort)
                continue;
            Bar = virtio_get_bar_index(&Header, Descriptor->u.Generic.Start);
            if (Bar < 0)
                continue;
            ASSERT(Bar < RTL_NUMBER_OF(Adapter->Bars));
            Adapter->Bars[Bar].Address = Descriptor->u.Generic.Start;
            Adapter->Bars[Bar].Length = Descriptor->u.Generic.Length;
            Adapter->Bars[Bar].Port = Descriptor->Type == CmResourceTypePort;
        }
        Full = (PCM_FULL_RESOURCE_DESCRIPTOR)&Full->PartialResourceList.PartialDescriptors[Full->PartialResourceList.Count];
    }
    return STATUS_SUCCESS;
}

static
BOOLEAN
ViogpuWaitForResponse(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    ULONGLONG Deadline;
    LARGE_INTEGER Slice;
    unsigned int Length;
    ULONG Spin;

    for (Spin = 0; Spin < VIOGPU_SPIN_COUNT; Spin++)
    {
        if (virtqueue_get_buf(Adapter->ControlQueue, &Length) != NULL)
            return TRUE;
        YieldProcessor();
    }

    Slice.QuadPart = VIOGPU_WAIT_SLICE;
    Deadline = KeQueryInterruptTime() + VIOGPU_COMMAND_TIMEOUT;
    for (;;)
    {
        (VOID)KeWaitForSingleObject(&Adapter->QueueEvent, Executive, KernelMode, FALSE, &Slice);
        if (virtqueue_get_buf(Adapter->ControlQueue, &Length) != NULL)
            return TRUE;
        if (KeQueryInterruptTime() >= Deadline)
            return FALSE;
    }
}

static
NTSTATUS
ViogpuExecute(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_reads_bytes_(CommandLength) const VOID *Command,
    _In_ ULONG CommandLength,
    _In_reads_bytes_opt_(ExtraLength) PVOID Extra,
    _In_ ULONG ExtraLength,
    _Out_writes_bytes_opt_(ResponseLength) PVOID Response,
    _In_ ULONG ResponseLength,
    _In_ ULONG ExpectedType)
{
    struct VirtIOBufferDescriptor Buffers[VIOGPU_MAX_ENTRY_PAGES + 2];
    VIRTIO_GPU_CTRL_HDR *Header;
    ULONG WireLength, Count = 0, Chunk;
    NTSTATUS Status;

    ASSERT(CommandLength >= sizeof(VIRTIO_GPU_CTRL_HDR));
    ASSERT(CommandLength <= VIOGPU_RESPONSE_OFFSET);
    ASSERT(ResponseLength <= PAGE_SIZE - VIOGPU_RESPONSE_OFFSET);
    ASSERT((Extra == NULL) == (ExtraLength == 0));
    ASSERT((Response == NULL) == (ResponseLength == 0));

    ViogpuAcquireMutex(&Adapter->CommandLock);
    if (Adapter->DeviceFailed)
    {
        ViogpuReleaseMutex(&Adapter->CommandLock);
        return STATUS_DEVICE_NOT_READY;
    }

    WireLength = Response != NULL ? ResponseLength : sizeof(VIRTIO_GPU_CTRL_HDR);
    Header = (VIRTIO_GPU_CTRL_HDR *)(Adapter->CommandPage + VIOGPU_RESPONSE_OFFSET);
    RtlCopyMemory(Adapter->CommandPage, Command, CommandLength);
    RtlZeroMemory(Header, WireLength);

    Buffers[Count].physAddr = MmGetPhysicalAddress(Adapter->CommandPage);
    Buffers[Count++].length = CommandLength;
    while (ExtraLength != 0)
    {
        ASSERT(Count <= VIOGPU_MAX_ENTRY_PAGES);
        Chunk = min(ExtraLength, PAGE_SIZE - BYTE_OFFSET(Extra));
        Buffers[Count].physAddr = MmGetPhysicalAddress(Extra);
        Buffers[Count++].length = Chunk;
        Extra = (PUCHAR)Extra + Chunk;
        ExtraLength -= Chunk;
    }
    Buffers[Count].physAddr = MmGetPhysicalAddress(Header);
    Buffers[Count].length = WireLength;

    if (virtqueue_add_buf(Adapter->ControlQueue, Buffers, Count, 1, Adapter, NULL, 0) < 0)
    {
        ViogpuReleaseMutex(&Adapter->CommandLock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    virtqueue_kick(Adapter->ControlQueue);

    if (!ViogpuWaitForResponse(Adapter))
    {
        DPRINT1("VIOGPU: no answer to command 0x%lx\n", ((const VIRTIO_GPU_CTRL_HDR *)Command)->Type);
        Adapter->DeviceFailed = TRUE;
        Status = STATUS_IO_TIMEOUT;
    }
    else if (Header->Type != ExpectedType)
    {
        DPRINT1("VIOGPU: command 0x%lx answered 0x%lx\n", ((const VIRTIO_GPU_CTRL_HDR *)Command)->Type, Header->Type);
        Status = STATUS_UNSUCCESSFUL;
    }
    else
    {
        if (Response != NULL)
            RtlCopyMemory(Response, Header, ResponseLength);
        Status = STATUS_SUCCESS;
    }
    ViogpuReleaseMutex(&Adapter->CommandLock);
    return Status;
}

static
NTSTATUS
ViogpuExecuteSimple(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_reads_bytes_(CommandLength) const VOID *Command,
    _In_ ULONG CommandLength)
{
    return ViogpuExecute(Adapter, Command, CommandLength, NULL, 0, NULL, 0, VIRTIO_GPU_RESP_OK_NODATA);
}

static
VOID
ViogpuReadEdid(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG Index)
{
    PVIOGPU_OUTPUT Output = &Adapter->Outputs[Index];
    VIRTIO_GPU_RESP_EDID *Response;
    VIRTIO_GPU_GET_EDID Command;
    NTSTATUS Status;

    Output->EdidLength = 0;
    if (!Adapter->EdidSupported)
        return;
    Response = ExAllocatePoolZero(NonPagedPool, sizeof(*Response), VIOGPU_POOL_TAG);
    if (Response == NULL)
        return;

    RtlZeroMemory(&Command, sizeof(Command));
    Command.Header.Type = VIRTIO_GPU_CMD_GET_EDID;
    Command.Scanout = Index;
    Status = ViogpuExecute(Adapter, &Command, sizeof(Command), NULL, 0, Response, sizeof(*Response),
                           VIRTIO_GPU_RESP_OK_EDID);
    if (NT_SUCCESS(Status) && Response->Size <= sizeof(Output->Edid))
    {
        RtlCopyMemory(Output->Edid, Response->Edid, Response->Size);
        Output->EdidLength = Response->Size;
    }
    ExFreePoolWithTag(Response, VIOGPU_POOL_TAG);
}

static
VOID
ViogpuRefreshOutputs(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ BOOLEAN Indicate)
{
    VIRTIO_GPU_RESP_DISPLAY_INFO *Info;
    VIRTIO_GPU_CTRL_HDR Command;
    DXGK_CHILD_STATUS ChildStatus;
    PVIOGPU_OUTPUT Output;
    BOOLEAN Connected;
    ULONG Index;
    NTSTATUS Status;

    Info = ExAllocatePoolZero(NonPagedPool, sizeof(*Info), VIOGPU_POOL_TAG);
    if (Info == NULL)
        return;
    RtlZeroMemory(&Command, sizeof(Command));
    Command.Type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;
    Status = ViogpuExecute(Adapter, &Command, sizeof(Command), NULL, 0, Info, sizeof(*Info),
                           VIRTIO_GPU_RESP_OK_DISPLAY_INFO);
    for (Index = 0; NT_SUCCESS(Status) && Index < Adapter->OutputCount; Index++)
    {
        Output = &Adapter->Outputs[Index];
        Connected = Info->Modes[Index].Enabled != 0;
        /* TODO: follow a new size of a connected output, such as a resized window on the host */
        if (Connected == Output->Connected)
            continue;

        if (Connected)
        {
            Output->PreferredWidth = Info->Modes[Index].Rect.Width;
            Output->PreferredHeight = Info->Modes[Index].Rect.Height;
            if (Output->PreferredWidth < VIOGPU_MIN_WIDTH || Output->PreferredWidth > VIOGPU_MAX_WIDTH ||
                Output->PreferredHeight < VIOGPU_MIN_HEIGHT || Output->PreferredHeight > VIOGPU_MAX_HEIGHT)
            {
                Output->PreferredWidth = VIOGPU_DEFAULT_WIDTH;
                Output->PreferredHeight = VIOGPU_DEFAULT_HEIGHT;
            }
            ViogpuReadEdid(Adapter, Index);
        }
        Output->Connected = Connected;
        DPRINT1("VIOGPU: output %lu %s, %lux%lu\n", Index, Connected ? "connected" : "disconnected",
                Output->PreferredWidth, Output->PreferredHeight);

        if (Indicate)
        {
            RtlZeroMemory(&ChildStatus, sizeof(ChildStatus));
            ChildStatus.Type = StatusConnection;
            ChildStatus.ChildUid = Index;
            ChildStatus.HotPlug.Connected = Connected;
            (VOID)Adapter->DxgkInterface.DxgkCbIndicateChildStatus(Adapter->DxgkInterface.DeviceHandle, &ChildStatus);
        }
    }
    ExFreePoolWithTag(Info, VIOGPU_POOL_TAG);
}

static KSTART_ROUTINE ViogpuWorker;

static
VOID
NTAPI
ViogpuWorker(
    _In_ PVOID Context)
{
    PVIOGPU_ADAPTER Adapter = Context;
    PVOID Events[2] = { &Adapter->StopEvent, &Adapter->ConfigEvent };
    ULONG Pending;

    while (KeWaitForMultipleObjects(RTL_NUMBER_OF(Events), Events, WaitAny, Executive, KernelMode,
                                    FALSE, NULL, NULL) != STATUS_WAIT_0)
    {
        virtio_get_config(&Adapter->Device, FIELD_OFFSET(VIRTIO_GPU_CONFIG, EventsRead), &Pending, sizeof(Pending));
        if ((Pending & VIRTIO_GPU_EVENT_DISPLAY) == 0)
            continue;
        Pending = VIRTIO_GPU_EVENT_DISPLAY;
        virtio_set_config(&Adapter->Device, FIELD_OFFSET(VIRTIO_GPU_CONFIG, EventsClear), &Pending, sizeof(Pending));
        ViogpuRefreshOutputs(Adapter, TRUE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN
ViogpuDeviceInterrupt(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    UCHAR Cause;

    if (!InterlockedCompareExchange(&Adapter->InterruptEnabled, 0, 0))
        return FALSE;
    Cause = Adapter->MessageInterrupt ? VIOGPU_ISR_QUEUE | VIOGPU_ISR_CONFIG : virtio_read_isr_status(&Adapter->Device);
    if (Cause == 0)
        return FALSE;
    InterlockedOr(&Adapter->PendingInterrupts, Cause);
    (VOID)Adapter->DxgkInterface.DxgkCbQueueDpc(Adapter->DxgkInterface.DeviceHandle);
    return TRUE;
}

VOID
ViogpuDeviceDpc(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    LONG Pending = InterlockedExchange(&Adapter->PendingInterrupts, 0);

    if (Pending & VIOGPU_ISR_QUEUE)
        KeSetEvent(&Adapter->QueueEvent, IO_NO_INCREMENT, FALSE);
    if (Pending & VIOGPU_ISR_CONFIG)
        KeSetEvent(&Adapter->ConfigEvent, IO_NO_INCREMENT, FALSE);
}

static KSYNCHRONIZE_ROUTINE ViogpuDisableInterrupt;

static
BOOLEAN
NTAPI
ViogpuDisableInterrupt(
    _In_ PVOID Context)
{
    PVIOGPU_ADAPTER Adapter = Context;

    InterlockedExchange(&Adapter->InterruptEnabled, 0);
    return TRUE;
}

VOID
ViogpuDeviceStop(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    PVIOGPU_SOURCE Source;
    BOOLEAN Result;
    ULONG Index;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Adapter->WorkerThread != NULL)
    {
        KeSetEvent(&Adapter->StopEvent, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(Adapter->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Adapter->WorkerThread);
        Adapter->WorkerThread = NULL;
    }

    if (Adapter->DeviceInitialized)
    {
        if (!NT_SUCCESS(Adapter->DxgkInterface.DxgkCbSynchronizeExecution(Adapter->DxgkInterface.DeviceHandle,
                                                                         ViogpuDisableInterrupt, Adapter, 0, &Result)))
        {
            InterlockedExchange(&Adapter->InterruptEnabled, 0);
        }
        ViogpuAcquireMutex(&Adapter->CommandLock);
        Adapter->DeviceFailed = TRUE;
        virtio_device_reset(&Adapter->Device);
        virtio_delete_queues(&Adapter->Device);
        virtio_device_shutdown(&Adapter->Device);
        Adapter->ControlQueue = NULL;
        Adapter->DeviceInitialized = FALSE;
        ViogpuReleaseMutex(&Adapter->CommandLock);
    }

    for (Index = 0; Index < RTL_NUMBER_OF(Adapter->Sources); Index++)
    {
        Source = &Adapter->Sources[Index];
        ViogpuAcquireMutex(&Source->Lock);
        Source->Active = FALSE;
        Source->TargetMask = 0;
        Source->ResourceId = 0;
        if (Source->Frame != NULL)
            ExFreePoolWithTag(Source->Frame, VIOGPU_POOL_TAG);
        Source->Frame = NULL;
        Source->FrameSize = 0;
        ViogpuReleaseMutex(&Source->Lock);
        Adapter->Outputs[Index].Connected = FALSE;
        Adapter->Outputs[Index].SourceId = VIOGPU_NO_SOURCE;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(Adapter->Bars); Index++)
    {
        if (Adapter->Bars[Index].Mapping != NULL)
            MmUnmapIoSpace(Adapter->Bars[Index].Mapping, Adapter->Bars[Index].Length);
    }
    RtlZeroMemory(Adapter->Bars, sizeof(Adapter->Bars));
    if (Adapter->CommandPage != NULL)
    {
        MmFreeContiguousMemory(Adapter->CommandPage);
        Adapter->CommandPage = NULL;
    }
}

static
NTSTATUS
ViogpuStartWorker(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Handle;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = PsCreateSystemThread(&Handle, THREAD_ALL_ACCESS, &Attributes, NULL, NULL, ViogpuWorker, Adapter);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ObReferenceObjectByHandle(Handle, SYNCHRONIZE, *PsThreadType, KernelMode,
                                       (PVOID *)&Adapter->WorkerThread, NULL);
    ASSERT(NT_SUCCESS(Status));
    ZwClose(Handle);
    return Status;
}

NTSTATUS
ViogpuDeviceStart(
    _Inout_ PVIOGPU_ADAPTER Adapter)
{
    ULONG64 Offered, Wanted = 0;
    NTSTATUS Status;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(!Adapter->DeviceInitialized);
    ASSERT(Adapter->WorkerThread == NULL);

    KeClearEvent(&Adapter->StopEvent);
    KeClearEvent(&Adapter->QueueEvent);
    KeClearEvent(&Adapter->ConfigEvent);
    Adapter->DeviceFailed = FALSE;
    Adapter->MessageInterrupt = FALSE;
    Adapter->PendingInterrupts = 0;
    Adapter->NextResourceId = 1;

    Status = ViogpuFindResources(Adapter);
    if (!NT_SUCCESS(Status))
        return Status;
    Adapter->CommandPage = ViogpuAllocateContiguous(Adapter, PAGE_SIZE);
    if (Adapter->CommandPage == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = virtio_device_initialize(&Adapter->Device, &ViogpuSystemOps, Adapter, Adapter->MessageInterrupt);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("VIOGPU: the device cannot be initialized 0x%08lx\n", Status);
        ViogpuDeviceStop(Adapter);
        return Status;
    }
    Adapter->DeviceInitialized = TRUE;

    Offered = virtio_get_features(&Adapter->Device);
    if (!virtio_is_feature_enabled(Offered, VIRTIO_F_VERSION_1))
    {
        ViogpuDeviceStop(Adapter);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    virtio_feature_enable(Wanted, VIRTIO_F_VERSION_1);
    Adapter->EdidSupported = virtio_is_feature_enabled(Offered, VIRTIO_GPU_F_EDID);
    if (Adapter->EdidSupported)
        virtio_feature_enable(Wanted, VIRTIO_GPU_F_EDID);
    Status = virtio_set_features(&Adapter->Device, Wanted);
    if (NT_SUCCESS(Status))
        Status = virtio_find_queues(&Adapter->Device, 1, &Adapter->ControlQueue);
    if (NT_SUCCESS(Status) && virtio_get_queue_size(Adapter->ControlQueue) < VIOGPU_MAX_ENTRY_PAGES + 2)
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("VIOGPU: no usable control queue 0x%08lx\n", Status);
        ViogpuDeviceStop(Adapter);
        return Status;
    }

    virtio_get_config(&Adapter->Device, FIELD_OFFSET(VIRTIO_GPU_CONFIG, NumScanouts), &Adapter->OutputCount,
                      sizeof(Adapter->OutputCount));
    Adapter->OutputCount = min(Adapter->OutputCount, VIRTIO_GPU_MAX_SCANOUTS);
    if (Adapter->OutputCount == 0)
    {
        ViogpuDeviceStop(Adapter);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    InterlockedExchange(&Adapter->InterruptEnabled, 1);
    virtio_device_ready(&Adapter->Device);
    ViogpuRefreshOutputs(Adapter, FALSE);
    if (Adapter->DeviceFailed)
        Status = STATUS_IO_TIMEOUT;
    else
        Status = ViogpuStartWorker(Adapter);
    if (!NT_SUCCESS(Status))
    {
        ViogpuDeviceStop(Adapter);
        return Status;
    }
    DPRINT1("VIOGPU: %lu outputs, EDID %u, message interrupt %u\n", Adapter->OutputCount, Adapter->EdidSupported,
            Adapter->MessageInterrupt);
    return STATUS_SUCCESS;
}

static
VIRTIO_GPU_MEM_ENTRY *
ViogpuDescribeFrame(
    _In_ PUCHAR Frame,
    _In_ SIZE_T Size,
    _Out_ PULONG EntryCount)
{
    ULONG Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Frame, Size);
    VIRTIO_GPU_MEM_ENTRY *Entries;
    ULONG64 Address;
    ULONG Count = 0, Chunk;

    *EntryCount = 0;
    Entries = ExAllocatePoolZero(NonPagedPool, Pages * sizeof(*Entries), VIOGPU_POOL_TAG);
    if (Entries == NULL)
        return NULL;
    while (Size != 0)
    {
        Chunk = (ULONG)min(Size, (SIZE_T)(PAGE_SIZE - BYTE_OFFSET(Frame)));
        Address = MmGetPhysicalAddress(Frame).QuadPart;
        if (Count != 0 && Entries[Count - 1].Address + Entries[Count - 1].Length == Address)
        {
            Entries[Count - 1].Length += Chunk;
        }
        else
        {
            ASSERT(Count < Pages);
            Entries[Count].Address = Address;
            Entries[Count++].Length = Chunk;
        }
        Frame += Chunk;
        Size -= Chunk;
    }
    *EntryCount = Count;
    return Entries;
}

NTSTATUS
ViogpuCreateFrame(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _Outptr_ PUCHAR *Frame,
    _Out_ PULONG ResourceId)
{
    SIZE_T Size = (SIZE_T)Width * VIOGPU_BYTES_PER_PIXEL * Height;
    VIRTIO_GPU_RESOURCE_CREATE_2D Create;
    VIRTIO_GPU_ATTACH_BACKING Attach;
    VIRTIO_GPU_RESOURCE_ID Unref;
    VIRTIO_GPU_MEM_ENTRY *Entries;
    PUCHAR Memory;
    ULONG Count;
    NTSTATUS Status;

    ASSERT(Width >= VIOGPU_MIN_WIDTH && Width <= VIOGPU_MAX_WIDTH);
    ASSERT(Height >= VIOGPU_MIN_HEIGHT && Height <= VIOGPU_MAX_HEIGHT);
    *Frame = NULL;
    *ResourceId = 0;
    Memory = ExAllocatePoolZero(NonPagedPool, Size, VIOGPU_POOL_TAG);
    if (Memory == NULL)
        return STATUS_NO_MEMORY;
    Entries = ViogpuDescribeFrame(Memory, Size, &Count);
    if (Entries == NULL)
    {
        ExFreePoolWithTag(Memory, VIOGPU_POOL_TAG);
        return STATUS_NO_MEMORY;
    }

    RtlZeroMemory(&Create, sizeof(Create));
    Create.Header.Type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    Create.ResourceId = InterlockedIncrement((PLONG)&Adapter->NextResourceId) - 1;
    Create.Format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    Create.Width = Width;
    Create.Height = Height;
    Status = ViogpuExecuteSimple(Adapter, &Create, sizeof(Create));
    if (NT_SUCCESS(Status))
    {
        RtlZeroMemory(&Attach, sizeof(Attach));
        Attach.Header.Type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
        Attach.ResourceId = Create.ResourceId;
        Attach.EntryCount = Count;
        Status = ViogpuExecute(Adapter, &Attach, sizeof(Attach), Entries, Count * sizeof(*Entries), NULL, 0,
                               VIRTIO_GPU_RESP_OK_NODATA);
        if (!NT_SUCCESS(Status) && !Adapter->DeviceFailed)
        {
            RtlZeroMemory(&Unref, sizeof(Unref));
            Unref.Header.Type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
            Unref.ResourceId = Create.ResourceId;
            (VOID)ViogpuExecuteSimple(Adapter, &Unref, sizeof(Unref));
        }
    }
    if (Adapter->DeviceFailed)
    {
        /* TODO: free the memory a hung device may still read once the device has been reset */
        return STATUS_DEVICE_NOT_READY;
    }
    ExFreePoolWithTag(Entries, VIOGPU_POOL_TAG);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Memory, VIOGPU_POOL_TAG);
        return Status;
    }
    *Frame = Memory;
    *ResourceId = Create.ResourceId;
    return STATUS_SUCCESS;
}

VOID
ViogpuDestroyFrame(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ PUCHAR Frame,
    _In_ ULONG ResourceId)
{
    VIRTIO_GPU_RESOURCE_ID Command;
    NTSTATUS Status;

    ASSERT(Frame != NULL);
    ASSERT(ResourceId != 0);
    RtlZeroMemory(&Command, sizeof(Command));
    Command.ResourceId = ResourceId;
    Command.Header.Type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    Status = ViogpuExecuteSimple(Adapter, &Command, sizeof(Command));
    Command.Header.Type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    (VOID)ViogpuExecuteSimple(Adapter, &Command, sizeof(Command));
    if (NT_SUCCESS(Status))
        ExFreePoolWithTag(Frame, VIOGPU_POOL_TAG);
    else
        DPRINT1("VIOGPU: the device kept the memory of resource %lu\n", ResourceId);
}

NTSTATUS
ViogpuSetScanout(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG ScanoutId,
    _In_ ULONG ResourceId,
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    VIRTIO_GPU_SET_SCANOUT Command;

    ASSERT(ScanoutId < Adapter->OutputCount);
    RtlZeroMemory(&Command, sizeof(Command));
    Command.Header.Type = VIRTIO_GPU_CMD_SET_SCANOUT;
    Command.Rect.Width = Width;
    Command.Rect.Height = Height;
    Command.ScanoutId = ScanoutId;
    Command.ResourceId = ResourceId;
    return ViogpuExecuteSimple(Adapter, &Command, sizeof(Command));
}

static
VOID
ViogpuConvertRect(
    _In_ const RECT *Rect,
    _Out_ VIRTIO_GPU_RECT *Wire)
{
    ASSERT(Rect->left >= 0);
    ASSERT(Rect->top >= 0);
    ASSERT(Rect->left < Rect->right);
    ASSERT(Rect->top < Rect->bottom);
    Wire->X = Rect->left;
    Wire->Y = Rect->top;
    Wire->Width = Rect->right - Rect->left;
    Wire->Height = Rect->bottom - Rect->top;
}

NTSTATUS
ViogpuTransfer(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG ResourceId,
    _In_ ULONG Pitch,
    _In_ const RECT *Rect)
{
    VIRTIO_GPU_TRANSFER_TO_HOST_2D Command;

    RtlZeroMemory(&Command, sizeof(Command));
    Command.Header.Type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    ViogpuConvertRect(Rect, &Command.Rect);
    Command.Offset = (ULONG64)Rect->top * Pitch + (ULONG64)Rect->left * VIOGPU_BYTES_PER_PIXEL;
    Command.ResourceId = ResourceId;
    return ViogpuExecuteSimple(Adapter, &Command, sizeof(Command));
}

NTSTATUS
ViogpuFlush(
    _Inout_ PVIOGPU_ADAPTER Adapter,
    _In_ ULONG ResourceId,
    _In_ const RECT *Rect)
{
    VIRTIO_GPU_RESOURCE_FLUSH Command;

    RtlZeroMemory(&Command, sizeof(Command));
    Command.Header.Type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    ViogpuConvertRect(Rect, &Command.Rect);
    Command.ResourceId = ResourceId;
    return ViogpuExecuteSimple(Adapter, &Command, sizeof(Command));
}
