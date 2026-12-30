/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Each session opens the input devices of its own seat
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "subsystems/win/win32k/user/ntuser/input.c"
#include <hostrt.h>

#define DEVICES 6

static const struct
{
    PCWSTR Path;
    BOOLEAN Keyboard;
    ULONG Type;
    ULONG SeatId;
} Device[DEVICES] =
{
    { L"\\??\\keyboard-console", TRUE, REG_NONE, 0 },
    { L"\\??\\keyboard-seat-2", TRUE, REG_DWORD, 2 },
    { L"\\??\\keyboard-seat-3", TRUE, REG_DWORD, 3 },
    { L"\\??\\mouse-zero", FALSE, REG_DWORD, 0 },
    { L"\\??\\mouse-seat-2", FALSE, REG_DWORD, 2 },
    { L"\\??\\mouse-other-type", FALSE, REG_SZ, 3 },
};

BOOLEAN gbConsoleSession;
static ULONG Opened, Keys, Starts, Stops;

static ULONG IndexOf(PCUNICODE_STRING Path)
{
    ULONG i;

    for (i = 0; i < DEVICES; i++)
    {
        if (Path->Length == wcslen(Device[i].Path) * sizeof(WCHAR) && !memcmp(Path->Buffer, Device[i].Path, Path->Length))
            return i;
    }
    return MAXULONG;
}

NTSTATUS NTAPI IoOpenDeviceInterfaceRegistryKey(PUNICODE_STRING Path, ACCESS_MASK Access, PHANDLE Key)
{
    ULONG i = IndexOf(Path);

    if (i == MAXULONG)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    Keys++;
    *Key = (HANDLE)(ULONG_PTR)(i + 1);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ZwQueryValueKey(HANDLE Key, PUNICODE_STRING Name, KEY_VALUE_INFORMATION_CLASS Class, PVOID Buffer, ULONG Length, PULONG Returned)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info = Buffer;
    ULONG i = (ULONG)(ULONG_PTR)Key - 1;

    HOST_CHECK(i < DEVICES && Class == KeyValuePartialInformation);
    HOST_CHECK(Name->Length == 6 * sizeof(WCHAR) && !memcmp(Name->Buffer, L"SeatId", Name->Length));
    if (Device[i].Type == REG_NONE)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    HOST_CHECK(Length >= FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG));
    Info->Type = Device[i].Type;
    Info->DataLength = sizeof(ULONG);
    RtlCopyMemory(Info->Data, &Device[i].SeatId, sizeof(ULONG));
    *Returned = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ZwClose(HANDLE Handle)
{
    HOST_CHECK(Keys != 0);
    Keys--;
    return STATUS_SUCCESS;
}

/* Which devices the session tries to open is all that matters here */
NTSTATUS NTAPI ZwOpenFile(PHANDLE Handle, ACCESS_MASK Access, POBJECT_ATTRIBUTES Attributes, PIO_STATUS_BLOCK Iosb, ULONG Share, ULONG Options)
{
    ULONG i = IndexOf(Attributes->ObjectName);

    HOST_CHECK(i != MAXULONG && !(Opened & (1UL << i)));
    Opened |= 1UL << i;
    return STATUS_UNSUCCESSFUL;
}

NTSTATUS NTAPI IoRegisterPlugPlayNotification(IO_NOTIFICATION_EVENT_CATEGORY Category, ULONG Flags, PVOID Data, PDRIVER_OBJECT Driver,
                                              PDRIVER_NOTIFICATION_CALLBACK_ROUTINE Callback, PVOID Context, PVOID *Entry)
{
    *Entry = Context;
    return STATUS_SUCCESS;
}

PVOID NTAPI PsGetCurrentProcessWin32Process(VOID) { return NULL; }
NTSTATUS NTAPI IoUnregisterPlugPlayNotification(PVOID Entry) { return STATUS_SUCCESS; }
NTSTATUS NTAPI IoUnregisterPlugPlayNotificationEx(PVOID Entry) { return STATUS_SUCCESS; }
VOID NTAPI HidInputStart(VOID) { Starts++; }
VOID NTAPI HidInputStop(VOID) { Stops++; }
VOID NTAPI TouchInputStart(VOID) { }
VOID NTAPI TouchInputStop(VOID) { }

/* A mask of the devices the session opens when all of them arrive */
static ULONG Arrive(VOID)
{
    UNICODE_STRING Path;
    ULONG i;

    Opened = 0;
    if (gInputDevices == NULL)
        return 0;
    for (i = 0; i < DEVICES; i++)
    {
        RtlInitUnicodeString(&Path, Device[i].Path);
        HOST_CHECK(InputQueueArrival(gInputDevices, &Path, Device[i].Keyboard) == STATUS_SUCCESS);
    }
    InputDevicesAttachArrivals(gInputDevices);
    HOST_CHECK(IsListEmpty(&gInputDevices->Arrivals) && Keys == 0);
    return Opened;
}

/* A mask of the devices left in the list that Raw Input shows */
static ULONG Listed(ULONG Count)
{
    WCHAR List[256];
    PWSTR Entry = List;
    UNICODE_STRING Path;
    ULONG i, Mask = 0;

    for (i = 0; i < Count; i++)
    {
        wcscpy(Entry, Device[i].Path);
        Entry += wcslen(Entry) + 1;
    }
    *Entry = 0;
    UserKeepSessionInputDevices(List);
    for (Entry = List; *Entry; Entry += wcslen(Entry) + 1)
    {
        RtlInitUnicodeString(&Path, Entry);
        i = IndexOf(&Path);
        HOST_CHECK(i < Count && Mask < (1UL << i));
        Mask |= 1UL << i;
    }
    return Mask;
}

static VOID Check(PCSTR Case, ULONG Devices, ULONG Running)
{
    ULONG Mask = Arrive();

    HOST_CHECK_MSG(Mask == Devices, "%s: opens devices 0x%x, not 0x%x", Case, Mask, Devices);
    HOST_CHECK_MSG(Starts - Stops == Running, "%s: %u starts, %u stops", Case, Starts, Stops);
}

int main(void)
{
    HOST_CHECK(InitInputImpl(NULL) == STATUS_SUCCESS);

    gbConsoleSession = FALSE;
    ConsoleInputApply();
    Check("a session without a seat", 0, 0);
    HOST_CHECK(Listed(DEVICES) == (1 << DEVICES) - 1);

    UserSetInputSeat(0);
    HOST_CHECK_MSG(!KeReadStateEvent(&gConsoleInputChange->Request), "a display of the console starts the input of a session off it");
    UserSetInputSeat(2);
    HOST_CHECK(KeReadStateEvent(&gConsoleInputChange->Request));
    KeClearEvent(&gConsoleInputChange->Request);
    ConsoleInputApply();
    Check("the session of seat 2", 0x12, 1);
    HOST_CHECK(Listed(DEVICES) == 0x12 && Listed(1) == 0 && Listed(0) == 0);

    UserSetInputSeat(2);
    HOST_CHECK_MSG(!KeReadStateEvent(&gConsoleInputChange->Request), "a further display of the seat starts the input again");
    ConsoleInputApply();
    Check("nothing changed", 0x12, 1);
    HOST_CHECK(Starts == 1);

    gbConsoleSession = TRUE;
    ConsoleInputApply();
    Check("the session has the console", 0x29, 1);
    HOST_CHECK(Listed(DEVICES) == 0x29);

    gbConsoleSession = FALSE;
    ConsoleInputApply();
    Check("the session left the console", 0x12, 1);
    HOST_CHECK(Starts == 3 && Stops == 2);
    return HOST_CHECK_DONE();
}
