/*
 * Csound.c: csound engine initialisation and setup
 *
 *
 * Copyright (C) 2001-2006 Michael Gogins, Matt Ingalls, John D. Ramsdell,
 *                         John P. ffitch, Istvan Varga, Victor Lazzarini,
 *                         Steven Yi
 *
 * License
 *
 * This software is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this software; if not, write to the Free Software
 * Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
 *
 */

#if defined(HAVE_UNISTD_H) || defined(__unix) || defined(__unix__)
#include <unistd.h>
#endif

#include "csoundCore.h"
#include "engine_clock.h"
#include "opcode.h"
#include "csound_orc_structs.h"
#include "csmodule.h"
#include "csound_orc_optimize.h"
#include "corfile.h"
#include "csound_standard_types.h"
#include "csGblMtx.h"
#include "fftlib.h"
#include <stdio.h>
#include <stdarg.h>
#include <signal.h>
#include <time.h>
#include <ctype.h>
#include <limits.h>
#ifdef HAVE_SYS_TYPES_H
#include <sys/types.h>
#endif
#if defined(WIN32) && !defined(__CYGWIN__)
#include <winsock2.h>
#include <windows.h>
#endif
#include <math.h>
#include "oload.h"
#include "fgens.h"
#include "namedins.h"
#include "pvfileio.h"
#include "fftlib.h"
#include "lpred.h"
#include "cs_par_base.h"
#include "arrays_internal.h"
#include "namedins.h"
#include "find_opcode.h"
#include "udo.h"

#if defined(linux) || defined(BSD) || defined(__HAIKU__) || defined(__EMSCRIPTEN__) ||         \
    defined(__CYGWIN__)
#define PTHREAD_SPINLOCK_INITIALIZER 0
#endif

#include "csound_standard_types.h"

#include "csdebug.h"
#include <time.h>

int32_t init0(CSOUND *csound);
int32_t init0_pending(CSOUND *csound);
int32_t kperf(CSOUND *csound);
static int32_t set_output_wait(CSOUND *csound, int32_t waiting);
void csound_close_audio(CSOUND *);
int32_t csound_cleanup(CSOUND *);
int32_t get_time_resolution(void);

int32_t csoundGetMidiOutPort(CSOUND *csound);
void csoundSendMidiMsg(CSOUND *csound, int32_t status,
                       int32_t data1, int32_t data2,
                       int32_t port);

void allocate_message_queue(CSOUND *csound);
int32_t playopen_dummy(CSOUND *, const csRtAudioParams *parm);
void rtplay_dummy(CSOUND *, const cs_float *outBuf, int32_t nbytes);
int32_t recopen_dummy(CSOUND *, const csRtAudioParams *parm);
int32_t rtrecord_dummy(CSOUND *, cs_float *inBuf, int32_t nbytes);
void rtclose_dummy(CSOUND *);
int32_t audio_dev_list_dummy(CSOUND *, CS_AUDIODEVICE *, int32_t);
int32_t midi_dev_list_dummy(CSOUND *, CS_MIDIDEVICE *, int32_t);

/* dummy real time MIDI functions */
int32_t DummyMidiInOpen(CSOUND *csound, void **userData, const char *devName);
int32_t DummyMidiRead(CSOUND *csound, void *userData, unsigned char *buf,
                      int32_t nbytes);
int32_t DummyMidiOutOpen(CSOUND *csound, void **userData, const char *devName);
int32_t DummyMidiWrite(CSOUND *csound, void *userData, const unsigned char *buf,
                       int32_t nbytes);
void csound_init_rand(CSOUND *);
void init_boolean_constants(CSOUND *);

static void set_util_sr(CSOUND *csound, cs_float sr);
static void set_util_nchnls(CSOUND *csound, int32_t nchnls);
static int32_t csoundDeprecate(CSOUND *csound, char *name,
                               char *o, char *i, int32_t deprec);
void memreset(CSOUND *);
cs_float csoundPow2(CSOUND *csound, cs_float a);
int32_t csoundInitStaticModules(CSOUND *);
void close_all_files(CSOUND *);
void csoundInputMessage(CSOUND *csound, const char *message);
int32_t isstrcod(cs_float);
int32_t csoundFtError(const FGDATA *ff, const char *s, ...);
void csound_aops_init_tables(CSOUND *cs);
void csoundDeleteAllGlobalVariables(CSOUND *csound);
void (*msgcallback_)(CSOUND *, int32_t, const char *, va_list) = NULL;
void *csoundDCTSetup(CSOUND *csound, int32_t FFTsize, int32_t d);
void csoundDCT(CSOUND *csound, void *p, cs_float *sig);
void message_dequeue(CSOUND *csound);
int32_t *orc_error_count(void);
int32_t csound_compile_tree(CSOUND *csound, TREE *root, int32_t async);
int32_t csound_compile_orc(CSOUND *csound, const char *str,
                                 int32_t async);
int32_t csoundReadScore(CSOUND *csound, const char *message);
void score_read_unwind(CSOUND *csound);
void csoundDefaultMessageCallback(CSOUND *, int32_t, const char *,
                                         va_list);
static INSTRTXT **csoundGetInstrumentList(CSOUND *csound);
static int32_t csoundDoCallback_(CSOUND *, void *, uint32_t);
static void reset(CSOUND *);
extern const OENTRY opcodlst_1[];

#define STRING_HASH(arg) STRSH(arg)
#define STRSH(arg) #arg

static void *csoundGetNamedGens(CSOUND *csound) {
  return csound->namedgen;
}

static long csoundGetInputBufferSize(CSOUND *csound) {
  return csound->oparms_.inbufsamps;
}

static long csoundGetOutputBufferSize(CSOUND *csound) {
  return csound->oparms_.outbufsamps;
}

static uint32_t csoundGetNchnls(CSOUND *csound) {
  return csound->nchnls;
}

static uint32_t csoundGetNchnlsInput(CSOUND *csound) {
  if (csound->inchnls >= 0)
    return (uint32_t)csound->inchnls;
  else
    return csound->nchnls;
}

static INSTRTXT **csoundGetInstrumentList(CSOUND *csound) {
  return csound->engineState.instrtxtp;
}
static void set_util_sr(CSOUND *csound, cs_float sr) {
  csound->esr = sr;
}
static void set_util_nchnls(CSOUND *csound, int32_t nchnls) {
  csound->nchnls = nchnls;
}

static const char *csoundGetStrsets(CSOUND *csound, int32_t n) {
  if (csound->strsets == NULL)
    return NULL;
  else
    return csound->strsets[n];
}

static int32_t csoundGetStrsetsMax(CSOUND *csound) {
  return csound->strsmax;
}

static const char *csoundFileError(CSOUND *csound, void *ff) {
  CSFILE *f = (CSFILE *)ff;
  switch (f->type) {
  case CSFILE_SND_W:
  case CSFILE_SND_R:
    return csound->SndfileStrError(csound, f->sf);
  default:
    return "";
  }
}

void print_csound_version(CSOUND *csound) {
#ifdef USE_DOUBLE
#ifdef BETA
  csoundMessageS(csound, CSOUNDMSG_INFO,
                 Str("--Csound version %s beta (double samples) %s\n"
                     "[commit: %s]\n"),
                 CS_PACKAGE_VERSION, CS_PACKAGE_DATE,
                 STRING_HASH(GIT_HASH_VALUE));
#else
  csoundMessageS(csound, CSOUNDMSG_INFO,
                 Str("--Csound version %s (double samples) %s\n"
                     "[commit: %s]\n"),
                 CS_PACKAGE_VERSION, CS_PACKAGE_DATE,
                 STRING_HASH(GIT_HASH_VALUE));
#endif
#else
#ifdef BETA
  csoundMessageS(csound, CSOUNDMSG_INFO,
                 Str("--Csound version %s beta (float samples) %s\n"
                     "[commit: %s]\n"),
                 CS_PACKAGE_VERSION, CS_PACKAGE_DATE,
                 STRING_HASH(GIT_HASH_VALUE));
#else
  csoundMessageS(csound, CSOUNDMSG_INFO,
                 Str("--Csound version %s (float samples) %s\n"
                     "[commit: %s]\n"),
                 CS_PACKAGE_VERSION, CS_PACKAGE_DATE,
                 STRING_HASH(GIT_HASH_VALUE));
#endif
#endif
}

void print_sndfile_version(CSOUND *csound) {
#ifdef USE_LIBSNDFILE
  char buffer[128];
  csound->SndfileCommand(csound, NULL, SFC_GET_LIB_VERSION, buffer, 128);
  csoundMessageS(csound, CSOUNDMSG_INFO, Str("using %s\n"), buffer);
#else
  csoundMessageS(csound, CSOUNDMSG_INFO, "%s\n", Str("not using libsndfile"));
#endif
}

void print_engine_parameters(CSOUND *csound) {
  csoundMessageS(csound, CSOUNDMSG_INFO, Str("sr = %.1f,"), csound->esr);
  csoundMessageS(csound, CSOUNDMSG_INFO, Str(" kr = %.3f,"), csound->ekr);
  csoundMessageS(csound, CSOUNDMSG_INFO, Str(" ksmps = %d\n"), csound->ksmps);
  csoundMessageS(csound, CSOUNDMSG_INFO, Str("0dBFS level = %.1f,"), csound->e0dbfs);
  csoundMessageS(csound, CSOUNDMSG_INFO, Str(" A4 tuning = %.1f\n"), csound->A4);
}

static void free_opcode_table(CSOUND *csound) {
  int32_t i;
  CS_HASH_TABLE_ITEM *bucket;

  for (i = 0; i < csound->opcodes->table_size; i++) {
    bucket = csound->opcodes->buckets[i];

    while (bucket != NULL) {
      CONS_CELL *head = bucket->value;
      while (head != NULL) {
        CONS_CELL *next = head->next;
        OENTRY *entry = head->value;
        if (entry != NULL) {
          if (entry->useropinfo != NULL) {
            csound->Free(csound, entry->opname);
            csound->Free(csound, entry->outypes);
          }
          csound->Free(csound, entry);
        }
        csound->Free(csound, head);
        head = next;
      }
      bucket = bucket->next;
    }
  }

  cs_hash_table_free(csound, csound->opcodes);
}

/** Module API csound->Event() calls are always synchronous
    as in csound->ReadScore() and csound->InputMessage()
 */
static void csoundEvent_(CSOUND *csound, int32_t type,
                         const cs_float *pfields, int32_t pnum) {
  csoundEvent(csound, type, pfields, pnum, 0);
}


static void create_opcode_table(CSOUND *csound) {

  int32_t err;

  if (csound->opcodes != NULL) {
    free_opcode_table(csound);
  }
  csound->opcodes = cs_hash_table_create(csound);

  /* Basic Entry1 stuff */
  err = csoundAppendOpcodes(csound, &(opcodlst_1[0]), -1);

  if (UNLIKELY(err))
    csoundDie(csound, Str("Error allocating opcode list\n"));

  /* Record the built-in before external modules can override out. */
  csound->builtin_variadic_out = find_opcode_exact(csound, "out", "", "y");
}

#define MAX_MODULES 64

static void csoundModuleListAdd(CSOUND *csound, char *drv, char *type) {
  MODULE_INFO **modules =
      (MODULE_INFO **)csoundQueryGlobalVariable(csound, "_MODULES");
  if (modules != NULL) {
    int32_t i = 0;
    while (modules[i] != NULL && i < MAX_MODULES) {
      if (!strcmp(modules[i]->module, drv))
        return;
      i++;
    }
    modules[i] = (MODULE_INFO *)csound->Malloc(csound, sizeof(MODULE_INFO));
    strNcpy(modules[i]->module, drv, 11);
    strNcpy(modules[i]->type, type, 11);
  }
}

static int32_t csoundGetRandSeed(CSOUND *csound, int32_t which) {
  if (which > 1)
    return csound->randSeed1;
  else
    return csound->randSeed2;
}

static int32_t *csoundRandSeed31(CSOUND *csound) {
  return &(csound->randSeed1);
}

static int32_t csoundGetDitherMode(CSOUND *csound) {
  return csound->dither_output;
}

static int32_t csoundGetReinitFlag(CSOUND *csound) {
  if (opcode_execution_phase(csound) != OPCODE_INIT)
    return 0;
  INSDS *ip = opcode_execution_instrument(csound);
  return ip != NULL ? ip->reinitflag : 0;
}

static int32_t csoundGetTieFlag(CSOUND *csound) {
  if (opcode_execution_phase(csound) != OPCODE_INIT)
    return 0;
  INSDS *ip = opcode_execution_instrument(csound);
  return ip != NULL ? ip->tieflag : 0;
}

cs_float csoundSystemSr(CSOUND *csound, cs_float val) {
  if (val > 0)
    csound->_system_sr = val;
  return csound->_system_sr;
}

/* get type from name */
 static const CS_TYPE *csoundGetType(CSOUND *csound, const char *type) {
  return csoundGetTypeWithVarTypeName(csound->typePool, type);
}

static const CSOUND_UTIL *csoundGetCsoundUtility(CSOUND *csound) {
  return &csound->csound_util;
}

/*
  exact selects the type of search
 */
static const OENTRY *csoundFindOpcode(CSOUND *csound, int32_t exact,
                                      char *opname, char *outargs,
                                      char *inargs) {
  if (exact)
    return find_opcode_exact(csound, opname, outargs, inargs);
  else
    return find_opcode_new(csound, opname, outargs, inargs);
}

// NB: function naming convention
// all API functions (host/module)
// csound***(), corresponding to csound->***()
// but not all marked  (only for host API)

static const CSOUND cenviron_ = {
    /* attributes  */
    csoundGetNchnls,
    csoundGetNchnlsInput,
    csoundGet0dBFS,
    csoundGetA4,
    csoundGetTieFlag,
    csoundGetReinitFlag,
    csoundGetInstrumentList,
    csoundGetStrsetsMax,
    csoundGetStrsets,
    csoundGetHostData,
    csoundGetCurrentTimeSamples,
    csoundGetInputBufferSize,
    csoundGetOutputBufferSize,
    csoundGetDebug,
    { csoundGetSizeOfCsFloat },
    csoundGetParams,
    csoundGetEnv,
    csoundSystemSr,
    csoundGetSr,
    csoundGetKr,
    csoundGetKcounter,
    /* channels */
    csoundGetChannelPtr,
    csoundListChannels,
    /* events and performance */
    csoundEvent_,   /* csoundEvent_ is csoundEvent arity - 1*/
    csoundGetScoreOffsetSeconds,
    csoundSetScoreOffsetSeconds,
    csoundRewindScore,
    csoundInputMessage,
    csoundReadScore,
    /* message printout */
    csoundMessage,
    csoundMessageS,
    csoundMessageV,
    csoundGetMessageLevel,
    csoundSetMessageLevel,
    csoundSetMessageCallback,
    /* arguments to opcodes and types*/
    csoundGetArgString,
    csoundStringArg2Insno,
    csoundStringArg2Name,
    csoundGetType,
    csoundGetTypePool,
    csoundAddVariableType,
    /* memory allocation */
    csoundAuxAlloc,
    csoundAuxAllocAligned,
    csoundAuxAllocAsync,
    csoundMalloc,
    csoundCalloc,
    csoundCallocAligned,
    csoundRealloc,
    csoundStrdup,
    csoundFree,
    /* function tables */
    csoundFTCreate,
    csoundFTAlloc,
    csoundFTFree,
    csoundFTFind,
    csoundGetNamedGens,
    csoundGetTableArgs,
    /* instance variables */
    csoundCreateInstanceVariable,
    csoundQueryInstanceVariable,
    /* global and config variable manipulation */
    csoundCreateGlobalVariable,
    csoundQueryGlobalVariable,
    csoundQueryGlobalVariableNoCheck,
    csoundDestroyGlobalVariable,
    csoundCreateConfigurationVariable,
    csoundSetConfigurationVariable,
    csoundParseConfigurationVariable,
    csoundQueryConfigurationVariable,
    csoundListConfigurationVariables,
    csoundDeleteConfigurationVariable,
    csoundCfgErrorCodeToString,
    /* FFT support */
    csoundRealFFT2Setup,
    csoundRealFFT2,
    csoundGetInverseRealFFTScale,
    csoundComplexFFT,
    csoundInverseComplexFFT,
    csoundGetInverseComplexFFTScale,
    csoundRealFFTMult,
    csoundDCTSetup,
    csoundDCT,
    /* LPC support */
    csoundAutoCorrelation,
    csoundLPsetup,
    csoundLPfree,
    csoundLPred,
    csoundLPCeps,
    csoundCepsLP,
    csoundLPrms,
    /* PVOC-EX system */
    csoundPVOC_CreateFile,
    csoundPVOC_OpenFile,
    csoundPVOC_Closefile,
    csoundPVOC_PutFrames,
    csoundPVOC_GetFrames,
    csoundPVOC_FrameCount,
    csoundPVOC_fseek,
    csoundPVOC_ErrorStr,
    csoundPVOCEX_LoadFile,
    /* error messages */
    csoundDie,
    csoundInitError,
    csoundPerfError,
    csoundFtError,
    csoundWarning,
    csoundDebugMsg,
    csoundLongJmp,
    csoundErrorMsg,
    csoundErrMsgV,
    /* random numbers */
    csoundGetRandomSeedFromTime,
    csoundSeedRandMT,
    csoundRandMT,
    csoundRand31,
    csoundRandSeed31,
    csoundGetRandSeed,
    /* threads and locks */
    csoundCreateThread,
    csoundJoinThread,
    csoundCreateThreadLock,
    csoundDestroyThreadLock,
    csoundWaitThreadLock,
    csoundNotifyThreadLock,
    csoundWaitThreadLockNoTimeout,
    csoundCreateMutex,
    csoundLockMutexNoWait,
    csoundLockMutex,
    csoundUnlockMutex,
    csoundDestroyMutex,
    csoundCreateBarrier,
    csoundDestroyBarrier,
    csoundWaitBarrier,
    csoundGetCurrentThreadId,
    csoundSleep,
    csoundInitTimerStruct,
    csoundGetRealTime,
    csoundGetCPUTime,
    /* circular buffer */
    csoundCreateCircularBuffer,
    csoundReadCircularBuffer,
    csoundWriteCircularBuffer,
    csoundCheckCircularBuffer,
    csoundPeekCircularBuffer,
    csoundGetSizeCircularBuffer,
    csoundGetElementSizeCircularBuffer,
    csoundFlushCircularBuffer,
    csoundDestroyCircularBuffer,
    /* File access */
    csoundFindInputFile,
    csoundFindOutputFile,
    csoundFileOpen,
    csoundNotifyFileOpened,
    csoundFileClose,
    csoundFileError,
    csoundFileOpenAsync,
    csoundReadAsync,
    csoundWriteAsync,
    csoundFSeekAsync,
    csoundRewriteHeader,
    csoundLoadSoundFile,
    csoundLoadMemoryfile,
    csoundFDRecord,
    csoundFDClose,
    csoundCreateFileHandle,
    csoundGetFileName,
    csoundType2CsfileType,
    csoundSndfileType2CsfileType,
    csoundType2String,
    csoundGetStrFormat,
    sndfileSampleSize,
    /* sndfile interface */
    csoundSndfileOpen,
    csoundSndfileOpenFd,
    csoundSndfileClose,
    csoundSndfileWrite,
    csoundSndfileRead,
    csoundSndfileWriteSamples,
    csoundSndfileReadSamples,
    csoundSndfileSeek,
    csoundSndfileSetString,
    csoundSndfileStrError,
    csoundSndfileCommand,
    /* generic callbacks */
    csoundRegisterKeyboardCallback,
    csoundRemoveKeyboardCallback,
    csoundRegisterResetCallback,
    /* hash table funcs */
    cs_hash_table_create,  // csoundCreateHashTable
    cs_hash_table_get,   //   csoundGetHashTable
    cs_hash_table_put,    // etc
    cs_hash_table_remove,
    cs_hash_table_free,
    cs_hash_table_get_key,
    cs_hash_table_keys,
    cs_hash_table_values,
    /* opcodes and instruments  */
    csoundAppendOpcode,
    csoundAppendOpcodes,
    csoundFindOpcode,
    /* RT audio IO and callbacks */
    csoundSetPlayopenCallback,
    csoundSetRtplayCallback,
    csoundSetRecopenCallback,
    csoundSetRtrecordCallback,
    csoundSetRtcloseCallback,
    csoundSetAudioDeviceListCallback,
    csoundGetRtRecordUserData,
    csoundGetRtPlayUserData,
    csoundGetDitherMode,
    /* MIDI and callbacks */
    csoundSetExternalMidiInOpenCallback,
    csoundSetExternalMidiReadCallback,
    csoundSetExternalMidiInCloseCallback,
    csoundSetExternalMidiOutOpenCallback,
    csoundSetExternalMidiWriteCallback,
    csoundSetExternalMidiOutCloseCallback,
    csoundSetExternalMidiErrorStringCallback,
    csoundSetMIDIDeviceListCallback,
    csoundModuleListAdd,  // csoundModuleListAdd
    csoundSendMidiMsg,
    csoundGetMidiOutPort,
    /* displays & graphs */
    csoundSetDisplay,    // csoundSetDisplay
    csoundDisplay,    // csoundDisplay
    csoundDeinitDisplay,   // csoundDeinitDisplay
    csoundInitDisplay,   // csoundInitDisplay
    csoundSetIsGraphable,
    csoundSetMakeGraphCallback,
    csoundSetDrawGraphCallback,
    csoundSetKillGraphCallback,
    csoundSetExitGraphCallback,
    /* miscellaneous */
    csoundGetCsoundUtility,
    csoundPow2,
    csoundLocalizeString,
    csoundStrtod, // csoundStrtod
    csoundSprintf, // csoundSprintf
    csoundSscanf,  // csoundSscanf
    csoundDeprecate,
    /* arrays & structs */
    csound_array_prepare_write_impl,
    csound_array_prepare_opcode_write_impl,
    csound_array_ensure_capacity_impl,
    csoundRegisterStruct,
    set_output_wait,
    csoundParseOrc,
    csoundCompileTree,
    csoundDeleteTree,
    csoundCompileOrc,
    /* space for API expansion: 40 slots */
    {NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
     NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
     NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
     NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,},
    /* ------- private data (not to be used by hosts or externals) ------- */

    /* -------- Callback pointers preserved by csoundReset() (between the two markers) -------- */
    .first_callback_ = (SUBR) NULL,
    .InputChannelCallback_ = (channelCallback_t) NULL,
    .OutputChannelCallback_ = (channelCallback_t) NULL,
    .csoundMessageCallback_ = csoundDefaultMessageCallback,
    .csoundMakeGraphCallback_ = (void (*)(CSOUND *, WINDAT *, const char *)) NULL,
    .csoundDrawGraphCallback_ = (void (*)(CSOUND *, WINDAT *windat)) NULL,
    .csoundKillGraphCallback_ = (void (*)(CSOUND *, WINDAT *windat)) NULL,
    .csoundExitGraphCallback_ = (int32_t (*)(CSOUND *)) NULL,
    .OpenSoundFileCallback_ = (void*(*)(CSOUND*, const char*, int32_t,  void*)) NULL,
    .OpenFileCallback_ = (FILE*(*)(CSOUND*, const char*, const char*)) NULL,
    .FileOpenCallback_ = (void(*)(CSOUND*, const char*, int32_t,  int32_t,  int32_t)) NULL,
    .last_callback_ = (SUBR) NULL,
    /* -------- Callback pointers not preserved by csoundReset() -------- */
    .playopen_callback = playopen_dummy,
    .rtplay_callback = rtplay_dummy,
    .recopen_callback = recopen_dummy,
    .rtrecord_callback = rtrecord_dummy,
    .rtclose_callback = rtclose_dummy,
    .audio_dev_list_callback = audio_dev_list_dummy,
    .midi_dev_list_callback = midi_dev_list_dummy,
    .doCsoundCallback = csoundDoCallback_,
    .kperf = kperf,
    .csoundMessageStringCallback = (void (*)(CSOUND *csound, int32_t attr, const char *str)) NULL,
    .spinrecv = (void (*)(CSOUND *)) NULL,
    .spoutran = (void (*)(CSOUND *)) NULL,
    .audrecv = (int32_t (*)(CSOUND *, cs_float *, int32_t)) NULL,
    .audtran = (void (*)(CSOUND *, const cs_float *, int32_t)) NULL,
    .debug_cb = NULL,
    /* -------- Engine state, rates and timing -------- */
    .hostdata = NULL,
    .engineState = { (CS_VAR_POOL*)NULL,
        (CS_HASH_TABLE *) NULL,
        (CS_HASH_TABLE *) NULL,
        -1,
        (INSTRTXT**)NULL,
        { NULL,
          {
            0,0,
            NULL, NULL, NULL, NULL,
            0,0,
            NULL,
            0},
          0,0,0,

          NULL,
          0,
          0,
          NULL,
          NULL,
          NULL,
          NULL,
          NULL,
          0,
          0,
          0,
          0,
          FL(0.0),
          NULL,
          NULL,
          0,
          0,
          0
        },
        NULL,
        MAXINSNO,
      },
    .engineStatus = 0,
    .ksmps = DFLT_KSMPS,
    .nchnls = DFLT_NCHNLS,
    .inchnls = -1,
    .kcounter = 0L,
    .performance_epoch = 0L,
    .global_kcounter = 0L,
    .esr = DFLT_SR,
    .ekr = DFLT_KR,
    .onedsr = FL(0.0),
    .onedksmps = FL(0.0),
    .onedkr = FL(0.0),
    .sicvt = FL(0.0),
    .kicvt = FL(0.0),
    .tpidsr = FL(-1.0),
    .pidsr = FL(-1.0),
    .mpidsr = FL(-1.0),
    .mtpdsr = FL(-1.0),
    .e0dbfs = DFLT_DBFS,
    .dbfs_to_float = FL(1.0) / DFLT_DBFS,
    .A4 = 440.0,
    ._system_sr = -1,
    .csoundScoreOffsetSeconds_ = FL(0.0),
    .reinitflag = 0,
    .tieflag = 0,
    .icurTimeSamples = 0l,
    .curTime_inc = 0l,
    .timeOffs = 0.0,
    .beatOffs = 0.0,
    .curBeat = 0.0,
    .curBeat_inc = 0.0,
    .ibeatTime = 0L,
    .prvbt = FL(0.0),
    .curbt = FL(0.0),
    .nxtbt = FL(0.0),
    .curp2 = FL(0.0),
    .nxtim = FL(0.0),
    .cyclesRemaining = 0,
    .advanceCnt = 0,
    .sampsNeeded = 0,
    .initonly = 0,
    .cpu_power_busy = FL(0.0),
    .exitjmp =
#if defined(MSVC) ||defined(__POWERPC__) || defined(MACOSX)
      {0}
#elif defined(LINUX) && !defined(__ANDROID__)
      {{{0}}}
#else
      {0}
#endif
    ,
    /* -------- Instruments, opcodes and modules -------- */
    .ids = (OPDS*) NULL,
    .curip = (INSDS*) NULL,
    .instr0 = (INSTRTXT *) NULL,
    .dead_instr_pool = (INSTRTXT**)NULL,
    .dead_instr_no = 0,
    .frstoff = NULL,
    .actanchor = {0},
    .typePool = (TYPE_POOL*)NULL,
    .opcodes = (CS_HASH_TABLE*)NULL,
    .opcodeInfo = NULL,
    .nrecs = 0,
    .csmodule_db = NULL,
    .dl_opcodes_oplibs = (char*) NULL,
    .opcodedirWasOK = 1,
    .utility_db = NULL,
    .modules_loaded = 0,
    .default_modules_loaded = 0,
    .use_only_orchfile = 0,
    .orcname_mode = 0,
    /* -------- Function tables, generators and lookup tables -------- */
    .flist = NULL,
    .maxfnum = 0,
    .gensub = NULL,
    .genmax = GENMAX+1,
    .namedgen = NULL,
    .genlabs = 300,
    .sinetable = NULL,
    .sinelength = 16384,
    .cpsocfrc = NULL,
    .logbase2 = NULL,
    .isintab = (int16*) NULL,
    .FFT_max_size = 0,
    .FFT_table_1 = NULL,
    .FFT_table_2 = NULL,
    .tseg = NULL,
    .tpsave = NULL,
    .revlpsum = 0L,
    /* -------- Score, events and parsing -------- */
    .orchname = NULL,
    .scorename = NULL,
    .commandLineArgCount = 0,
    .commandLineArgs = NULL,
    .orchstr = NULL,
    .scorestr = NULL,
    .scstr = (CORFIL*)NULL,
    .expanded_orc = NULL,
    .expanded_sco = NULL,
    .currevent = (EVTBLK*) NULL,
    .evt = { 0, NULL, NULL, 0, '\0', 0, FL(0.0),
      FL(0.0), NULL},
    .init_event = NULL,
    .frstbp = NULL,
    .omacros = NULL,
    .smacros = NULL,
    .orc_macros = NULL,
    .sectcnt = 0,
    .inerrcnt = 0,
    .synterrcnt = 0,
    .perferrcnt = 0,
    .total_assert_cnt = 0,
    .warped = 0,
    .unused_jumpset = 0,
    .inZero = 1,
    .orcLineOffset = 1,
    .scoLineOffset = 0,
    .csdname = NULL,
    .xfilename = (char*) NULL,
    .score_parser = 0,
    .score_srt = NULL,
    .op = NULL,
    .mode = 0,
    .print_version = 0,
    .opcodedir = NULL,
    .aftouch = 127,
    .keep_tmp = 0,
    .evtFuncChain = NULL,
    .OrcTrigEvts = NULL,
    .freeEvtNodes = NULL,
    .csoundIsScorePending_ = 1,
    .Mforcdecs = 0,
    .Mxtroffs = 0,
    .MTrkend = 0,
    .rngcnt = {0L },
    .rngflg = 0,
    .multichan = 0,
    /* -------- Global variables, configuration and strings -------- */
    .namedGlobals = NULL,
    .cfgVariableDB = NULL,
    .envVarDB = NULL,
    .chn_db = NULL,
    .strsmax = 0,
    .strsets = (char**) NULL,
    .scnt = 0,
    .strsiz = 0,
    .sstrlen = 0,
    .sstrbuf = (char*) NULL,
    .oparms = (OPARMS*) NULL,
    .oparms_ = {
        0,
        0, 1, 0,
        0, 0, 0, 0,
        0,
        1,
        1, 0, 135,
        0, 0,
        0,
        0, 0, 0, 0,
        0, 0,
        0, 0, 0,
        0.0,
        0.0f, 0.0f,
        0, 0,
        (char*) NULL, (char*) NULL,
        (char*) NULL, (char*) NULL, (char*) NULL,
        (char*) NULL, (char*) NULL,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        1,
        0,
        0,
        1,
        0,
        0,
        0.0,
        0,
        0.4,
        0,
        0,
        0,
        0.0,
        DFLT_SR, DFLT_KR,
        0,
        0,
        0,
        1000
      },
    .disable_csd_options = 0,
    .options_checked = 0,
    .inChar_ = -1,
    .enableMsgAttr = 1,
    .info_message_request = 0,
    .list_structs_request = 0,
    .list_opcodes_request = 0,
    .init_thread_jump = 0,
    /* -------- Realtime audio I/O and buffers -------- */
    .spin = NULL,
    .spout = NULL,
    .spout_tmp = NULL,
    .nspin = 0,
    .nspout = 0,
    .auxspin = NULL,
    .rtRecord_userdata = NULL,
    .rtPlay_userdata = NULL,
    .realtime_audio_flag = 0,
    .dither_output = 0,
    .enableHostImplementedAudioIO = 0,
    .enableHostImplementedMIDIIO = 0,
    .hostRequestedBufferSize = 0,
    .stdin_assign_flg = 0,
    .stdout_assign_flg = 0,
    .io_initialised = 0,
    .SVrecvbuf = {0, 0, {0}},
    .remoteGlobals = NULL,
    /* -------- MIDI -------- */
    .m_chnbp = { NULL },
    .midiGlobals = (MGLOBAL*) NULL,
    .midi_clock_pulse = 0,
    .midi_start = 0,
    .midi_continue = 0,
    .midi_stop = 0,
    .midiout_port = 0,
    /* -------- File I/O -------- */
    .Linepipe = NULL,
    .Linefd = 0,
    .file_io_thread = NULL,
    .file_io_start = 0,
    .file_io_threadlock = NULL,
    .file_io_pass = 0,
    .open_files = NULL,
    .retired_files = NULL,
    .pvFileTable = NULL,
    .pvNumFiles = 0,
    .pvErrorCode = 0,
    .memfiles = (MEMFIL*) NULL,
    .pvx_memfiles = NULL,
    .sndmemfiles = NULL,
    .diskin2_async_state = NULL,
    .filedir = {NULL},
    /* -------- Memory management -------- */
    .memalloc_db = NULL,
    .alloc_queue = NULL,
    .alloc_queue_items = 0,
    .alloc_queue_active = 0,
    .alloc_queue_stopping = 0,
    .alloc_queue_midi = 0,
    .midi_event_pending = 0,
    .alloc_queue_wp = 0,
    .searchPathCache = NULL,
    .reset_list = NULL,
    .csoundCallbacks_ = NULL,
    .csoundCallbackSerial = 0,
    /* -------- Locks and synchronisation -------- */
    .API_lock = NULL,
    .array_storage_lock = NULL,
    .array_storage_spinlock = SPINLOCK_INIT,
    .spoutlock = SPINLOCK_INIT,
    .spinlock = SPINLOCK_INIT,
    .memlock = SPINLOCK_INIT,
    .spinlock1 = SPINLOCK_INIT,
    .open_files_lock = SPINLOCK_INIT,
    .alloc_queue_spinlock = SPINLOCK_INIT,
    .alloc_spinlock = SPINLOCK_INIT,
    .instance_spinlock = SPINLOCK_INIT,
    .async_ref_spinlock = SPINLOCK_INIT,
    .rt_event_spinlock = SPINLOCK_INIT,
    .diskin2_async_lock = SPINLOCK_INIT,
    .osc_spinlock = SPINLOCK_INIT,
    .channel_spinlock = SPINLOCK_INIT,
    .line_event_spinlock = SPINLOCK_INIT,
    .realtime_locks_initialized = 0,
    /* -------- Threads, parallel execution and DAG -------- */
    .event_insert_thread = NULL,
    .event_insert_loop = 0,
    .init_pass_threadlock = NULL,
    .multiThreadedComplete = 0,
    .multiThreadedThreadInfo = NULL,
    .multiThreadedDag = NULL,
    .barrier1 = NULL,
    .barrier2 = NULL,
    .dag_changed = 1,
    .dag_num_active = 0,
    .dag_task_map = NULL,
    .dag_task_status = NULL,
    .dag_task_watch = NULL,
    .dag_wlmm = NULL,
    .dag_task_dep = NULL,
    .dag_task_max_size = 100,
    .init_turnoff_pending = NULL,
    .parflag = 0,
    .taskflag = NULL,
    /* -------- Message output -------- */
    .message_buffer = NULL,
    .message_string_queue_lock = 0,
    .message_string_queue_dropped = 0,
    .message_string_queue_items = 0,
    .message_string_queue_wp = 0,
    .message_string_queue = NULL,
    .msg_queue = NULL,
    .msg_queue_write = 0,
    .msg_queue_read = 0,
    .msg_queue_warned = 0,
    .delayederrormessages = NULL,
    .printerrormessagesflag = NULL,
    .osc_message_anchor = {NULL, NULL, NULL, 0, 0, NULL},
    /* -------- Random number generators -------- */
    .randSeed1 = 0,
    .randSeed2 = 0,
    .csRandState = NULL,
    .randState_ = { 0, { 0U } },
    .ugens4_rand_16 = 1000,
    .ugens4_rand_15 = 1000,
    .rndfrac = 0.5,
    /* -------- Display and graphs -------- */
    .isGraphable_ = 0,
    .disprep_fftcoefs = (cs_float*) NULL,
    .winEPS_globals = NULL,
    /* -------- Sound file metadata and analysis -------- */
    .maxamp = { FL(0.0) },
    .smaxamp = { FL(0.0) },
    .omaxamp = { FL(0.0) },
    .maxpos = {0},
    .smaxpos = {0},
    .omaxpos = {0},
    .peakchunks = 1,
    .SF_csd_licence = (char*) NULL,
    .SF_id_title = (char*) NULL,
    .SF_id_copyright = (char*) NULL,
    .SF_id_scopyright = -1,
    .SF_id_software = (char*) NULL,
    .SF_id_artist = (char*) NULL,
    .SF_id_comment = (char*) NULL,
    .SF_id_date = (char*) NULL,
    /* -------- Sub-module static state and API bookkeeping -------- */
    .sread = {
        .bp = NULL, .prvibp = NULL,
        .sp = NULL, .nxp = NULL,
        .op = 0, .warpin = 0, .linpos = 0, .lincnt = 0,
        .prvp2 = -FL(1.0), .clock_base = FL(0.0), .warp_factor = FL(1.0),
        .curmem = NULL,
        .memend = NULL,
        .prs = NULL,
        .last_name = -1,
        .inputs = NULL, .str = NULL,
        .input_size = 0, .input_cnt = 0,
        .sorted = NULL,
        .nocarry = 0
      },
    .onefileStatics = {
        NULL,
        NULL, NULL, NULL,
        0, 0
      },
    .lineventStatics = {
        NULL, NULL,
        0,
        {
          0, NULL, NULL, 0, 0, 0, FL(0.0), FL(0.0), NULL
        },
        NULL,
        0,
        NULL, NULL,
        0, NULL, 0
      },
    .musmonStatics = {
        {0,0}, {0,0},
        0, 0, 0, 0, 0,
      },
    .libsndStatics = {
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        0,
        0,
        0,0,
        0,
        0,
        0,0,
        1U,
        NULL, NULL,
        0,
        0, 0,
      },
    .csRtClock = NULL,
    .csdebug_data = 0,
    .debug_cb_data = NULL,
    .csound_util = {
      csoundAddUtility,
      csoundRunUtility,
      csoundListUtilities,
      csoundSetUtilityDescription,
      csoundGetUtilityDescription,
      set_util_sr,
      set_util_nchnls,
      SAsndgetset,
      sndgetset,
      getsndin
      },
    .instance_count = 0,
    .readlineCallback = NULL,
    .readlineUserData = NULL,
    .readlineRequestId = 0,
    .msg_queue_status = CSOUND_SUCCESS,
    .instr0_waiting = NULL,
    .instr0_waiting_count = 0,
    .marked_sections = {{NULL, 0, 0}},
    .line_event_work = NULL,
    .line_event_work_size = 0,
    .orcScan = {0},
    .lineventDiscardLine = 0,
    .provisionalStructs = NULL,
    .dag_active_snapshot = NULL,
    .dag_active_retired = NULL,
    .provisionalInstrs = NULL,
    .openCompiles = 0,
    .unownedStructs = 0,
    .udoPerfRaises = 0,

};

static CS_NORETURN void jump_to_landing(CSOUND *csound, int32_t n);

static CS_NORETURN void api_call_jump(API_CALL *call, int32_t n)
{
  api_call_unwind(call);
  if (call->forwardJumpDepth >= 0) {
    CSOUND *csound = call->csound;
    opcode_dataspace_unwind_to(call->forwardJumpDepth);
    api_call_end(call);
    csoundLongJmp(csound, CSOUND_EXITJMP_SUCCESS - (n != 0 ? n : 1));
  }
  API_CALL_LONGJMP(call->target, n);
}

/* The top API frame belongs to this thread and instance. Keep the render
   epoch active while a device waits, so a second performance is rejected. */
static int32_t set_output_wait(CSOUND *csound, int32_t waiting)
{
  API_CALL *call = api_call_of(csound);
  if (call == NULL) return 0;
  if (waiting && call->output == OUTPUT_DELIVERING) {
    call->output = OUTPUT_WAITING;
    csoundUnlockMutex(csound->API_lock);
    return 1;
  }
  if (!waiting && call->output == OUTPUT_WAITING) {
    csoundLockMutex(csound->API_lock);
    call->output = OUTPUT_DELIVERING;
    return 1;
  }
  return 0;
}

void csoundLongJmp(CSOUND *csound, int32_t retval) {
  set_output_wait(csound, 0);
  score_read_unwind(csound);
  live_tables_unwind(csound);
  compile_tables_unwind(csound, api_call_of(csound));
#ifdef CSOUND_WASI_REALTIME
  CSOUND_WASI_COMPILE_JUMP *compile = csoundWasiCompileJumpContext(csound);
  if (compile != NULL && compile->enabled) {
    opcode_execution_restore(compile->execution);
    longjmp(compile->target, retval == 0 ? 1 : retval);
  }
  /* A worker cannot unwind the control caller's stack or safely recover a
     partly initialized opcode. P1 proc_exit stops
     all threads; avoid callbacks and cleanup that could wait on held locks. */
  if (csoundWasiIsWorkerThread())
    _Exit(EXIT_FAILURE);
#endif
  int32_t n = CSOUND_EXITJMP_SUCCESS;

  n = (retval < 0 ? n + retval : n - retval) & (CSOUND_EXITJMP_SUCCESS - 1);
  // printf("**** n = %d\n", n);
  if (!n)
    n = CSOUND_EXITJMP_SUCCESS;
  jump_to_landing(csound, n);
}

static void jump_to_landing(CSOUND *csound, int32_t n) {
  API_CALL *call;
  opcode_dataspace_unwind_reclaim(csound);
  init_pass_unwind(csound, n);
  /* An API call on this thread takes the jump as its error, and the init
     pass that made the call, if one did, goes on: its context stays. So
     does a call that catches its jumps inside a compile's call, as the frame
     that held exitjmp did then; outside one, it is reset below, as for
     exitjmp. */
  call = api_call_of(csound);
  if (call != NULL && (!call->catching || api_call_takes_passes(csound)))
    api_call_jump(call, n);

  /* Realtime init owns these fields on the event thread. A performance-time
     exit may arrive while that thread is inside an opcode, so cleanup defers
     resetting the shared init context until after joining it. */
  if (csound->event_insert_thread == NULL) {
    csound->curip = NULL;
    csound->ids = NULL;
    csound->reinitflag = 0;
    csound->tieflag = 0;
    PERF_ATOMIC_ADD(csound->perferrcnt, csound->inerrcnt);
    csound->inerrcnt = 0;
  }
  else {
    /* tells the cleanup that it owes the reset */
    engine_status_set(csound, CS_STATE_JMP);
  }
  // printf("**** longjmp with %d\n", n);

  if (call != NULL)
    api_call_jump(call, n);
  opcode_execution_unwind(csound);
  longjmp(csound->exitjmp, n);
}

void jump_on(CSOUND *csound, int32_t n) {
  API_CALL *call = api_call_of(csound);
  compile_tables_unwind(csound, call);
  if (call != NULL)
    api_call_jump(call, n);
  opcode_execution_unwind(csound);
  longjmp(csound->exitjmp, n);
}



typedef struct csInstance_s {
  CSOUND *csound;
  struct csInstance_s *nxt;
} csInstance_t;

/* initialisation state: */
/* 0: not done yet, 1: complete, 2: in progress, -1: failed */
static volatile int32_t init_done = 0;
/* chain of allocated Csound instances */
static volatile csInstance_t *instance_list = NULL;
/* non-zero if performance should be terminated now */
static volatile int32_t exitNow_ = 0;

#if !defined(WIN32)
static void destroy_all_instances(void) {
  volatile csInstance_t *p;

  csoundLock();
  init_done = -1; /* prevent the creation of any new instances */
  if (instance_list == NULL) {
    csoundUnLock();
    return;
  }
  csoundUnLock();
  csoundSleep(250);
  while (1) {
    csoundLock();
    p = instance_list;
    csoundUnLock();
    if (p == NULL) {
      break;
    }
    csoundDestroy(p->csound);
  }
}
#endif

#if defined(ANDROID) ||                                                        \
    (!defined(LINUX) && !defined(SGI) && !defined(__HAIKU__) &&                \
     !defined(__BEOS__) && !defined(__MACH__) && !defined(__EMSCRIPTEN__))

static char *signal_to_string(int32_t sig) {
  switch (sig) {
#ifdef SIGHUP
  case SIGHUP:
    return "Hangup";
#endif
#ifdef SIGINT
  case SIGINT:
    return "Interrupt";
#endif
#ifdef SIGQUIT
  case SIGQUIT:
    return "Quit";
#endif
#ifdef SIGILL
  case SIGILL:
    return "Illegal instruction";
#endif
#ifdef SIGTRAP
  case SIGTRAP:
    return "Trace trap";
#endif
#ifdef SIGABRT
  case SIGABRT:
    return "Abort";
#endif
#ifdef SIGBUS
  case SIGBUS:
    return "BUS error";
#endif
#ifdef SIGFPE
  case SIGFPE:
    return "Floating-point exception";
#endif
#ifdef SIGUSR1
  case SIGUSR1:
    return "User-defined signal 1";
#endif
#ifdef SIGSEGV
  case SIGSEGV:
    return "Segmentation violation";
#endif
#ifdef SIGUSR2
  case SIGUSR2:
    return "User-defined signal 2";
#endif
#ifdef SIGPIPE
  case SIGPIPE:
    return "Broken pipe";
#endif
#ifdef SIGALRM
  case SIGALRM:
    return "Alarm clock";
#endif
#ifdef SIGTERM
  case SIGTERM:
    return "Termination";
#endif
#ifdef SIGSTKFLT
  case SIGSTKFLT:
    return "???";
#endif
#ifdef SIGCHLD
  case SIGCHLD:
    return "Child status has changed";
#endif
#ifdef SIGCONT
  case SIGCONT:
    return "Continue";
#endif
#ifdef SIGSTOP
  case SIGSTOP:
    return "Stop, unblockable";
#endif
#ifdef SIGTSTP
  case SIGTSTP:
    return "Keyboard stop";
#endif
#ifdef SIGTTIN
  case SIGTTIN:
    return "Background read from tty";
#endif
#ifdef SIGTTOU
  case SIGTTOU:
    return "Background write to tty";
#endif
#ifdef SIGURG
  case SIGURG:
    return "Urgent condition on socket ";
#endif
#ifdef SIGXCPU
  case SIGXCPU:
    return "CPU limit exceeded";
#endif
#ifdef SIGXFSZ
  case SIGXFSZ:
    return "File size limit exceeded ";
#endif
#ifdef SIGVTALRM
  case SIGVTALRM:
    return "Virtual alarm clock ";
#endif
#ifdef SIGPROF
  case SIGPROF:
    return "Profiling alarm clock";
#endif
#ifdef SIGWINCH
  case SIGWINCH:
    return "Window size change ";
#endif
#ifdef SIGIO
  case SIGIO:
    return "I/O now possible";
#endif
#ifdef SIGPWR
  case SIGPWR:
    return "Power failure restart";
#endif
  default:
    return "???";
  }
}

#ifdef ANDROID
static void psignal_(int sig, char *str) {
  fprintf(stderr, "%s: %s\n", str, signal_to_string(sig));
}
#else
#if !defined(__CYGWIN__) && !defined(BSD)
void psignal(int sig, const char *str) {
  fprintf(stderr, "%s: %s\n", str, signal_to_string(sig));
}
#endif
#endif
#elif defined(__BEOS__)
static void psignal_(int sig, char *str) {
  fprintf(stderr, "%s: %s\n", str, strsignal(sig));
}
#endif

static void signal_handler(int sig) {
#if defined(HAVE_EXECINFO_H) && !defined(ANDROID)
#include <execinfo.h>

  {
    int32_t j, nptrs;
#define SIZE 100
    void *buffer[SIZE];
    char **strings;

    nptrs = backtrace(buffer, SIZE);
    printf("backtrace() returned %d addresses\n", nptrs);

    /* The call backtrace_symbols_fd(buffer, nptrs, STDOUT_FILENO)
       would produce similar output to the following: */

    strings = backtrace_symbols(buffer, nptrs);
    if (UNLIKELY(strings == NULL)) {
      perror("backtrace_symbols");
      exit(EXIT_FAILURE);
    }

    for (j = 0; j < nptrs; j++)
      printf("%s\n", strings[j]);

    free(strings);
  }
#endif

#if defined(SIGPIPE)
  if (sig == (int32_t)SIGPIPE) {
#ifdef ANDROID
    psignal_(sig, "Csound ignoring SIGPIPE");
#elif !defined(__wasm__)
    psignal(sig, "Csound ignoring SIGPIPE");
#endif
    return;
  }
#endif
#ifdef ANDROID
  psignal_(sig, "Csound tidy up");
#elif !defined(__wasm__)
  psignal(sig, "Csound tidy up");
#endif
#if !defined(__wasi__)
  if ((sig == (int32_t)SIGINT || sig == (int32_t)SIGTERM) && !exitNow_) {
    exitNow_ = -1;
    return;
  }
  exit(1);
#endif
}

static const int32_t sigs[] = {
#if defined(LINUX) || defined(SGI) || defined(sol) || defined(__MACH__)
    SIGHUP, SIGINT, SIGQUIT, SIGILL,  SIGTRAP, SIGABRT, SIGIOT,
    SIGBUS, SIGFPE, SIGSEGV, SIGPIPE, SIGTERM, SIGXCPU, SIGXFSZ,
#elif defined(WIN32)
    SIGINT, SIGILL, SIGABRT, SIGFPE, SIGSEGV, SIGTERM,
#elif defined(__EMX__)
    SIGHUP, SIGINT,  SIGQUIT, SIGILL,  SIGTRAP, SIGABRT, SIGBUS,
    SIGFPE, SIGUSR1, SIGSEGV, SIGUSR2, SIGPIPE, SIGTERM, SIGCHLD,
#endif
    -1};

static void install_signal_handler(void) {
  uint32_t i;
  for (i = 0; sigs[i] >= 0; i++) {
    signal(sigs[i], signal_handler);
  }
}



 int32_t csoundInitialize(int32_t flags) {
  int32_t n;

  do {
    csoundLock();
    n = init_done;
    switch (n) {
    case 2:
      csoundUnLock();
      csoundSleep(1);
    case 0:
      break;
    default:
      csoundUnLock();
      return n;
    }
  } while (n);
  init_done = 2;
  csoundUnLock();
  if (get_time_resolution() != 0) {
    csoundLock();
    init_done = -1;
    csoundUnLock();
    return -1;
  }
  if (!(flags & CSOUNDINIT_NO_SIGNAL_HANDLER)) {
    install_signal_handler();
  }
#if !defined(WIN32)
  if (!(flags & CSOUNDINIT_NO_ATEXIT))
    atexit(destroy_all_instances);
#endif
  csoundLock();
  init_done = 1;
  csoundUnLock();
  return 0;
}

 CSOUND *csoundCreate(void *hostdata, const char *opcodedir) {
  CSOUND *csound;
  csInstance_t *p;
  CSOUND_DEFAULT_SUBNORMAL_MODE();

  if (init_done != 1) {
    if (csoundInitialize(0) < 0)
      return NULL;
  }
  csound = (CSOUND *)malloc(sizeof(CSOUND));
  if (UNLIKELY(csound == NULL))
    return NULL;
  memcpy(csound, &cenviron_, sizeof(CSOUND));
  init_getstring(csound);
  csound->oparms = &(csound->oparms_);
  csound->hostdata = hostdata;
  p = (csInstance_t *)malloc(sizeof(csInstance_t));
  if (UNLIKELY(p == NULL)) {
    free(csound);
    return NULL;
  }
  csoundLock();
  p->csound = csound;
  p->nxt = (csInstance_t *)instance_list;
  instance_list = p;
  csoundUnLock();
  // no csoundStrdup yet so we use strdup and
  // free it later in csoundDestroy
  if (opcodedir != NULL)
    csound->opcodedir = strdup(opcodedir);
  csoundReset(csound);
  csound->API_lock = csoundCreateMutex(1);
  /* This is the inverse of the structured-array protocol's functional
     spinlock test in csound_standard_types.c. */
#if !defined(MSVC) && !defined(MACOSX) && \
    !(defined(__GNUC__) && \
      (defined(HAVE_PTHREAD_SPIN_LOCK) || defined(HAVE_ATOMIC_BUILTIN)))
  csound->array_storage_lock = csoundCreateMutex(0);
#endif
  allocate_message_queue(csound);
  // version is displayed by default, can be suppressed via --suppress-version
  csound->print_version = 1;
  return csound;
}

typedef struct CsoundCallbackEntry_s CsoundCallbackEntry_t;
/* csoundDoCallback_ depends on entries being inserted only at the head of
   the list, each with a serial higher than any before it. */
struct CsoundCallbackEntry_s {
  uint32_t typeMask;
  CsoundCallbackEntry_t *nxt;
  void *userData;
  int32_t (*func)(void *, void *, uint32_t);
  uint64_t serial; /* higher than that of every entry registered before it */
};

 void csoundDestroy(CSOUND *csound) {
  csInstance_t *p, *prv = NULL;

  csoundLock();
  p = (csInstance_t *)instance_list;
  while (p != NULL && p->csound != csound) {
    prv = p;
    p = p->nxt;
  }
  if (p == NULL) {
    csoundUnLock();
    return;
  }
  if (prv == NULL)
    instance_list = p->nxt;
  else
    prv->nxt = p->nxt;
  csoundUnLock();
  free(p);

  reset(csound);

  if (csound->csoundCallbacks_ != NULL) {
    CsoundCallbackEntry_t *pp, *nxt;
    pp = (CsoundCallbackEntry_t *)csound->csoundCallbacks_;
    do {
      nxt = pp->nxt;
      free((void *)pp);
      pp = nxt;
    } while (pp != (CsoundCallbackEntry_t *)NULL);
  }
  /* no callback is left to call into them */
  csoundCloseFailedModules(csound);
  if (csound->API_lock != NULL) {
    // csoundLockMutex(csound->API_lock);
    csoundDestroyMutex(csound->API_lock);
  }
  if (csound->array_storage_lock != NULL) {
    csoundDestroyMutex(csound->array_storage_lock);
  }
  // free opcodedir
  free(csound->opcodedir);
  /* clear the pointer */
  // *(csound->self) = NULL;
  free((void *)csound);
}

 int32_t csoundGetVersion(void) {
  return (int32_t)(CS_VERSION * 1000 + CS_SUBVER * 10 + CS_PATCHLEVEL);
}

 void *csoundGetHostData(CSOUND *csound) {
  return csound->hostdata;
}

 void csoundSetHostData(CSOUND *csound, void *hostData) {
  csound->hostdata = hostData;
}


/* csound_compile_tree, taking the jumps made inside it at the call's
   target: this frame's, and the API_CALL its caller's, as for
   csound_compile_orc. */
static CS_NOINLINE int32_t compile_tree_own_jumps(CSOUND *csound,
                                                  API_CALL *call, TREE *root,
                                                  int32_t async)
{
  int32_t retVal;
  if ((retVal = setjmp(call->target)))
    return retVal;
  return csound_compile_tree(csound, root, async);
}

int32_t csoundCompileTree(CSOUND *csound, TREE *root, int32_t async) {
  API_CALL call;
  int32_t retVal;
  /* A standalone tree can come from another thread, or precede a failed
     parse on this one. Preserve any enclosing compiler's diagnostics. */
  int32_t savedErrors = *orc_error_count();
  *orc_error_count() = 0;
  open_compile(csound);
  api_call_begin(csound, &call);
  retVal = compile_tree_own_jumps(csound, &call, root, async);
  api_call_end(&call);
  close_compile(csound);
  *orc_error_count() = savedErrors;
  /* the first jump that an init pass of the global code took */
  return call.jumped ? call.jumped : retVal;
}

 int32_t csoundCompileOrc(CSOUND *csound, const char *str,
                                int32_t async) {
  return csound_compile_orc(csound, str, async);
}

static CS_NOINLINE cs_float eval_code_body(CSOUND *csound, const char *str)
{
  if (str == NULL || csound_compile_orc(csound, str, 0) != CSOUND_SUCCESS)
    return FL(0.0);
  /* The block evaluated: before the start its global code runs below, and
     a compilestr in it puts another global instrument in instr 0's place. */
  if (csound->API_lock != NULL)
    csoundLockMutex(csound->API_lock);
  INSTRTXT *evaluated = csound->instr0;
  if (csound->API_lock != NULL)
    csoundUnlockMutex(csound->API_lock);
  if (!(csound->engineStatus & CS_STATE_COMP)) {
    init0_pending(csound);
  }
  if (csound->API_lock != NULL)
    csoundLockMutex(csound->API_lock);
  cs_float retval = (evaluated != NULL && evaluated->instance != NULL)
                    ? evaluated->instance[0].retval
                    : FL(0.0);
  if (csound->API_lock != NULL)
    csoundUnlockMutex(csound->API_lock);
  return retval;
}

static CS_NOINLINE cs_float eval_code_own_jumps(CSOUND *csound, API_CALL *call,
                                               const char *str)
{
  if (setjmp(call->target) != 0)
    return FL(0.0);
  return eval_code_body(csound, str);
}

cs_float csoundEvalCode(CSOUND *csound, const char *str)
{
  if (!api_call_running(csound)) {
    API_CALL call;
    cs_float retval;
    api_call_begin(csound, &call);
    retval = eval_code_own_jumps(csound, &call, str);
    api_call_end(&call);
    return retval;
  }
  return eval_code_body(csound, str);
}


 uint32_t csoundGetChannels(CSOUND *csound, int32_t isInput) {
  if (isInput)
    return csoundGetNchnlsInput(csound);
  else
    return csoundGetNchnls(csound);
}

 int64_t csoundGetCurrentTimeSamples(CSOUND *csound) {
  // icurTimeSamples is frames updated in ksmps-blocks
  return engine_time_samples(csound);
}

 cs_float csoundGetSr(CSOUND *csound) {
  return csound->esr;
}

 cs_float csoundGetKr(CSOUND *csound) {
  return csound->ekr;
}

 uint32_t csoundGetKsmps(CSOUND *csound) {
  return csound->ksmps;
}

 cs_float csoundGet0dBFS(CSOUND *csound) {
  return csound->e0dbfs;
}

uint64_t csoundGetKcounter(CSOUND *csound) {
  return engine_kcounter(csound);
}

 cs_float csoundGetA4(CSOUND *csound) {
  return (cs_float)csound->A4;
}

 int32_t csoundErrCnt(CSOUND *csound) {
  return PERF_ATOMIC_GET(csound->perferrcnt);
}

 cs_float *csoundGetSpin(CSOUND *csound) {
  return csound->spin;
}

 const cs_float *csoundGetSpout(CSOUND *csound) {
  return csound->spout;
}

 const char *csoundGetOutputName(CSOUND *csound) {
  return (const char *)csound->oparms_.outfilename;
}

 const char *csoundGetInputName(CSOUND *csound) {
  return (const char *)csound->oparms_.infilename;
}


 void csoundKeyPress(CSOUND *csound, char c) {
  csound->inChar_ = (int32_t)((unsigned char)c);
}

 void
csoundSetInputChannelCallback(CSOUND *csound,
                              channelCallback_t inputChannelCalback) {
  csound->InputChannelCallback_ = inputChannelCalback;
}

 void
csoundSetOutputChannelCallback(CSOUND *csound,
                               channelCallback_t outputChannelCalback) {
  csound->OutputChannelCallback_ = outputChannelCalback;
}


 int32_t csoundSetIsGraphable(CSOUND *csound, int32_t isGraphable) {
  int32_t prv = csound->isGraphable_;
  csound->isGraphable_ = isGraphable;
  return prv;
}

 void csoundSetMakeGraphCallback(CSOUND *csound,
                                       void (*makeGraphCB)(CSOUND *csound,
                                                           WINDAT *windat,
                                                           const char *name)) {
  csound->csoundMakeGraphCallback_ = makeGraphCB;
}

 void csoundSetDrawGraphCallback(
    CSOUND *csound, void (*drawGraphCallback)(CSOUND *csound, WINDAT *windat)) {
  csound->csoundDrawGraphCallback_ = drawGraphCallback;
}

 void csoundSetKillGraphCallback(
    CSOUND *csound, void (*killGraphCallback)(CSOUND *csound, WINDAT *windat)) {
  csound->csoundKillGraphCallback_ = killGraphCallback;
}

 void csoundSetExitGraphCallback(CSOUND *csound,
                                       int32_t (*exitGraphCallback)(CSOUND *)) {
  csound->csoundExitGraphCallback_ = exitGraphCallback;
}

/*
 * OPCODES
 */
static OENTRY *find_shared_udo_entry(CONS_CELL *head, const OENTRY *prototype,
                                     const char *name) {
  for (CONS_CELL *cell = head; cell != NULL; cell = cell->next) {
    OENTRY *entry = cell->value;
    if (entry->init == prototype->init && entry->perf == prototype->perf &&
        entry->deinit == prototype->deinit &&
        strcmp(entry->opname, name) == 0 && entry->outypes != NULL &&
        entry->intypes != NULL &&
        strcmp(entry->outypes, prototype->outypes) == 0 &&
        strcmp(entry->intypes, prototype->intypes) == 0)
      return entry;
  }
  return NULL;
}

static CS_NOINLINE int32_t opcode_list_new_oentry(CSOUND *csound,
                                                  const OENTRY *ep,
                                                  int32_t prepend,
                                                  OPCODINFO *udo) {
  CONS_CELL *head;
  OENTRY *entryCopy;
  char *shortName;
  if (UNLIKELY(ep->opname == NULL || csound->opcodes == NULL))
    return CSOUND_ERROR;

  shortName = get_opcode_short_name(csound, ep->opname);
  head = cs_hash_table_get(csound, csound->opcodes, shortName);
  const OENTRY *prototype = NULL;
  OENTRY *shared = NULL;
  if (udo != NULL && !prepend && head != NULL) {
    prototype = find_opcode(csound, "##userOpcode");
    /* Ordinary overloads can bind first to an earlier void entry. Keep the
       appended placeholder and the shared callback used by both bodies. */
    shared = find_shared_udo_entry(head, prototype, ep->opname);
  }
  /* A fresh entry can be selected by another parse before this one merges,
     or after it is discarded. Inherit the body in service for its signature.
     Registration and merge both hold the opcode registry mutex. */
  if (udo != NULL && shared == NULL && head != NULL) {
    for (OPCODINFO *prior = csound->opcodeInfo; prior != NULL; prior = prior->prv) {
      if (strcmp(prior->name, udo->name) == 0 &&
          strcmp(prior->outtypes, udo->outtypes) == 0 &&
          inargs_match(prior->intypes, udo->intypes) == 0) {
        udo->latest = prior->latest;
        break;
      }
    }
  }
  entryCopy = csound->Malloc(csound, sizeof(OENTRY));
  memcpy(entryCopy, shared == NULL ? ep : prototype, sizeof(OENTRY));
  entryCopy->opname = ep->opname;
  entryCopy->useropinfo = shared == NULL ? udo : NULL;

  int32_t state = live_tables_lock(csound);
  if (head != NULL) {
    if (prepend) {
      /* Prepend new entry so redefinitions are found first */
      CONS_CELL *newHead = cs_cons(csound, entryCopy, head);
      cs_hash_table_put(csound, csound->opcodes, shortName, newHead);
    } else {
      /* Append to preserve polymorphic opcode ordering */
      cs_cons_append(head, cs_cons(csound, entryCopy, NULL));
    }
  } else {
    head = cs_cons(csound, entryCopy, NULL);
    cs_hash_table_put(csound, csound->opcodes, shortName, head);
  }
  live_tables_unlock(csound, state);

  ATOMIC_INCR(csound->opcode_def_generation);
  if (shortName != ep->opname) {
    csound->Free(csound, shortName);
  }

  if (udo != NULL) {
    if (shared != NULL) {
      /* Notes call through this entry already. Until the new body is merged
         they need the one that is in service. */
      if (shared->useropinfo != NULL)
        udo->latest = ((OPCODINFO *)shared->useropinfo)->latest;
      shared->useropinfo = udo;
      shared->dsblksiz = ep->dsblksiz;
      shared->outypes = ep->outypes;
      shared->intypes = ep->intypes;
      shared->flags |= ep->flags;
    }
    OENTRY *entry = shared != NULL ? shared : entryCopy;
    udo->oentry = entry;
    state = live_tables_lock(csound);
    udo->prv = csound->opcodeInfo;
    csound->opcodeInfo = udo;
    live_tables_unlock(csound, state);
    /* UDO definitions are already visible while this parse is verified. */
    return add_opcode_def(csound, entry);
  }
  return CSOUND_SUCCESS;
}

typedef struct {
  const OENTRY *entries;
  int32_t count;
  int32_t prepend;
  OPCODINFO *udo;
} OPCODE_REGISTRATION;

static int32_t register_opcode_entries(CSOUND *csound, void *data) {
  const OPCODE_REGISTRATION *registration = data;
  const OENTRY *entry = registration->entries;
  int32_t result = CSOUND_SUCCESS;
  for (int32_t i = 0; i < registration->count && entry->opname != NULL;
       i++, entry++) {
    int32_t error = opcode_list_new_oentry(csound, entry, registration->prepend,
                                           registration->udo);
    if (UNLIKELY(error != CSOUND_SUCCESS)) {
      csoundErrorMsg(csound, registration->prepend
                    ? Str("Failed to prepend opcode entry for %s.\n")
                    : Str("Failed to allocate opcode entry for %s.\n"),
                     entry->opname);
      result = error;
    }
  }
  return result;
}

int32_t register_udo_entry(CSOUND *csound, const OENTRY *entry, int32_t prepend,
                           OPCODINFO *info) {
  OPCODE_REGISTRATION registration = {entry, 1, prepend, info};
  return with_opcode_registry_lock(csound, register_opcode_entries,
                                   &registration);
}

 int32_t csoundAppendOpcode(CSOUND *csound,
                              const char *opname, size_t dsblksiz, int32_t flags,
                              const char *outypes, const char *intypes,
                              int32_t (*init)(CSOUND *, void *),
                              int32_t (*perf)(CSOUND *, void *),
                              int32_t (*deinit)(CSOUND *, void *))
{
  OENTRY  tmpEntry = {0};
  if (UNLIKELY(opname == NULL))
    return CSOUND_ERROR;
  tmpEntry.opname     = (char*) opname;
  tmpEntry.dsblksiz   =  dsblksiz;
  tmpEntry.flags      =  flags;
  tmpEntry.outypes    = (char*) outypes;
  tmpEntry.intypes    = (char*) intypes;
  tmpEntry.init     = init;
  tmpEntry.perf     = perf;
  tmpEntry.deinit     = deinit;
  return csoundAppendOpcodes(csound, &tmpEntry, 1);
}

/**
 * Appends a list of opcodes implemented by external software to Csound's
 * internal opcode list. The list should either be terminated with an entry
 * that has a NULL opname, or the number of entries (> 0) should be specified
 * in 'n'. Returns zero on success.
 */

int32_t csoundAppendOpcodes(CSOUND *csound, const OENTRY *opcodeList,
                            int32_t n) {
  if (UNLIKELY(opcodeList == NULL))
    return -1;
  OPCODE_REGISTRATION registration = {opcodeList, n > 0 ? n : INT32_MAX, 0, NULL};
  return with_opcode_registry_lock(csound, register_opcode_entries,
                                   &registration);
}

/**
 * Prepends a list of opcodes to Csound's internal opcode list.
 * Used for UDO redefinitions so new definitions are found first.
 * Returns zero on success.
 */
int32_t csoundPrependOpcodes(CSOUND *csound, const OENTRY *opcodeList,
                             int32_t n) {
  if (UNLIKELY(opcodeList == NULL))
    return -1;
  OPCODE_REGISTRATION registration = {opcodeList, n > 0 ? n : INT32_MAX, 1, NULL};
  return with_opcode_registry_lock(csound, register_opcode_entries,
                                   &registration);
}

static int32_t csoundDeprecate(CSOUND *csound, char *name,
                        char *o, char *i, int32_t deprec) {
  OENTRY *e = (OENTRY *)
    csound->FindOpcode(csound, 1, name, o, i);
  if(e) {
    e->deprecated = deprec;
    return CSOUND_SUCCESS;
  } else return CSOUND_ERROR;
}

 int32_t csoundGetModule(CSOUND *csound, int32_t no, char **module,
                               char **type) {
  MODULE_INFO **modules;
  /* Module enumeration implies the default directories have been scanned.
     A host may call this first. Once they have been, nothing is loaded
     again. */
  if (UNLIKELY(!csound->default_modules_loaded &&
               csoundCatchJump(csound, csoundLoadDefaultModules)
                   != CSOUND_SUCCESS))
    return CSOUND_ERROR;
  modules =
      (MODULE_INFO **)csoundQueryGlobalVariable(csound, "_MODULES");
  if (UNLIKELY(modules == NULL || no >= MAX_MODULES || modules[no] == NULL))
    return CSOUND_ERROR;
  *module = modules[no]->module;
  *type = modules[no]->type;
  return CSOUND_SUCCESS;
}

 int32_t csoundLoadPlugins(CSOUND *csound, const char *dir) {
  if (dir != NULL) {
    csound->Message(csound, Str("loading plugins from %s\n"), dir);
    int32_t err = csoundLoadAndInitModules(csound, dir);
    if (!err) {
      return CSOUND_SUCCESS;
    } else
      return err;
  } else
    return CSOUND_ERROR;
}

/**
 * Register a function to be called by csoundReset(), in reverse order
 * of registration, before unloading external modules. The function takes
 * the Csound instance pointer as the first argument, and the pointer
 * passed here as 'userData' as the second, and is expected to return zero
 * on success.
 * The return value of csoundRegisterResetCallback() is zero on success.
 */
typedef struct resetCallback_s {
  void *userData;
  int32_t (*func)(CSOUND *, void *);
  struct resetCallback_s *nxt;
} resetCallback_t;

int32_t csoundRegisterResetCallback(CSOUND *csound, void *userData,
                                    int32_t (*func)(CSOUND *, void *)) {
  resetCallback_t *dp = (resetCallback_t *)malloc(sizeof(resetCallback_t));

  if (UNLIKELY(dp == NULL))
    return CSOUND_MEMORY;
  dp->userData = userData;
  dp->func = func;
  dp->nxt = csound->reset_list;
  csound->reset_list = (void *)dp;
  return CSOUND_SUCCESS;
}

static void reset(CSOUND *csound) {
  CSOUND *saved_env;
  void *p1, *p2;
  uintptr_t length;
  uintptr_t end, start;
  int32_t n = 0;

#if defined(CSOUND_WASI_REALTIME) && defined(CSOUND_WASI_BROWSER)
  csoundRealtimeApiStopWasi(csound);
#endif

  /* Close audio before worker shutdown. csound_cleanup() safely repeats
     this idempotent operation for direct cleanup callers. */
  csound_close_audio(csound);

#ifdef PARCS
  // stop multicore threads, join workers, and release barriers/DAG state
  if (csound->oparms->numThreads > 1 &&
      csound->multiThreadedThreadInfo != NULL) {
    if (PERF_ATOMIC_GET(csound->multiThreadedComplete) == 0) {
      PERF_ATOMIC_SET(csound->multiThreadedComplete, 1);
#ifdef PARCS_USE_LOCK_BARRIER
      if (csound->barrier1 != NULL)
        csound->WaitBarrier(csound->barrier1);
#else
      PERF_ATOMIC_SET(csound->parflag, !PERF_ATOMIC_GET(csound->parflag));
#endif
    }
    THREADINFO *t = csound->multiThreadedThreadInfo;
    while (t != NULL) {
      if (t->threadId != NULL) {
        csound->JoinThread(t->threadId);
      }
      t = t->next;
    }
    t = csound->multiThreadedThreadInfo;
    while (t != NULL) {
      THREADINFO *next = t->next;
      csound->Free(csound, t);
      t = next;
    }
    csound->multiThreadedThreadInfo = NULL;
  }
#ifdef PARCS_USE_LOCK_BARRIER
  if (csound->barrier1 != NULL)
    csp_barrier_dealloc(csound, &(csound->barrier1));
#endif
  if (csound->barrier2 != NULL)
    csp_barrier_dealloc(csound, &(csound->barrier2));
  if (csound->taskflag != NULL) {
    csound->Free(csound, csound->taskflag);
    csound->taskflag = NULL;
  }
  dag_cleanup(csound);
#endif
  csound_cleanup(csound);
#ifdef PARCS
  dag_cleanup_active_snapshots(csound);
#endif
  /* call registered reset callbacks */
  while (csound->reset_list != NULL) {
    resetCallback_t *p = (resetCallback_t *)csound->reset_list;
    p->func(csound, p->userData);
    csound->reset_list = (void *)p->nxt;
    free(p);
  }
  /* call local destructor routines of external modules */
  /* should check return value... */
  csoundDestroyModules(csound);

  /* IV - Feb 01 2005: clean up configuration variables and */
  /* named dynamic "global" variables of Csound instance */
  csoundDeleteAllConfigurationVariables(csound);
  csoundDeleteAllGlobalVariables(csound);

  if (csound->opcodes != NULL) {
    free_opcode_table(csound);
    csound->opcodes = NULL;
  }
  if (csound->opcodeInfo != NULL) {
    free_opcode_info_chain(csound);
  }

  csound->oparms_.odebug = 0;
  /* RWD 9:2000 not terribly vital, but good to do this somewhere... */
  pvsys_release(csound);
  close_all_files(csound);
  /* delete temporary files created by this Csound instance */
  remove_tmpfiles(csound);
  free_memfiles(csound);

  while (csound->filedir[n]) /* Clear source directory */
    csound->Free(csound, csound->filedir[n++]);

  opcode_dataspace_drain(csound);
  memreset(csound);

  /**
   * Copy everything EXCEPT the function pointers.
   * We do it by saving them and copying them back again...
   * hope that this does not fail...
   */
  /* VL 07.06.2013 - check if the status is COMP before
     resetting.
  */
  // CSOUND **self = csound->self;
  saved_env = (CSOUND *)malloc(sizeof(CSOUND));
  memcpy(saved_env, csound, sizeof(CSOUND));
  memcpy(csound, &cenviron_, sizeof(CSOUND));
  end = (uintptr_t) & (csound->first_callback_); /* used to be &(csound->ids) */
  start = (uintptr_t)csound;
  length = end - start;
  memcpy((void *)csound, (void *)saved_env, (size_t)length);
  csound->oparms = &(csound->oparms_);
  csound->hostdata = saved_env->hostdata;
  csound->opcodedir = saved_env->opcodedir;
  p1 = (void *)&(csound->first_callback_);
  p2 = (void *)&(csound->last_callback_);
  length = (uintptr_t)p2 - (uintptr_t)p1;
  memcpy(p1, (void *)&(saved_env->first_callback_), (size_t)length);
  csound->csoundCallbacks_ = saved_env->csoundCallbacks_;
  csound->csoundCallbackSerial = saved_env->csoundCallbackSerial;
  csound->readlineCallback = saved_env->readlineCallback;
  csound->readlineUserData = saved_env->readlineUserData;
  csound->readlineRequestId = saved_env->readlineRequestId;
  csound->API_lock = saved_env->API_lock;
  csound->array_storage_lock = saved_env->array_storage_lock;
#ifdef HAVE_PTHREAD_SPIN_LOCK
  csound->memlock = saved_env->memlock;
  csound->spinlock = saved_env->spinlock;
  csound->spoutlock = saved_env->spoutlock;
  csound->spinlock1 = saved_env->spinlock1;
  csound->array_storage_spinlock = saved_env->array_storage_spinlock;
  csound->open_files_lock = saved_env->open_files_lock;
  csound->channel_spinlock = saved_env->channel_spinlock;
  csound->line_event_spinlock = saved_env->line_event_spinlock;
#endif
  csound->enableHostImplementedMIDIIO = saved_env->enableHostImplementedMIDIIO;
  csound->preserve_subnormals = saved_env->preserve_subnormals;
  memcpy(&(csound->exitjmp), &(saved_env->exitjmp), sizeof(jmp_buf));
  csound->memalloc_db = saved_env->memalloc_db;
  /* what a failed module left behind may outlive the reset */
  csound->failed_modules = saved_env->failed_modules;
  csound->message_buffer =
      saved_env->message_buffer; /*VL 19.06.21 keep msg buffer */
  csound->default_modules_loaded = 0;
  // csound->self = self;
  free(saved_env);
}

 void csoundReset(CSOUND *csound) {
  int32_t i;
  OPARMS *O = csound->oparms;

  if (csound->engineStatus & CS_STATE_COMP ||
      csound->engineStatus & CS_STATE_PRE) {
    /* and reset */
    csound->Message(csound, Str("resetting Csound instance\n"));
    reset(csound);
    /* clear compiled flag */
    csound->engineStatus &= ~(CS_STATE_COMP);
  } else {
    csoundSpinLockInit(&csound->spoutlock);
    csoundSpinLockInit(&csound->spinlock);
    csoundSpinLockInit(&csound->memlock);
    csoundSpinLockInit(&csound->spinlock1);
    csoundSpinLockInit(&csound->array_storage_spinlock);
    csoundSpinLockInit(&csound->open_files_lock);
    csoundSpinLockInit(&csound->channel_spinlock);
    csoundSpinLockInit(&csound->line_event_spinlock);
    if (UNLIKELY(O->odebug))
      csound->Message(csound, "init spinlocks\n");
  }
  /* OSC listeners can run before the UDP server starts, also after reset. */
  csoundSpinLockInit(&csound->osc_spinlock);

  if (msgcallback_ != NULL) {
    csoundSetMessageCallback(csound, msgcallback_);
  } else {
    csoundSetMessageCallback(csound, csoundDefaultMessageCallback);
  }
  csound->printerrormessagesflag = (void *)1234;
  /* copysystem environment variables */
  i = csoundInitEnv(csound);
  if (UNLIKELY(i != CSOUND_SUCCESS)) {
    csound->engineStatus |= CS_STATE_JMP;
    csound->Die(csound, Str("Failed during csoundInitEnv\n"));
  }
  csound_init_rand(csound);
  csound->engineState.stringPool = cs_hash_table_create(csound);
  csound->engineState.constantsPool = cs_hash_table_create(csound);
  csound->engineStatus |= CS_STATE_PRE;
  if (UNLIKELY(csoundInitChannelDb(csound) != CSOUND_SUCCESS)) {
    csound->engineStatus |= CS_STATE_JMP;
    csound->Die(csound, Str("Failed to initialize channel database\n"));
  }
  csound_aops_init_tables(csound);
  create_opcode_table(csound);

  /* now load and pre-initialise external modules for this instance */
  /* this function returns an error value that may be worth checking */
  {
#ifndef BUILD_PLUGINS
    int32_t err = csoundInitStaticModules(csound);
    if (csound->delayederrormessages &&
        csound->printerrormessagesflag == NULL) {
      csound->Warning(csound, "%s\n", csound->delayederrormessages);
      csound->Free(csound, csound->delayederrormessages);
      csound->delayederrormessages = NULL;
    }
    if (UNLIKELY(err == CSOUND_ERROR))
      csound->Die(csound, Str("Failed during csoundInitStaticModules\n"));
#endif
#ifndef BARE_METAL
    csoundCreateGlobalVariable(csound, "_MODULES",
                               (size_t)MAX_MODULES * sizeof(MODULE_INFO *));
    char *modules = (char *)csoundQueryGlobalVariable(csound, "_MODULES");
    memset(modules, 0, sizeof(MODULE_INFO *) * MAX_MODULES);

    /* The default plugin directories are scanned lazily, on first use
       (csoundLoadDefaultModules()), rather than here. This keeps option-only
       runs such as `csound --version` from touching installed modules, and
       lets the scan observe the decoded verbosity. */

    if (csoundInitModules(csound) != 0)
      csound->LongJmp(csound, 1);

#endif // BARE_METAL
    init_pvsys(csound);
    /* utilities depend on this as well as orchs; may get changed by an orch */
    dbfs_init(csound, DFLT_DBFS);
    csound->csRtClock = (RTCLOCK *)csound->Calloc(csound, sizeof(RTCLOCK));
    csoundInitTimerStruct(csound->csRtClock);
    csound->engineStatus |= /*CS_STATE_COMP |*/ CS_STATE_CLN;

    /* do not know file type yet */
    O->filetyp = -1;
    csound->peakchunks = 1;
    csound->typePool = csound->Calloc(csound, sizeof(TYPE_POOL));
    csound->engineState.varPool = csoundCreateVarPool(csound);
    add_standard_types(csound, csound->typePool);
    init_boolean_constants(csound);
    /* csoundLoadExternals(csound); */
  }
  int32_t max_len = 21;
  char *s;

#ifndef BARE_METAL
  /* allow selecting real time audio module */
  csoundCreateGlobalVariable(csound, "_RTAUDIO", (size_t)max_len);
  s = csoundQueryGlobalVariable(csound, "_RTAUDIO");
#ifdef __wasi__
  strcpy(s, "null");
#else
#ifndef LINUX
#ifdef __HAIKU__
  strcpy(s, "haiku");
#else
#ifdef __MACH__
  strcpy(s, "auhal");
#else
#ifdef _WIN32
  strcpy(s, "PortAudio");
#else
  strcpy(s, "PortAudio");
#endif
#endif
#endif
#else
  strcpy(s, "alsa");
#endif
#endif

  csoundCreateConfigurationVariable(csound, "rtaudio", s, CSOUNDCFG_STRING, 0,
                                    NULL, &max_len,
                                    Str("Real time audio module name"), NULL);
#endif
  /* initialise real time MIDI */
  csound->midiGlobals = (MGLOBAL *)csound->Calloc(csound, sizeof(MGLOBAL));
  csound->midiGlobals->bufp = &(csound->midiGlobals->mbuf[0]);
  csound->midiGlobals->filep = csound->midiGlobals->bufp;
  csound->midiGlobals->endatp = csound->midiGlobals->bufp;
  csoundCreateGlobalVariable(csound, "_RTMIDI", (size_t)max_len);
  csound->SetMIDIDeviceListCallback(csound, midi_dev_list_dummy);
  csound->SetExternalMidiInOpenCallback(csound, DummyMidiInOpen);
  csound->SetExternalMidiReadCallback(csound, DummyMidiRead);
  csound->SetExternalMidiOutOpenCallback(csound, DummyMidiOutOpen);
  csound->SetExternalMidiWriteCallback(csound, DummyMidiWrite);

  s = csoundQueryGlobalVariable(csound, "_RTMIDI");
  strcpy(s, "null");
  if (csound->enableHostImplementedMIDIIO == 0)
#ifndef LINUX
#ifdef __HAIKU__
    strcpy(s, "haiku");
#else
    strcpy(s, "portmidi");
#endif
#else
    strcpy(s, "alsa");
#endif
  else
    strcpy(s, "hostbased");

  csoundCreateConfigurationVariable(csound, "rtmidi", s, CSOUNDCFG_STRING, 0,
                                    NULL, &max_len,
                                    Str("Real time MIDI module name"), NULL);
  /* Private compiler state for --optimize, reset with the engine.
     Keep this outside OPARMS so the public parameter layout stays unchanged. */
  {
    csoundCreateGlobalVariable(csound, "__orc_optimizer", sizeof(int32_t));
    int32_t *passes = csoundQueryGlobalVariable(csound, "__orc_optimizer");
    *passes = CSOUND_OPT_DEFAULT;
  }
  max_len = 256; /* should be the same as in csoundCore.h */
  csoundCreateConfigurationVariable(
      csound, "mute_tracks", &(csound->midiGlobals->muteTrackList[0]),
      CSOUNDCFG_STRING, 0, NULL, &max_len,
      Str("Ignore events (other than tempo "
          "changes) in tracks defined by pattern"),
      NULL);
  csoundCreateConfigurationVariable(csound, "raw_controller_mode",
                                    &(csound->midiGlobals->rawControllerMode),
                                    CSOUNDCFG_BOOLEAN, 0, NULL, NULL,
                                    Str("Do not handle special MIDI controllers"
                                        " (sustain pedal etc.)"),
                                    NULL);
#ifndef BARE_METAL
  /* sound file tag options */
  max_len = 201;
  i = (max_len + 7) & (~7);
  csound->SF_id_title = (char *)csound->Calloc(csound, (size_t)i * (size_t)6);
  csoundCreateConfigurationVariable(csound, "id_title", csound->SF_id_title,
                                    CSOUNDCFG_STRING, 0, NULL, &max_len,
                                    Str("Title tag in output soundfile "
                                        "(no spaces)"),
                                    NULL);
  csound->SF_id_copyright = (char *)csound->SF_id_title + (int32_t)i;
  csoundCreateConfigurationVariable(csound, "id_copyright",
                                    csound->SF_id_copyright, CSOUNDCFG_STRING,
                                    0, NULL, &max_len,
                                    Str("Copyright tag in output soundfile"
                                        " (no spaces)"),
                                    NULL);
  csoundCreateConfigurationVariable(csound, "id_scopyright",
                                    &csound->SF_id_scopyright,
                                    CSOUNDCFG_INTEGER, 0, NULL, &max_len,
                                    Str("Short Copyright tag in"
                                        " output soundfile"),
                                    NULL);
  csound->SF_id_software = (char *)csound->SF_id_copyright + (int32_t)i;
  csoundCreateConfigurationVariable(csound, "id_software",
                                    csound->SF_id_software, CSOUNDCFG_STRING, 0,
                                    NULL, &max_len,
                                    Str("Software tag in output soundfile"
                                        " (no spaces)"),
                                    NULL);
  csound->SF_id_artist = (char *)csound->SF_id_software + (int32_t)i;
  csoundCreateConfigurationVariable(csound, "id_artist", csound->SF_id_artist,
                                    CSOUNDCFG_STRING, 0, NULL, &max_len,
                                    Str("Artist tag in output soundfile "
                                        "(no spaces)"),
                                    NULL);
  csound->SF_id_comment = (char *)csound->SF_id_artist + (int32_t)i;
  csoundCreateConfigurationVariable(csound, "id_comment", csound->SF_id_comment,
                                    CSOUNDCFG_STRING, 0, NULL, &max_len,
                                    Str("Comment tag in output soundfile"
                                        " (no spaces)"),
                                    NULL);
  csound->SF_id_date = (char *)csound->SF_id_comment + (int32_t)i;
  csoundCreateConfigurationVariable(csound, "id_date", csound->SF_id_date,
                                    CSOUNDCFG_STRING, 0, NULL, &max_len,
                                    Str("Date tag in output soundfile "
                                        "(no spaces)"),
                                    NULL);
  {
    cs_float minValF = FL(0.0);

    csoundCreateConfigurationVariable(csound, "msg_color",
                                      &(csound->enableMsgAttr),
                                      CSOUNDCFG_BOOLEAN, 0, NULL, NULL,
                                      Str("Enable message attributes "
                                          "(colors etc.)"),
                                      NULL);
    csoundCreateConfigurationVariable(
        csound, "skip_seconds", &(csound->csoundScoreOffsetSeconds_),
        CSOUNDCFG_MYFLT, 0, &minValF, NULL,
        Str("Start score playback at the specified"
            " time, skipping earlier events"),
        NULL);
  }
  csoundCreateConfigurationVariable(csound, "ignore_csopts",
                                    &(csound->disable_csd_options),
                                    CSOUNDCFG_BOOLEAN, 0, NULL, NULL,
                                    Str("Ignore <CsOptions> in CSD files"
                                        " (default: no)"),
                                    NULL);
#endif
}

 int32_t csoundGetDebug(CSOUND *csound) {
  return csound->oparms_.odebug;
}

 void csoundSetDebug(CSOUND *csound, int32_t debug) {
  csound->oparms_.odebug = debug;
}

/* Returns the first error, which ends the walk, else CSOUND_SUCCESS if a
   callback answered, else 1: none is set for type, or each ignored the call.
   sensekey reads stdin only on 1. */
static int32_t csoundDoCallback_(CSOUND *csound, void *p, uint32_t type) {
  int32_t result = 1;
  if (csound->csoundCallbacks_ != NULL) {
    CsoundCallbackEntry_t *pp;
    pp = (CsoundCallbackEntry_t *)csound->csoundCallbacks_;
    do {
      if (pp->typeMask & type) {
        uint64_t serial = pp->serial;
        int32_t retval = pp->func(pp->userData, p, type);
        if (retval < 0)
          return retval;
        if (retval == CSOUND_SUCCESS)
          result = CSOUND_SUCCESS;
        /* The call may have removed this entry or any other, so hold on to
           nothing across it. The list is newest first: go on to the first
           entry older than the one just called. */
        /* O(n) per call, O(n^2) per round, deliberately: callbacks are few. */
        pp = (CsoundCallbackEntry_t *)csound->csoundCallbacks_;
        while (pp != (CsoundCallbackEntry_t *)NULL && pp->serial >= serial)
          pp = pp->nxt;
      } else {
        pp = pp->nxt;
      }
    } while (pp != (CsoundCallbackEntry_t *)NULL);
  }
  return result;
}

/**
 * Sets a callback function that will be called on keyboard
 * events. The callback is preserved on csoundReset(), and multiple
 * callbacks may be set and will be called in reverse order of
 * registration. If the same function is set again, it is only moved
 * in the list of callbacks so that it will be called first, and the
 * user data and type mask parameters are updated. 'typeMask' can be the
 * bitwise OR of callback types for which the function should be called,
 * or zero for all types.
 * Returns zero on success, CSOUND_ERROR if the specified function
 * pointer or type mask is invalid, and CSOUND_MEMORY if there is not
 * enough memory.
 *
 * The callback function takes the following arguments:
 *   void *userData
 *     the "user data" pointer, as specified when setting the callback
 *   void *p
 *     data pointer, depending on the callback type
 *   uint32_t type
 *     callback type, can be one of the following (more may be added in
 *     future versions of Csound):
 *       CSOUND_CALLBACK_KBD_EVENT
 *       CSOUND_CALLBACK_KBD_TEXT
 *         called by the sensekey opcode to fetch key codes. The data
 *         pointer is a pointer to a single value of type 'int', for
 *         returning the key code, which can be in the range 1 to 65535,
 *         or 0 if there is no keyboard event.
 *         For CSOUND_CALLBACK_KBD_EVENT, both key press and release
 *         events should be returned (with 65536 (0x10000) added to the
 *         key code in the latter case) as unshifted ASCII codes.
 *         CSOUND_CALLBACK_KBD_TEXT expects key press events only as the
 *         actual text that is typed.
 * The return value should be zero on success, negative on error, and
 * positive if the callback was ignored (for example because the type is
 * not known). The callbacks for the type are called in turn until one
 * returns an error, and sensekey then has no key. Otherwise, if one or
 * more returned zero, sensekey takes the key they left; if none did, it
 * reads the key set by csoundKeyPress() or, if none has been set, stdin
 * (the console on Windows).
 * This function is not thread-safe. Call it when the performance is not
 * running or, if it is, only on the thread performing, which includes from
 * inside a keyboard callback; never from another thread. With -j, callbacks
 * can run on several threads at once, so from inside one this holds only if
 * no other thread can be calling callbacks at that moment.
 */

 int32_t csoundRegisterKeyboardCallback(
    CSOUND *csound, int32_t (*func)(void *userData, void *p, uint32_t type),
    void *userData, uint32_t typeMask) {
  CsoundCallbackEntry_t *pp;

  if (UNLIKELY(func == (int32_t(*)(void *, void *, uint32_t))NULL ||
               (typeMask & (~(CSOUND_CALLBACK_KBD_EVENT |
                              CSOUND_CALLBACK_KBD_TEXT))) != 0U))
    return CSOUND_ERROR;
  csoundRemoveKeyboardCallback(csound, func);
  pp = (CsoundCallbackEntry_t *)malloc(sizeof(CsoundCallbackEntry_t));
  if (UNLIKELY(pp == (CsoundCallbackEntry_t *)NULL))
    return CSOUND_MEMORY;
  pp->typeMask = (typeMask ? typeMask : 0xFFFFFFFFU);
  pp->nxt = (CsoundCallbackEntry_t *)csound->csoundCallbacks_;
  pp->userData = userData;
  pp->func = func;
  pp->serial = ++csound->csoundCallbackSerial;
  csound->csoundCallbacks_ = (void *)pp;

  return CSOUND_SUCCESS;
}

/**
 * Removes a callback previously set with csoundRegisterKeyboardCallback().
 * This function is not thread-safe. Call it when the performance is not
 * running or, if it is, only on the thread performing, which includes from
 * inside a keyboard callback; never from another thread. With -j, callbacks
 * can run on several threads at once, so from inside one this holds only if
 * no other thread can be calling callbacks at that moment.
 */

 void csoundRemoveKeyboardCallback(CSOUND *csound,
                                         int32_t (*func)(void *, void *,
                                                         uint32_t)) {
  CsoundCallbackEntry_t *pp, *prv;

  pp = (CsoundCallbackEntry_t *)csound->csoundCallbacks_;
  prv = (CsoundCallbackEntry_t *)NULL;
  while (pp != (CsoundCallbackEntry_t *)NULL) {
    if (pp->func == func) {
      if (prv != (CsoundCallbackEntry_t *)NULL)
        prv->nxt = pp->nxt;
      else
        csound->csoundCallbacks_ = (void *)pp->nxt;
      free((void *)pp);
      return;
    }
    prv = pp;
    pp = pp->nxt;
  }
}

 void csoundSetOpenSoundFileCallback(
    CSOUND *p,
    void *(*openSoundFileCallback)(CSOUND *, const char *, int32_t, void *)) {
  p->OpenSoundFileCallback_ = openSoundFileCallback;
}

 void csoundSetOpenFileCallback(CSOUND *p,
                                      FILE *(*openFileCallback)(CSOUND *,
                                                                const char *,
                                                                const char *)) {
  p->OpenFileCallback_ = openFileCallback;
}

void csoundSetFileOpenCallback(CSOUND *p,
                               void (*fileOpenCallback)(CSOUND *, const char *,
                                                        int32_t, int32_t,
                                                        int32_t)) {
  p->FileOpenCallback_ = fileOpenCallback;
}

/* csoundNotifyFileOpened() should be called by plugins via
   csound->NotifyFileOpened() to let Csound know that they opened a file
   without using one of the standard mechanisms (csound->FileOpen() or
   csoundLoadMemoryfile()).  The notification is passed on to the host if it
   has set the FileOpen callback. */
void csoundNotifyFileOpened(CSOUND *csound, const char *pathname,
                            int32_t csFileType, int32_t writing,
                            int32_t temporary) {
  if (csound->FileOpenCallback_ != NULL)
    csound->FileOpenCallback_(csound, pathname, csFileType, writing, temporary);
  return;
}

/**
 * Return the size of cs_float in bytes.
 */
int32_t csoundGetSizeOfCsFloat(void) {
  return (int32_t)sizeof(cs_float);
}

int32_t csoundGetSizeOfCsDouble(void) {
  return (int32_t)sizeof(cs_double);
}

int32_t csoundGetSizeOfMYFLT(void) {
  return csoundGetSizeOfCsFloat();
}

/**
 * Returns the name of the opcode of which the data structure
 * is pointed to by 'p'.
 */
char *csoundGetOpcodeName(void *p) {
  return ((OPDS *)p)->optext->t.oentry->opname;
}

/** Returns the CS_TYPE for an opcode's arg pointer */

const CS_TYPE *csoundGetTypeForArg(const void *argPtr) {
  const char *ptr = (const char *)argPtr;
  const CS_TYPE *varType = *(const CS_TYPE *const *)(ptr - CS_VAR_TYPE_OFFSET);
  return varType;
}

/**
 * Returns the number of input arguments for opcode 'p'.
 */
int32_t csoundGetInputArgCnt(void *p) {
  return (int32_t)((OPDS *)p)->optext->t.inArgCount;
}

/**
 * Returns the name of input argument 'n' (counting from 0) for opcode 'p'.
 */
char *csoundGetInputArgName(void *p, int32_t n) {
  if ((uint32_t)n >= (uint32_t)((OPDS *)p)->optext->t.inArgCount)
    return (char *)NULL;
  return (char *)((OPDS *)p)->optext->t.inlist->arg[n];
}

/**
 * Returns the number of output arguments for opcode 'p'.
 */
int32_t csoundGetOutputArgCnt(void *p) {
  return (int32_t)((OPDS *)p)->optext->t.outArgCount;
}

/**
 * Returns the name of output argument 'n' (counting from 0) for opcode 'p'.
 */
char *csoundGetOutputArgName(void *p, int32_t n) {
  if ((uint32_t)n >= (uint32_t)((OPDS *)p)->optext->t.outArgCount)
    return (char *)NULL;
  return (char *)((OPDS *)p)->optext->t.outlist->arg[n];
}

/**
 * Set release time in control periods (1 / csound->ekr second units)
 * for opcode 'p' to 'n'. If the current release time is longer than
 * the specified value, it is not changed.
 * Returns the new release time.
 */
int32_t csoundSetReleaseLength(void *p, int32_t n) {
  if (n > (int32_t)((OPDS *)p)->insdshead->xtratim)
    ((OPDS *)p)->insdshead->xtratim = n;
  return (int32_t)((OPDS *)p)->insdshead->xtratim;
}

/**
 * Set release time in seconds for opcode 'p' to 'n'.
 * If the current release time is longer than the specified value,
 * it is not changed.
 * Returns the new release time in seconds.
 */
cs_float csoundSetReleaseLengthSeconds(void *p, cs_float n) {
  int32_t kcnt = (int32_t)(n * ((OPDS *)p)->insdshead->csound->ekr + FL(0.5));
  if (kcnt > (int32_t)((OPDS *)p)->insdshead->xtratim)
    ((OPDS *)p)->insdshead->xtratim = kcnt;
  return ((cs_float)((OPDS *)p)->insdshead->xtratim *
          ((OPDS *)p)->insdshead->csound->onedkr);
}
