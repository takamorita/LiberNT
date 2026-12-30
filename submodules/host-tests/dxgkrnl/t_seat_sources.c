/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     An output given to a seat goes to one session started off the console, and to the next one after its end
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/display.c"
#include <hostrt.h>

#define OUTPUTS 3
#define SESSIONS 5

static DXGKRNL_ADAPTER Adapter;
static DXGKRNL_MINIPORT_CONTEXT Miniport;
static DXGKP_DISPLAY_BRIDGE Bridge;
static DXGKP_SOURCE_DISPLAY Displays[OUTPUTS];
static DEVICE_OBJECT Pdo;
static EPROCESS Processes[SESSIONS];
static NTSTATUS ExitStatus[SESSIONS];
static LONG References[SESSIONS];
static ULONG Current, SeatIds[OUTPUTS], SeatType = REG_DWORD;
static LONG OpenKeys;
static PCWSTR InstanceId = L"PCI\\VEN_1AF4&DEV_1050\\3&11583659&0&08";

ULONG NTAPI PsGetCurrentProcessSessionId(VOID) { return Current; }
ULONG NTAPI PsGetProcessSessionId(PEPROCESS Process) { return (ULONG)(Process - Processes); }
PEPROCESS NTAPI PsGetCurrentProcess(VOID) { return &Processes[Current]; }
NTSTATUS NTAPI PsGetProcessExitStatus(PEPROCESS Process) { return ExitStatus[Process - Processes]; }
BOOLEAN DxgkVidPnGetSourcePrimarySize(PDXGKRNL_ADAPTER a, D3DDDI_VIDEO_PRESENT_SOURCE_ID Source, PULONG Width, PULONG Height) { return FALSE; }

LONG_PTR FASTCALL
ObfReferenceObject(PVOID Object)
{
    if ((PEPROCESS)Object >= Processes && (PEPROCESS)Object < &Processes[SESSIONS])
        References[(PEPROCESS)Object - Processes]++;
    return 1;
}

LONG_PTR FASTCALL
ObfDereferenceObject(PVOID Object)
{
    if ((PEPROCESS)Object >= Processes && (PEPROCESS)Object < &Processes[SESSIONS])
        References[(PEPROCESS)Object - Processes]--;
    return 1;
}

NTSTATUS NTAPI
IoGetDevicePropertyData(PDEVICE_OBJECT Device, CONST DEVPROPKEY *PropertyKey, LCID Lcid, ULONG Flags, ULONG Size, PVOID Data,
                        PULONG RequiredSize, PDEVPROPTYPE Type)
{
    *RequiredSize = (ULONG)((wcslen(InstanceId) + 1) * sizeof(WCHAR));
    *Type = DEVPROP_TYPE_STRING;
    if (Size < *RequiredSize)
        return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(Data, InstanceId, *RequiredSize);
    return STATUS_SUCCESS;
}

/* The last character of the settings key is the number of the source */
NTSTATUS NTAPI
ZwOpenKey(PHANDLE Key, ACCESS_MASK Access, POBJECT_ATTRIBUTES Attributes)
{
    static const WCHAR Prefix[] = L"\\Driver\\Display\\000";
    PUNICODE_STRING Name = Attributes->ObjectName;
    ULONG Source = Name->Buffer[Name->Length / sizeof(WCHAR) - 1] - L'0';

    HOST_CHECK(Name->Length == sizeof(Prefix) && RtlCompareMemory(Name->Buffer, Prefix, sizeof(Prefix) - sizeof(WCHAR)) == sizeof(Prefix) - sizeof(WCHAR));
    HOST_CHECK(Source < OUTPUTS);
    *Key = (HANDLE)&SeatIds[Source];
    OpenKeys++;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ZwClose(HANDLE Key) { OpenKeys--; return STATUS_SUCCESS; }

NTSTATUS NTAPI
ZwQueryValueKey(HANDLE Key, PUNICODE_STRING Name, KEY_VALUE_INFORMATION_CLASS Class, PVOID Information, ULONG Length, PULONG ResultLength)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info = Information;

    HOST_CHECK(Name->Length == sizeof(L"SeatId") - sizeof(WCHAR) && Class == KeyValuePartialInformation);
    *ResultLength = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG);
    if (*(PULONG)Key == 0)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    HOST_CHECK(Length >= *ResultLength);
    Info->Type = SeatType;
    Info->DataLength = sizeof(ULONG);
    RtlCopyMemory(Info->Data, Key, sizeof(ULONG));
    return STATUS_SUCCESS;
}

static VOID NTAPI Win32kCallout(PVOID Context) { }

static BOOLEAN
Use(ULONG Session, ULONG Source, BOOLEAN Enable)
{
    VIDEO_DEVICE_SESSION_STATUS Status = { Enable, 7 };
    ULONG_PTR Returned = 0;

    Current = Session;
    HOST_CHECK(DxgkpSourceDisplayControl(&Displays[Source], IOCTL_VIDEO_USE_DEVICE_IN_SESSION, KernelMode, &Status, sizeof(Status),
                                         sizeof(Status), &Returned) == STATUS_SUCCESS);
    HOST_CHECK(Returned == sizeof(Status) && OpenKeys == 0);
    return Status.bSuccess != 0;
}

/* What win32k does with a display that it may use */
static VOID
Register(ULONG Session, ULONG Source, BOOLEAN DisplaySession)
{
    VIDEO_WIN32K_CALLBACKS Callbacks = { 0 };
    ULONG_PTR Returned = 0;

    Current = Session;
    Callbacks.Callout = DisplaySession ? (PVIDEO_WIN32K_CALLOUT)Win32kCallout : NULL;
    HOST_CHECK(DxgkpSourceDisplayControl(&Displays[Source], IOCTL_VIDEO_INIT_WIN32K_CALLBACKS, KernelMode, &Callbacks, sizeof(Callbacks),
                                         sizeof(Callbacks), &Returned) == STATUS_SUCCESS);
    HOST_CHECK(Returned == sizeof(Callbacks) && Callbacks.pPhysDeviceObject == &Pdo && OpenKeys == 0);
}

static BOOLEAN
Registered(ULONG Session)
{
    BOOLEAN Found;
    KIRQL OldIrql;

    KeAcquireSpinLock(&g_DisplayWin32kProcessLock, &OldIrql);
    Found = DxgkpFindWin32kSession(Session) != NULL;
    KeReleaseSpinLock(&g_DisplayWin32kProcessLock, OldIrql);
    return Found;
}

int
main(void)
{
    VIDEO_WIN32K_CALLBACKS Callbacks = { 0 };
    ULONG i;

    RtlInitUnicodeString(&Adapter.DeviceRegistryPath, L"\\Driver");
    Adapter.PhysicalDeviceObject = &Pdo;
    Adapter.MiniportContext = &Miniport;
    Adapter.NumberOfVideoPresentSources = OUTPUTS;
    Miniport.IsDisplayOnlyDriver = TRUE;
    for (i = 0; i < SESSIONS; i++)
        ExitStatus[i] = STATUS_PENDING;
    for (i = 0; i < OUTPUTS; i++)
    {
        Displays[i].Signature = DXGKP_SOURCE_DISPLAY_SIGNATURE;
        Displays[i].Adapter = &Adapter;
        Displays[i].VidPnSourceId = i;
        Displays[i].UseSessionId = MAXULONG;
    }
    SeatIds[1] = SeatIds[2] = 2;

    /* The console starts */
    SharedUserData->ActiveConsoleId = 0;
    HOST_CHECK_MSG(!Use(1, 1, TRUE), "the first session takes the output of a seat");
    HOST_CHECK(Use(1, 0, TRUE));
    Callbacks.Callout = (PVIDEO_WIN32K_CALLOUT)Win32kCallout;
    HOST_CHECK(DxgkpBindWin32kSession(&Bridge, &Processes[1], &Callbacks) == STATUS_SUCCESS);
    SharedUserData->ActiveConsoleId = 1;
    HOST_CHECK_MSG(!Use(1, 1, TRUE), "the console takes the output of a seat");

    /* The first session off the console gets one output, and keeps it */
    HOST_CHECK_MSG(!Use(2, 0, TRUE), "another session takes the output of the console");
    HOST_CHECK_MSG(Use(2, 1, TRUE), "a session off the console does not get the output of the seat");
    Register(2, 1, TRUE);
    HOST_CHECK_MSG(Registered(2), "the session of the seat is not registered");
    HOST_CHECK(Bridge.Win32kSessionId == 1);
    HOST_CHECK_MSG(!Use(2, 2, TRUE), "one session takes the outputs of two seats");
    HOST_CHECK_MSG(!Use(3, 1, TRUE), "a further session takes an output that is in use");
    HOST_CHECK_MSG(Use(3, 2, TRUE), "a further session does not get the output that is left");
    Register(3, 2, TRUE);
    HOST_CHECK(Use(2, 1, TRUE));
    HOST_CHECK(References[2] == 1 && References[3] == 1);

    /* Only the display session of a win32k is registered, and the console's registration stays with its own device */
    Register(4, 1, FALSE);
    HOST_CHECK(!Registered(4));
    Register(1, 0, TRUE);
    HOST_CHECK(References[1] == 1);

    /* The session of the seat ends */
    ExitStatus[2] = STATUS_SUCCESS;
    DxgkDisplayWin32kProcessCleanup(&Processes[2]);
    HOST_CHECK(!Registered(2) && References[2] == 0);
    HOST_CHECK_MSG(!Use(1, 1, TRUE), "the console takes the output of a seat whose session has ended");
    HOST_CHECK_MSG(Use(4, 1, TRUE), "the next session does not get the output of the seat");
    HOST_CHECK(Use(4, 1, FALSE) && Displays[1].UseSessionId == MAXULONG);

    /* Without a seat, or with a value of another type, the output is the console's again */
    SeatType = REG_BINARY;
    HOST_CHECK(!Use(4, 1, TRUE) && Use(1, 1, TRUE) && Use(1, 1, FALSE));
    SeatType = REG_DWORD;
    SeatIds[1] = 0;
    HOST_CHECK(!Use(4, 1, TRUE) && Use(1, 1, TRUE) && Use(1, 1, FALSE));

    /* The instance of a remote display names its session, whatever its settings say */
    SeatIds[1] = 2;
    InstanceId = L"SWD\\RemoteDisplayEnum\\RdpVdd_RemoteDisplay&SessionId_0004";
    HOST_CHECK(Use(4, 1, TRUE));
    HOST_CHECK(Use(4, 1, FALSE));
    HOST_CHECK(!Use(3, 1, TRUE));

    DxgkDisplayWin32kProcessCleanup(&Processes[1]);
    DxgkDisplayWin32kProcessCleanup(&Processes[3]);
    for (i = 0; i < SESSIONS; i++)
        HOST_CHECK_MSG(References[i] == 0, "%d references to session %u are left", (int)References[i], i);
    HOST_CHECK(IsListEmpty(&g_DisplayWin32kSessions));
    return HOST_CHECK_DONE();
}
