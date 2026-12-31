/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A further output whose monitor's own size the miniport does not offer gets the largest one that fits it
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/directx/dxgkrnl/display.c"
#include <hostrt.h>

#define TARGET 4144

static DXGKP_VIDPN_TARGET_MODESET Set;
static PDXGKP_VIDPN_TARGET_MODESET Sets[1] = { &Set };
static DXGKP_VIDPN VidPn;
static D3DKMDT_VIDEO_SIGNAL_INFO OwnTiming;
static BOOLEAN MonitorKnown;

ULONG DxgkVidPnTargetIndexFromId(PDXGKP_VIDPN v, D3DDDI_VIDEO_PRESENT_TARGET_ID Id) { return Id == TARGET ? 0 : MAXULONG; }

CONST D3DKMDT_VIDEO_SIGNAL_INFO *
DxgkVidPnQueryTargetMonitorPreferredTiming(PDXGKP_VIDPN v, D3DDDI_VIDEO_PRESENT_TARGET_ID Id)
{
    return MonitorKnown ? &OwnTiming : NULL;
}

static VOID
Offer(UINT Width, UINT Height, UINT Hz, BOOLEAN Preferred)
{
    D3DKMDT_VIDPN_TARGET_MODE *Mode = &Set.Modes[Set.NumModes];

    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Id = (UINT)Set.NumModes++;
    Mode->VideoSignalInfo.ActiveSize.cx = Width;
    Mode->VideoSignalInfo.ActiveSize.cy = Height;
    Mode->VideoSignalInfo.VSyncFreq.Numerator = Hz;
    Mode->VideoSignalInfo.VSyncFreq.Denominator = 1;
    Mode->VideoSignalInfo.ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    Mode->Preference = Preferred ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
}

static VOID
OfferUsual(VOID)
{
    Set.NumModes = 0;
    Offer(640, 480, 60, FALSE);
    Offer(1024, 768, 60, FALSE);
    Offer(1920, 1080, 50, FALSE);
    Offer(1920, 1080, 60, FALSE);
    Offer(1280, 720, 60, FALSE);
    Offer(2560, 1440, 60, FALSE);
}

static VOID
Expect(UINT Width, UINT Height, UINT Hz)
{
    UINT GotWidth, GotHeight;

    HOST_CHECK(DxgkpPinExtraPathTargetMode(&VidPn, TARGET, 0, 0, NULL, &GotWidth, &GotHeight));
    HOST_CHECK_MSG(GotWidth == Width && GotHeight == Height, "%ux%u instead of %ux%u", GotWidth, GotHeight, Width, Height);
    HOST_CHECK(Set.Modes[Set.PinnedModeId].VideoSignalInfo.VSyncFreq.Numerator == Hz);
}

int
main(void)
{
    VidPn.TargetModeSets = Sets;
    OwnTiming.ActiveSize.cx = 1920;
    OwnTiming.ActiveSize.cy = 1280;
    OwnTiming.VSyncFreq.Numerator = 60;
    OwnTiming.VSyncFreq.Denominator = 1;
    MonitorKnown = TRUE;

    /* 1920x1280 is not offered: the full-width timing, at 60 Hz, and nothing larger than the monitor */
    OfferUsual();
    Expect(1920, 1080, 60);

    /* The monitor's own size and a timing the miniport prefers come first */
    Offer(1920, 1280, 60, FALSE);
    Expect(1920, 1280, 60);
    Offer(1280, 1024, 60, TRUE);
    Expect(1280, 1024, 60);

    /* Nothing fits the monitor, or nothing is known of it: as before */
    OfferUsual();
    OwnTiming.ActiveSize.cx = 320;
    OwnTiming.ActiveSize.cy = 200;
    Expect(1024, 768, 60);
    MonitorKnown = FALSE;
    Expect(1024, 768, 60);
    return HOST_CHECK_DONE();
}
