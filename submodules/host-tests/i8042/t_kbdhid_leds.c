/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Setting the keyboard indicators sends them to the lamps of the keyboard, outside the caller, until the device stops
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "drivers/hid/kbdhid/kbdhid.c"
#include <hostrt.h>

#define TEST_REPORT_ID 3

static KBDHID_DEVICE_EXTENSION Extension;
static DEVICE_OBJECT Device = { .DeviceExtension = &Extension }, Lower;
static int Transfers, NextFlags = -1;
static UCHAR Sent[2];
static USAGE MissingUsage;

/* The lamps are bits 0, 1, 2 and 4 of the byte after the report ID */
NTSTATUS NTAPI HidP_GetSpecificButtonCaps(HIDP_REPORT_TYPE ReportType, USAGE UsagePage, USHORT LinkCollection, USAGE Usage, PHIDP_BUTTON_CAPS ButtonCaps,
                                          PUSHORT ButtonCapsLength, PHIDP_PREPARSED_DATA PreparsedData)
{
    (void)LinkCollection;
    (void)PreparsedData;
    HOST_CHECK(ReportType == HidP_Output && UsagePage == HID_USAGE_PAGE_LED && *ButtonCapsLength == 1);
    if (Usage == MissingUsage)
        return HIDP_STATUS_USAGE_NOT_FOUND;
    memset(ButtonCaps, 0, sizeof(*ButtonCaps));
    ButtonCaps->ReportID = TEST_REPORT_ID;
    return HIDP_STATUS_SUCCESS;
}

NTSTATUS NTAPI HidP_SetUsages(HIDP_REPORT_TYPE ReportType, USAGE UsagePage, USHORT LinkCollection, PUSAGE UsageList, PULONG UsageLength,
                              PHIDP_PREPARSED_DATA PreparsedData, PCHAR Report, ULONG ReportLength)
{
    (void)LinkCollection;
    (void)PreparsedData;
    HOST_CHECK(ReportType == HidP_Output && UsagePage == HID_USAGE_PAGE_LED && *UsageLength == 1 && ReportLength == 2);
    HOST_CHECK(Report[0] == TEST_REPORT_ID && UsageList[0] != MissingUsage);
    Report[1] |= 1 << (UsageList[0] - 1);
    return HIDP_STATUS_SUCCESS;
}

static void SetIndicators(USHORT Flags)
{
    KEYBOARD_INDICATOR_PARAMETERS Indicators = { 0, Flags };
    IO_STATUS_BLOCK Completed = { .Status = STATUS_PENDING };
    PIRP Irp = HostAllocateIrp(1);
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    int Before = Transfers;

    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_KEYBOARD_SET_INDICATORS;
    Stack->Parameters.DeviceIoControl.InputBufferLength = sizeof(Indicators);
    Irp->AssociatedIrp.SystemBuffer = &Indicators;
    Irp->UserIosb = &Completed;
    HOST_CHECK(KbdHid_InternalDeviceControl(&Device, Irp) == STATUS_SUCCESS);
    HOST_CHECK(Completed.Status == STATUS_SUCCESS);
    HOST_CHECK_MSG(Transfers == Before, "the caller waited for the transfer");
    HOST_CHECK(Extension.KeyboardIndicator.LedFlags == Flags);
    free(Irp);
}

PIRP IoBuildDeviceIoControlRequest(ULONG IoControlCode, PDEVICE_OBJECT DeviceObject, PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer,
                                   ULONG OutputBufferLength, BOOLEAN InternalDeviceIoControl, PKEVENT Event, PIO_STATUS_BLOCK IoStatusBlock)
{
    static IRP Request;

    (void)Event;
    HOST_CHECK(IoControlCode == IOCTL_HID_SET_OUTPUT_REPORT && DeviceObject == &Lower && !InternalDeviceIoControl);
    HOST_CHECK(InputBufferLength == sizeof(Sent) && !OutputBuffer && !OutputBufferLength);
    HOST_CHECK(HostIrql == PASSIVE_LEVEL);
    memcpy(Sent, InputBuffer, sizeof(Sent));
    IoStatusBlock->Status = STATUS_SUCCESS;
    return &Request;
}

NTSTATUS IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    int Flags = NextFlags;

    (void)Irp;
    HOST_CHECK(DeviceObject == &Lower);
    ++Transfers;
    HOST_CHECK(!KeReadStateEvent(&Extension.LedIdle));

    /* The user presses another lock key meanwhile */
    NextFlags = -1;
    if (Flags >= 0)
        SetIndicators((USHORT)Flags);
    return STATUS_SUCCESS;
}

int main(void)
{
    Extension.NextDeviceObject = &Lower;
    KeInitializeSpinLock(&Extension.LedLock);
    KeInitializeEvent(&Extension.LedIdle, NotificationEvent, TRUE);
    Extension.LedWorkItem = IoAllocateWorkItem(&Device);

    /* Before the start there is nothing to send to */
    SetIndicators(KEYBOARD_NUM_LOCK_ON);
    HOST_CHECK(!HostQueuedWorkItems());

    /* The start shows the state that was set before */
    MissingUsage = HID_USAGE_LED_KANA;
    KbdHid_FindLeds(&Extension, NULL, sizeof(Sent));
    HOST_CHECK(Extension.LedMask == (KEYBOARD_NUM_LOCK_ON | KEYBOARD_CAPS_LOCK_ON | KEYBOARD_SCROLL_LOCK_ON));
    KbdHid_StartLeds(&Extension);
    HostRunWorkItems();
    HOST_CHECK(Transfers == 1 && Sent[0] == TEST_REPORT_ID && Sent[1] == 1);

    SetIndicators(KEYBOARD_CAPS_LOCK_ON);
    HostRunWorkItems();
    HOST_CHECK(Transfers == 2 && Sent[1] == 2);

    /* All off still names the report, and a lamp the keyboard lacks is left out */
    SetIndicators(0);
    HostRunWorkItems();
    HOST_CHECK(Transfers == 3 && Sent[0] == TEST_REPORT_ID && Sent[1] == 0);
    SetIndicators(KEYBOARD_SCROLL_LOCK_ON | KEYBOARD_KANA_LOCK_ON);
    HostRunWorkItems();
    HOST_CHECK(Transfers == 4 && Sent[1] == 4);

    /* Changes before the work item runs share a transfer, one during the transfer gets its own */
    SetIndicators(KEYBOARD_NUM_LOCK_ON);
    SetIndicators(KEYBOARD_NUM_LOCK_ON | KEYBOARD_CAPS_LOCK_ON);
    HOST_CHECK(HostQueuedWorkItems() == 1);
    NextFlags = KEYBOARD_CAPS_LOCK_ON;
    HostRunWorkItems();
    HOST_CHECK(Transfers == 6 && Sent[1] == 2 && !HostQueuedWorkItems());
    HOST_CHECK(KeReadStateEvent(&Extension.LedIdle));

    /* A stopped device is left alone */
    KbdHid_StopLeds(&Extension);
    SetIndicators(KEYBOARD_NUM_LOCK_ON);
    HOST_CHECK(!HostQueuedWorkItems() && Transfers == 6);

    /* A keyboard without lamps gets no report */
    KbdHid_FindLeds(&Extension, NULL, 0);
    HOST_CHECK(!Extension.LedMask);
    KbdHid_StartLeds(&Extension);
    SetIndicators(KEYBOARD_CAPS_LOCK_ON);
    HOST_CHECK(!HostQueuedWorkItems() && Transfers == 6);
    KbdHid_StopLeds(&Extension);
    IoFreeWorkItem(Extension.LedWorkItem);
    return HOST_CHECK_DONE();
}
