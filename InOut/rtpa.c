/*
  rtpa.c:

  Copyright (C) 2004, 2005 John ffitch, Istvan Varga,
  Michael Gogins, Victor Lazzarini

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

/*                                              RTPA.C for PortAudio    */

#if defined(_WIN32) && defined(_MSC_VER)
#include <windows.h>
#endif
#include "csdl.h"
#include "rt_audio_wait.h"
#include "rt_audio_fade.h"
#if !defined(WIN32)
#include "soundio.h"
#endif
#include <portaudio.h>

#define PA_BL_COREAUDIO_CLOSE_SILENCE_MS 450

typedef struct PaAlsaStreamInfo {
  unsigned long   size;
  PaHostApiTypeId hostApiType;
  unsigned long   version;
  const char      *deviceString;
} PaAlsaStreamInfo;

typedef struct devparams_ {
  PaStream    *handle;        /* stream handle                    */
  cs_float32       *buf;           /* sample conversion buffer         */
  int32_t      bufSamples;    /* buffer size in samples           */
  int32_t      sampleRate;    /* stream sample rate               */
  int32_t      isCoreAudio;       /* CoreAudio needs a longer tail  */
  int32_t      nchns;         /* number of channels               */
} DEVPARAMS;

typedef struct PA_BLOCKING_STREAM_ {
  CSOUND      *csound;
  PaStream    *paStream;
  int32_t         mode;                   /* 1: rec, 2: play, 3: full-duplex  */
  int32_t         inBufSamples;
  int32_t         outBufSamples;
  int32_t         currentInputIndex;
  int32_t         currentOutputIndex;
  cs_float       *inputBuffer;
  cs_float       *outputBuffer;
  csRtAudioParams inParm;
  csRtAudioParams outParm;
  PaStreamParameters inputPaParameters;
  PaStreamParameters outputPaParameters;
#ifdef WIN32
  int32_t         paused;                 /* VL: to allow for smooth pausing  */
#endif
  int32_t  complete;
  RT_AUDIO_FADE closeFade;
  int32_t  ksmps;
  void *incb;
  void *outcb;
} PA_BLOCKING_STREAM;

static int32_t pa_PrintErrMsg(CSOUND *csound, const char *fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  csound->ErrMsgV(csound, Str(" *** PortAudio: error: "), fmt, args);
  va_end(args);
  return -1;
}

static int32_t init_portaudio(CSOUND *csound)
{
  char  *s;
  int32_t   err;
  /* initialise PortAudio */
  if (!csound->QueryGlobalVariable(csound, "::PortAudio::NeedsTerminate")) {
    if (csound->CreateGlobalVariable(csound,
                                     "::PortAudio::NeedsTerminate", 1) != 0)
      return -1;
    err = (int32_t) Pa_Initialize();
    if (UNLIKELY(err != (int32_t) paNoError)) {
      return pa_PrintErrMsg(csound, "%d: %s\n",
                            err, Pa_GetErrorText((PaError) err));
    }
    /* print PortAudio version */
    {
      if ((s = (char*) Pa_GetVersionText()) != NULL)
        csound->ErrorMsg(csound, "%s\n", s);
    }
  }
  return 0;
}

/* list available input or output devices; returns the number of devices */
int32_t list_devices(CSOUND *csound, CS_AUDIODEVICE *list, int32_t isOutput){
  PaDeviceInfo  *dev_info;
  PaHostApiInfo *api_info;
  int32_t           i, j, ndev;
  char          tmp[256], *s;

  if (init_portaudio(csound) != 0)
    return 0;

  if ((s = (char*) csound->QueryGlobalVariable(csound, "_RTAUDIO")) == NULL)
    return 0;

  ndev = (int32_t) Pa_GetDeviceCount();
  for (i = j = 0; i < ndev; i++) {
    dev_info = (PaDeviceInfo*) Pa_GetDeviceInfo((PaDeviceIndex) i);
    if ((isOutput && dev_info->maxOutputChannels > 0) ||
        (!isOutput && dev_info->maxInputChannels > 0))
      j++;
  }
  if (!j) return 0;
  if(list!=NULL) {
    for (i = j = 0; i < ndev; i++) {
      dev_info = (PaDeviceInfo*) Pa_GetDeviceInfo((PaDeviceIndex) i);
      api_info = (PaHostApiInfo*) Pa_GetHostApiInfo(dev_info->hostApi);
      if ((isOutput && dev_info->maxOutputChannels > 0) ||
          (!isOutput && dev_info->maxInputChannels > 0)) {
        //strncpy(list[j].device_name, dev_info->name, 63);
        snprintf(list[j].device_name, sizeof(list[j].device_name)-1, "%s [%s, %d in, %d out]",
                 dev_info->name, api_info->name, dev_info->maxInputChannels,
                 dev_info->maxOutputChannels);
        if (isOutput) {
          snprintf(tmp, 256, "dac%d", j);
        } else {
          snprintf(tmp, 256, "adc%d", j);
        }
        strncpy(list[j].device_id, tmp, sizeof(list[j].device_id)-1);
        list[j].device_id[sizeof(list[j].device_id)-1]='\0';

        strncpy(list[j].rt_module, s, sizeof(list[j].rt_module)-1);
        list[j].rt_module[sizeof(list[j].rt_module)-1]='\0';

        list[j].max_nchnls =
          isOutput ?  dev_info->maxOutputChannels : dev_info->maxInputChannels;
        list[j].isOutput = isOutput;
        j++;
      }
    }
  }
  return j;
}


static int32_t list_portaudio_devices(CSOUND *csound,
                                      int32_t print_list, int32_t play)
{
  int32_t i,n = list_devices(csound, NULL, play);
  IGN(print_list);
  CS_AUDIODEVICE *devs =
    (CS_AUDIODEVICE *) csound->Malloc(csound, n*sizeof(CS_AUDIODEVICE));
  list_devices(csound, devs, play);
  {
    for(i=0; i < n; i++)
      csound->ErrorMsg(csound, " %3d: %s (%s)\n",
                       i, devs[i].device_id, devs[i].device_name);

  }
  csound->Free(csound, devs);
  return n;
}

static void DAC_channels(CSOUND *csound, int32_t chans){
  int32_t *dachans = (int32_t *) csound->QueryGlobalVariable(csound, "_DAC_CHANNELS_");
  if (dachans == NULL) {
    if (csound->CreateGlobalVariable(csound, "_DAC_CHANNELS_",
                                     sizeof(int32_t)) != 0)
      return;
    dachans = (int32_t *) csound->QueryGlobalVariable(csound, "_DAC_CHANNELS_");
    *dachans = chans;
  }
}

static void ADC_channels(CSOUND *csound, int32_t chans){
  int32_t *dachans = (int32_t *) csound->QueryGlobalVariable(csound, "_ADC_CHANNELS_");
  if (dachans == NULL) {
    if (csound->CreateGlobalVariable(csound, "_ADC_CHANNELS_",
                                     sizeof(int32_t)) != 0)
      return;
    dachans = (int32_t *) csound->QueryGlobalVariable(csound, "_ADC_CHANNELS_");
    *dachans = chans;
  }
}

/* select PortAudio device; returns the actual device number */
static int32_t select_portaudio_device(CSOUND *csound, int32_t devNum, int32_t play)
{
  PaDeviceInfo  *dev_info;
  int32_t           i, j, maxNum;

  maxNum = list_portaudio_devices(csound, 1, play) - 1;
  if (maxNum < 0)
    return -1;
  if (devNum == 1024) {
    if (play)
      devNum = (int32_t) Pa_GetDefaultOutputDevice();
    else
      devNum = (int32_t) Pa_GetDefaultInputDevice();
  }
  else {
    if (devNum < 0 || devNum > maxNum) {
      /* listPortAudioDevices_blocking(csound, 1, play); */
      pa_PrintErrMsg(csound, Str("%s device number %d is out of range\n"),
                     (play ? Str("output") : Str("input")), devNum);
      return -1;
    }
    for (i = j = 0; j <= maxNum; i++) {
      dev_info = (PaDeviceInfo*) Pa_GetDeviceInfo((PaDeviceIndex) i);
      if ((play && dev_info->maxOutputChannels > 0) ||
          (!play && dev_info->maxInputChannels > 0)) {
        if (j == devNum)
          break;
        j++;
      }
    }
    devNum = i;
  }
  dev_info = (PaDeviceInfo*) Pa_GetDeviceInfo((PaDeviceIndex) devNum);
  if (dev_info) {
    csound->ErrorMsg(csound, Str("PortAudio: selected %s device '%s'\n"),
                     (play ? Str("output") : Str("input")),
                     dev_info->name);
    if(play) {
      csound->GetSystemSr(csound, (cs_float) dev_info->defaultSampleRate);
      DAC_channels(csound, dev_info->maxOutputChannels);
    } else ADC_channels(csound, dev_info->maxInputChannels);
  }
  else
    pa_PrintErrMsg(csound, "%s\n",
                   Str("PortAudio: failed to obtain device info.\n"));
  return devNum;
}

static int32_t set_stream_parameters(CSOUND *csound, PaStreamParameters *sp,
                                     csRtAudioParams *parm,
                                     int32_t is_playback)
{
  int32_t dev;
  memset(sp, 0, sizeof(PaStreamParameters));
  if (UNLIKELY(parm->devName != NULL && parm->devName[0] != '\0')) {
    return pa_PrintErrMsg(csound,
                          Str("Must specify a device number, not a name\n"));
  }
  dev = select_portaudio_device(csound, parm->devNum, is_playback);
  if(parm->sampleRate < 0) {
    parm->sampleRate = csound->GetSystemSr(csound, 0);
  }
  if (dev < 0)
    return -1;
  sp->device = (PaDeviceIndex) dev;
  // VL this is causing problems to open the microphone input
#ifdef __APPLE__
  sp->channelCount = parm->nChannels; //(parm->nChannels < 2 ? 2 : parm->nChannels);
#else
  sp->channelCount = (parm->nChannels < 2 ? 2 : parm->nChannels);
#endif  
  sp->sampleFormat = (PaSampleFormat) paFloat32;
  sp->suggestedLatency = (PaTime) ((cs_double) parm->bufSamp_SW
                                   / (cs_double) parm->sampleRate);
  sp->hostApiSpecificStreamInfo = NULL;
  return 0;
}



static int32_t audio_callback(const void *input, void *output,unsigned long framecount,
                              const PaStreamCallbackTimeInfo *timeInfo,
                              PaStreamCallbackFlags statusFlags, void *userData){

  PA_BLOCKING_STREAM *pabs = (PA_BLOCKING_STREAM*) userData;
  CSOUND  *csound = pabs->csound;
  cs_float32   *paInput = (cs_float32*) input;
  cs_float32   *paOutput = (cs_float32*) output;
  int32_t samps;
  int32_t nout = 0;

  if ((pabs->mode & 2) && paOutput != NULL) {
    memset(paOutput, 0, (size_t) pabs->outBufSamples * sizeof(cs_float32));
  }

#ifdef WIN32
  if (pabs->paStream == NULL)
    return paContinue;
  if (pabs->paused)
    return (ATOMIC_GET(pabs->complete) ? paComplete : paContinue);
#endif

  if (pabs->mode & 1){
    samps = (int32_t) (pabs->inParm.nChannels*framecount);
    for(int i = 0; i < samps; i++)
      pabs->inputBuffer[i] = paInput[i];
    csound->WriteCircularBuffer(csound,pabs->incb,pabs->inputBuffer,samps);
  }
  if (pabs->mode & 2) {
    samps = pabs->outBufSamples;
    /* Once closing, fade the audio still queued out to silence, as
       Ardour does when stopping its engine, so the stream never ends
       on a non-zero sample. The fade spans the queued audio and so
       reaches zero exactly when the buffer drains. */
    if (ATOMIC_GET(pabs->complete) && pabs->closeFade.lengthFrames == 0) {
      int32_t queued = csound->CheckCircularBuffer(csound, pabs->outcb, 0);
      rt_audio_fade_begin(&pabs->closeFade, queued,
                          pabs->outParm.nChannels);
    }
    nout = csound->ReadCircularBuffer(csound, pabs->outcb,
                                      pabs->outputBuffer, samps);
    if (ATOMIC_GET(pabs->complete) && nout > 0)
      rt_audio_fade_apply(&pabs->closeFade, pabs->outputBuffer, nout,
                          pabs->outParm.nChannels);
    for(int i = 0; i < nout; i++)
      paOutput[i] = pabs->outputBuffer[i];
  }

  /* Once closing, continue until queued output is drained. */
  if (ATOMIC_GET(pabs->complete)) {
    if ((pabs->mode & 2) == 0 || nout == 0)
      return paComplete;
  }

  return paContinue;
}

static int32_t rtrecord_noblock(CSOUND *csound, cs_float *inbuff_, int32_t nbytes)
{
  int32_t n = nbytes/sizeof(cs_float);
  int32_t m = 0, l;
  PA_BLOCKING_STREAM *pabs = (PA_BLOCKING_STREAM*) *(csound->GetRtRecordUserData(csound));
  do{
    l = csound->ReadCircularBuffer(csound,pabs->incb,&inbuff_[m],n);
    m += l;
    n -= l;
    if(n)
#ifdef WIN32
    csound->Sleep(1); // ms res
#else
    usleep(100); // more responsive
#endif 
  } while(n);
  return nbytes;
}

static void rtplay_noblock(CSOUND *csound, const cs_float *outbuff_, int32_t nbytes)
{
  int32_t n = nbytes/sizeof(cs_float);
  int32_t m = 0, l;
  PA_BLOCKING_STREAM *pabs = (PA_BLOCKING_STREAM*) *(csound->GetRtPlayUserData(csound));
  do {
    l = csound->WriteCircularBuffer(csound, pabs->outcb,&outbuff_[m],n);
    m += l;
    n -= l;
    if (n) {
#ifdef WIN32
      CSOUND_OUTPUT_WAIT(csound, csound->Sleep(1));
#else
      CSOUND_OUTPUT_WAIT(csound, usleep(100));
#endif
    }
  } while(n);
}

static int32_t recopen_noblock(CSOUND *csound, const csRtAudioParams *parm)
{
  CSOUND *p = csound;
  PA_BLOCKING_STREAM *pabs;

  pabs = (PA_BLOCKING_STREAM*) p->QueryGlobalVariable(p, "_rtpaGlobals");
  if (pabs == NULL) {
    if (p->CreateGlobalVariable(p, "_rtpaGlobals", sizeof(PA_BLOCKING_STREAM))
        != 0)
      return -1;
    pabs = (PA_BLOCKING_STREAM*) p->QueryGlobalVariable(p, "_rtpaGlobals");
    pabs->csound = p;
  }
  pabs->incb = csound->CreateCircularBuffer(csound,parm->bufSamp_HW*parm->nChannels,
                                            sizeof(cs_float));
  pabs->mode |= 1;
  memcpy(&(pabs->inParm), parm, sizeof(csRtAudioParams));
  *(p->GetRtRecordUserData(p)) = (void*) pabs;
  pabs->ksmps = parm->ksmps;
  ATOMIC_SET(pabs->complete, 0);
  rt_audio_fade_reset(&pabs->closeFade);
  return 0;
}

static void rtclose_noblock(CSOUND *csound);
static int32_t set_device_params_noblock(CSOUND *csound)
{
  PA_BLOCKING_STREAM  *pabs;
  PaStream            *stream = NULL;
  PaError             err;

  pabs = (PA_BLOCKING_STREAM*) csound->QueryGlobalVariable(csound,
                                                           "_rtpaGlobals");
  if (pabs == NULL)
    return -1;
  if (UNLIKELY(init_portaudio(csound) != 0))
    goto err_return;

  if (UNLIKELY((int32_t) Pa_GetDeviceCount() <= 0)) {
    pa_PrintErrMsg(csound, Str("No sound device is available\n"));
    goto err_return;
  }

  if (UNLIKELY(pabs->mode & 1)) {
    if (set_stream_parameters(csound, &(pabs->inputPaParameters),
                              &(pabs->inParm), 0) != 0)
      goto err_return;
    pabs->inBufSamples = pabs->inParm.bufSamp_SW
      * (int32_t) pabs->inputPaParameters.channelCount;
    pabs->inputBuffer = (cs_float*) csound->Calloc(csound,
                                                (size_t) pabs->inBufSamples*
                                                sizeof(cs_float));
    if (UNLIKELY(pabs->inputBuffer == NULL)) {
      pa_PrintErrMsg(csound, Str("Memory allocation failure\n"));
      goto err_return;
    }
  }
  if (pabs->mode & 2) {
    if (UNLIKELY(set_stream_parameters(csound, &(pabs->outputPaParameters),
                                       &(pabs->outParm), 1) != 0))
      goto err_return;
    pabs->outBufSamples = pabs->outParm.bufSamp_SW
      * (int32_t) pabs->outputPaParameters.channelCount;
    pabs->outputBuffer = (cs_float*) csound->Calloc(csound,
                                                 (size_t) pabs->outBufSamples*
                                                 sizeof(cs_float));
    if (UNLIKELY(pabs->outputBuffer == NULL)) {
      pa_PrintErrMsg(csound, Str("Memory allocation failure\n"));
      goto err_return;
    }
  }
  if ((pabs->mode & 3) == 3) {
    if (UNLIKELY(pabs->inParm.bufSamp_SW != pabs->outParm.bufSamp_SW)) {
      pa_PrintErrMsg(csound, Str("Inconsistent full-duplex buffer sizes\n"));
      goto err_return;
    }
    if (UNLIKELY(pabs->inParm.sampleRate != pabs->outParm.sampleRate)) {
      pa_PrintErrMsg(csound, Str("Inconsistent full-duplex sample rates\n"));
      goto err_return;
    }
    if (UNLIKELY(((pabs->inParm.bufSamp_SW / pabs->ksmps) *
                  pabs->ksmps) != pabs->inParm.bufSamp_SW))
      csound->Warning(csound,
                      "%s\n", Str("WARNING: buffer size should be an integer "
                                "multiple of ksmps in full-duplex mode\n"));
  }
  
  err = Pa_OpenStream(&stream,
                      (pabs->mode & 1 ? &(pabs->inputPaParameters)
                       : (PaStreamParameters*) NULL),
                      (pabs->mode & 2 ? &(pabs->outputPaParameters)
                       : (PaStreamParameters*) NULL),
                      (cs_double) (pabs->mode & 2 ? pabs->outParm.sampleRate
                                : pabs->inParm.sampleRate),
                      (unsigned long) (pabs->mode & 2 ?
                                       pabs->outParm.bufSamp_SW
                                       : pabs->inParm.bufSamp_SW),
                      (csound->GetDitherMode(csound) ?
                       (PaStreamFlags) paNoFlag : (PaStreamFlags) paDitherOff),
                      audio_callback,
                      (void*) pabs);
  if (UNLIKELY(err != paNoError)) {
    pa_PrintErrMsg(csound, "%d: %s\n", (int32_t) err, Pa_GetErrorText(err));
    goto err_return;
  }

  err = Pa_StartStream(stream);
  if (UNLIKELY(err != paNoError)) {
    Pa_CloseStream(stream);
    pa_PrintErrMsg(csound, "%d: %s\n", (int32_t) err, Pa_GetErrorText(err));
    goto err_return;
  }
  
  pabs->paStream = stream;
  return 0;

  /* clean up and report error */
 err_return:
  rtclose_noblock(csound);
  return -1;
}

static int32_t playopen_noblock(CSOUND *csound, const csRtAudioParams *parm)
{
  CSOUND *p = csound;
  PA_BLOCKING_STREAM *pabs;

  pabs = (PA_BLOCKING_STREAM*) p->QueryGlobalVariable(p, "_rtpaGlobals");
  if (pabs == NULL) {
    if (p->CreateGlobalVariable(p, "_rtpaGlobals", sizeof(PA_BLOCKING_STREAM))
        != 0)
      return -1;
    pabs = (PA_BLOCKING_STREAM*) p->QueryGlobalVariable(p, "_rtpaGlobals");
    pabs->csound = p;
  }
  pabs->outcb = csound->CreateCircularBuffer(csound,parm->bufSamp_HW*parm->nChannels,
                                             sizeof(cs_float));
  pabs->mode |= 2;
  memcpy(&(pabs->outParm), parm, sizeof(csRtAudioParams));
  *(p->GetRtPlayUserData(p)) = (void*) pabs;
  pabs->ksmps = parm->ksmps;
  ATOMIC_SET(pabs->complete, 0);
  rt_audio_fade_reset(&pabs->closeFade);


  return set_device_params_noblock(p);
}


/* close the I/O device entirely */
static void rtclose_noblock(CSOUND *csound)
{
  PA_BLOCKING_STREAM *pabs;
  pabs = (PA_BLOCKING_STREAM*) csound->QueryGlobalVariable(csound,
                                                           "_rtpaGlobals");
  {
    csound->ErrorMsg(csound, "%s", Str("closing device\n"));
  }
  if (pabs == NULL)
    return;

  /* Mark completion first so the callback drains the queued output and
     then finishes the stream by returning paComplete. */
  ATOMIC_SET(pabs->complete, 1);

  if (pabs->paStream != NULL) {
    PaStream  *stream = pabs->paStream;
    /* Wait for the callback to drain the queued audio, bounded by one
       hardware buffer plus host latency, so closing does not cut off
       the audio tail abruptly (cf. rtauhal/rtwasapi). */
    int32_t waitMs = 50;
    if ((pabs->mode & 2) && pabs->outParm.sampleRate > 0) {
      waitMs = (int32_t) (((cs_double) (pabs->outParm.bufSamp_HW
                                     + pabs->outParm.bufSamp_SW)
                           / (cs_double) pabs->outParm.sampleRate)
                          * 1000.0 + 0.999) + 10;
      if (waitMs < 50)
        waitMs = 50;
    }
    while (waitMs > 0 && Pa_IsStreamActive(stream) == 1) {
      csound->Sleep((size_t) 1);
      waitMs--;
    }
    /* Some host APIs (e.g. CoreAudio) discard pending audio on
       Pa_StopStream, so give the device time to play out the faded
       tail before stopping; otherwise the fade is cut mid-way and a
       click is still heard. */
    {
      const PaStreamInfo *info = Pa_GetStreamInfo(stream);
      cs_double lat = 0.005;
      if (info != NULL && info->outputLatency > 0.0)
        lat = info->outputLatency;
      else if ((pabs->mode & 2) && pabs->outParm.sampleRate > 0)
        lat = 3.0 * (cs_double) pabs->outParm.bufSamp_SW
              / (cs_double) pabs->outParm.sampleRate;
      csound->Sleep((size_t) ((int32_t) (lat * 1000.0) + 10));
    }
    /* If the drain timed out, stop the callback before closing so it
       never touches the destroyed globals. */
    Pa_StopStream(stream);
    Pa_CloseStream(stream);
  }

  if (pabs->outputBuffer != NULL) {
    csound->Free(csound,pabs->outputBuffer);
    pabs->outputBuffer = NULL;
  }
  if (pabs->inputBuffer != NULL) {
    csound->Free(csound,pabs->inputBuffer);
    pabs->inputBuffer = NULL;
  }
  if (pabs->incb != NULL)
    csound->DestroyCircularBuffer(csound, pabs->incb);
  if (pabs->outcb != NULL)
    csound->DestroyCircularBuffer(csound, pabs->outcb);
  pabs->incb = NULL;
  pabs->outcb = NULL;
  pabs->paStream = NULL;
  *(csound->GetRtRecordUserData(csound)) = NULL;
  *(csound->GetRtPlayUserData(csound)) = NULL;
  csound->DestroyGlobalVariable(csound, "_rtpaGlobals");
}

/**
 *  blocking interface 
 */

/* set up audio device */
static int32_t set_device_params(CSOUND *csound, DEVPARAMS *dev,
                                 const csRtAudioParams *parm, int32_t play)
{
  PaStreamParameters  streamParams;
  CSOUND              *p = csound;
  int32_t                 err;

  /* set parameters */
  memset(dev, 0, sizeof(DEVPARAMS));
  memset(&streamParams, 0, sizeof(PaStreamParameters));
  streamParams.hostApiSpecificStreamInfo = NULL;
  if (UNLIKELY(parm->devName != NULL && parm->devName[0] != '\0')) {
#if !defined(LINUX)
    list_portaudio_devices(p, 1, play);
    pa_PrintErrMsg(p, "%s\n", Str("Must specify a device number, not a name"));
    return -1;
#else
    PaAlsaStreamInfo info;
    p->Message(p, Str("PortAudio: using ALSA device '%s'\n"), parm->devName);
    memset(&info, 0, sizeof(PaAlsaStreamInfo));
    info.deviceString = parm->devName;
    info.hostApiType = paALSA;
    info.version = 1;
    info.size = sizeof(info);
    streamParams.device = paUseHostApiSpecificDeviceSpecification;
    streamParams.hostApiSpecificStreamInfo = &info;
#endif
  }
  else {
    int32_t devNum = select_portaudio_device(p, parm->devNum, play);
    if (devNum < 0)
      return -1;
    streamParams.device = (PaDeviceIndex) devNum;
    {
      const PaDeviceInfo *deviceInfo = Pa_GetDeviceInfo(streamParams.device);
      const PaHostApiInfo *hostApiInfo = deviceInfo != NULL
        ? Pa_GetHostApiInfo(deviceInfo->hostApi) : NULL;
      dev->isCoreAudio = hostApiInfo != NULL &&
                         hostApiInfo->type == paCoreAudio;
    }
  }
  streamParams.channelCount = parm->nChannels;
  streamParams.sampleFormat = paFloat32;
  streamParams.suggestedLatency = (PaTime) ((cs_double) parm->bufSamp_HW
                                            / (cs_double) parm->sampleRate);
  /* open stream */
  if (play) {
    err = (int32_t) Pa_OpenStream(&(dev->handle), NULL, &streamParams,
                                  (cs_double) parm->sampleRate,
                                  (unsigned long) parm->bufSamp_SW,
                                  (csound->GetDitherMode(csound) ?
                                   paNoFlag:paDitherOff),
                                  NULL, NULL);
  }
  else {
    err = (int32_t) Pa_OpenStream(&(dev->handle), &streamParams, NULL,
                                  (cs_double) parm->sampleRate,
                                  (unsigned long) parm->bufSamp_SW,
                                  paNoFlag, NULL, NULL);
  }
  if (UNLIKELY(err != (int32_t) paNoError)) {
    pa_PrintErrMsg(p, "%d: %s\n", err, Pa_GetErrorText((PaError) err));
    return -1;
  }
  /* set up device parameters */
  dev->nchns = parm->nChannels;
  dev->bufSamples = parm->bufSamp_SW * parm->nChannels;
  dev->sampleRate = (int32_t) parm->sampleRate;
  dev->buf = (cs_float32*) p->Calloc(p, (size_t) (parm->bufSamp_SW
                                             * parm->nChannels
                                             * (int32_t) sizeof(cs_float32)));
  if (UNLIKELY(dev->buf == NULL)) {
    pa_PrintErrMsg(p, "%s\n", Str("Memory allocation failure"));
    Pa_CloseStream(dev->handle);
    dev->handle = NULL;
    return -1;
  }

  return 0;
}

/* open for audio input */
static int32_t recopen_blocking(CSOUND *csound, const csRtAudioParams *parm)
{
  DEVPARAMS *dev;
  int32_t       retval;

  if (init_portaudio(csound) != 0)
    return -1;
  /* check if the device is already opened */
  if (*(csound->GetRtRecordUserData(csound)) != NULL)
    return 0;
  /* allocate structure */
  dev = (DEVPARAMS*) csound->Calloc(csound, sizeof(DEVPARAMS));
  if (UNLIKELY(dev == NULL)) {
    pa_PrintErrMsg(csound, "%s\n", Str("Memory allocation failure"));
    return -1;
  }
  *(csound->GetRtRecordUserData(csound)) = (void*) dev;
  /* set up parameters and open stream */
  retval = set_device_params(csound, dev, parm, 0);
  if (retval != 0) {
    csound->Free(csound, dev);
    *(csound->GetRtRecordUserData(csound)) = NULL;
  }
  else
    Pa_StartStream(dev->handle);
  return retval;
}

/* open for audio output */
static int32_t playopen_blocking(CSOUND *csound, const csRtAudioParams *parm)
{
  DEVPARAMS *dev;
  int32_t       retval;

  if (init_portaudio(csound) != 0)
    return -1;
  /* check if the device is already opened */
  if (*(csound->GetRtPlayUserData(csound)) != NULL)
    return 0;
  /* allocate structure */
  dev = (DEVPARAMS*) csound->Calloc(csound, sizeof(DEVPARAMS));
  if (UNLIKELY(dev == NULL)) {
    pa_PrintErrMsg(csound, "%s\n", Str("Memory allocation failure"));
    return -1;
  }
  *(csound->GetRtPlayUserData(csound)) = (void*) dev;
  /* set up parameters and open stream */
  retval = set_device_params(csound, dev, parm, 1);
  if (retval != 0) {
    csound->Free(csound, dev);
    *(csound->GetRtPlayUserData(csound)) = NULL;
  }
  else
    Pa_StartStream(dev->handle);
  return retval;
}

/* get samples from ADC */
static int32_t rtrecord_blocking(CSOUND *csound, cs_float *inbuf, int32_t nbytes)
{
  DEVPARAMS *dev;
  int32_t       i, n, err;

  dev = (DEVPARAMS*) (*(csound->GetRtRecordUserData(csound)));
  /* calculate the number of samples to record */
  n = nbytes / (dev->nchns * (int32_t) sizeof(cs_float));
  err = (int32_t) Pa_ReadStream(dev->handle, dev->buf, (unsigned long) n);
  if (UNLIKELY(err != (int32_t) paNoError && (csound->GetMessageLevel(csound) & 4)))
    csound->Warning(csound, "%s\n", Str("Buffer overrun in real-time audio input"));
  /* convert samples to cs_float */
  for (i = 0; i < (n * dev->nchns); i++)
    inbuf[i] = (cs_float) dev->buf[i];

  return nbytes;
}

/* put samples to DAC */
static void rtplay_blocking(CSOUND *csound, const cs_float *outbuf, int32_t nbytes)
{
  DEVPARAMS *dev;
  int32_t       i, n, err;

  dev = (DEVPARAMS*) (*(csound->GetRtPlayUserData(csound)));
  /* calculate the number of samples to play */
  n = nbytes / (dev->nchns * (int32_t) sizeof(cs_float));
  /* convert samples from cs_float */
  for (i = 0; i < (n * dev->nchns); i++)
    dev->buf[i] = (cs_float32) outbuf[i];
  CSOUND_OUTPUT_WAIT(csound,
      err = (int32_t) Pa_WriteStream(dev->handle, dev->buf, (unsigned long) n));
  if (UNLIKELY(err != (int32_t) paNoError &&
               (csound->GetMessageLevel(csound) & 4)))
    csound->Warning(csound, "%s\n",
                    Str("Buffer underrun in real-time audio output"));
}

static void pad_blocking_output_with_silence(CSOUND *csound, DEVPARAMS *dev)
{
  const PaStreamInfo *info = Pa_GetStreamInfo(dev->handle);
  int32_t bufferFrames = dev->nchns > 0 ? dev->bufSamples / dev->nchns : 0;
  int32_t padFrames = bufferFrames;

  if (bufferFrames <= 0)
    return;
  if (info != NULL && info->outputLatency > 0.0 && dev->sampleRate > 0) {
    cs_double latencyFrames;
    latencyFrames = info->outputLatency * (cs_double) dev->sampleRate;
    if (latencyFrames < 2147483647.0)
      padFrames = (int32_t) (latencyFrames + 0.999999);
  }
  if (padFrames < bufferFrames)
    padFrames = bufferFrames;
  /* PortAudio 19.7 stops and resets the CoreAudio AudioUnit immediately
     after its private blocking ring has drained. On modern macOS that can
     still click long after the reported output latency has elapsed: testing
     on Apple Silicon found that 400 ms still clicked while 450 ms was clean.
     Keep feeding real zero buffers for that interval so the final rendered
     fade clears the device before PortAudio reaches AudioUnitStop and
     AudioUnitReset. Unlike sleeping, this does not deliberately starve the
     BLIO callback, and no rendered audio is repeated. */
  if (dev->isCoreAudio && dev->sampleRate > 0) {
    int32_t closeMs = PA_BL_COREAUDIO_CLOSE_SILENCE_MS;
    {
      cs_double closeFrames = (cs_double) dev->sampleRate *
                           (cs_double) closeMs / 1000.0;
      int32_t minFrames = (int32_t) (closeFrames + 0.999999);
      if (padFrames < minFrames)
        padFrames = minFrames;
    }
  }
  if (padFrames <= 0)
    return;

  memset(dev->buf, 0, (size_t) dev->bufSamples * sizeof(cs_float32));
  while (padFrames > 0) {
    int32_t n = padFrames < bufferFrames ? padFrames : bufferFrames;
    PaError err = Pa_WriteStream(dev->handle, dev->buf, (unsigned long) n);
    if (UNLIKELY(err != paNoError && err != paOutputUnderflowed)) {
      if (csound->GetMessageLevel(csound) & 4)
        csound->Warning(csound, "%s\n",
                        Str("Error padding real-time audio output "
                            "with silence during close"));
      break;
    }
    padFrames -= n;
  }
}

/* close the I/O device entirely  */
/* called only when both complete */
static void rtclose_blocking(CSOUND *csound)
{
  DEVPARAMS *dev;
  csound->ErrorMsg(csound, "%s", Str("closing device\n"));
  /* Drain output first. Stopping a separate CoreAudio input stream can
     otherwise disturb output that is still queued on the same device. */
  dev = (DEVPARAMS*) (*(csound->GetRtPlayUserData(csound)));
  if (dev != NULL) {
    *(csound->GetRtPlayUserData(csound)) = NULL;
    if (dev->handle != NULL) {
      /* Keep the CoreAudio blocking ring fed with silence long enough for
         the fade to clear the device before PortAudio stops and resets its
         AudioUnit. */
      pad_blocking_output_with_silence(csound, dev);
      Pa_StopStream(dev->handle);
      Pa_CloseStream(dev->handle);
    }
    if (dev->buf != NULL)
      csound->Free(csound, dev->buf);
    csound->Free(csound, dev);
  }
  dev = (DEVPARAMS*) (*(csound->GetRtRecordUserData(csound)));
  if (dev != NULL) {
    *(csound->GetRtRecordUserData(csound)) = NULL;
    if (dev->handle != NULL) {
      Pa_StopStream(dev->handle);
      Pa_CloseStream(dev->handle);
    }
    if (dev->buf != NULL)
      csound->Free(csound, dev->buf);
    csound->Free(csound, dev);
  }
}

#ifdef WIN32
#ifdef __cplusplus
extern "C"
{
#endif
  typedef void (*PaUtilLogCallback ) (const char *log);
  extern  void PaUtil_SetDebugPrintFunction(PaUtilLogCallback  cb);
#ifdef __cplusplus
}
#endif

static void PaNoOpDebugPrint(const char* msg) {
}
#endif

/* module interface functions */

 int32_t csoundModuleCreate(CSOUND *csound)
{
  IGN(csound);
#ifdef WIN32
  PaUtil_SetDebugPrintFunction(PaNoOpDebugPrint);
#endif
  return 0;
}

 int32_t csoundModuleInit(CSOUND *csound)
{
  char    *s = NULL;
  char    drv[12];
  int32_t     i;
  memset(drv, '\0', 12);
  csound->ModuleListAdd(csound, "pa_bl", "audio");
  csound->ModuleListAdd(csound, "pa_cb", "audio");
  if ((s = (char*) csound->QueryGlobalVariable(csound, "_RTAUDIO")) == NULL)
    return 0;
  for (i = 0; s[i] != '\0' && i < 11; i++)
    drv[i] = s[i] & (char) 0xDF;
  drv[i] = '\0';
  if (!(strcmp(drv, "PORTAUDIO") == 0 || strcmp(drv, "PA") == 0 ||
        strcmp(drv, "PA_BL") == 0 || strcmp(drv, "PA_CB") == 0)) {
    return 0;
  }
  csound->DebugMsg(csound, "%s\n", Str("rtaudio: PortAudio module enabled ...\n"));
  /* set function pointers */
#ifdef LINUX
  if (strcmp(drv, "PA_CB") != 0)
#else
    if (strcmp(drv, "PA_BL") == 0)
#endif
      {
        csound->MessageS(csound, CSOUNDMSG_INFO, "%s",
                         Str("using blocking interface\n"));
        csound->SetPlayopenCallback(csound, playopen_blocking);
        csound->SetRecopenCallback(csound, recopen_blocking);
        csound->SetRtplayCallback(csound, rtplay_blocking);
        csound->SetRtrecordCallback(csound, rtrecord_blocking);
        csound->SetRtcloseCallback(csound, rtclose_blocking);
        csound->SetAudioDeviceListCallback(csound, list_devices);
      }
    else {
      csound->MessageS(csound, CSOUNDMSG_INFO, "%s",
                       Str("using callback interface\n"));
      csound->SetPlayopenCallback(csound, playopen_noblock);
      csound->SetRecopenCallback(csound, recopen_noblock);
      csound->SetRtplayCallback(csound, rtplay_noblock);
      csound->SetRtrecordCallback(csound, rtrecord_noblock);
      csound->SetRtcloseCallback(csound, rtclose_noblock);
      csound->SetAudioDeviceListCallback(csound, list_devices);
    }

  csound->ModuleListAdd(csound, s, "audio");
  return 0;
}

 int32_t csoundModuleDestroy(CSOUND *csound)
{
  if (csound->QueryGlobalVariable(csound, "::PortAudio::NeedsTerminate")) {
    csound->DestroyGlobalVariable(csound, "::PortAudio::NeedsTerminate");
    return ((int32_t) Pa_Terminate() == (int32_t) paNoError ? 0 : -1);
  }
  return 0;
}

 int32_t csoundModuleInfo(void)
{
  return CSOUND_MODULE_INFO;
}
