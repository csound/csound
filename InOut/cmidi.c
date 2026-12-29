/*
  cmidi.c:

  Copyright (C) 2011 V Lazzarini

  This file is part of Csound.

  The Csound Library is free software; you can redistribute it
  and/or modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 2.1 of the License, or (at your option) any later version.

  Csound is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with Csound; if not, write to the Free Software
  Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
*/

/* Realtime MIDI using coremidi */


#include <CoreMIDI/CoreMIDI.h>
#ifndef IOS
#include <CoreAudio/HostTime.h>
#endif
#include <CoreFoundation/CoreFoundation.h>
#include "csdl.h"                               /*      CMIDI.C         */
#include "midiops.h"


/* MIDI message queue size */
#define DSIZE 4096

/* MIDI data struct */
typedef struct {
  Byte status;
  Byte data1;
  Byte data2;
  Byte port;
  Byte flag;
} MIDIdata;

/* user data for MIDI input callbacks */
typedef struct _cdata {
  MIDIdata *mdata;
  int32_t p; int32_t q;
  MIDIClientRef mclient;
  int32_t multiport;
} cdata;

/* user data for MIDI output */
typedef struct _odata {
  MIDIClientRef mclient;
  MIDIPortRef mport;
  MIDIEndpointRef *dest;
  int32_t ndest;
  int32_t multiport;
} odata;

/* used to distinguish between 1 and 2-byte messages */
static  const   int32_t     datbyts[8] = { 2, 2, 2, 2, 1, 1, 2, 0 };


/* copy the name of a CoreMIDI endpoint into a fixed-size buffer */
static void getEndpointName(MIDIEndpointRef endpoint, char *buf, size_t size)
{
  CFStringRef name = NULL;
  buf[0] = '\0';
  if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyName, &name) == noErr
      && name != NULL) {
    CFStringGetCString(name, buf, (CFIndex) size, kCFStringEncodingUTF8);
    CFRelease(name);
  }
}


/* what a device name chooses */
enum { ALL_DEVICES = -1, NO_DEVICE = -2 };

/* The number of the device `dev` names among `count` sources, or
   destinations for `output`; ALL_DEVICES for "all", 'a' and 'm', setting
   *mapped for 'm'; or NO_DEVICE, said as an error, for a name, or for a
   number past the last device. */
static int32_t chooseDevice(CSOUND *csound, const char *dev, int32_t count,
                            int32_t output, int32_t *mapped)
{
  long n = 0;
  *mapped = 0;
  if (dev != NULL && dev[0] != '\0') {
    char *end = NULL;
    if (!strcmp(dev, "all") || !strcmp(dev, "a") || !strcmp(dev, "m")) {
      *mapped = !strcmp(dev, "m");
      return ALL_DEVICES;
    }
    if (dev[0] >= '0' && dev[0] <= '9')
      n = strtol(dev, &end, 10);
    if (end == NULL || *end != '\0') {
      csound->ErrorMsg(csound, output
                       ? Str("CoreMIDI: invalid MIDI output device '%s': give "
                             "a number (>=0), 'a' for all or 'm' for port "
                             "mapped\n")
                       : Str("CoreMIDI: invalid MIDI input device '%s': give "
                             "a number (>=0), 'a' for all or 'm' for port "
                             "mapped\n"), dev);
      return NO_DEVICE;
    }
  }
  if (n >= count) {
    if (count < 1)
      csound->ErrorMsg(csound, "%s", output
                       ? Str("CoreMIDI: no MIDI output destinations available\n")
                       : Str("CoreMIDI: no MIDI input sources available\n"));
    else  /* a number, as it was given */
      csound->ErrorMsg(csound, output
                       ? Str("CoreMIDI: MIDI output device %s is out of range\n")
                       : Str("CoreMIDI: MIDI input device %s is out of range\n"),
                       dev);
    return NO_DEVICE;
  }
  return (int32_t) n;
}


/* coremidi callback, called when MIDI data is available */
static void ReadProc(const MIDIPacketList *pktlist, void *refcon, void *srcConnRefCon)
{
  cdata *data = (cdata *)refcon;
  MIDIdata *mdata = data->mdata;
  int32_t *p = &data->p;
  /* the source connection refcon holds the port number for mapping */
  int32_t port = (int32_t)(long) srcConnRefCon;
  UInt32 i;
  MIDIPacket *packet = &((MIDIPacketList *)pktlist)->packet[0];

  for (i = 0; i < pktlist->numPackets; i++) {
    UInt32 j = 0;
    while (j < packet->length) {
      Byte *curpack = &packet->data[j];
      int32_t st = (int32_t) curpack[0];
      int32_t nb;
      if (st < 0x80) {          /* stray data byte (running status) */
        j++;
        continue;
      }
      nb = datbyts[(st - 0x80) >> 4] + 1;
      if (j + (UInt32) nb > packet->length) break;
      mdata[*p].status = (Byte) st;
      mdata[*p].data1 = (nb > 1) ? curpack[1] : 0;
      mdata[*p].data2 = (nb > 2) ? curpack[2] : 0;
      mdata[*p].port = (Byte) port;
      mdata[*p].flag = 1;
      (*p)++;
      if (*p == DSIZE) *p = 0;
      j += nb;
    }
    packet = MIDIPacketNext(packet);
  }

}


static int32_t listDevices(CSOUND *csound, CS_MIDIDEVICE *list, int32_t isOutput)
{
  int32_t k, endpoints;
  MIDIEndpointRef endpoint;
  char tmp[64];
  char *drv = (char*) (csound->QueryGlobalVariable(csound, "_RTMIDI"));
  endpoints = isOutput ? (int32_t) MIDIGetNumberOfDestinations()
                       : (int32_t) MIDIGetNumberOfSources();
  if (list == NULL) return endpoints;
  for(k=0; k < endpoints; k++) {
    endpoint = isOutput ? MIDIGetDestination(k) : MIDIGetSource(k);
    getEndpointName(endpoint, list[k].device_name,
                    sizeof(list[k].device_name));
    snprintf(tmp, 64, "%d", k);
    snprintf(list[k].device_id, sizeof(list[k].device_id), "%s", tmp);
    list[k].isOutput = isOutput;
    list[k].interface_name[0] = '\0';
    list[k].midi_module[0] = '\0';
    if (drv != NULL)
      snprintf(list[k].midi_module, sizeof(list[k].midi_module), "%s", drv);
  }
  return endpoints;
}


/* csound MIDI input open callback, sets the device for input */
static int32_t MidiInDeviceOpen(CSOUND *csound, void **userData, const char *dev)
{
  int32_t k, endpoints, port = 0, mapped;
  CFStringRef cname = NULL, pname = NULL;
  CFStringEncoding defaultEncoding = CFStringGetSystemEncoding();
  MIDIClientRef mclient = (MIDIClientRef) 0;
  MIDIPortRef mport =  (MIDIPortRef) 0;
  MIDIEndpointRef endpoint;
  MIDIdata *mdata;
  OSStatus ret;
  const OPARMS *O = csound->GetOParms(csound);
  cdata *refcon;

  endpoints = (int32_t) MIDIGetNumberOfSources();
  k = chooseDevice(csound, dev, endpoints, 0, &mapped);
  if (k == NO_DEVICE)
    return -1;

  mdata = (MIDIdata *) csound->Malloc(csound, DSIZE*sizeof(MIDIdata));
  refcon = (cdata *) csound->Malloc(csound, sizeof(cdata));
  memset(mdata, 0, sizeof(MIDIdata)*DSIZE);
  refcon->mdata = mdata;
  refcon->p = 0;
  refcon->q = 0;
  refcon->multiport = 0;
  /* MIDI client */
  cname = CFStringCreateWithCString(NULL, "my client", defaultEncoding);
  ret = MIDIClientCreate(cname, NULL, NULL, &mclient);
  if (!ret){
    /* MIDI input port */
    pname = CFStringCreateWithCString(NULL, "inport", defaultEncoding);
    ret = MIDIInputPortCreate(mclient, pname, ReadProc, refcon, &mport);
    if (ret)
      csound->ErrorMsg(csound,
                       Str("CoreMIDI: could not create input port (error %d)\n"),
                       (int32_t) ret);
    else {
      /* sources, we connect to all available input sources */
      if(O->msglevel || O->odebug)
        csound->Message(csound, Str("%d MIDI sources in system\n"), endpoints);
      if (k == ALL_DEVICES) {
        /* 'm' maps each source to a separate port (16 channels each) */
        refcon->multiport = mapped;
        if(O->msglevel || O->odebug)
          csound->Message(csound, "%s",
                          mapped ? Str("receiving from all sources, "
                                       "mapped to ports\n")
                                 : Str("receiving from all sources\n"));
        for(k=0; k < endpoints; k++){
          OSStatus err;
          endpoint = MIDIGetSource(k);
          /* a source that fails does not stop the others */
          err = MIDIPortConnectSource(mport, endpoint, (void *)(long) port);
          if (err)
            csound->Warning(csound,
                            Str("CoreMIDI: could not connect MIDI input device "
                                "%d (error %d)\n"), k, (int32_t) err);
          else if(O->msglevel || O->odebug) {
            if (mapped)
              csound->Message(csound,
                              Str("device %d mapped to channels %d to %d\n"),
                              k, port*16+1, (port+1)*16);
            else {
              char name[128];
              getEndpointName(endpoint, name, sizeof(name));
              csound->Message(csound, Str("connecting midi device %d: %s\n"),
                              k, name);
            }
          }
          port++;
        }
      }
      else{
        endpoint = MIDIGetSource(k);
        ret = MIDIPortConnectSource(mport, endpoint, (void *)(long) 0);
        if (ret)
          csound->ErrorMsg(csound,
                           Str("CoreMIDI: could not connect MIDI input device "
                               "%d (error %d)\n"), k, (int32_t) ret);
        else if(O->msglevel || O->odebug) {
          char name[128];
          getEndpointName(endpoint, name, sizeof(name));
          csound->Message(csound, Str("connecting midi device %d: %s\n"), k,
                          name);
        }
      }

    }
  }
  else
    csound->ErrorMsg(csound,
                     Str("CoreMIDI: could not create MIDI client (error %d)\n"),
                     (int32_t) ret);
  if (pname) CFRelease(pname);
  if (cname) CFRelease(cname);
  if (ret) {
    if (mclient) MIDIClientDispose(mclient);  /* and its port */
    csound->Free(csound, mdata);
    csound->Free(csound, refcon);
    return -1;
  }
  refcon->mclient = mclient;
  *userData = (void*) refcon;
  /* report success */
  return 0;
}

static int32_t MidiOutDeviceOpen(CSOUND *csound, void **userData, const char *dev)
{
  int32_t k, ndest, devnum = 0, openall = 0, multiport = 0;
  CFStringRef cname = NULL, pname = NULL;
  CFStringEncoding defaultEncoding = CFStringGetSystemEncoding();
  const OPARMS *O = csound->GetOParms(csound);
  odata *data;
  OSStatus ret;

  ndest = (int32_t) MIDIGetNumberOfDestinations();
  devnum = chooseDevice(csound, dev, ndest, 1, &multiport);
  if (devnum == NO_DEVICE)
    return -1;
  openall = devnum == ALL_DEVICES;

  data = (odata *) csound->Malloc(csound, sizeof(odata));
  data->mclient = (MIDIClientRef) 0;
  data->mport = (MIDIPortRef) 0;
  data->dest = NULL;
  data->ndest = 0;
  data->multiport = 0;

  if (openall && ndest < 1) {
    if(O->msglevel || O->odebug)
      csound->Message(csound,
                      Str("CoreMIDI: no MIDI output destinations available\n"));
    *userData = (void*) data;
    return 0;
  }

  /* MIDI client and output port */
  cname = CFStringCreateWithCString(NULL, "csound out client",
                                    defaultEncoding);
  ret = MIDIClientCreate(cname, NULL, NULL, &data->mclient);
  if (!ret) {
    pname = CFStringCreateWithCString(NULL, "outport", defaultEncoding);
    ret = MIDIOutputPortCreate(data->mclient, pname, &data->mport);
  }
  if (ret) {
    csound->Message(csound, "%s", Str("CoreMIDI: could not open output port\n"));
    if (data->mclient) MIDIClientDispose(data->mclient);
    if (pname) CFRelease(pname);
    if (cname) CFRelease(cname);
    csound->Free(csound, data);
    return -1;
  }

  if (openall) {
    data->dest = (MIDIEndpointRef *)
      csound->Malloc(csound, ndest*sizeof(MIDIEndpointRef));
    for (k = 0; k < ndest; k++)
      data->dest[data->ndest++] = MIDIGetDestination(k);
    data->multiport = multiport;
    if(O->msglevel || O->odebug)
      csound->Message(csound,
                      Str("CoreMIDI: sending to all %d output destinations%s\n"),
                      data->ndest, multiport ? Str(" (port mapped)") : "");
  }
  else {
    char name[128];
    data->dest = (MIDIEndpointRef *)
      csound->Malloc(csound, sizeof(MIDIEndpointRef));
    data->dest[0] = MIDIGetDestination(devnum);
    data->ndest = 1;
    if(O->msglevel || O->odebug) {
      getEndpointName(data->dest[0], name, sizeof(name));
      csound->Message(csound, Str("selected MIDI output device %d: %s\n"),
                      devnum, name);
    }
  }

  if (pname) CFRelease(pname);
  if (cname) CFRelease(cname);
  *userData = (void*) data;
  /* report success */
  return 0;
}

/* csound MIDI read callback, called every k-cycle */
static int32_t MidiDataRead(CSOUND *csound, void *userData,
                            unsigned char *mbuf, int32_t nbytes)
{
  IGN(csound);
  cdata *data = (cdata *)userData;
  MIDIdata *mdata = data->mdata;
  int32_t *q = &data->q, st, d1, d2, port, n = 0;
  int32_t map = data->multiport ? 1 : 0;

  /* check if there is new data in circular queue */
  while (mdata[*q].flag) {
    st = (int32_t) mdata[*q].status;
    d1 = (int32_t) mdata[*q].data1;
    d2 = (int32_t) mdata[*q].data2;
    port = (int32_t) mdata[*q].port;

    if (st < 0x80) goto next;

    if (st >= 0xF0 &&
        !(st == 0xF8 || st == 0xFA || st == 0xFB ||
          st == 0xFC || st == 0xFF)) goto next;

    {
      /* status-only messages (e.g. real-time clock) carry no port byte */
      int32_t nd = datbyts[(st - 0x80) >> 4];
      int32_t len = nd + 1 + ((map && nd > 0) ? 1 : 0);

      nbytes -= len;
      if (nbytes < 0) break;

      /* write to csound midi buffer */
      n += len;
      switch (nd) {
      case 0:
        *mbuf++ = (unsigned char) st;
        break;
      case 1:
        *mbuf++ = (unsigned char) st;
        /* when mapping, a port byte (0x80 | port) follows the status */
        if (map) *mbuf++ = (unsigned char) (0x80 | port);
        *mbuf++ = (unsigned char) d1;
        break;
      case 2:
        *mbuf++ = (unsigned char) st;
        if (map) *mbuf++ = (unsigned char) (0x80 | port);
        *mbuf++ = (unsigned char) d1;
        *mbuf++ = (unsigned char) d2;
        break;
      }
    }
    /* mark as read */
  next:
    mdata[*q].flag = 0;
    (*q)++;
    if (*q==DSIZE) *q = 0;

  }

  /* return the number of bytes read */
  return n;
}

/* csound close device callback */
static int32_t MidiInDeviceClose(CSOUND *csound, void *userData)
{
  cdata * data = (cdata *)userData;
  if (data != NULL) {
    MIDIClientDispose(data->mclient);
    csound->Free(csound, data->mdata);
    csound->Free(csound, data);
  }
  return 0;
}

static int32_t MidiDataWrite(CSOUND *csound, void *userData,
                             const unsigned char *mbuf, int32_t nbytes)
{
  odata *data = (odata *)userData;
  int32_t i, pos, sent = 0, mess_port;
  UInt32 bufsize;
  /* module-level MIDI messages are at most a few bytes long, so build the
     packet list on the stack to avoid allocating on the audio thread */
  Byte stackbuf[2048];
  Byte *buf = stackbuf;
  MIDIPacketList *pktlist;
  MIDIPacket *packet;

  if (data == NULL || data->mport == (MIDIPortRef) 0 ||
      data->ndest < 1 || nbytes < 1)
    return nbytes;

  /* port of the message, used for multiport mapping */
  mess_port = csound->GetMidiOutPort(csound);

  /* build a packet list, not splitting MIDI messages across packets */
  bufsize = (UInt32) (sizeof(MIDIPacketList) + (size_t) nbytes +
                      ((size_t) nbytes / 256 + 1) * sizeof(MIDIPacket));
  if (bufsize > sizeof(stackbuf)) {
    buf = (Byte *) csound->Malloc(csound, bufsize);
    if (UNLIKELY(buf == NULL))
      return 0;
  }
  pktlist = (MIDIPacketList *) buf;
  packet = MIDIPacketListInit(pktlist);

  pos = 0;
  while (pos < nbytes) {
    int32_t len = 0, avail = nbytes - pos;
    while (len < avail && len < 256) {
      int32_t st = (int32_t) mbuf[pos + len];
      int32_t msglen = (st >= 0x80) ? datbyts[(st - 0x80) >> 4] + 1 : 1;
      if (len + msglen > 256) break;
      len += msglen;
    }
    if (len == 0) len = (avail > 256 ? 256 : avail);
    packet = MIDIPacketListAdd(pktlist, bufsize, packet, 0,
                               (ByteCount) len, (const Byte *) (mbuf + pos));
    if (UNLIKELY(packet == NULL)) {
      if (buf != stackbuf) csound->Free(csound, buf);
      return 0;
    }
    pos += len;
  }

  for (i = 0; i < data->ndest; i++) {
    OSStatus status;
    if (data->multiport && mess_port != i)
      continue;
    status = MIDISend(data->mport, data->dest[i], pktlist);
    if (UNLIKELY(status != noErr)) {
      csound->ErrorMsg(csound,
                       Str(" *** CoreMIDI: error %d sending MIDI message\n"),
                       (int32_t) status);
    } else {
      sent++;
    }
  }
  if (buf != stackbuf) csound->Free(csound, buf);

  /* return the number of bytes written, counting the message as written
     when it was sent to at least one destination; 0 if all sends failed
     (or no destination matched the message port) */
  return sent > 0 ? nbytes : 0;
}



static int32_t MidiOutDeviceClose(CSOUND *csound, void *userData)
{
  odata *data = (odata *)userData;
  if (data != NULL) {
    if (data->mport) MIDIPortDispose(data->mport);
    if (data->mclient) MIDIClientDispose(data->mclient);
    if (data->dest) csound->Free(csound, data->dest);
    csound->Free(csound, data);
  }
  return 0;
}

/* module interface functions */

 int32_t csoundModuleCreate(CSOUND *csound)
{
  /* nothing to do, report success */
  //csound->Message(csound, "%s",
  //                Str("CoreMIDI real time MIDI plugin for Csound\n"));
  IGN(csound);
  return 0;
}

 int32_t csoundModuleInit(CSOUND *csound)
{
  char    *drv;
  csound->ModuleListAdd(csound, "coremidi", "midi");
  drv = (char*) (csound->QueryGlobalVariable(csound, "_RTMIDI"));
  if (drv == NULL)
    return 0;
  if (!(strcmp(drv, "coremidi") == 0 || strcmp(drv, "CoreMidi") == 0 ||
        strcmp(drv, "CoreMIDI") == 0 || strcmp(drv, "cm") == 0))
    return 0;
  csound->DebugMsg(csound, "%s\n", Str("rtmidi: CoreMIDI module enabled\n"));
  csound->SetExternalMidiInOpenCallback(csound, MidiInDeviceOpen);
  csound->SetExternalMidiReadCallback(csound, MidiDataRead);
  csound->SetExternalMidiInCloseCallback(csound, MidiInDeviceClose);
  csound->SetExternalMidiOutOpenCallback(csound, MidiOutDeviceOpen);
  csound->SetExternalMidiWriteCallback(csound, MidiDataWrite);
  csound->SetExternalMidiOutCloseCallback(csound, MidiOutDeviceClose);
  csound->SetMIDIDeviceListCallback(csound,listDevices);
  return 0;
}

 int32_t csoundModuleInfo(void)
{
  return CSOUND_MODULE_INFO;
}
