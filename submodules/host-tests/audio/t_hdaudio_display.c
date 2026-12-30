/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A display codec keeps playing on a monitor whose port the graphics hardware reset
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "hdacodec.c"

#define AFG 1
#define FIRST_CONVERTER 2
#define CONVERTERS 2
#define FIRST_PORT 4
#define PORTS 3
#define NODES 8
#define TAG 5
#define SET_STREAM 0x706
#define SET_TRANSMIT 0x732

static struct
{
    unsigned select, power, control, transmit, stream, connected;
} Node[NODES];
static unsigned Failures, SelectWrites;

#define CHECK(Condition, ...) do { if (!(Condition)) { Failures++; printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

void *HdaHostAllocate(size_t Size) { return (malloc)(Size); }
void HdaHostFree(void *Address) { (free)(Address); }
void HdaHostStall(unsigned Microseconds) { }
int HdaHostVPrint(const char *Format, va_list Arguments) { return 0; }
int HdaHostVFormat(char *Buffer, size_t Size, const char *Format, va_list Arguments) { return vsnprintf(Buffer, Size, Format, Arguments); }
void HdaHostPanic(const char *Message) { printf("panic: %s\n", Message); exit(1); }

static uint32_t Parameter(unsigned node, unsigned id)
{
    int port = node >= FIRST_PORT && node < FIRST_PORT + PORTS;
    int converter = node >= FIRST_CONVERTER && node < FIRST_CONVERTER + CONVERTERS;

    switch (id)
    {
    case HDA_PARAM_SUB_NODE_COUNT:
        return node == 0 ? AFG << 16 | 1 : node == AFG ? FIRST_CONVERTER << 16 | (CONVERTERS + PORTS) : 0;
    case HDA_PARAM_FCT_GRP_TYPE:
        return node == AFG ? 1 : 0;
    case HDA_PARAM_AUDIO_WIDGET_CAP:
        /* Digital, stereo; a converter with its own format, a port with a connection list and events */
        return converter ? 0x00000211 : port ? 0x00400381 : HDA_INVALID;
    case HDA_PARAM_SUPP_PCM_SIZE_RATE:
        return 1 << 17 | 1 << 6;
    case HDA_PARAM_SUPP_STREAM_FORMATS:
        return 1;
    case HDA_PARAM_PIN_CAP:
        /* HDMI output that detects a monitor */
        return port ? 0x00000094 : 0;
    case HDA_PARAM_CONN_LIST_LENGTH:
        return port ? CONVERTERS : 0;
    }
    return 0;
}

static uint32_t Command(void *Context, uint32_t Verb)
{
    unsigned node = (Verb >> 20) & 0xff, verb = (Verb >> 8) & 0xfff, payload = Verb & 0xff;

    if (node >= NODES)
        return HDA_INVALID;
    switch (verb)
    {
    case 0xf00: return Parameter(node, payload);
    case 0xf01: return Node[node].select;
    case 0x701: Node[node].select = payload; SelectWrites++; return 0;
    case 0xf02: return payload == 0 ? FIRST_CONVERTER | (FIRST_CONVERTER + 1) << 8 : 0;
    case 0xf05: return Node[node].power | Node[node].power << 4;
    case 0x705: Node[node].power = payload; return 0;
    case 0xf07: return Node[node].control;
    case 0x707: Node[node].control = payload; return 0;
    case SET_STREAM: Node[node].stream = payload; return 0;
    case SET_TRANSMIT: Node[node].transmit = payload; return 0;
    case 0xf09: return Node[node].connected ? 0xc0000000 : 0;
    case 0xf1c: return 0x18560010;
    case 0xf2e: return 8;
    case 0xf2f: return 0x80000000 | (payload == 0 ? 0x10 : payload == 7 ? 0x01 : 0);
    }
    return 0;
}

static int UnsolAlloc(void *Context) { return TAG; }
static void UnsolFree(void *Context, int Tag) { }
static void Schedule(void *Context, struct callout *Callout, unsigned Milliseconds) { }
static void Cancel(void *Context, struct callout *Callout) { }

/* What the hardware does to a port whose monitor moves to another pipe */
static void ResetPort(unsigned port)
{
    Node[port].select = 0;
    Node[port].transmit = 0;
    Node[port].control = 0;
}

int main(void)
{
    static const HDACODEC_HOST Host = { NULL, Command, UnsolAlloc, UnsolFree, Schedule, Cancel };
    static const HDACODEC_IDENTITY Identity = { 2, AFG, 0x8086, 0x281c, 0, 0, 0x80860101, 1 };
    const unsigned first = FIRST_PORT, second = FIRST_PORT + 1;
    unsigned i, control, transmit, writes;
    HDACODEC *codec;
    int error;

    Node[first].connected = Node[second].connected = 1;
    error = HdaCodecAttach(&Host, &Identity, &codec);
    if (error != 0)
    {
        printf("attach returns %d\n", error);
        return 1;
    }
    CHECK(HdaCodecEndpointCount(codec) == CONVERTERS, "%u endpoints", HdaCodecEndpointCount(codec));
    CHECK(Node[first].select == 0 && Node[second].select == 1, "the ports use converters %u and %u", Node[first].select, Node[second].select);
    for (i = 0; i < CONVERTERS; i++)
    {
        error = HdaCodecStreamStart(codec, i, i + 1, 48000, 16, 2, 0);
        CHECK(error == 0, "stream %u returns %d", i, error);
    }
    control = Node[second].control;
    transmit = Node[second].transmit;
    CHECK(control != 0 && transmit != 0, "the second port does not play: control 0x%x, infoframe 0x%x", control, transmit);

    /* The first monitor leaves and the second one, which stays connected, moves to its pipe */
    Node[first].connected = 0;
    ResetPort(first);
    ResetPort(second);
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[second].select == 1, "the second port takes converter %u", Node[second].select);
    CHECK(Node[second].control == control, "the second port has control 0x%x, expected 0x%x", Node[second].control, control);
    CHECK(Node[second].transmit == transmit, "the second port sends infoframes 0x%x, expected 0x%x", Node[second].transmit, transmit);
    CHECK(Node[FIRST_CONVERTER + 1].stream == 2 << 4, "the second converter plays 0x%x", Node[FIRST_CONVERTER + 1].stream);

    /* The first monitor returns, and the second one moves back */
    Node[first].connected = 1;
    ResetPort(second);
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[first].select == 0 && Node[second].select == 1, "the ports use converters %u and %u after the return",
          Node[first].select, Node[second].select);
    CHECK(Node[first].transmit == transmit && Node[second].transmit == transmit, "infoframes 0x%x and 0x%x after the return",
          Node[first].transmit, Node[second].transmit);

    /* The first monitor leaves, and the mode set that follows disconnects the second one for a moment */
    Node[first].connected = Node[second].connected = 0;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    Node[second].connected = 1;
    ResetPort(second);
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[second].select == 1, "the second monitor moves to converter %u", Node[second].select);
    CHECK(Node[second].transmit == transmit, "the second port sends infoframes 0x%x after its return", Node[second].transmit);
    Node[first].connected = 1;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[first].select == 0 && Node[second].select == 1, "the ports use converters %u and %u after both returned",
          Node[first].select, Node[second].select);
    /* With the first one gone for good, another port gets its converter */
    Node[first].connected = 0;
    Node[FIRST_PORT + 2].connected = 1;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[FIRST_PORT + 2].select == 0 && Node[second].select == 1, "the third port uses converter %u", Node[FIRST_PORT + 2].select);
    Node[FIRST_PORT + 2].connected = 0;
    Node[first].connected = 1;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);

    /* A stopped endpoint gets its converter back as well, but nothing starts to play */
    HdaCodecStreamStop(codec, 1);
    ResetPort(second);
    writes = SelectWrites;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[second].select == 1 && SelectWrites != writes, "a silent port is not set up again");
    CHECK(Node[FIRST_CONVERTER + 1].stream == 0, "a stopped converter plays 0x%x", Node[FIRST_CONVERTER + 1].stream);

    HdaCodecDetach(codec);

    /* A monitor that returns keeps its converter although the one on the port before it is new */
    Node[first].connected = 0;
    CHECK(HdaCodecAttach(&Host, &Identity, &codec) == 0, "the second attach fails");
    CHECK(Node[second].select == 0, "the only monitor uses converter %u", Node[second].select);
    Node[second].connected = 0;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    Node[first].connected = Node[second].connected = 1;
    HdaCodecUnsolicited(codec, (uint32_t)TAG << 26);
    CHECK(Node[first].select == 1 && Node[second].select == 0, "the ports use converters %u and %u after a return beside a new monitor",
          Node[first].select, Node[second].select);
    HdaCodecDetach(codec);
    printf("%u failures\n", Failures);
    return Failures != 0;
}
