/*
  coremidi_server.h:

  Keeps macOS's MIDIServer running while the CoreMIDI tests use it.

  macOS stops MIDIServer a few seconds after its last client leaves. A
  process whose first CoreMIDI call meets a server that is stopping gets
  error -304 from it, and from every later call: neither trying again nor
  MIDIRestart() helps, though a new process works. So another process makes
  the first call, and holds the server for this one.
*/

#ifndef CSOUND_TEST_COREMIDI_SERVER_H
#define CSOUND_TEST_COREMIDI_SERVER_H

#include <cstdio>

/* True if MIDIServer is running and stays until this process ends. Call it
   before any CoreMIDI function. */
inline bool holdMidiServer() {
  static const bool held = [] {
    /* A holder can itself meet the stopping server. It then exits, and the
       next one starts a new server. */
    for (int i = 0; i < 3; i++) {
      FILE *holder = popen("exec '" CSOUND_TEST_COREMIDI_HOLDER "'", "r+");
      if (holder == nullptr)
        return false;
      if (fgetc(holder) == '+')
        return true;  /* left open: it ends when this process does */
      pclose(holder);
    }
    return false;
  }();
  return held;
}

#endif
