/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A session has the input of the seat whose display it was given
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "subsystems/win/win32k/gdi/eng/device.c"
#include <hostrt.h>

static ULONG Type, Value, Seat, Calls;

NTSTATUS NTAPI RegOpenKey(LPCWSTR Name, PHKEY Key) { *Key = (HKEY)1; return STATUS_SUCCESS; }
NTSTATUS NTAPI ZwClose(HANDLE Handle) { return STATUS_SUCCESS; }

NTSTATUS NTAPI RegQueryValue(HKEY Key, PCWSTR Name, ULONG Wanted, PVOID Data, PULONG Length)
{
    if (Wanted == REG_SZ)
    {
        wcscpy(Data, L"settings");
        return STATUS_SUCCESS;
    }
    HOST_CHECK(Wanted == REG_DWORD && *Length == sizeof(ULONG) && !wcscmp(Name, L"SeatId"));
    if (Type != REG_DWORD)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    *(PULONG)Data = Value;
    return STATUS_SUCCESS;
}

VOID NTAPI UserSetInputSeat(ULONG SeatId) { Seat = SeatId; Calls++; }

int main(void)
{
    static GRAPHICS_DEVICE Device;

    wcscpy(Device.szNtDeviceName, L"\\Device\\Video1");
    Device.DeviceObject = (PDEVICE_OBJECT)&Device;
    EngpTakeInputSeat(&Device);
    HOST_CHECK(Calls == 0 || Seat == 0);
    Type = REG_DWORD;
    Value = 3;
    EngpTakeInputSeat(&Device);
    HOST_CHECK_MSG(Seat == 3, "the input is of seat %u", Seat);
    return HOST_CHECK_DONE();
}
