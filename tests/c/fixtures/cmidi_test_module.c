/*
  cmidi_test_module.c:

  InOut/cmidi.c compiled against stand-in CoreMIDI functions, so that a
  test can make each step of opening MIDI input fail. The stand-ins offer
  three sources. csound_test_cmidi_fail names the step that fails, with
  error -304; a failing connection is that of source 1 alone, the middle
  one. csound_test_cmidi_clients counts the clients not yet disposed of,
  and csound_test_cmidi_ports has the port each source is connected with,
  or -1.
*/

#include <CoreMIDI/CoreMIDI.h>
#include <stdint.h>

int csound_test_cmidi_fail = 0;  /* 1 client, 2 port, 3 connection */
int csound_test_cmidi_clients = 0;
int csound_test_cmidi_ports[3] = {-1, -1, -1};

static ItemCount test_sources(void) { return 3; }
static MIDIEndpointRef test_source(ItemCount n)
{
    return (MIDIEndpointRef) (n + 1);
}
static OSStatus test_client_create(CFStringRef name, MIDINotifyProc proc,
                                   void *refcon, MIDIClientRef *client)
{
    (void) name; (void) proc; (void) refcon;
    if (csound_test_cmidi_fail == 1) return -304;
    csound_test_cmidi_clients++;
    *client = 1;
    return noErr;
}
static OSStatus test_client_dispose(MIDIClientRef client)
{
    (void) client;
    csound_test_cmidi_clients--;
    return noErr;
}
static OSStatus test_port_create(MIDIClientRef client, CFStringRef name,
                                 MIDIReadProc proc, void *refcon,
                                 MIDIPortRef *port)
{
    (void) client; (void) name; (void) proc; (void) refcon;
    if (csound_test_cmidi_fail == 2) return -304;
    *port = 1;
    return noErr;
}
static OSStatus test_connect(MIDIPortRef port, MIDIEndpointRef source,
                             void *refcon)
{
    (void) port;
    if (csound_test_cmidi_fail == 3 && source == 2) return -304;
    csound_test_cmidi_ports[source - 1] = (int) (intptr_t) refcon;
    return noErr;
}
static OSStatus test_name(MIDIObjectRef object, CFStringRef property,
                          CFStringRef *name)
{
    (void) object; (void) property; (void) name;
    return -304;
}

#define MIDIGetNumberOfSources test_sources
#define MIDIGetSource test_source
#define MIDIClientCreate test_client_create
#define MIDIClientDispose test_client_dispose
#define MIDIInputPortCreate test_port_create
#define MIDIPortConnectSource test_connect
#define MIDIObjectGetStringProperty test_name
/* libcsound defines these too */
#define csoundModuleCreate csound_test_cmidi_module_create
#define csoundModuleInit csound_test_cmidi_module_init
#define csoundModuleInfo csound_test_cmidi_module_info
#include "../../../InOut/cmidi.c"

int32_t csound_test_cmidi_open_input(CSOUND *csound, void **data,
                                     const char *dev)
{
    return MidiInDeviceOpen(csound, data, dev);
}
int32_t csound_test_cmidi_close_input(CSOUND *csound, void *data)
{
    return MidiInDeviceClose(csound, data);
}
