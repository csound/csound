/*
  csound_rtaudio.h: realtime audio module functions

  Copyright (C) 1991-2024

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

#ifndef _CSOUND_RTAUDIO_
#define _CSOUND_RTAUDIO_
#ifdef __cplusplus
extern "C" {
#endif /*  __cplusplus */

  /** @defgroup AUDIOIO Audio I/O
   *
   *  @{ */

  /**
   * Real-time audio parameters structure
   */
  typedef struct {
    /** device name (NULL/empty: default) */
    char    *devName;
    /** device number (0-1023), 1024: default */
    int32_t     devNum;
    /** buffer fragment size (-b) in sample frames */
    uint32_t     bufSamp_SW;
    /** total buffer size (-B) in sample frames */
    int32_t     bufSamp_HW;
    /** number of channels */
    int32_t     nChannels;
    /** sample format (AE_SHORT etc.) */
    int32_t     sampleFormat;
    /** sample rate in Hz */
    cs_float32   sampleRate;
    /** ksmps */
    int32_t ksmps;
  } csRtAudioParams;

  typedef int32_t (*devOpenFunc)(CSOUND *, const csRtAudioParams *);
  typedef void (*audioOutFunc)(CSOUND *, const cs_float *, int32_t) ;
  typedef int32_t (*audioInFunc)(CSOUND *, cs_float *, int32_t);
  typedef int32_t (*audioDevListFunc)(CSOUND *,
                                      CS_AUDIODEVICE *, int32_t);

  PUBLIC void **csoundGetRtRecordUserData(CSOUND *);
  PUBLIC void **csoundGetRtPlayUserData(CSOUND *);
  /**
   * Sets the callback that opens real time audio output.
   * If it is NULL when output opens, the open fails.
   */
  PUBLIC void csoundSetPlayopenCallback(CSOUND *, devOpenFunc);
  /**
   * Sets the callback that writes real time audio output. It is taken
   * when output opens, and if it is NULL then, the open fails.
   */
  PUBLIC void csoundSetRtplayCallback(CSOUND *, audioOutFunc);
  /**
   * Sets the callback that opens real time audio input.
   * If it is NULL when input opens, the open fails.
   */
  PUBLIC void csoundSetRecopenCallback(CSOUND *, devOpenFunc);
  /**
   * Sets the callback that reads real time audio input. It is taken
   * when input opens, and if it is NULL then, the open fails.
   */
  PUBLIC void csoundSetRtrecordCallback(CSOUND *, audioInFunc);
  /**
   * Sets the callback that closes real time audio. With NULL, none is
   * called.
   */
  PUBLIC void csoundSetRtcloseCallback(CSOUND *, void (*)(CSOUND *));
  /**
   * Sets a function that is called to obtain a list of audio devices.
   * With NULL, no device is listed. The function returns how many devices
   * there are when its list is NULL, and otherwise how many it filled, at
   * most that many, or a negative number on an error. (See csoundGetAudioDevList())
   */
  PUBLIC void csoundSetAudioDeviceListCallback(CSOUND *csound, audioDevListFunc);

  /**
   * Calling this function after csoundCreate()
   * and before the start of performance will disable all default
   * handling of sound I/O by the Csound library via its audio backend module.
   * Host application should in this case use the spin/spout buffers directly.
   */
  PUBLIC void csoundSetHostAudioIO(CSOUND *);

  /**
   * Renders realtime output while applying a linear fade over the specified
   * number of sample frames. Call this from the thread that owns performance,
   * after requesting an orderly stop and before destroying the Csound instance.
   * This function advances performance while rendering the fade and is not
   * safe to call concurrently with csoundPerform() or csoundPerformKsmps().
   */
  PUBLIC int32_t csoundPerformOutputFade(CSOUND *, uint32_t frames);

  /**
   *  Sets the current RT audio module. This loads the plugins if they are
   *  not loaded yet, and starts them again if they are. If a plugin fails
   *  to load or start, this returns, and a later csoundStart() fails on it.
   */
  PUBLIC void csoundSetRTAudioModule(CSOUND *csound, const char *module);

  /** @}*/


#ifdef __cplusplus
}
#endif /*  __cplusplus */
#endif // _CSOUND_RTAUDIO_
