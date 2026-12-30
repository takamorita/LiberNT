/*
 * PROJECT:     LiberNT Bluetooth USB transport
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     MediaTek MT7902, MT7920, MT7921, MT7922 and MT7925 firmware download
 * COPYRIGHT:   Copyright 2026 goXXip
 *              Copyright 2021 MediaTek Inc. (protocol and file format after the ISC licensed btmtk.c)
 */

#include "bthusb.h"
#include "mediatek.h"

#define NDEBUG
#include <debug.h>

#define MTK_VENDOR_ID               0x0e8d

#define MTK_REG_CHIP                0x70010200
#define MTK_REG_FLAVOR              0x70010020
#define MTK_REG_FIRMWARE_VERSION    0x80021004
#define MTK_REG_ENDPOINT_RESET      0x74011890
#define MTK_ENDPOINT_RESET_IN_OUT   0x00010001

/* Vendor commands are HCI commands, but their events come only when the host asks on the control pipe */
#define MTK_HCI_VENDOR_COMMAND      0xfc6f
#define MTK_HCI_PRIVATE_COMMAND     0xfc5d
#define MTK_HCI_VENDOR_EVENT        0xe4
#define MTK_EVENT_SIZE              64
#define MTK_COMMAND_TIMEOUT_MS      10000

#define MTK_OP_DOWNLOAD             0x01
#define MTK_OP_FUNCTION             0x06

/* The answer to MTK_OP_DOWNLOAD */
#define MTK_DOWNLOAD_NEEDED         0
#define MTK_DOWNLOAD_BUSY           1
#define MTK_DOWNLOAD_DONE           2

#define MTK_BLOCK_FIRST             1
#define MTK_BLOCK_NEXT              2
#define MTK_BLOCK_LAST              3
#define MTK_BLOCK_SIZE              250

/* A header, a descriptor with the count of the sections, a map entry for each section */
#define MTK_FILE_SECTION_COUNT      (32 + 12)
#define MTK_FILE_MAP                (32 + 64)
#define MTK_MAP_SIZE                64
#define MTK_MAP_OFFSET              4
#define MTK_MAP_SPEC                12
#define MTK_MAP_SPEC_SIZE           52
#define MTK_MAP_DOWNLOAD_SIZE       16

static const struct
{
    USHORT VendorId;
    USHORT ProductId;
} MediaTekProducts[] =
{
    { 0x043e, 0x3109 }, { 0x043e, 0x310c }, { 0x0489, 0xe0c8 }, { 0x0489, 0xe0cd },
    { 0x0489, 0xe0d8 }, { 0x0489, 0xe0d9 }, { 0x0489, 0xe0e0 }, { 0x0489, 0xe0e2 },
    { 0x0489, 0xe0e4 }, { 0x0489, 0xe0f1 }, { 0x0489, 0xe0f2 }, { 0x0489, 0xe0f5 },
    { 0x0489, 0xe0f6 }, { 0x0489, 0xe102 }, { 0x0489, 0xe111 }, { 0x0489, 0xe113 },
    { 0x0489, 0xe118 }, { 0x0489, 0xe11e }, { 0x0489, 0xe124 }, { 0x0489, 0xe134 },
    { 0x0489, 0xe139 }, { 0x0489, 0xe14e }, { 0x0489, 0xe14f }, { 0x0489, 0xe150 },
    { 0x0489, 0xe151 }, { 0x0489, 0xe152 }, { 0x0489, 0xe153 }, { 0x04ca, 0x3801 },
    { 0x04ca, 0x3802 }, { 0x04ca, 0x3804 }, { 0x04ca, 0x38e4 }, { 0x13d3, 0x3560 },
    { 0x13d3, 0x3563 }, { 0x13d3, 0x3564 }, { 0x13d3, 0x3567 }, { 0x13d3, 0x3568 },
    { 0x13d3, 0x3576 }, { 0x13d3, 0x3578 }, { 0x13d3, 0x3583 }, { 0x13d3, 0x3584 },
    { 0x13d3, 0x3585 }, { 0x13d3, 0x3602 }, { 0x13d3, 0x3603 }, { 0x13d3, 0x3604 },
    { 0x13d3, 0x3605 }, { 0x13d3, 0x3606 }, { 0x13d3, 0x3607 }, { 0x13d3, 0x3608 },
    { 0x13d3, 0x3610 }, { 0x13d3, 0x3613 }, { 0x13d3, 0x3614 }, { 0x13d3, 0x3615 },
    { 0x13d3, 0x3620 }, { 0x13d3, 0x3621 }, { 0x13d3, 0x3622 }, { 0x13d3, 0x3627 },
    { 0x13d3, 0x3628 }, { 0x13d3, 0x3630 }, { 0x13d3, 0x3633 }, { 0x2c7c, 0x7009 },
    { 0x35f5, 0x7922 },
};

BOOLEAN
BthUsbIsMediaTek(
    _In_ USHORT VendorId,
    _In_ USHORT ProductId)
{
    ULONG Index;

    if (VendorId == MTK_VENDOR_ID)
        return TRUE;
    for (Index = 0; Index < RTL_NUMBER_OF(MediaTekProducts); Index++)
    {
        if (MediaTekProducts[Index].VendorId == VendorId && MediaTekProducts[Index].ProductId == ProductId)
            return TRUE;
    }
    return FALSE;
}

BOOLEAN
BthUsbMediaTekPrivateEvent(
    _In_reads_bytes_(Length) const UCHAR *Event,
    _In_ ULONG Length)
{
    if (Length && Event[0] == MTK_HCI_VENDOR_EVENT)
        return TRUE;
    return Length >= 5 && Event[0] == HCI_EVENT_COMMAND_COMPLETE &&
           (Event[3] | (Event[4] << 8)) == MTK_HCI_PRIVATE_COMMAND;
}

static
ULONG
MtkGet32(
    _In_reads_bytes_(4) const UCHAR *Data)
{
    return Data[0] | (Data[1] << 8) | (Data[2] << 16) | ((ULONG)Data[3] << 24);
}

static
VOID
MtkSleep(
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -(LONGLONG)Milliseconds * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static
NTSTATUS
MtkReadRegister(
    _In_ PBTHUSB_DEVICE Dev,
    _In_ ULONG Register,
    _Out_ PULONG Value)
{
    UCHAR Data[4] = { 0 };
    NTSTATUS Status;

    Status = BthUsbControl(Dev, 0xC0, 0x63, (USHORT)(Register >> 16), (USHORT)Register, Data, sizeof(Data));
    *Value = MtkGet32(Data);
    return Status;
}

static
NTSTATUS
MtkCommand(
    _In_ PBTHUSB_DEVICE Dev,
    _In_ UCHAR Operation,
    _In_ UCHAR Flag,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_range_(0, MTK_BLOCK_SIZE) UCHAR Length,
    _Out_opt_ PUCHAR Answer)
{
    UCHAR Command[3 + 5 + MTK_BLOCK_SIZE], Event[MTK_EVENT_SIZE];
    ULONGLONG Deadline;
    ULONG Attempt;
    NTSTATUS Status;

    Command[0] = (UCHAR)MTK_HCI_VENDOR_COMMAND;
    Command[1] = (UCHAR)(MTK_HCI_VENDOR_COMMAND >> 8);
    Command[2] = 5 + Length;
    Command[3] = 1;
    Command[4] = Operation;
    Command[5] = Length + 1;
    Command[6] = 0;
    Command[7] = Flag;
    RtlCopyMemory(Command + 8, Data, Length);
    Status = BthUsbWrite(Dev, HciPacketCommand, Command, 8 + Length, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Deadline = KeQueryInterruptTime() + (ULONGLONG)MTK_COMMAND_TIMEOUT_MS * 10000;
    for (Attempt = 0;; Attempt++)
    {
        /* The length does not tell whether there was an event, see BthUsbControl */
        RtlZeroMemory(Event, sizeof(Event));
        Status = BthUsbControl(Dev, 0xC0, 0x01, 48, 0, Event, sizeof(Event));
        if (Dev->Stopping)
            return STATUS_CANCELLED;
        if (NT_SUCCESS(Status) && Event[0] == MTK_HCI_VENDOR_EVENT)
            break;
        if (KeQueryInterruptTime() >= Deadline)
            return STATUS_IO_TIMEOUT;
        /* A firmware takes thousands of commands, and a sleep lasts a clock tick */
        if (Attempt < 20)
            KeStallExecutionProcessor(500);
        else
            MtkSleep(1);
    }
    if (Event[1] < 5 || Event[3] != Operation)
    {
        DPRINT1("BTHUSB: MediaTek command %u answered with %u, %u bytes\n", Operation, Event[3], Event[1]);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    if (Answer)
        *Answer = Event[6];
    return STATUS_SUCCESS;
}

static
NTSTATUS
MtkSendSection(
    _In_ PBTHUSB_DEVICE Dev,
    _In_reads_bytes_(MTK_MAP_SIZE) const UCHAR *Map,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    UCHAR Request[1 + MTK_MAP_SPEC_SIZE], Answer = MTK_DOWNLOAD_BUSY, Flag = MTK_BLOCK_FIRST;
    NTSTATUS Status;
    ULONG Retry;

    Request[0] = 0;
    RtlCopyMemory(Request + 1, Map + MTK_MAP_SPEC, MTK_MAP_SPEC_SIZE);
    for (Retry = 0; Retry < 20 && Answer == MTK_DOWNLOAD_BUSY; Retry++)
    {
        if (Retry)
            MtkSleep(100);
        Status = MtkCommand(Dev, MTK_OP_DOWNLOAD, 0, Request, sizeof(Request), &Answer);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Answer == MTK_DOWNLOAD_BUSY)
        return STATUS_DEVICE_BUSY;
    /* After a sleep of the system the controller still has it */
    if (Answer == MTK_DOWNLOAD_DONE)
        return STATUS_SUCCESS;

    while (Length)
    {
        UCHAR Block = (UCHAR)min(Length, MTK_BLOCK_SIZE);

        if (Flag != MTK_BLOCK_FIRST)
            Flag = Block == Length ? MTK_BLOCK_LAST : MTK_BLOCK_NEXT;
        Status = MtkCommand(Dev, MTK_OP_DOWNLOAD, Flag, Data, Block, &Answer);
        if (!NT_SUCCESS(Status))
            return Status;
        if (Answer == MTK_DOWNLOAD_BUSY)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        Flag = MTK_BLOCK_NEXT;
        Data += Block;
        Length -= Block;
    }
    return STATUS_SUCCESS;
}

static
NTSTATUS
MtkSendFirmware(
    _In_ PBTHUSB_DEVICE Dev,
    _In_reads_bytes_(Length) const UCHAR *File,
    _In_ ULONG Length)
{
    ULONG Count, Index;
    NTSTATUS Status;

    if (Length < MTK_FILE_MAP)
        return STATUS_INVALID_IMAGE_FORMAT;
    Count = MtkGet32(File + MTK_FILE_SECTION_COUNT);
    if (!Count || Count > (Length - MTK_FILE_MAP) / MTK_MAP_SIZE)
        return STATUS_INVALID_IMAGE_FORMAT;
    /* All of the file before the first byte goes out */
    for (Index = 0; Index < Count; Index++)
    {
        const UCHAR *Map = File + MTK_FILE_MAP + Index * MTK_MAP_SIZE;
        ULONG Offset = MtkGet32(Map + MTK_MAP_OFFSET), Size = MtkGet32(Map + MTK_MAP_DOWNLOAD_SIZE);

        if (Size && (Offset > Length || Size > Length - Offset))
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    for (Index = 0; Index < Count; Index++)
    {
        const UCHAR *Map = File + MTK_FILE_MAP + Index * MTK_MAP_SIZE;
        ULONG Size = MtkGet32(Map + MTK_MAP_DOWNLOAD_SIZE);

        if (!Size)
            continue;
        Status = MtkSendSection(Dev, Map, File + MtkGet32(Map + MTK_MAP_OFFSET), Size);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("BTHUSB: MediaTek firmware section %lu failed 0x%08lx\n", Index, Status);
            return Status;
        }
    }
    /* The firmware starts */
    MtkSleep(120);
    return STATUS_SUCCESS;
}

NTSTATUS
BthUsbMediaTekInitialize(
    _In_ PBTHUSB_DEVICE Dev)
{
    ULONG Chip, Version, Flavor, Length;
    UCHAR Reset[4] = { (UCHAR)MTK_ENDPOINT_RESET_IN_OUT, (UCHAR)(MTK_ENDPOINT_RESET_IN_OUT >> 8),
                       (UCHAR)(MTK_ENDPOINT_RESET_IN_OUT >> 16), (UCHAR)(MTK_ENDPOINT_RESET_IN_OUT >> 24) };
    UCHAR Enable = 1;
    WCHAR Name[96];
    PUCHAR File;
    NTSTATUS Status;

    Status = MtkReadRegister(Dev, MTK_REG_CHIP, &Chip);
    if (NT_SUCCESS(Status))
        Status = MtkReadRegister(Dev, MTK_REG_FIRMWARE_VERSION, &Version);
    if (NT_SUCCESS(Status))
        Status = MtkReadRegister(Dev, MTK_REG_FLAVOR, &Flavor);
    if (!NT_SUCCESS(Status))
        return Dev->Stopping ? Status : STATUS_NOT_SUPPORTED;
    if (Chip != 0x7902 && Chip != 0x7922 && Chip != 0x7925 && Chip != 0x7961)
    {
        DPRINT1("BTHUSB: MediaTek chip 0x%08lx is not known\n", Chip);
        return STATUS_NOT_SUPPORTED;
    }

    Status = RtlStringCbPrintfW(Name, sizeof(Name),
                                L"\\SystemRoot\\System32\\drivers\\mediatek\\BT_RAM_CODE_MT%04x_1%s_%x_hdr.bin",
                                Chip, Chip == 0x7961 && (Flavor & 0x80) ? L"a" : L"", (Version & 0xFF) + 1);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = BthUsbReadFirmware(Name, &File, &Length);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MtkSendFirmware(Dev, File, Length);
    ExFreePoolWithTag(File, BTHUSB_TAG);
    if (!NT_SUCCESS(Status))
        return Status;

    /* An option of the endpoints; Bluetooth works without it */
    Status = BthUsbControl(Dev, 0x5E, 0x02, (USHORT)(MTK_REG_ENDPOINT_RESET >> 16), (USHORT)MTK_REG_ENDPOINT_RESET,
                           Reset, sizeof(Reset));
    if (!NT_SUCCESS(Status))
        DPRINT1("BTHUSB: MediaTek endpoint option not set 0x%08lx\n", Status);

    return MtkCommand(Dev, MTK_OP_FUNCTION, 0, &Enable, sizeof(Enable), NULL);
}
