/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     BTHUSB sends a firmware to the Intel controllers that start in a bootloader
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/bluetooth/bthusb/intel.c"
#include <hostrt.h>

#define BOOT_ADDRESS 0x00024800

static BTHUSB_DEVICE Dev;

/* The controller */
static UCHAR Variant, FirmwareType, LimitedEvents;
static ULONG Controller, Radio;
static BOOLEAN AnswersTlv, Tlv, RejectsDownload;
static UCHAR Sent[4096], SentTypes[64];
static ULONG SentLength, SentCount, Boots, DdcRecords, DdcBytes;
static BOOLEAN DdcBeforeBoot;

/* The disk */
static UCHAR Sfi[4096], Ddc[] = {0x03, 0x28, 0x01, 0x18, 0x04, 0x29, 0x01, 0x03, 0x00};
static ULONG SfiLength;
static BOOLEAN NoSfi, NoDdc;
static char Opened[2][128];
static ULONG OpenCount;

static BTHUSB_PACKET *Event;

VOID NTAPI ExFreePoolWithTag(PVOID P, ULONG Tag) { (void)Tag; free(P); }

NTSTATUS BthUsbReadFirmware(PCWSTR Name, PUCHAR *Buffer, PULONG Length)
{
    ULONG i;
    BOOLEAN IsDdc;

    HOST_CHECK(OpenCount < 2);
    for (i = 0; Name[i] && i < sizeof(Opened[0]) - 1; i++)
        Opened[OpenCount][i] = (char)Name[i];
    Opened[OpenCount++][i] = 0;
    IsDdc = Name[i - 3] == 'd';
    if (IsDdc ? NoDdc : NoSfi)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    *Length = IsDdc ? sizeof(Ddc) : SfiLength;
    *Buffer = malloc(*Length);
    memcpy(*Buffer, IsDdc ? Ddc : Sfi, *Length);
    return STATUS_SUCCESS;
}

static VOID QueueEvent(const UCHAR *Data, ULONG Length)
{
    HOST_CHECK(Event == NULL);
    Event = calloc(1, sizeof(*Event) + Length);
    Event->Length = Length;
    memcpy(Event->Data, Data, Length);
}

PBTHUSB_PACKET BthUsbTakePacket(PBTHUSB_DEVICE Device, BTHUSB_RX_KIND Kind)
{
    BTHUSB_PACKET *Packet = Event;

    HOST_CHECK(Device == &Dev && Kind == BthUsbRxEvent);
    Event = NULL;
    return Packet;
}

static ULONG PutTlv(PUCHAR Out, UCHAR Type, UCHAR Size, ULONG Value)
{
    Out[0] = Type;
    Out[1] = Size;
    memcpy(Out + 2, &Value, Size);
    return 2 + Size;
}

NTSTATUS NTAPI BthUsbHciCommand(PVOID Context, USHORT Opcode, const UCHAR *Parameters, UCHAR ParameterLength,
                                PUCHAR Result, ULONG ResultSize, PULONG ResultLength)
{
    UCHAR Answer[255] = {0};
    ULONG Length = 1;

    HOST_CHECK(Context == &Dev);
    switch (Opcode)
    {
        case 0xfc05:
            if (Tlv || (AnswersTlv && ParameterLength))
            {
                Length += PutTlv(Answer + Length, 0x10, 4, Controller);
                Length += PutTlv(Answer + Length, 0x11, 4, Radio);
                Length += PutTlv(Answer + Length, 0x12, 4, 0x3700 | ((ULONG)Variant << 16));
                Length += PutTlv(Answer + Length, 0x1c, 1, FirmwareType == 0x23 ? 3 : 1);
                Length += PutTlv(Answer + Length, 0x2f, 1, 1);
            }
            else
            {
                const UCHAR Version[] = {0, 0x37, Variant, 0x10, FirmwareType, 0x01, 83, 7, 26, 0};
                memcpy(Answer, Version, Length = sizeof(Version));
            }
            break;
        case 0xfc0d:
            HOST_CHECK(ParameterLength == 0 && !Tlv);
            Answer[4] = 5;
            Answer[21] = LimitedEvents;
            Length = 23;
            break;
        case 0xfc09:
            HOST_CHECK(FirmwareType == 0x06 && ParameterLength >= 2);
            HOST_CHECK_MSG((ParameterLength - 1) % 4 == 0, "a fragment has %u bytes", ParameterLength - 1);
            HOST_CHECK(SentCount < sizeof(SentTypes) && SentLength + ParameterLength < sizeof(Sent));
            SentTypes[SentCount++] = Parameters[0];
            memcpy(Sent + SentLength, Parameters + 1, ParameterLength - 1);
            SentLength += ParameterLength - 1;
            if (Parameters[0] == 1 && SentLength == 640 + SfiLength - (Tlv ? 964 : 644) - (Tlv ? 320 : 0))
            {
                const UCHAR Done[] = {0xff, 5, 6, RejectsDownload, 0x09, 0xfc, 0};
                QueueEvent(Done, sizeof(Done));
            }
            break;
        case 0xfc8b:
            if (FirmwareType != 0x23) DdcBeforeBoot = TRUE;
            HOST_CHECK(Parameters[0] + 1 == ParameterLength);
            DdcRecords++;
            DdcBytes += ParameterLength;
            break;
        default:
            HOST_CHECK_MSG(FALSE, "command %04x", Opcode);
    }
    if (ResultLength)
        *ResultLength = min(Length, ResultSize);
    if (Result)
        memcpy(Result, Answer, min(Length, ResultSize));
    return STATUS_SUCCESS;
}

NTSTATUS BthUsbWrite(PBTHUSB_DEVICE Device, BTHX_HCI_PACKET_TYPE Type, const UCHAR *Data, ULONG Length, WDFREQUEST Request)
{
    const UCHAR Boot[] = {0x01, 0xfc, 8, 0, 1, 0, 1, (UCHAR)BOOT_ADDRESS, (UCHAR)(BOOT_ADDRESS >> 8), (UCHAR)(BOOT_ADDRESS >> 16), 0};
    const UCHAR Booted[] = {0xff, 7, 2, 0, 1, 0, 0, 0, 0};

    (void)Device; (void)Request;
    HOST_CHECK(Type == HciPacketCommand && Length == sizeof(Boot) && memcmp(Data, Boot, Length) == 0);
    Boots++;
    FirmwareType = 0x23;
    QueueEvent(Booted, sizeof(Booted));
    return STATUS_SUCCESS;
}

static ULONG AddRecord(ULONG Offset, USHORT Opcode, UCHAR Length)
{
    Sfi[Offset] = (UCHAR)Opcode;
    Sfi[Offset + 1] = (UCHAR)(Opcode >> 8);
    Sfi[Offset + 2] = Length;
    memset(Sfi + Offset + 3, (UCHAR)Offset, Length);
    return Offset + 3 + Length;
}

static NTSTATUS Start(void)
{
    ULONG Offset = Tlv ? 964 : 644, i, Value = BOOT_ADDRESS;

    for (i = 0; i < Offset; i++)
        Sfi[i] = (UCHAR)(i * 7);
    memcpy(Sfi, "\6\0\0", 4);
    memcpy(Sfi + 8, "\0\0\1", 4);
    if (Tlv)
    {
        memcpy(Sfi + 644, "\6\0\0", 4);
        memcpy(Sfi + 652, "\0\0\2", 4);
    }
    Offset = AddRecord(Offset, 0xfc8e, 245);  /* 248 bytes go alone */
    Offset = AddRecord(Offset, 0xfc8e, 2);    /* 5 + 3 bytes go together, as do the last 10 + 6 */
    Offset = AddRecord(Offset, 0xfc02, 0);
    Offset = AddRecord(Offset, 0xfc8e, 5);
    Offset = AddRecord(Offset, 0xfc0e, 7);
    memcpy(Sfi + Offset - 7, &Value, sizeof(Value));
    SfiLength = AddRecord(Offset, 0xfc02, 3);

    memset(&Dev, 0, sizeof(Dev));
    KeInitializeEvent(&Dev.EventArrived, SynchronizationEvent, FALSE);
    KeInitializeSpinLock(&Dev.Lock);
    Dev.IntelBootloader = TRUE;
    SentLength = SentCount = Boots = DdcRecords = DdcBytes = OpenCount = 0;
    DdcBeforeBoot = FALSE;
    free(Event);
    Event = NULL;
    memset(Opened, 0, sizeof(Opened));
    return BthUsbIntelInitialize(&Dev);
}

static void Reset(void)
{
    Variant = 0x13;
    FirmwareType = 0x06;
    LimitedEvents = 0;
    Controller = 0x01000400;
    Radio = 0x01000410;
    AnswersTlv = Tlv = RejectsDownload = NoSfi = NoDdc = FALSE;
}

static void CheckRunning(const char *Name, ULONG Records)
{
    HOST_CHECK_MSG(Boots == 1, "%s: %u boots", Name, Boots);
    HOST_CHECK_MSG(!Dev.IntelBootloader, "%s: events still come through the bulk pipe", Name);
    HOST_CHECK_MSG(DdcRecords == Records && !DdcBeforeBoot, "%s: %u configuration records", Name, DdcRecords);
}

int main(void)
{
    /* 128 bytes of header, 256 of key and 256 of signature in pieces of up to 252 bytes, then the payload */
    static const UCHAR Types[] = {0, 3, 3, 2, 2, 1, 1, 1, 1};
    static const struct { ULONG Controller, Radio; const char *Name; } Shared[] =
    {
        {0x00000400, 0x01000400, "\\ibt-0040-0140.sfi"},  /* its own */
        {0x00000400, 0x00000501, "\\ibt-0040-0041.sfi"},  /* 1050, an AX101 */
        {0x00000400, 0x01000504, "\\ibt-0040-0041.sfi"},  /* 4150 */
        {0x00000401, 0x01000202, "\\ibt-1040-1020.sfi"},  /* 2120 */
        {0x01000400, 0x00000501, "\\ibt-0140-1050.sfi"},  /* another controller */
    };
    NTSTATUS Status;
    ULONG i;

    HOST_CHECK(BthUsbIntelHasBootloader(0x8087, 0x0026));
    HOST_CHECK(BthUsbIntelHasBootloader(0x8087, 0x0033));
    HOST_CHECK(!BthUsbIntelHasBootloader(0x8087, 0x07dc));
    HOST_CHECK(!BthUsbIntelHasBootloader(0x0bda, 0x0026));

    Reset();
    Status = Start();
    HOST_CHECK_MSG(NT_SUCCESS(Status), "AX201: %08x", Status);
    HOST_CHECK_MSG(strstr(Opened[0], "\\drivers\\intel\\ibt-19-0-4.sfi") != NULL, "opened %s", Opened[0]);
    HOST_CHECK_MSG(strstr(Opened[1], "\\drivers\\intel\\ibt-19-0-4.ddc") != NULL, "opened %s", Opened[1]);
    HOST_CHECK_MSG(SentCount == sizeof(Types) && memcmp(SentTypes, Types, sizeof(Types)) == 0, "%u fragments", SentCount);
    HOST_CHECK(memcmp(Sent, Sfi, 128) == 0);
    HOST_CHECK(memcmp(Sent + 128, Sfi + 128, 256) == 0);
    HOST_CHECK(memcmp(Sent + 384, Sfi + 388, 256) == 0);
    HOST_CHECK(SentLength == 640 + SfiLength - 644 && memcmp(Sent + 640, Sfi + 644, SfiLength - 644) == 0);
    HOST_CHECK(DdcBytes == sizeof(Ddc));
    CheckRunning("AX201", 2);

    Reset();
    AnswersTlv = TRUE;
    HOST_CHECK(NT_SUCCESS(Start()) && strstr(Opened[0], "ibt-19-0-4.sfi"));
    CheckRunning("AX201 with the newer version format", 2);

    Reset();
    NoDdc = TRUE;
    HOST_CHECK(NT_SUCCESS(Start()));
    CheckRunning("no configuration file", 0);

    /* The firmware survives a restart that leaves the controller powered */
    Reset();
    FirmwareType = 0x23;
    HOST_CHECK(NT_SUCCESS(Start()));
    HOST_CHECK(!Dev.IntelBootloader && SentCount == 0 && Boots == 0 && OpenCount == 0);

    /* 8260 has the device revision of the boot parameters in its file names */
    Reset();
    Variant = 0x0b;
    HOST_CHECK(NT_SUCCESS(Start()));
    HOST_CHECK_MSG(strstr(Opened[0], "\\ibt-11-5.sfi") != NULL, "opened %s", Opened[0]);
    CheckRunning("8260", 2);

    Reset();
    Variant = 0x0b;
    LimitedEvents = 1;
    HOST_CHECK(Start() == STATUS_NOT_SUPPORTED && SentCount == 0 && Boots == 0);

    Reset();
    NoSfi = TRUE;
    HOST_CHECK(Start() == STATUS_OBJECT_NAME_NOT_FOUND && SentCount == 0 && Boots == 0);

    Reset();
    RejectsDownload = TRUE;
    HOST_CHECK(!NT_SUCCESS(Start()) && Boots == 0);

    Reset();
    Variant = 0x15;
    HOST_CHECK(Start() == STATUS_NOT_SUPPORTED && SentCount == 0);

    /* AX211 keeps the names and the ECDSA firmware that it had */
    Reset();
    Tlv = TRUE;
    Variant = 0x17;
    Status = Start();
    HOST_CHECK_MSG(NT_SUCCESS(Status), "AX211: %08x", Status);
    HOST_CHECK_MSG(strstr(Opened[0], "\\ibt-0140-0141.sfi") != NULL, "opened %s", Opened[0]);
    HOST_CHECK(SentTypes[0] == 0 && SentTypes[1] == 3 && SentTypes[2] == 2 && SentTypes[3] == 1);
    HOST_CHECK(memcmp(Sent, Sfi + 644, 320) == 0 && memcmp(Sent + 320, Sfi + 964, SfiLength - 964) == 0);
    CheckRunning("AX211", 2);

    /* Radio modules that share a firmware */
    for (i = 0; i < RTL_NUMBER_OF(Shared); i++)
    {
        Reset();
        Tlv = TRUE;
        Variant = 0x18;
        Controller = Shared[i].Controller;
        Radio = Shared[i].Radio;
        HOST_CHECK(NT_SUCCESS(Start()));
        HOST_CHECK_MSG(strstr(Opened[0], Shared[i].Name) != NULL, "%u: opened %s", i, Opened[0]);
        CheckRunning(Shared[i].Name, 2);
    }
    return HOST_CHECK_DONE();
}
