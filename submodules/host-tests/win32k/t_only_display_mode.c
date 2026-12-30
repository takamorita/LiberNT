/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The only display goes back to its mode when its monitor returns
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <ntifs.h>
#include "subsystems/win/win32k/user/ntuser/display.c"
#include <hostrt.h>
#include "win32k_displays.h"

PPDEVOBJ gppdevDetached;
BOOLEAN gbConsoleSession = TRUE;
BOOLEAN EngpIsDisconnectedGraphicsDevice(PGRAPHICS_DEVICE pGraphicsDevice) { return FALSE; }
VOID NTAPI EngpReleaseDisconnectedGraphicsDevice(VOID) { }

/* The driver announces a change and shows this mode */
static VOID Announce(BOOL Gone, ULONG Width, ULONG Height)
{
    ULONG Turns;

    Lost[0] = Gone;
    DriverModes[0].VisScreenWidth = Width;
    DriverModes[0].VisScreenHeight = Height;
    InterlockedExchange(&Devices[0].lMonitorEvent, 1);
    UserQueueDisplayConfigurationUpdate();
    for (Turns = 0; gUserDisplayConfigurationPending != 0 && Turns < 5; Turns++)
        co_UserProcessDisplayConfigurationUpdate();
    HOST_CHECK(gUserDisplayConfigurationPending == 0);
}

static VOID Check(const char *Case, ULONG Width, ULONG Height, ULONG Frequency)
{
    const DEVMODEW *Mode = gpmdev->ppdevGlobal->pdmwDev;

    HOST_CHECK_MSG(Mode->dmPelsWidth == Width && Mode->dmPelsHeight == Height && Mode->dmDisplayFrequency == Frequency,
                   "%s: %ux%u at %u Hz", Case, (ULONG)Mode->dmPelsWidth, (ULONG)Mode->dmPelsHeight, (ULONG)Mode->dmDisplayFrequency);
    CheckNothingHeld();
}

static VOID Start(VOID)
{
    StartDesktop(1);
    Check("the start", 1920, 1080, 60);
}

static LONG Choose(ULONG Width, ULONG Height)
{
    UNICODE_STRING Name;
    DEVMODEW Mode;

    RtlZeroMemory(&Mode, sizeof(Mode));
    Mode.dmSize = sizeof(Mode);
    Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    Mode.dmPelsWidth = Width;
    Mode.dmPelsHeight = Height;
    RtlInitUnicodeString(&Name, Devices[0].szWinDeviceName);
    return UserChangeDisplaySettings(&Name, &Mode, 0, NULL);
}

int main(void)
{
    ULONG Round, Count;

    AddMode(0, 1920, 1080);
    AddMode(0, 1280, 720);
    AddMode(0, 1024, 768);

    Start();
    for (Round = 0; Round < 3; Round++)
    {
        Announce(TRUE, 1920, 1080);
        Announce(FALSE, 1024, 768);
        Check("the monitor returns", 1920, 1080, 60);
        HOST_CHECK(Devices[0].sizlUnplugged.cx == 0 && Devices[0].lMonitorEvent == 0);
    }

    /* The driver leaves the mode already when the monitor goes; no source can be enabled without one */
    Announce(TRUE, 1024, 768);
    Announce(TRUE, 1024, 768);
    Announce(FALSE, 1024, 768);
    Check("the mode changed without a monitor", 1920, 1080, 60);

    /* A mode the driver could set without a monitor is not the one to return to */
    SetMode(&GlobalPdev, &Modes[0][2]);
    Devices[0].sizlUnplugged.cx = 1920;
    Devices[0].sizlUnplugged.cy = 1080;
    Devices[0].ulUnpluggedFrequency = 60;
    Announce(TRUE, 1024, 768);
    Announce(FALSE, 1024, 768);
    Check("the driver set a mode without a monitor", 1920, 1080, 60);

    /* The session of a seat learns of the return without an event for its device, and the driver still needs the mode again */
    Lost[0] = TRUE;
    UserQueueDisplayConfigurationUpdate();
    co_UserProcessDisplayConfigurationUpdate();
    HOST_CHECK(Devices[0].sizlUnplugged.cx == 1920 && Devices[0].lMonitorEvent == 0);
    Lost[0] = FALSE;
    DriverModes[0].VisScreenWidth = 1024;
    DriverModes[0].VisScreenHeight = 768;
    Count = ModeSets;
    UserQueueDisplayConfigurationUpdate();
    co_UserProcessDisplayConfigurationUpdate();
    Check("the monitor returns without an event", 1920, 1080, 60);
    HOST_CHECK(ModeSets == Count + 1 && Devices[0].sizlUnplugged.cx == 0);

    /* After the return the display follows its driver again, as in a window of a virtual machine */
    Announce(FALSE, 1280, 720);
    Check("the driver changes the mode later", 1280, 720, 60);
    Announce(FALSE, 1920, 1080);
    Check("the driver changes the mode back", 1920, 1080, 60);

    /* Another monitor */
    Announce(TRUE, 1920, 1080);
    Modes[0][0].dmPelsWidth = 1600;
    Announce(FALSE, 1024, 768);
    Check("the new monitor does not list the mode", 1024, 768, 60);
    HOST_CHECK(Devices[0].sizlUnplugged.cx == 0);
    Modes[0][0].dmPelsWidth = 1920;

    Start();
    Announce(TRUE, 1920, 1080);
    Modes[0][0].dmDisplayFrequency = 50;
    Announce(FALSE, 1024, 768);
    Check("the new monitor lists another frequency", 1920, 1080, 50);
    Modes[0][0].dmDisplayFrequency = 60;

    /* The monitor lists nothing at first */
    Start();
    Announce(TRUE, 1920, 1080);
    Count = Devices[0].cDevModes;
    Devices[0].cDevModes = 0;
    Announce(FALSE, 1024, 768);
    Check("the monitor lists no modes", 1920, 1080, 60);
    Devices[0].cDevModes = Count;

    /* The event is kept until a mode could be set */
    Start();
    Announce(TRUE, 1920, 1080);
    FailSwitch = TRUE;
    Announce(FALSE, 1024, 768);
    HOST_CHECK(Devices[0].lMonitorEvent != 0 && Devices[0].sizlUnplugged.cx == 1920);
    FailSwitch = FALSE;
    UserQueueDisplayConfigurationUpdate();
    co_UserProcessDisplayConfigurationUpdate();
    Check("the mode is set with the next update", 1920, 1080, 60);
    HOST_CHECK(Devices[0].lMonitorEvent == 0 && Devices[0].sizlUnplugged.cx == 0);

    /* A program chooses another mode while the monitor is away; Lost makes every mode set fail, so only the choice sees one */
    Start();
    Announce(TRUE, 1920, 1080);
    Lost[0] = FALSE;
    HOST_CHECK(Choose(1280, 720) == DISP_CHANGE_SUCCESSFUL);
    HOST_CHECK(Devices[0].sizlUnplugged.cx == 0);
    Announce(TRUE, 1280, 720);
    Announce(FALSE, 1024, 768);
    Check("a mode chosen without a monitor", 1280, 720, 60);
    return HOST_CHECK_DONE();
}
