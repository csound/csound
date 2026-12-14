/*
  rtopensl.c
  OpenSl ES Audio Module for Csound

  Copyright (C) 2011 Victor Lazzarini.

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
#include <SLES/OpenSLES.h>
#include "SLES/OpenSLES_Android.h"
#include "csoundCore.h"
#include <android/log.h>
#include <stdint.h>
#include <time.h>
#include "../../../../InOut/rt_audio_fade.h"
#include "../../../../InOut/rt_audio_wait.h"

cs_float *get_output_buffer(CSOUND *csound);
int perform_buffer(CSOUND *csound);

typedef struct OPEN_SL_PARAMS_ {

  CSOUND      *csound;

  // engine interfaces
  SLObjectItf engineObject;
  SLEngineItf engineEngine;

  // output mix interfaces
  SLObjectItf outputMixObject;

  // buffer queue player interfaces
  SLObjectItf bqPlayerObject;
  SLPlayItf bqPlayerPlay;
  SLBufferQueueItf bqPlayerBufferQueue;
  SLEffectSendItf bqPlayerEffectSend;

  // recorder interfaces
  SLObjectItf recorderObject;
  SLRecordItf recorderRecord;
  SLBufferQueueItf recorderBufferQueue;

  // buffers
  cs_float *outputBuffer;
  cs_float *inputBuffer;
  short *recBuffer;
  short *playBuffer;
  int outBufSamples;
  int inBufSamples;

  // circular buffers
  void *incb;
  void *outcb;

  // parameters
  csRtAudioParams outParm;
  csRtAudioParams inParm;

  // stream time
  __uint64_t *streamTime;

  // async flag;
  int async;

  int run;
  volatile int32_t closing;
  volatile int32_t outputDone;
  int32_t outputFinalQueued;
  RT_AUDIO_FADE closeFade;
} open_sl_params;


#define CONV16BIT (32768)
#define CONVMYFLT FL(1./32768.)

// this callback handler is called every time a buffer finishes playing
void bqPlayerCallback(SLBufferQueueItf bq, void *context)
{
  open_sl_params *p = (open_sl_params *) context;
  CSOUND *csound = p->csound;
  int32_t closing;

  closing = ATOMIC_GET(p->closing);
  if(closing && p->outputFinalQueued) {
    ATOMIC_SET(p->outputDone, 1);
    return;
  }

  if(p->async){
    int read=0, items = p->outBufSamples, i;
    int nchnls = csound->GetNchnls(csound);
    cs_float *outputBuffer = p->outputBuffer;
    short *playBuffer = p->playBuffer;
    memset(playBuffer, 0, items*sizeof(short));
    if(closing && p->closeFade.lengthFrames == 0) {
      int queued = csound->CheckCircularBuffer(csound, p->outcb, 0);
      rt_audio_fade_begin(&p->closeFade, queued, nchnls);
    }
    read = csound->ReadCircularBuffer(csound,p->outcb,outputBuffer,items);
    if(closing)
      rt_audio_fade_apply(&p->closeFade, outputBuffer, read, nchnls);
    for(i=0;i < read; i++)
      playBuffer[i] = (short) (outputBuffer[i]*CONV16BIT);
    if(closing && csound->CheckCircularBuffer(csound, p->outcb, 0) == 0)
      p->outputFinalQueued = 1;
    if(closing && read == 0) {
      ATOMIC_SET(p->outputDone, 1);
      return;
    }
    (*bq)->Enqueue(bq,playBuffer,items*sizeof(short));
    if(p->streamTime != NULL) *p->streamTime +=
                                items/csound->GetNchnls(csound);
  }
  else {
    // run Csound 
    int items = p->outBufSamples,
      i, ret = 1, paused;
    int nchnls = csound->GetNchnls(csound);
    short *playBuffer = p->playBuffer;
    memset(playBuffer, 0, items*sizeof(short));
    cs_float *outputBuffer = get_output_buffer(csound);
    if(outputBuffer != NULL) {
      if(closing) {
        rt_audio_fade_begin(&p->closeFade, items, nchnls);
        for(i=0; i < items; i += nchnls) {
          cs_float gain = rt_audio_fade_next_gain(&p->closeFade);
          for(int32_t channel=0; channel < nchnls; channel++)
            playBuffer[i+channel] =
              (short) (outputBuffer[i+channel]*gain*CONV16BIT);
        }
        p->outputFinalQueued = 1;
      }
      else {
        paused = *((int *) csound->QueryGlobalVariable(csound,"::paused::"));
        if(!paused) ret = perform_buffer(csound);
        else csound->Message(csound, Str("paused \n"));
        if(ret==0) {
          for(i=0;i < items; i++)
            playBuffer[i] = (short) (outputBuffer[i]*CONV16BIT);
        }
        else {
          ATOMIC_SET(p->outputDone, 1);
          return;
        }
      }
    }
    else if(closing) {
      p->outputFinalQueued = 1;
    }
    (*bq)->Enqueue(bq,playBuffer,items*sizeof(short));
    if(p->streamTime != NULL)
      (*p->streamTime) += (items/csound->GetNchnls(csound));
  }
}

#define MICROS 1000000
void androidrtplay_(CSOUND *csound, const cs_float *buffer, int nbytes)
{
  open_sl_params *p =
    (open_sl_params *) *(csound->GetRtPlayUserData(csound));
  if(p->async){
    int n = nbytes/sizeof(cs_float);
    int m = 0, l;
    cs_float sr = csoundGetSr(csound);
    do{
      l = csound->WriteCircularBuffer(csound,p->outcb,&buffer[m],n);
      m += l;
      n -= l;
      if (n) CSOUND_OUTPUT_WAIT(csound, usleep(MICROS/sr));
    } while(n);
  }

}

SLresult openSLCreateEngine(open_sl_params *params)
{
  SLresult result;

  // create engine
  result = slCreateEngine(&(params->engineObject), 0, NULL, 0, NULL, NULL);
  if(result != SL_RESULT_SUCCESS) goto engine_end;

  params->csound->Message(params->csound, Str("engineObject... \n"));
  // realize the engine
  result = (*params->engineObject)->Realize(params->engineObject,
                                            SL_BOOLEAN_FALSE);
  if(result != SL_RESULT_SUCCESS) goto engine_end;

  params->csound->Message(params->csound, Str("realized... \n"));
  // get the engine interface, which is needed in order to create other objects
  result = (*params->engineObject)->GetInterface(params->engineObject,
                                                 SL_IID_ENGINE,
                                                 &(params->engineEngine));
  if(result != SL_RESULT_SUCCESS) goto engine_end;

  params->csound->Message(params->csound, Str("interface acquired... \n"));

 engine_end:
  return result;
}

int openSLPlayOpen(open_sl_params *params)
{
  SLresult result;
  SLuint32 sr = params->outParm.sampleRate;

  params->csound->Message(params->csound, "openSLPlayOpen...\n");

  // configure audio source
  SLDataLocator_BufferQueue loc_bufq = {SL_DATALOCATOR_BUFFERQUEUE, 1};
  params->csound->Message(params->csound, "==== sr: %d\n", sr);
  switch(sr){

  case 8000:
    sr = SL_SAMPLINGRATE_8;
    break;
  case 11025:
    sr = SL_SAMPLINGRATE_11_025;
    break;
  case 16000:
    sr = SL_SAMPLINGRATE_16;
    break;
  case 22050:
    sr = SL_SAMPLINGRATE_22_05;
    break;
  case 24000:
    sr = SL_SAMPLINGRATE_24;
    break;
  case 32000:
    sr = SL_SAMPLINGRATE_32;
    break;
  case 44100:
    sr = SL_SAMPLINGRATE_44_1;
    break;
  case 48000:
    sr = SL_SAMPLINGRATE_48;
    break;
  case 64000:
    sr = SL_SAMPLINGRATE_64;
    break;
  case 88200:
    sr = SL_SAMPLINGRATE_88_2;
    break;
  case 96000:
    sr = SL_SAMPLINGRATE_96;
    break;
  case 192000:
    sr = SL_SAMPLINGRATE_192;
    break;
  default:
    return -1;
  }

  const SLInterfaceID ids[] = {SL_IID_VOLUME};
  const SLboolean req[] = {SL_BOOLEAN_FALSE};
  result = (*params->engineEngine)->CreateOutputMix(params->engineEngine,
                                                    &(params->outputMixObject), 1, ids, req);
  if(result != SL_RESULT_SUCCESS) goto end_openaudio;

  // realize the output mix
  result = (*params->outputMixObject)->Realize(params->outputMixObject, SL_BOOLEAN_FALSE);
  int chnls = params->csound->GetNchnls(params->csound);
  int speakers;
  if(chnls == 1) speakers =  SL_SPEAKER_FRONT_CENTER;
  else speakers = SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT;

  SLDataFormat_PCM format_pcm = {SL_DATAFORMAT_PCM, chnls , sr,
				 SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
				 speakers, SL_BYTEORDER_LITTLEENDIAN};

  SLDataSource audioSrc = {&loc_bufq, &format_pcm};

  // configure audio sink
  SLDataLocator_OutputMix loc_outmix = {SL_DATALOCATOR_OUTPUTMIX, params->outputMixObject};
  SLDataSink audioSnk = {&loc_outmix, NULL};

  // create audio player
  const SLInterfaceID ids1[] = {SL_IID_BUFFERQUEUE};
  const SLboolean req1[] = {SL_BOOLEAN_TRUE};
  result = (*params->engineEngine)->CreateAudioPlayer(params->engineEngine,
                                                      &(params->bqPlayerObject),
                                                      &audioSrc, &audioSnk,
						      1, ids1, req1);
  if(result != SL_RESULT_SUCCESS) goto end_openaudio;

  // realize the player
  result = (*params->bqPlayerObject)->Realize(params->bqPlayerObject,
                                              SL_BOOLEAN_FALSE);
  if(result != SL_RESULT_SUCCESS) goto end_openaudio;

  // get the play interface
  result = (*params->bqPlayerObject)->GetInterface(params->bqPlayerObject,
                                                   SL_IID_PLAY,
                                                   &(params->bqPlayerPlay));
  if(result != SL_RESULT_SUCCESS) goto end_openaudio;

  // get the buffer queue interface
  result =
    (*params->bqPlayerObject)->GetInterface(params->bqPlayerObject,
                                            SL_IID_BUFFERQUEUE,
                                            &(params->bqPlayerBufferQueue));
  if(result != SL_RESULT_SUCCESS) goto end_openaudio;

  // register callback on the buffer queue
  result =
    (*params->bqPlayerBufferQueue)->RegisterCallback(params->bqPlayerBufferQueue,
                                                     bqPlayerCallback, params);
  if(result != SL_RESULT_SUCCESS) goto end_openaudio;

  // set the player's state to playing
  result = (*params->bqPlayerPlay)->SetPlayState(params->bqPlayerPlay,
                                                 SL_PLAYSTATE_PLAYING);

  if((params->playBuffer = (short *)
      params->csound->Calloc(params->csound,
                             params->outBufSamples*sizeof(short))) == NULL) {
    return -1;
  }
  usleep(MICROS*0.1);
  params->csound->Message(params->csound, "playbuffer zero \n");
  memset(params->playBuffer, 0, params->outBufSamples*sizeof(short));
  (*params->bqPlayerBufferQueue)->Enqueue(params->bqPlayerBufferQueue,
					  params->playBuffer,
                                          params->outBufSamples*sizeof(short));
 end_openaudio:
  return result;
}

int openSLInitOutParams(open_sl_params *params){
  CSOUND *csound = params->csound;
  params->outBufSamples  = params->outParm.bufSamp_SW*csound->GetNchnls(csound);
  if((params->outputBuffer =
      (cs_float *) csound->Calloc(csound, params->outBufSamples*sizeof(cs_float)))
     == NULL){
    csound->Message(csound, Str("Memory allocation failure in opensl module.\n"));
    goto err_return;
  }
  if((params->outcb = csoundCreateCircularBuffer(csound,
                                                 params->outParm.bufSamp_HW*
                                                 csound->GetNchnls(csound),
                                                 sizeof(cs_float))) == NULL) {
    return -1;
  }
  memset(params->outputBuffer, 0, params->outBufSamples*sizeof(cs_float));
  csound->Message(csound, Str("HW buffersize = %d, SW = %d \n"), params->outParm.bufSamp_HW,
                  params->outParm.bufSamp_SW);

  return OK;

 err_return:
  return -1;
}

/* open for audio output */
int androidplayopen_(CSOUND *csound, const csRtAudioParams *parm)
{
  CSOUND *p = csound;
  open_sl_params *params;
  int returnVal;
  csound->Message(csound, Str("androidplayopen... \n"));
  params = (open_sl_params*) p->QueryGlobalVariable(p, "_openslGlobals");
  if (params == NULL) {
    if (p->CreateGlobalVariable(p, "_openslGlobals", sizeof(open_sl_params))
	!= 0)
      return -1;
    params = (open_sl_params*) p->QueryGlobalVariable(p, "_openslGlobals");
    memset(params, 0, sizeof(open_sl_params));
    params->csound = p;
    csound->Message(csound, Str("about to start engine... \n"));
    if(openSLCreateEngine(params) != SL_RESULT_SUCCESS) {
      csound->Message(csound, Str("OpenSL: engine create error \n"));
      return -1;
    }
    else csound->Message(csound, Str("OpenSL: engine create\n"));
  }
  params->run = 0;
  ATOMIC_SET(params->closing, 0);
  ATOMIC_SET(params->outputDone, 0);
  params->outputFinalQueued = 0;
  rt_audio_fade_reset(&params->closeFade);
  params->async =  *((int *)csoundQueryGlobalVariable(csound,"::async::"));
  memcpy(&(params->outParm), parm, sizeof(csRtAudioParams));
  *(p->GetRtPlayUserData(p)) = (void*) params;
  if (p->CreateGlobalVariable(p, "::streamtime::", sizeof(__uint64_t))
      == 0){
    params->streamTime = (__uint64_t *) p->QueryGlobalVariable(p, "::streamtime::");
    *params->streamTime = 0;
  } else params->streamTime = NULL;
  returnVal = openSLInitOutParams(params);
  if(openSLPlayOpen(params) !=  SL_RESULT_SUCCESS)
    returnVal = -1;
  else csound->Message(csound, Str("OpenSL: open for output.\n"));
  csound->Message(csound, "outbuff samples: %d \n", params->outBufSamples);
  return returnVal;
}
// ===============================

// this callback handler is called every time a buffer finishes recording
void bqRecorderCallback(SLBufferQueueItf bq, void *context)
{
  open_sl_params *p = (open_sl_params *) context;
  CSOUND *csound = p->csound;
  int nchnls = csound->GetNchnls_i(csound);
  int items = p->inBufSamples/nchnls,i,k,n;
  cs_float *inputBuffer = p->inputBuffer;
  short *recBuffer = p->recBuffer;
  if(ATOMIC_GET(p->closing))
    return;
  /* convert mono to stereo */
  for(i=n=0; i < items; i++, n+=nchnls) {
    for(k=0; k < nchnls; k++)
      inputBuffer[n+k] = recBuffer[i]*CONVMYFLT;
  }
  csound->WriteCircularBuffer(csound,p->incb,p->inputBuffer,items*nchnls);
  if(!ATOMIC_GET(p->closing))
    (*p->recorderBufferQueue)->Enqueue(p->recorderBufferQueue, recBuffer,
                                       items*sizeof(short));
}

/* get samples from ADC */
int androidrtrecord_(CSOUND *csound, cs_float *buffer, int nbytes)
{
  open_sl_params *p;
  int n = nbytes/sizeof(cs_float);
  int m = 0, l;
  p = (open_sl_params *) *(csound->GetRtRecordUserData(csound));
  cs_float sr = csoundGetSr(csound);
  do{
    l = csound->ReadCircularBuffer(csound,p->incb,&buffer[m],n);
    m += l;
    n -= l;
    if(n) usleep(MICROS/sr);    
  } while(n);
  return nbytes;
}

int openSLRecOpen(open_sl_params *params){

  SLresult result;
  SLuint32 sr = params->inParm.sampleRate;
  CSOUND *csound = params->csound;
  int nchnls;
  switch(sr){

  case 8000:
    sr = SL_SAMPLINGRATE_8;
    break;
  case 11025:
    sr = SL_SAMPLINGRATE_11_025;
    break;
  case 16000:
    sr = SL_SAMPLINGRATE_16;
    break;
  case 22050:
    sr = SL_SAMPLINGRATE_22_05;
    break;
  case 24000:
    sr = SL_SAMPLINGRATE_24;
    break;
  case 32000:
    sr = SL_SAMPLINGRATE_32;
    break;
  case 44100:
    sr = SL_SAMPLINGRATE_44_1;
    break;
  case 48000:
    sr = SL_SAMPLINGRATE_48;
    break;
  case 64000:
    sr = SL_SAMPLINGRATE_64;
    break;
  case 88200:
    sr = SL_SAMPLINGRATE_88_2;
    break;
  case 96000:
    sr = SL_SAMPLINGRATE_96;
    break;
  case 192000:
    sr = SL_SAMPLINGRATE_192;
    break;
  default:
    return -1;
  }
  nchnls = csound->GetNchnls_i(params->csound); /* allowing multi channel input */
  // configure audio source
  SLDataLocator_IODevice loc_dev = {SL_DATALOCATOR_IODEVICE, SL_IODEVICE_AUDIOINPUT,
				    SL_DEFAULTDEVICEID_AUDIOINPUT, NULL};
  SLDataSource audioSrc = {&loc_dev, NULL};

  // configure audio sink
  SLDataLocator_BufferQueue loc_bq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
  SLDataFormat_PCM format_pcm = {SL_DATAFORMAT_PCM,nchnls,sr,
				 SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
				 SL_SPEAKER_FRONT_CENTER, SL_BYTEORDER_LITTLEENDIAN};
  SLDataSink audioSnk = {&loc_bq, &format_pcm};

  // create audio recorder
  // (requires the RECORD_AUDIO permission)
  const SLInterfaceID id[1] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
  const SLboolean req[1] = {SL_BOOLEAN_TRUE};
  result =
    (*params->engineEngine)->CreateAudioRecorder(params->engineEngine,
                                                 &(params->recorderObject),
                                                 &audioSrc,&audioSnk, 1, id, req);
  if (SL_RESULT_SUCCESS != result) {
    csound->Message(csound, Str("OpenSL: CreateAudioRecorder failed.\n"));
    goto end_recopen;
  }
  // realize the audio recorder
  result = (*params->recorderObject)->Realize(params->recorderObject, SL_BOOLEAN_FALSE);
  if (SL_RESULT_SUCCESS != result) {
    csound->Message(csound, Str("OpenSL: Realize failed.\n"));
    goto end_recopen;
  } 
  // get the record interface
  result = (*params->recorderObject)->GetInterface(params->recorderObject,
                                                   SL_IID_RECORD,
                                                   &(params->recorderRecord));
  if (SL_RESULT_SUCCESS != result) {
    csound->Message(csound, Str("OpenSL: GetInterface SL_IID_RECORD failed.\n"));
    goto end_recopen;
  } 
  // get the buffer queue interface
  result = (*params->recorderObject)->GetInterface(params->recorderObject,
                                                   SL_IID_ANDROIDSIMPLEBUFFERQUEUE,
						   &(params->recorderBufferQueue));
  if (SL_RESULT_SUCCESS != result) {
    csound->Message(csound, Str("OpenSL: GetInterface SL_IID_BUFFERQUEUE failed.\n"));
    goto end_recopen;
  } 
  // register callback on the buffer queue
  result = (*params->recorderBufferQueue)->RegisterCallback(params->recorderBufferQueue,
                                                            bqRecorderCallback,
							    params);
  if (SL_RESULT_SUCCESS != result) {
    csound->Message(csound, Str("OpenSL: RegisterCallback failed.\n"));
    goto end_recopen;
  } 
  result = (*params->recorderRecord)->SetRecordState(params->recorderRecord,
                                                     SL_RECORDSTATE_RECORDING);
  if (SL_RESULT_SUCCESS != result) {
    csound->Message(csound, Str("OpenSL: SetRecordState failed.\n"));
    goto end_recopen;
  } 

  if((params->recBuffer = (short *)
      params->csound->Calloc(params->csound,
                             params->inBufSamples*sizeof(short))) == NULL) {
    return -1;
  }
  memset(params->recBuffer, 0, params->inBufSamples*sizeof(short));
  (*params->recorderBufferQueue)->Enqueue(params->recorderBufferQueue,
					  params->recBuffer,
                                          params->inBufSamples*
                                          sizeof(short)/csound->GetNchnls_i(csound));
 end_recopen:
  return result;
}

int openSLInitInParams(open_sl_params *params){
  CSOUND *csound = params->csound;
  params->inBufSamples  = params->inParm.bufSamp_SW*csound->GetNchnls_i(csound);
  if((params->inputBuffer =
      (cs_float *)csound->Calloc(csound, params->inBufSamples*sizeof(cs_float)))
     == NULL){
    csound->Message(params->csound,
                    Str("Memory allocation failure in opensl module.\n"));
    return -1;
  }
  memset(params->inputBuffer, 0, params->inBufSamples*sizeof(cs_float));
  if((params->incb = csoundCreateCircularBuffer(csound,
                                                params->inParm.bufSamp_HW*
                                                csound->GetNchnls_i(csound),
                                                sizeof(cs_float)))== NULL) {
    return -1;
  }
  return OK;
}
/* open for audio input */
int androidrecopen_(CSOUND *csound, const csRtAudioParams *parm)
{
  CSOUND *p = csound;
  int returnVal;
  open_sl_params *params;
  params = (open_sl_params*) p->QueryGlobalVariable(p, "_openslGlobals");
  if (params == NULL) {
    if (p->CreateGlobalVariable(p, "_openslGlobals", sizeof(open_sl_params))
	!= 0)
      return -1;
    params = (open_sl_params*) p->QueryGlobalVariable(p, "_openslGlobals");
    memset(params, 0, sizeof(open_sl_params));
    params->csound = p;

    if(openSLCreateEngine(params) != SL_RESULT_SUCCESS) {
      csound->Message(csound, Str("OpenSL: engine create error.\n"));
      return -1;
    }
  }
  memcpy(&(params->inParm), parm, sizeof(csRtAudioParams));
  *(p->GetRtRecordUserData(p)) = (void*) params;
  returnVal = openSLInitInParams(params);
  if(returnVal !=  SL_RESULT_SUCCESS) {
    csound->Message(csound, Str("OpenSL: openSLInitInParams error (%d).\n"),
                    returnVal);
  }
  returnVal = openSLRecOpen(params);
  if(returnVal !=  SL_RESULT_SUCCESS) {
    csound->Message(csound, Str("OpenSL: openSLRecOpen error (%d).\n"),
                    returnVal);
    returnVal = -1;
  } else
    csound->Message(csound, Str("OpenSL: open for input.\n"));
  return returnVal;
}

/* close the I/O device entirely */
void androidrtclose_(CSOUND *csound)
{
  open_sl_params *params;
  params = (open_sl_params *) csound->QueryGlobalVariable(csound,
							  "_openslGlobals");
  if (params == NULL)
    return;
  params->run = 0;
  ATOMIC_SET(params->closing, 1);
  *(csound->GetRtRecordUserData(csound)) = NULL;
  *(csound->GetRtPlayUserData(csound)) = NULL;
  // destroy buffer queue audio player object, and invalidate
  // all associated interfaces
  if (params->bqPlayerObject != NULL) {
    SLuint32 state = SL_PLAYSTATE_PLAYING;
    int32_t queued = params->outcb != NULL ?
      csound->CheckCircularBuffer(csound, params->outcb, 0) : 0;
    int32_t frames = (queued + params->outBufSamples) /
      csound->GetNchnls(csound);
    int32_t timeout = (int32_t)
      ((frames * 1000) / csoundGetSr(csound)) + 100;
    if(timeout > 2000) timeout = 2000;
    while(timeout-- > 0 && !ATOMIC_GET(params->outputDone))
      usleep(1000);
    (*params->bqPlayerPlay)->SetPlayState(params->bqPlayerPlay,
                                          SL_PLAYSTATE_STOPPED);
    for(timeout = 2000; timeout > 0; timeout--) {
      (*params->bqPlayerPlay)->GetPlayState(params->bqPlayerPlay, &state);
      if(state == SL_PLAYSTATE_STOPPED)
        break;
      usleep(1000);
    }
    (*params->bqPlayerObject)->Destroy(params->bqPlayerObject);
    params->bqPlayerObject = NULL;
    params->bqPlayerPlay = NULL;
    params->bqPlayerBufferQueue = NULL;
    params->bqPlayerEffectSend = NULL;
  }

  // destroy audio recorder object, and invalidate all associated interfaces
  if (params->recorderObject != NULL) {
    SLuint32 state = SL_RECORDSTATE_RECORDING;
    int32_t timeout;
    (*params->recorderRecord)->SetRecordState(params->recorderRecord,
                                              SL_RECORDSTATE_STOPPED);
    for(timeout = 2000; timeout > 0; timeout--) {
      (*params->recorderRecord)->GetRecordState(params->recorderRecord, &state);
      if(state == SL_RECORDSTATE_STOPPED)
        break;
      usleep(1000);
    }
    (*params->recorderObject)->Destroy(params->recorderObject);
    params->recorderObject = NULL;
    params->recorderRecord = NULL;
    params->recorderBufferQueue = NULL;
  }

  // destroy output mix object, and invalidate all associated interfaces
  if (params->outputMixObject != NULL) {
    (*params->outputMixObject)->Destroy(params->outputMixObject);
    params->outputMixObject = NULL;
  }

  // destroy engine object, and invalidate all associated interfaces
  if (params->engineObject != NULL) {
    (*params->engineObject)->Destroy(params->engineObject);
    params->engineObject = NULL;
    params->engineEngine = NULL;
  }

  if(params->incb != NULL)
    csound->DestroyCircularBuffer(csound, params->incb);
  if(params->outcb != NULL)
    csound->DestroyCircularBuffer(csound, params->outcb);

  if (params->outputBuffer != NULL) {
    csound->Free(csound, params->outputBuffer);
    params->outputBuffer = NULL;
  }

  if (params->inputBuffer != NULL) {
    csound->Free(csound, params->inputBuffer);
    params->inputBuffer = NULL;
  }

  if (params->playBuffer != NULL) {
    csound->Free(csound, params->playBuffer);
    params->playBuffer = NULL;
  }

  if (params->recBuffer != NULL) {
    csound->Free(csound, params->recBuffer);
    params->recBuffer = NULL;
  }

  csound->DestroyGlobalVariable(csound, "_openslGlobals");
  csound->Message(csound, Str("Closing Csound realtime audio.\n"));

}
