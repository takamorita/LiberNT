/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The HD Audio bus reports the display codec missing without holding the interrupt lock
 * COPYRIGHT:   Copyright 2026 LiberNT
 *
 * WdfChildListUpdateChildDescriptionAsMissing may be called at up to DISPATCH_LEVEL; the interrupt lock raises to DIRQL.
 */

#include "drivers/wdm/audio/hdaudbus/sgpc.cpp"
#include <hostrt.h>
#include <hostwdf.h>

static FDO_CONTEXT Fdo;
static LONG Held;
static ULONG Missing;

static VOID NTAPI AcquireLock(PWDF_DRIVER_GLOBALS DriverGlobals, WDFINTERRUPT Interrupt)
{
    Held++;
}

static VOID NTAPI ReleaseLock(PWDF_DRIVER_GLOBALS DriverGlobals, WDFINTERRUPT Interrupt)
{
    Held--;
}

static WDFCHILDLIST NTAPI DefaultChildList(PWDF_DRIVER_GLOBALS DriverGlobals, WDFDEVICE Device)
{
    return (WDFCHILDLIST)&Fdo;
}

static NTSTATUS NTAPI UpdateAsMissing(PWDF_DRIVER_GLOBALS DriverGlobals, WDFCHILDLIST ChildList,
                                      PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Header)
{
    PPDO_IDENTIFICATION_DESCRIPTION Description = CONTAINING_RECORD(Header, PDO_IDENTIFICATION_DESCRIPTION, Header);

    HOST_CHECK_MSG(Held == 0, "the child list is updated under the interrupt lock");
    HOST_CHECK(Description->FdoContext == &Fdo);
    HOST_CHECK(RtlEqualMemory(&Description->CodecIds, &Fdo.GraphicsCodecIds, sizeof(Description->CodecIds)));
    Missing++;
    return STATUS_SUCCESS;
}

int main()
{
    HostWdfSet(WdfInterruptAcquireLock, AcquireLock);
    HostWdfSet(WdfInterruptReleaseLock, ReleaseLock);
    HostWdfSet(WdfFdoGetDefaultChildList, DefaultChildList);
    HostWdfSet(WdfChildListUpdateChildDescriptionAsMissing, UpdateAsMissing);

    Fdo.UseSGPCCodec = TRUE;
    Fdo.GraphicsCodecConnected = TRUE;
    Fdo.GraphicsCodecAddress = 2;
    Fdo.enumeratedCodecMask = 0x0005;
    Fdo.numCodecs = 2;
    Fdo.GraphicsCodecIds.IsGraphicsCodec = TRUE;
    EjectGraphicsCodec(&Fdo);
    HOST_CHECK_MSG(Missing == 1, "the codec is reported missing %u times", Missing);
    HOST_CHECK(Held == 0 && Fdo.numCodecs == 1 && Fdo.enumeratedCodecMask == 0x0001 && !Fdo.GraphicsCodecConnected);
    EjectGraphicsCodec(&Fdo);
    HOST_CHECK_MSG(Missing == 1, "a codec that is gone is reported missing again");
    return HOST_CHECK_DONE();
}
