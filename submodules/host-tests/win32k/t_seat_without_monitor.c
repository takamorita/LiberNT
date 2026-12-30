/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The session of a seat starts on the disconnected display while none of its displays has a monitor
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "subsystems/win/win32k/gdi/eng/device.c"
#include <hostrt.h>

#define DISPLAY_COUNT 2
#define NO_ANSWER MAXULONG

static GRAPHICS_DEVICE Devices[DISPLAY_COUNT];
static DEVICE_OBJECT Objects[DISPLAY_COUNT];
static ULONG Monitors[DISPLAY_COUNT], ConsoleId;
static BOOL ListHeld, HasSeat;
static MDEVOBJ Desktop;

PMDEVOBJ gpmdev;
BOOL gbBaseVideo;
PUSER_SESSION gpDisplaySession = (PUSER_SESSION)&Desktop;

PUSER_SESSION FASTCALL UserGetCurrentSession(VOID) { return gpDisplaySession; }
PVOID NTAPI PsGetCurrentProcessWin32Process(VOID) { return NULL; }
ULONG NTAPI PsGetCurrentProcessSessionId(VOID) { return 2; }
BOOLEAN NTAPI UserHasInputSeat(VOID) { return HasSeat; }
ULONG NTAPI RtlGetActiveConsoleId(VOID) { return ConsoleId; }
VOID APIENTRY EngAcquireSemaphore(HSEMAPHORE Semaphore) { HOST_CHECK(!ListHeld); ListHeld = TRUE; }
VOID NTAPI EngAcquireSemaphoreShared(HSEMAPHORE Semaphore) { EngAcquireSemaphore(Semaphore); }
VOID APIENTRY EngReleaseSemaphore(HSEMAPHORE Semaphore) { HOST_CHECK(ListHeld); ListHeld = FALSE; }
NTSTATUS NTAPI RegOpenKey(LPCWSTR Name, PHKEY Key) { *Key = (HKEY)1; return STATUS_SUCCESS; }
NTSTATUS NTAPI RegQueryValue(HKEY Key, PCWSTR Name, ULONG Type, PVOID Data, PULONG Length) { return STATUS_OBJECT_NAME_NOT_FOUND; }
BOOL NTAPI RegReadDWORD(HKEY Key, PCWSTR Name, PDWORD Value) { return FALSE; }
NTSTATUS NTAPI ZwClose(HANDLE Handle) { return STATUS_SUCCESS; }

PIRP NTAPI IoBuildDeviceIoControlRequest(ULONG Code, PDEVICE_OBJECT Device, PVOID In, ULONG InSize, PVOID Out, ULONG OutSize, BOOLEAN Internal,
                                         PRKEVENT Event, PIO_STATUS_BLOCK Iosb)
{
    static IRP Irp;
    ULONG Index = (ULONG)(Device - Objects);

    HOST_CHECK(!ListHeld && Index < DISPLAY_COUNT && Code == IOCTL_VIDEO_DXGK_QUERY_SOURCE_MONITOR && OutSize == sizeof(ULONG));
    if (Monitors[Index] != NO_ANSWER)
    {
        *(PULONG)Out = Monitors[Index];
        Iosb->Information = sizeof(ULONG);
    }
    return &Irp;
}

NTSTATUS FASTCALL IofCallDriver(PDEVICE_OBJECT Device, PIRP Irp)
{
    return Monitors[Device - Objects] == NO_ANSWER ? STATUS_NOT_IMPLEMENTED : STATUS_SUCCESS;
}

static PGRAPHICS_DEVICE Disconnected(VOID)
{
    PGRAPHICS_DEVICE pGraphicsDevice;

    for (pGraphicsDevice = gpGraphicsDeviceFirst; pGraphicsDevice; pGraphicsDevice = pGraphicsDevice->pNextGraphicsDevice)
    {
        if (EngpIsDisconnectedGraphicsDevice(pGraphicsDevice))
            break;
    }
    return pGraphicsDevice;
}

static VOID Start(ULONG Displays, ULONG First, ULONG Second)
{
    PGRAPHICS_DEVICE pGraphicsDevice = Disconnected();
    ULONG i;

    if (pGraphicsDevice != NULL)
    {
        ExFreePoolWithTag(pGraphicsDevice->pDiplayDrivers, GDITAG_DRVSUP);
        ExFreePoolWithTag(pGraphicsDevice, GDITAG_GDEVICE);
    }
    gpGraphicsDeviceFirst = gpGraphicsDeviceLast = gpPrimaryGraphicsDevice = gpVgaGraphicsDevice = NULL;
    InitializeListHead(&gGraphicsDeviceNotifyAgreed);
    RtlZeroMemory(Devices, sizeof(Devices));
    gpmdev = NULL;
    ConsoleId = 1;
    HasSeat = Displays != 0;
    Monitors[0] = First;
    Monitors[1] = Second;
    for (i = 0; i < Displays; i++)
    {
        Devices[i].DeviceObject = &Objects[i];
        _swprintf(Devices[i].szNtDeviceName, L"\\Device\\Video%u", i);
        _swprintf(Devices[i].szWinDeviceName, L"\\\\.\\DISPLAY%u", i + 1);
        EngpLinkGraphicsDevice(&Devices[i]);
    }
}

/* Without a wanted main display it is the disconnected one */
static VOID Check(const char *Case, BOOL WantDisconnected, PGRAPHICS_DEVICE Primary)
{
    PGRAPHICS_DEVICE pGraphicsDevice;

    HOST_CHECK(NT_SUCCESS(EngpUpdateGraphicsDeviceList()));
    if (Primary == NULL)
        Primary = Disconnected();
    HOST_CHECK_MSG((Disconnected() != NULL) == WantDisconnected, "%s: the disconnected display is %s", Case, WantDisconnected ? "missing" : "listed");
    HOST_CHECK_MSG(gpPrimaryGraphicsDevice == Primary, "%s: the main display is %u", Case, (ULONG)(gpPrimaryGraphicsDevice - Devices));
    for (pGraphicsDevice = gpGraphicsDeviceFirst; pGraphicsDevice; pGraphicsDevice = pGraphicsDevice->pNextGraphicsDevice)
        HOST_CHECK(!(pGraphicsDevice->StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) == (pGraphicsDevice != gpPrimaryGraphicsDevice));
}

int main(void)
{
    Start(0, 0, 0);
    Check("no display", TRUE, NULL);

    Start(1, 0, 0);
    Check("a seat without a monitor", TRUE, NULL);
    Check("the same seat again", TRUE, NULL);

    Start(2, 0, 0);
    Check("a seat of two without a monitor", TRUE, NULL);

    Start(1, 1, 0);
    Check("a seat with a monitor", FALSE, &Devices[0]);
    Monitors[0] = 0;
    Check("the monitor left before the first desktop", TRUE, NULL);
    Monitors[0] = 1;
    Check("the monitor is back before the first desktop", TRUE, &Devices[0]);

    Start(1, 1, 0);
    Check("a seat with a monitor", FALSE, &Devices[0]);
    gpmdev = &Desktop;
    Monitors[0] = 0;
    Check("the monitor left the desktop", FALSE, &Devices[0]);

    Start(2, 0, 1);
    Check("only the second one has a monitor", FALSE, &Devices[1]);

    Start(1, NO_ANSWER, 0);
    Check("a driver that does not tell", FALSE, &Devices[0]);

    Start(1, 0, 0);
    HasSeat = FALSE;
    Check("a remote display", FALSE, &Devices[0]);

    Start(1, 0, 0);
    ConsoleId = 2;
    HasSeat = FALSE;
    Check("the console without a monitor", FALSE, &Devices[0]);

    Start(0, 0, 0);
    return HOST_CHECK_DONE();
}
