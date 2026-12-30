/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The HD Audio bus plays the DMA buffer from the byte its client starts at
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "drivers/wdm/audio/hdaudbus/hdaudio.cpp"
#include <hostrt.h>
#include <hostwdf.h>
#include <stdlib.h>

#define FIRST_PAGE 0x1000

static FDO_CONTEXT Fdo;
static PDO_DEVICE_DATA Pdo;
static HDAC_STREAM Stream;
static HDAC_BDLENTRY Bdl[HDA_MAX_BDL_ENTRIES];

/* No two pages follow each other in physical memory */
static ULONGLONG PhysicalPage(SIZE_T Page)
{
    return FIRST_PAGE + 2 * Page;
}

extern "C" PMDL NTAPI MmAllocatePagesForMdl(PHYSICAL_ADDRESS LowAddress, PHYSICAL_ADDRESS HighAddress, PHYSICAL_ADDRESS SkipBytes,
                                            SIZE_T TotalBytes)
{
    SIZE_T Pages = BYTES_TO_PAGES(TotalBytes);
    PMDL Mdl = (PMDL)calloc(1, sizeof(MDL) + Pages * sizeof(PFN_NUMBER));

    Mdl->ByteCount = (ULONG)(Pages * PAGE_SIZE);
    for (SIZE_T i = 0; i < Pages; i++)
        MmGetMdlPfnArray(Mdl)[i] = PhysicalPage(i);
    return Mdl;
}

static VOID NTAPI InterruptLock(PWDF_DRIVER_GLOBALS DriverGlobals, WDFINTERRUPT Interrupt)
{
}

void hdac_stream_reset(PHDAC_STREAM stream)
{
}

void hdac_stream_setup(PHDAC_STREAM stream)
{
}

static VOID CheckBuffer(ULONG Notifications, SIZE_T Requested, UINT32 Bits, UINT32 Channels)
{
    SIZE_T Size = 0, Offset = 0, Position = 0, Wrong = 0;
    ULONG Fifo, Interrupts = 0;
    BOOLEAN AtHalf = FALSE;
    PMDL Mdl = NULL;
    NTSTATUS Status;
    UCHAR Tag;

    RtlZeroMemory(&Stream, sizeof(Stream));
    RtlZeroMemory(Bdl, sizeof(Bdl));
    Pdo.FdoContext = &Fdo;
    Stream.PdoContext = &Pdo;
    Stream.bdl = Bdl;
    Stream.streamFormat.ContainerSize = (USHORT)Bits;
    Stream.streamFormat.NumberOfChannels = (USHORT)Channels;

    Status = HDA_AllocateDmaBufferWithNotification(&Pdo, &Stream, Notifications, Requested, &Mdl, &Size, &Offset, &Tag, &Fifo);
    HOST_CHECK_MSG(Status == STATUS_SUCCESS, "%zu bytes: 0x%08X", (size_t)Requested, (unsigned)Status);
    if (!NT_SUCCESS(Status))
        return;
    HOST_CHECK_MSG(Offset < PAGE_SIZE, "%zu bytes, %u notifications: the buffer starts at %zu, past the first page",
                   (size_t)Requested, Notifications, (size_t)Offset);
    HOST_CHECK_MSG(Offset + Size <= Mdl->ByteCount, "%zu bytes: the buffer ends past its pages", (size_t)Requested);
    for (ULONG i = 0; i < Stream.numBlocks; i++)
    {
        SIZE_T Byte = Offset + Position;
        ULONGLONG Address = ((ULONGLONG)Bdl[i].highAddr << 32) | Bdl[i].lowAddr;

        if (Address != PhysicalPage(Byte / PAGE_SIZE) * PAGE_SIZE + Byte % PAGE_SIZE || Byte % PAGE_SIZE + Bdl[i].len > PAGE_SIZE)
            Wrong++;
        Position += Bdl[i].len;
        if (Bdl[i].ioc)
        {
            Interrupts++;
            AtHalf = AtHalf || Position == Size / 2;
        }
    }
    HOST_CHECK_MSG(Wrong == 0, "%zu bytes, %u notifications: %zu of %u blocks are not where the client has them",
                   (size_t)Requested, Notifications, (size_t)Wrong, Stream.numBlocks);
    HOST_CHECK_MSG(Position == Size, "%zu bytes: the blocks cover %zu of %zu", (size_t)Requested, (size_t)Position, (size_t)Size);
    if (Notifications == 2)
        HOST_CHECK_MSG(Interrupts == 2 && AtHalf, "%zu bytes: %u interrupts", (size_t)Requested, Interrupts);
    free(Mdl);
}

int main()
{
    static const SIZE_T Sizes[] = { 256, 3840, 7680, 8192, 8448, 16384, 19200, 32768, 65536, 0x40000, 0x200000 };

    HostWdfSet(WdfInterruptAcquireLock, InterruptLock);
    HostWdfSet(WdfInterruptReleaseLock, InterruptLock);
    for (ULONG i = 0; i < RTL_NUMBER_OF(Sizes); i++)
    {
        for (ULONG Notifications = 1; Notifications <= 2; Notifications++)
        {
            CheckBuffer(Notifications, Sizes[i], 16, 2);
            CheckBuffer(Notifications, Sizes[i], 32, 2);
            CheckBuffer(Notifications, Sizes[i], 32, 6);
        }
    }
    return HOST_CHECK_DONE();
}
