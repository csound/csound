/*
    csound_rtio.c: engine rtio

    Copyright (C) 2025 The Csound Developers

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
#include "csoundCore.h"
#include "../InOut/rt_audio_wait.h"
#include "engine_clock.h"
#include "csmodule.h"

/* dummy functions for the case when no real-time audio module is available */
static cs_double *get_dummy_rtaudio_globals(CSOUND *csound) {
  cs_double *p;

  p = (cs_double *)csound->QueryGlobalVariable(csound, "__rtaudio_null_state");
  if (p == NULL) {
    if (UNLIKELY(csound->CreateGlobalVariable(csound, "__rtaudio_null_state",
                                              sizeof(cs_double) * 4) != 0))
      csound->Die(csound, Str("rtdummy: failed to allocate globals\n"));
#ifndef __wasi__
    csound->Message(csound, Str("rtaudio: dummy module enabled\n"));
#endif
    p = (cs_double *)csound->QueryGlobalVariable(csound, "__rtaudio_null_state");
  }
  return p;
}

static void dummy_rtaudio_timer(CSOUND *csound, const cs_double *p) {
  cs_double timeWait;
  int32_t i;

  timeWait = p[0] - csound->GetRealTime(csound->csRtClock);
  i = (int32_t)(timeWait * 1000.0 + 0.5);
  if (i > 0)
    CSOUND_OUTPUT_WAIT(csound, csound->Sleep((size_t)i));
}

int32_t playopen_dummy(CSOUND *csound, const csRtAudioParams *parm) {
  cs_double *p;
  char *s;

  /* find out if the use of dummy real-time audio functions was requested, */
  /* or an unknown plugin name was specified; the latter case is an error  */
  s = (char *)csoundQueryGlobalVariable(csound, "_RTAUDIO");
  if (s != NULL && !(strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
                     strcmp(s, "NULL") == 0)) {
    if (s[0] == '\0')
      csoundErrorMsg(csound,
                     Str(" *** error: rtaudio module set to empty string\n"));
    else {
      // print_opcodedir_warning(csound);
      csoundErrorMsg(
          csound, Str(" unknown rtaudio module: '%s', using dummy module\n"), s);
    }
    // return CSOUND_ERROR;
  }
  p = get_dummy_rtaudio_globals(csound);
  csound->rtPlay_userdata = (void *)p;
  p[0] = csound->GetRealTime(csound->csRtClock);
  p[1] = 1.0 / ((cs_double)((int32_t)sizeof(cs_float) * parm->nChannels) *
                (cs_double)parm->sampleRate);
  return CSOUND_SUCCESS;
}

void rtplay_dummy(CSOUND *csound, const cs_float *outBuf, int32_t nbytes) {
  cs_double *p = (cs_double *)csound->rtPlay_userdata;
  (void)outBuf;
  p[0] += ((cs_double)nbytes * p[1]);
  dummy_rtaudio_timer(csound, p);
}

int32_t recopen_dummy(CSOUND *csound, const csRtAudioParams *parm) {
  cs_double *p;
  char *s;

  /* find out if the use of dummy real-time audio functions was requested, */
  /* or an unknown plugin name was specified; the latter case is an error  */
  s = (char *)csoundQueryGlobalVariable(csound, "_RTAUDIO");
  if (s != NULL && !(strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
                     strcmp(s, "NULL") == 0)) {
    if (s[0] == '\0')
      csoundErrorMsg(csound,
                     Str(" *** error: rtaudio module set to empty string\n"));
    else {
      // print_opcodedir_warning(csound);
      csoundErrorMsg(
          csound, Str(" unknown rtaudio module: '%s', using dummy module\n"), s);
    }
    // return CSOUND_ERROR;
  }
  p = (cs_double *)get_dummy_rtaudio_globals(csound) + 2;
  csound->rtRecord_userdata = (void *)p;
  p[0] = csound->GetRealTime(csound->csRtClock);
  p[1] = 1.0 / ((cs_double)((int32_t)sizeof(cs_float) * parm->nChannels) *
                (cs_double)parm->sampleRate);
  return CSOUND_SUCCESS;
}

int32_t rtrecord_dummy(CSOUND *csound, cs_float *inBuf, int32_t nbytes) {
  cs_double *p = (cs_double *)csound->rtRecord_userdata;

  /* for (i = 0; i < (nbytes / (int32_t) sizeof(cs_float)); i++) */
  /*   ((cs_float*) inBuf)[i] = FL(0.0); */
  memset(inBuf, 0, nbytes);

  p[0] += ((cs_double)nbytes * p[1]);
  dummy_rtaudio_timer(csound, p);

  return nbytes;
}

void rtclose_dummy(CSOUND *csound) {
  csound->rtPlay_userdata = NULL;
  csound->rtRecord_userdata = NULL;
}

int32_t audio_dev_list_dummy(CSOUND *csound, CS_AUDIODEVICE *list,
                             int32_t isOutput) {
  IGN(csound);
  IGN(list);
  IGN(isOutput);
  return 0;
}

int32_t midi_dev_list_dummy(CSOUND *csound, CS_MIDIDEVICE *list,
                            int32_t isOutput) {
  IGN(csound);
  IGN(list);
  IGN(isOutput);
  return 0;
}

void csoundSetPlayopenCallback(
    CSOUND *csound,
    int32_t (*playopen__)(CSOUND *, const csRtAudioParams *parm)) {
  csound->playopen_callback = playopen__;
}

void csoundSetRtplayCallback(CSOUND *csound,
                             void (*rtplay__)(CSOUND *, const cs_float *outBuf,
                                              int32_t nbytes)) {
  csound->rtplay_callback = rtplay__;
}

void csoundSetRecopenCallback(
    CSOUND *csound,
    int32_t (*recopen__)(CSOUND *, const csRtAudioParams *parm)) {
  csound->recopen_callback = recopen__;
}

void csoundSetRtrecordCallback(CSOUND *csound,
                               int32_t (*rtrecord__)(CSOUND *, cs_float *inBuf,
                                                     int32_t nbytes)) {
  csound->rtrecord_callback = rtrecord__;
}

void csoundSetRtcloseCallback(CSOUND *csound, void (*rtclose__)(CSOUND *)) {
  csound->rtclose_callback = rtclose__;
}

void csoundSetAudioDeviceListCallback(
    CSOUND *csound, int32_t (*audiodevlist__)(CSOUND *, CS_AUDIODEVICE *list,
                                              int32_t isOutput)) {
  csound->audio_dev_list_callback = audiodevlist__;
}

 void csoundSetMIDIDeviceListCallback(
    CSOUND *csound,
    int32_t (*mididevlist__)(CSOUND *, CS_MIDIDEVICE *list, int32_t isOutput)) {
  csound->midi_dev_list_callback = mididevlist__;
}

 int32_t csoundGetAudioDevList(CSOUND *csound, CS_AUDIODEVICE *list,
                                     int32_t isOutput) {
  if (csound->audio_dev_list_callback == NULL)
    return 0;
  return csound->audio_dev_list_callback(csound, list, isOutput);
}

 int32_t csoundGetMIDIDevList(CSOUND *csound, CS_MIDIDEVICE *list,
                                    int32_t isOutput) {
  if (csound->midi_dev_list_callback == NULL)
    return 0;
  return csound->midi_dev_list_callback(csound, list, isOutput);
}

/* dummy real time MIDI functions */
int32_t DummyMidiInOpen(CSOUND *csound, void **userData, const char *devName) {
  char *s;

  (void)devName;
  *userData = NULL;
  s = (char *)csoundQueryGlobalVariable(csound, "_RTMIDI");
  if (UNLIKELY(s == NULL || (strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
                             strcmp(s, "NULL") == 0))) {
    csoundMessage(csound, Str("!!WARNING: real time midi input disabled, "
                              "using dummy functions\n"));
    return 0;
  }
  if (s[0] == '\0')
    csoundErrorMsg(csound,
                      Str("error: -+rtmidi set to empty string\n"));
  else {
    print_opcodedir_warning(csound);
    csoundErrorMsg(csound,
                      Str("error: -+rtmidi='%s': unknown module\n"), s);
  }
  return -1;
}

/* Matches the MIDI input callback signature. */

/* NOLINTNEXTLINE(readability-non-const-parameter) */
int32_t DummyMidiRead(CSOUND *csound, void *userData, unsigned char *buf,
                      int32_t nbytes) {
  (void)csound;
  (void)userData;
  (void)buf;
  (void)nbytes;
  return 0;
}

int32_t DummyMidiOutOpen(CSOUND *csound, void **userData, const char *devName) {
  char *s;

  (void)devName;
  *userData = NULL;
  s = (char *)csoundQueryGlobalVariable(csound, "_RTMIDI");
  if (s == NULL || (strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
                    strcmp(s, "NULL") == 0)) {
    csoundMessage(csound, Str("WARNING: real time midi output disabled, "
                              "using dummy functions\n"));
    return 0;
  }
  if (s[0] == '\0')
    csoundErrorMsg(csound,
                      Str("error: -+rtmidi set to empty string\n"));
  else {
    print_opcodedir_warning(csound);
    csoundErrorMsg(csound,
                      Str("error: -+rtmidi='%s': unknown module\n"), s);
  }
  return -1;
}

int32_t DummyMidiWrite(CSOUND *csound, void *userData, const unsigned char *buf,
                       int32_t nbytes) {
  (void)csound;
  (void)userData;
  (void)buf;
  return nbytes;
}

static const char *midi_err_msg = Str_noop("Unknown MIDI error");

/**
 * Returns pointer to a string constant storing an error massage
 * for error code 'errcode'.
 */
const char *csoundExternalMidiErrorString(CSOUND *csound, int32_t errcode) {
  if (csound->midiGlobals->MidiErrorStringCallback == NULL)
    return midi_err_msg;
  return (csound->midiGlobals->MidiErrorStringCallback(errcode));
}

/* Set real time MIDI function pointers. */
 void csoundSetExternalMidiInOpenCallback(
    CSOUND *csound, int32_t (*func)(CSOUND *, void **, const char *)) {
  csound->midiGlobals->MidiInOpenCallback = func;
}

 void csoundSetExternalMidiReadCallback(CSOUND *csound,
                                              int32_t (*func)(CSOUND *, void *,
                                                              unsigned char *,
                                                              int32_t)) {
  csound->midiGlobals->MidiReadCallback = func;
}

 void csoundSetExternalMidiInCloseCallback(CSOUND *csound,
                                                 int32_t (*func)(CSOUND *,
                                                                 void *)) {
  csound->midiGlobals->MidiInCloseCallback = func;
}

 void csoundSetExternalMidiOutOpenCallback(
    CSOUND *csound, int32_t (*func)(CSOUND *, void **, const char *)) {
  csound->midiGlobals->MidiOutOpenCallback = func;
}

 void csoundSetExternalMidiWriteCallback(
    CSOUND *csound,
    int32_t (*func)(CSOUND *, void *, const unsigned char *, int32_t)) {
  csound->midiGlobals->MidiWriteCallback = func;
}

 void csoundSetExternalMidiOutCloseCallback(CSOUND *csound,
                                                  int32_t (*func)(CSOUND *,
                                                                  void *)) {
  csound->midiGlobals->MidiOutCloseCallback = func;
}

 void
csoundSetExternalMidiErrorStringCallback(CSOUND *csound,
                                         const char *(*func)(int32_t)) {
  csound->midiGlobals->MidiErrorStringCallback = func;
}

/**
 * Calling this function with a non-zero will disable all default
 * handling of sound I/O by the Csound library, allowing the host
 * application to use the spin/<spout/input/output buffers directly.
 * If 'bufSize' is greater than zero, the buffer size (-b) will be
 * set to the integer multiple of ksmps that is nearest to the value
 * specified.
 */

 void csoundSetHostImplementedAudioIO(CSOUND *csound, int32_t state,
                                            int32_t bufSize) {
  csound->enableHostImplementedAudioIO = state;
  csound->hostRequestedBufferSize = (bufSize > 0 ? bufSize : 0);
}

 void csoundSetHostImplementedMIDIIO(CSOUND *csound, int32_t state) {
  csound->enableHostImplementedMIDIIO = state;
}

 cs_double csoundGetScoreTime(CSOUND *csound) {
  cs_double curtime = engine_time_samples(csound);
  cs_double esr = csound->esr;
  return curtime / esr;
}

 void csoundSetHostAudioIO(CSOUND *csound) {
  csound->enableHostImplementedAudioIO = 1;
}

 void csoundSetHostMIDIIO(CSOUND *csound) {
  csound->enableHostImplementedMIDIIO = 1;
}

/**
 * Return pointer to user data pointer for real time audio input.
 */
void **csoundGetRtRecordUserData(CSOUND *csound) {
  return &(csound->rtRecord_userdata);
}

/**
 * Return pointer to user data pointer for real time audio output.
 */
void **csoundGetRtPlayUserData(CSOUND *csound) {
  return &(csound->rtPlay_userdata);
}


/* Loads and starts the plugins, or starts them again once they have been,
   so that the module just chosen sets its callbacks. */
static int32_t start_modules(CSOUND *csound) {
  if (!csound->default_modules_loaded)
    return csoundLoadDefaultModules(csound);
  return csoundInitModules(csound);
}

 void csoundSetRTAudioModule(CSOUND *csound, const char *module) {
  char *s;
  if ((s = csoundQueryGlobalVariable(csound, "_RTAUDIO")) != NULL)
    strNcpy(s, module, 20);
  if (UNLIKELY(s == NULL))
    return; /* Should not happen */
  if (strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
      strcmp(s, "NULL") == 0) {
    csound->Message(csound, Str("setting dummy interface\n"));
    csound->SetPlayopenCallback(csound, playopen_dummy);
    csound->SetRecopenCallback(csound, recopen_dummy);
    csound->SetRtplayCallback(csound, rtplay_dummy);
    csound->SetRtrecordCallback(csound, rtrecord_dummy);
    csound->SetRtcloseCallback(csound, rtclose_dummy);
    csound->SetAudioDeviceListCallback(csound, audio_dev_list_dummy);
    return;
  }
  /* A host may call this first: a plugin that fails to load or start ends
     the call. It returns nothing to say so, and csoundStart() starts the
     plugins again, and fails on it, even after a compile that has started
     them. */
  if (csoundCatchJump(csound, start_modules) != CSOUND_SUCCESS)
    csound->modules_loaded = 0;
}

 void csoundSetMIDIModule(CSOUND *csound, const char *module) {
  char *s;

  if ((s = csoundQueryGlobalVariable(csound, "_RTMIDI")) != NULL)
    strNcpy(s, module, 20);
  if (UNLIKELY(s == NULL))
    return; /* Should not happen */
  if (strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
      strcmp(s, "NULL") == 0) {
    csound->SetMIDIDeviceListCallback(csound, midi_dev_list_dummy);
    csound->SetExternalMidiInOpenCallback(csound, DummyMidiInOpen);
    csound->SetExternalMidiReadCallback(csound, DummyMidiRead);
    csound->SetExternalMidiInCloseCallback(csound, NULL);
    csound->SetExternalMidiOutOpenCallback(csound, DummyMidiOutOpen);
    csound->SetExternalMidiWriteCallback(csound, DummyMidiWrite);
    csound->SetExternalMidiOutCloseCallback(csound, NULL);

    return;
  }
  /* as in csoundSetRTAudioModule() */
  if (csoundCatchJump(csound, start_modules) != CSOUND_SUCCESS)
    csound->modules_loaded = 0;
}
