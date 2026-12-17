/*
    sndlib.c:

    Copyright (C) 2004 John ffitch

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

#include "csoundCore.h"                 /*             SNDLIB.C         */
#include "engine_clock.h"
#include "soundfile.h"
#include "soundio.h"
#include <stdlib.h>
#include <time.h>
#include <inttypes.h>

#ifdef HAVE_SYS_TYPES_H
# include <sys/types.h>
#endif

#ifdef PIPES
# if defined(SGI) || defined(LINUX) || defined(__BEOS__) || defined(NeXT) ||  \
     defined(__MACH__)
#  define _popen popen
#  define _pclose pclose
# endif
extern  FILE *  _popen(const char *, const char *);
extern  int32_t     _pclose(FILE *);
#endif

static  void    sndwrterr(CSOUND *, int32_t, int32_t);
static  void    sndfilein_noscale(CSOUND *csound);

#define STA(x)   (csound->libsndStatics.x)

static inline void alloc_globals(CSOUND *csound)
{
    csound->libsndStatics.nframes = (uint32)1;
}

static void reset_output_fade(CSOUND *csound)
{
  STA(outputFadeFrames) = 0;
  STA(outputFadePos) = 0;
}

int32_t csoundPerformOutputFade(CSOUND *csound, uint32_t frames)
{
  int32_t result = 0;

  if (frames == 0 || STA(pipdevout) != 2 || !STA(osfopen))
    return 0;
  STA(outputFadeFrames) = frames;
  STA(outputFadePos) = 0;
  while (!result && STA(outputFadePos) < frames)
    result = csoundPerformKsmps(csound);
  return result;
}

/* VL 28.1.24
   interleave spraw into output buffer and
   copy back into spout when done
   uses spraw as temporary buffer
*/
static inline void spout_interleave(CSOUND *csound, int32_t scal) {
  OPARMS  *O = csound->oparms;
   uint32_t nchnls = csound->nchnls, ksmps=csound->ksmps;
   int32_t   i,j,start=0,end=ksmps;
   int32_t spoutrem = csound->nspout;
   cs_float   *spout = csound->spout, *spinter = csound->spout_tmp;
   cs_float   x, absamp = FL(0.0);
   uint32  nframes = csound->libsndStatics.nframes;
   cs_float lim = O->limiter*csound->e0dbfs;
   cs_float rlim = lim==0 ? 0 : FL(1.0)/lim;
   cs_float k1 = FL(1.0)/TANH(FL(1.0)); /*  1.31304 */
   nchk:
    /* if nspout remaining > buf rem, prepare to send in parts */
   if (spoutrem > (int32_t) csound->libsndStatics.outbufrem) {
     end = start + csound->libsndStatics.outbufrem/nchnls;
   }
  spoutrem -= (end-start)*nchnls;
  csound->libsndStatics.outbufrem -= (end-start)*nchnls;
  for(j=start; j<end; j++) {
    cs_float fadeGain = FL(1.0);
    if (STA(outputFadeFrames) != 0) {
      if (STA(outputFadeFrames) <= 1 ||
          STA(outputFadePos) >= STA(outputFadeFrames))
        fadeGain = FL(0.0);
      else
        fadeGain = (cs_float) (STA(outputFadeFrames) -
                            STA(outputFadePos) - 1) /
                   (cs_float) (STA(outputFadeFrames) - 1);
    }
    for(i=0; i< (int32_t) nchnls;i++) {
     absamp = spinter[i*ksmps+j] * fadeGain;
      // built inlimiter start ****
      // There is a rather awkward problem in reporting out of range not being
      // confused by the limited value but passing the clipped values to the
      // output.  Current solution is nasty and should be easier
      if (O->limiter) {
        x = absamp;
        if (UNLIKELY(x>=lim))
          x = lim;
        else if (UNLIKELY(x<= -lim))
          x = -lim;
        else
          x = lim*k1*TANH(x*rlim);
        if (csound->libsndStatics.osfopen) {
          *csound->libsndStatics.outbufp++ = scal ? x * csound->dbfs_to_float: x;
        }
      }
      // limiter end ****
       else {
         if (csound->libsndStatics.osfopen) {
           *csound->libsndStatics.outbufp++ = scal ? absamp * csound->dbfs_to_float :
                                              absamp;
        }
       }
      *spout++ = absamp;
      if (absamp < FL(0.0)) absamp = -absamp;
      if (absamp > csound->maxamp[i]) {   //  maxamp this seg
        csound->maxamp[i] = absamp;
        csound->maxpos[i] = nframes;
      }
      if (absamp > csound->e0dbfs) {    // out of range?
        csound->rngcnt[i]++;            //  report it
        csound->rngflg = 1;
      }
      }
       if (STA(outputFadeFrames) != 0 &&
           STA(outputFadePos) < STA(outputFadeFrames))
         STA(outputFadePos)++;
       nframes++;
  }

  if (!csound->libsndStatics.outbufrem) {
      if (csound->libsndStatics.osfopen) {
        csound->nrecs++;
        csound->audtran(csound, csound->libsndStatics.outbuf,
                        csound->libsndStatics.outbufsiz); /* Flush buffer */
        csound->libsndStatics.outbufp = (cs_float*) csound->libsndStatics.outbuf;
      }
      csound->libsndStatics.outbufrem = csound->oparms_.outbufsamps;
      if (spoutrem) {
        start = end;
        end = ksmps;
        goto nchk;
      }
    }
    csound->libsndStatics.nframes = nframes;
}

/* The interface requires 2 functions:
   spoutran to transfer nspout items to buffer
   audtran to actually write the data

   spoutran is called with nchnls*ksamps items and this need to be
   buffered until outbufsiz items have been accumulated.  It will call
   audtran to flush when this happens.
*/
static void spoutsf(CSOUND *csound) {
  spout_interleave(csound,1);
}

/* special version of spoutsf for "raw" floating point files */
static void spoutsf_noscale(CSOUND *csound)
{
  spout_interleave(csound,0);
}

/* diskfile write option for audtran's */
/*      assigned during sf_open_out()    */

static void writesf(CSOUND *csound, const cs_float *outbuf, int32_t nbytes)
{
   OPARMS  *O = csound->oparms;
    int32_t     n;

    if (UNLIKELY(STA(outfile) == NULL))
      return;
    n = (int32_t) csound->SndfileWriteSamples(csound, STA(outfile), (cs_float*) outbuf,
                             nbytes / sizeof(cs_float)) * (int32_t) sizeof(cs_float);
    if (UNLIKELY(n < nbytes))
      sndwrterr(csound, n, nbytes);
    if (UNLIKELY(O->rewrt_hdr))
      csoundRewriteHeader(csound,(void *)STA(outfile));
    switch (O->heartbeat) {
      case 1:
        csound->MessageS(csound, CSOUNDMSG_REALTIME,
                                 "%c\010", "|/-\\"[csound->nrecs & 3]);
        break;
      case 2:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, ".");
        break;
      case 3:
        {
          char    s[512];
          CS_SPRINTF(s, "%ld(%.3f)%n", (long) csound->nrecs,
                  engine_time_samples(csound)/csound->esr, &n);
          if (n > 0) {
            memset(&(s[n]), '\b', n);
            s[n + n] = '\0';
            csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s",  s);
          }
        }
        break;
      case 4:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s", "\a");
        break;
    }
}

static void writesf_dither_16(CSOUND *csound, const cs_float *outbuf, int32_t nbytes)
{
   OPARMS  *O = csound->oparms;
    int32_t     n;
    int32_t m = nbytes / sizeof(cs_float);
    cs_float *buf = (cs_float*) outbuf;
    int32_t    dith;

    if (UNLIKELY(STA(outfile) == NULL))
      return;
    dith = STA(dither);
    for (n=0; n<m; n++) {
      int32_t   tmp = ((dith * 15625) + 1) & 0xFFFF;
      int32_t   rnd = ((tmp * 15625) + 1) & 0xFFFF;
      cs_float result;
      dith = rnd;
      rnd = (rnd+tmp)>>1;           /* triangular distribution */
      result = (cs_float) (rnd - 0x8000)  / ((cs_float) 0x10000);
      result /= ((cs_float) 0x7fff);
      buf[n] += result;
    }
    STA(dither) = dith;
    n = (int32_t) csound->SndfileWriteSamples(csound, STA(outfile), (cs_float*) outbuf,
                             nbytes / sizeof(cs_float)) * (int32_t) sizeof(cs_float);
    if (UNLIKELY(n < nbytes))
      sndwrterr(csound, n, nbytes);
    if (UNLIKELY(O->rewrt_hdr))
      csoundRewriteHeader(csound,STA(outfile));
    switch (O->heartbeat) {
      case 1:
        csound->MessageS(csound, CSOUNDMSG_REALTIME,
                                 "%c\010", "|/-\\"[csound->nrecs & 3]);
        break;
      case 2:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, ".");
        break;
      case 3:
        {
          char    s[512];
          CS_SPRINTF(s, "%ld(%.3f)%n", (long) csound->nrecs,
                  engine_time_samples(csound)/csound->esr, &n);
          if (n > 0) {
            memset(&(s[n]), '\b', n);
            s[n + n] = '\0';
            csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s", s);
          }
        }
        break;
      case 4:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, "\a");
        break;
    }
}

static void writesf_dither_8(CSOUND *csound, const cs_float *outbuf, int32_t nbytes)
{
   OPARMS  *O = csound->oparms;
    int32_t     n;
    int32_t m = nbytes / sizeof(cs_float);
    cs_float *buf = (cs_float*) outbuf;
    int32_t dith;

    if (UNLIKELY(STA(outfile) == NULL))
      return;
    dith = STA(dither);
    for (n=0; n<m; n++) {
      int32_t   tmp = ((dith * 15625) + 1) & 0xFFFF;
      int32_t   rnd = ((tmp * 15625) + 1) & 0xFFFF;
      cs_float result;
      dith = rnd;
      rnd = (rnd+tmp)>>1;           /* triangular distribution */
      result = (cs_float) (rnd - 0x8000)  / ((cs_float) 0x10000);
      result /= ((cs_float) 0x7f);
      buf[n] += result;
    }
    STA(dither) = dith;
    n = (int32_t) csound->SndfileWriteSamples(csound, STA(outfile), (cs_float*) outbuf,
                             nbytes / sizeof(cs_float)) * (int32_t) sizeof(cs_float);
    if (UNLIKELY(n < nbytes))
      sndwrterr(csound, n, nbytes);
    if (UNLIKELY(O->rewrt_hdr))
      csoundRewriteHeader(csound,STA(outfile));
    switch (O->heartbeat) {
      case 1:
        csound->MessageS(csound, CSOUNDMSG_REALTIME,
                                 "%c\010", "|/-\\"[csound->nrecs & 3]);
        break;
      case 2:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, ".");
        break;
      case 3:
        {
          char    s[512];
          CS_SPRINTF(s, "%ld(%.3f)%n", (long) csound->nrecs,
                  engine_time_samples(csound)/csound->esr, &n);
          if (n > 0) {
            memset(&(s[n]), '\b', n);
            s[n + n] = '\0';
            csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s", s);
          }
        }
        break;
      case 4:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, "\a");
        break;
    }
}

static void writesf_dither_u16(CSOUND *csound, const cs_float *outbuf, int32_t nbytes)
{
   OPARMS  *O = csound->oparms;
    int32_t     n;
    int32_t m = nbytes / sizeof(cs_float);
    cs_float *buf = (cs_float*) outbuf;
    int32_t dith;

    if (UNLIKELY(STA(outfile) == NULL))
      return;
    dith = STA(dither);
    for (n=0; n<m; n++) {
      int32_t   rnd = ((dith * 15625) + 1) & 0xFFFF;
      cs_float result;
      dith =  rnd;
      result = (cs_float) (rnd - 0x8000)  / ((cs_float) 0x10000);
      result /= ((cs_float) 0x7fff);
      buf[n] += result;
    }
    STA(dither) = dith;
    n = (int32_t) csound->SndfileWriteSamples(csound, STA(outfile), (cs_float*) outbuf,
                             nbytes / sizeof(cs_float)) * (int32_t) sizeof(cs_float);
    if (UNLIKELY(n < nbytes))
      sndwrterr(csound, n, nbytes);
    if (UNLIKELY(O->rewrt_hdr))
      csoundRewriteHeader(csound,STA(outfile));
    switch (O->heartbeat) {
      case 1:
        csound->MessageS(csound, CSOUNDMSG_REALTIME,
                                 "%c\010", "|/-\\"[csound->nrecs & 3]);
        break;
      case 2:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, ".");
        break;
      case 3:
        {
          char    s[512];
          CS_SPRINTF(s, "%ld(%.3f)%n", (long) csound->nrecs,
                  engine_time_samples(csound)/csound->esr, &n);
          if (n > 0) {
            memset(&(s[n]), '\b', n);
            s[n + n] = '\0';
            csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s",  s);
          }
        }
        break;
      case 4:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s",  "\a");
        break;
    }
}

static void writesf_dither_u8(CSOUND *csound, const cs_float *outbuf, int32_t nbytes)
{
   OPARMS  *O = csound->oparms;
    int32_t     n;
    int32_t m = nbytes / sizeof(cs_float);
    cs_float *buf = (cs_float*) outbuf;
    int32_t dith;

    if (UNLIKELY(STA(outfile) == NULL))
      return;
    dith = STA(dither);
    for (n=0; n<m; n++) {
      int32_t   rnd = ((dith * 15625) + 1) & 0xFFFF;
      cs_float result;
      STA(dither) = rnd;
      result = (cs_float) (rnd - 0x8000)  / ((cs_float) 0x10000);
      result /= ((cs_float) 0x7f);
      buf[n] += result;
    }
    STA(dither) = dith;
    n = (int32_t)
      csound->SndfileWriteSamples(csound, STA(outfile), (cs_float*) outbuf,
                             nbytes / sizeof(cs_float)) * (int32_t) sizeof(cs_float);
    if (UNLIKELY(n < nbytes))
      sndwrterr(csound, n, nbytes);
    if (UNLIKELY(O->rewrt_hdr))
      csoundRewriteHeader(csound,STA(outfile));
    switch (O->heartbeat) {
      case 1:
        csound->MessageS(csound, CSOUNDMSG_REALTIME,
                                 "%c\010", "|/-\\"[csound->nrecs & 3]);
        break;
      case 2:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, ".");
        break;
      case 3:
        {
          char    s[512];
          CS_SPRINTF(s, "%ld(%.3f)%n", (long) csound->nrecs,
                  engine_time_samples(csound)/csound->esr, &n);
          if (n > 0) {
            memset(&(s[n]), '\b', n);
            s[n + n] = '\0';
            csound->MessageS(csound, CSOUNDMSG_REALTIME, "%s", s);
          }
        }
        break;
      case 4:
        csound->MessageS(csound, CSOUNDMSG_REALTIME, "\a");
        break;
    }
}

static int32_t readsf(CSOUND *csound, cs_float *inbuf, int32_t inbufsize)
{
    int32_t i, n;

    (void) csound;
    n = inbufsize / (int32_t) sizeof(cs_float);
    i = (int32_t)  csound->SndfileReadSamples(csound,STA(infile), inbuf, n);
    if (UNLIKELY(i < 0))
      return inbufsize;
    memset(&inbuf[i], 0, (n-i)*sizeof(cs_float));
    return inbufsize;
}

/* Checks if the specified file name is a real-time audio device. */
/* Returns the device number (defaults to 1024) if it is, and -1 otherwise. */
/* If a device name is specified, and 'devName' is not NULL, a pointer to it */
/* is stored in *devName. */
/* Called from musmon, str_ops and here */

int32_t check_rtaudio_name(char *fName, char **devName, int32_t isOutput)
{
    char  *s;

    if (devName != NULL)
      *devName = (char*) NULL;
    if (fName == NULL)
      return -1;
    s = fName;
    if ((isOutput && strncmp(fName, "dac", 3) == 0) ||
        (!isOutput && strncmp(fName, "adc", 3) == 0))
      s += 3;
    else if (strncmp(fName, "devaudio", 8) == 0)
      s += 8;
    else
      return -1;
    if (*s == (char) '\0')
      return 1024;
    if (*s == (char) ':') {
      if (devName != NULL) {
       *devName = &(s[1]);
      }
      return 1024;
    }
    else {
      int32_t devNum = 0;
      while (*s >= (char) '0' && *s <= (char) '9') {
        devNum = devNum * 10 + ((int32_t) *s - (int32_t) '0');
        if (devNum >= 1024)
          break;
        if (*(++s) == (char) '\0')
          return devNum;
      }
    }
    return -1;
}

void sf_open_in(CSOUND *csound)           /* init for continuous soundin */
{
   OPARMS  *O = csound->oparms;
    char    *sfname, *fullName;
    SFLIB_INFO sfinfo;
    int32_t     fileType = (int32_t) TYP_RAW;
    int32_t     isfd = 0;   /* stdin */

    if(csound->inchnls < 1)
       csound->Die(csound,
                 Str("error: cannot run input audio with nchnls_i=0\n"));


    alloc_globals(csound);
    STA(inbufrem) = (uint32) 0;    /* start with empty buffer */
    sfname = O->infilename;
    if (UNLIKELY(sfname == NULL || sfname[0] == '\0'))
      csound->Die(csound, Str("error: no input file name\n"));

    if (strcmp(sfname, "stdin") == 0) {
      STA(pipdevin) = 1;
    }
#ifdef PIPES
    else if (sfname[0] == '|') {
      STA(pin) = _popen(sfname + 1, "r");
      isfd = fileno(STA(pin));
      STA(pipdevin) = 1;
    }
#endif
    else {
      csRtAudioParams   parm;
      /* check for real time audio input, and get device name/number */
      parm.devNum = check_rtaudio_name(sfname, &(parm.devName), 0);
      if (parm.devNum >= 0) {
        /* set device parameters */
        parm.bufSamp_SW   =
          (uint32_t) O->inbufsamps / (uint32_t) csound->inchnls;
        parm.bufSamp_HW   = O->oMaxLag;
        parm.nChannels    = csound->inchnls;
        parm.sampleFormat = O->informat;
        parm.sampleRate   = (cs_float32) csound->esr;
        parm.ksmps = csound->ksmps;
        /* open devaudio for input */
        if (UNLIKELY(csound->recopen_callback == NULL ||
                     csound->rtrecord_callback == NULL ||
                     csound->recopen_callback(csound, &parm) != 0))
          csoundDie(csound, Str("Failed to initialise real time audio input\n"));
        /*  & redirect audio gets  */
        csound->audrecv = csound->rtrecord_callback;
        STA(pipdevin) = 2;       /* no backward seeks !     */
        goto inset;             /* no header processing    */
      }
    }
    /* open file */
    memset(&sfinfo, 0, sizeof(SFLIB_INFO));
    if (STA(pipdevin)) {
      STA(infile) = csound->SndfileOpenFd(csound,isfd, SFM_READ, &sfinfo, 0);
      if (UNLIKELY(STA(infile) == NULL)) {
        /* open failed: possibly raw file, but cannot seek back to try again */
        const char *sfError = Str(csound->SndfileStrError(csound,NULL));
        csoundDie(csound, Str("isfinit: cannot open %s -- %s\n"), sfname, sfError);
      }
    }
    else {
      fullName = csoundFindInputFile(csound, sfname, "SFDIR;SSDIR");
      if (UNLIKELY(fullName == NULL))                     /* if not found */
        csoundDie(csound, Str("isfinit: cannot open %s\n"), sfname);
      STA(infile) = csound->SndfileOpen(csound,fullName, SFM_READ, &sfinfo);
      if (STA(infile) == NULL) {
        /* open failed: maybe raw file ? */
        memset(&sfinfo, 0, sizeof(SFLIB_INFO));
        sfinfo.samplerate = (int32_t) CS_FLOAT2LRND(csound->esr);
        sfinfo.channels = csound->nchnls;
        /* FIXME: assumes input sample format is same as output */
        sfinfo.format = TYPE2SF(TYP_RAW) | FORMAT2SF(O->outformat);
        STA(infile) = csound->SndfileOpen(csound,fullName, SFM_READ, &sfinfo);  /* try again */
      }
      if (UNLIKELY(STA(infile) == NULL)) {
        const char *sfError = Str(csound->SndfileStrError(csound,NULL));
        csoundDie(csound, Str("isfinit: cannot open %s -- %s\n"), fullName, sfError);
      }
      /* only notify the host if we opened a real file, not stdin or a pipe */
      csoundNotifyFileOpened(csound, fullName,
                              csoundSndfileType2CsfileType(sfinfo.format), 0, 0);
      sfname = fullName;
    }
    /* chk the hdr codes  */
    if (sfinfo.samplerate != (int32_t) CS_FLOAT2LRND(csound->esr)) {
      csound->Warning(csound, Str("audio_in %s has sr = %d, orch sr = %d\n"),
                              sfname, (int32_t) sfinfo.samplerate,
                              (int32_t) CS_FLOAT2LRND(csound->esr));
    }
    if (sfinfo.channels != csound->inchnls) {
      csound->Warning(csound, Str("audio_in %s has %d chnls, orch %d chnls_i\n"),
                              sfname, (int32_t) sfinfo.channels, csound->inchnls);
    }
    /* Do we care about the format?  Can assume float?? */
    O->informat = SF2FORMAT(sfinfo.format);
    fileType = (int32_t) SF2TYPE(sfinfo.format);
    csound->audrecv = readsf;           /* will use standard audio gets  */
    if ((O->informat == AE_FLOAT || O->informat == AE_DOUBLE) &&
        !(fileType == TYP_WAV || fileType == TYP_AIFF || fileType == TYP_W64)) {
      /* do not scale "raw" floating point files */
      csound->spinrecv = sndfilein_noscale;
    }

 inset:
    /* calc inbufsize reqd */
    STA(inbufsiz) = (unsigned) (O->inbufsamps * sizeof(cs_float));
    STA(inbuf) = (cs_float*) csound->Calloc(csound,
                                         STA(inbufsiz)); /* alloc inbuf space */
    if(csound->oparms->msglevel > 0) {
      if (STA(pipdevout) == 2) {
        csound->Message(csound,
                        Str("reading %d sample blks of %lu-bit floats from %s\n"),
                        O->inbufsamps * O->sndfileSampleSize,
                        (unsigned long) sizeof(cs_float)*8, sfname);
      }
      else {
        csound->Message(csound,
                        Str("reading %d-byte blks of %s from %s (%s)\n"),
                        O->inbufsamps * (int32_t) sndfileSampleSize(FORMAT2SF(O->informat)),
                        csoundGetStrFormat(O->informat), sfname, csoundType2String(fileType));
      }
    }
    STA(isfopen) = 1;
}

static char* copyrightcode(int32_t n)
{
      char* a[] = {
        "All Rights Reserved\n",
        "Creative Commons Attribution-NonCommercial-NoDerivatives\nCC BY-NC-ND\n",
        "Creative Commons Attribution-NonCommercial-ShareAlike\nCC BY-NC-SA\n",
        "Creative Commons Attribution-NonCommercial\nCC BY-NC\n",
        "Creative Commons Attribution-NoDerivatives\nCC BY-ND\n",
        "Creative Commons Attribution-ShareAlike\nCC BY-SA\n",
        "Creative Commons Attribution\nCC BY\n",
        "Licenced under BSD\n"
      };
      if (n>=8) n = 0;
      return a[n];
}

void sf_open_out(CSOUND *csound)                  /* init for sound out       */
{                                               /* (not called if nosound)  */
   OPARMS  *O = csound->oparms;
    char    *s, *fName, *fullName;
    SFLIB_INFO sfinfo;
    int32_t     osfd = 1;   /* stdout */

    alloc_globals(csound);
    if (O->outfilename == NULL) {
      switch (O->filetyp) {
      case TYP_WAV:
      case TYP_W64:
      case TYP_WAVEX:
      case TYP_RF64:
        O->outfilename = "test.wav";
        break;
      case TYP_AIFF:
        O->outfilename = "test.aif";
        break;
      case TYP_AU:
        O->outfilename = "test.au";
        break;
      case TYP_PAF:
        O->outfilename = "test.paf";
        break;
      case TYP_SVX:
        O->outfilename = "test.svx";
        break;
      case TYP_NIST:
        O->outfilename = "test.sph";
        break;
      case TYP_VOC:
        O->outfilename = "test.voc";
        break;
      /* case TYP_IRCAM: */
      /*   O->outfilename = ""; */
      /*   break; */
      /* case TYP_MAT4: */
      /*   O->outfilename = ""; */
      /*   break;  */
      /* case TYP_MAT5: */
      /*   O->outfilename = ""; */
      /*   break;  */
      /* case TYP_PVF: */
      /*   O->outfilename = ""; */
      /*   break;   */
      case TYP_XI:
        O->outfilename = "test.xi";
        break;
      /* case TYP_HTK: */
      /*   O->outfilename = ""; */
      /*   break;   */
      /* case TYP_SDS: */
      /*   O->outfilename = "test.sds"; */
      /*   break;   */
      case TYP_AVR:
        O->outfilename = "test.avr";
        break;
      case TYP_SD2:
        O->outfilename = "test.sd2";
        break;
      case TYP_FLAC:
        O->outfilename = "test.flac";
        break;
      case TYP_CAF:
        O->outfilename = "test.caf";
        break;
      case TYP_OGG:
        O->outfilename = "test.ogg";
        break;
      case TYP_MPEG:
        O->outfilename = "test.mp3";
        break;
      /* case TYP_MPC2K: */
      /*   O->outfilename = ""; */
      /*   break; */
      default:
        O->outfilename = "test";
        break;
      }
    }
    STA(sfoutname) = fName = O->outfilename;

    if (strcmp(fName, "stdout") == 0) {
      STA(pipdevout) = 1;
    }
#ifdef PIPES
    else if (fName[0] == '|') {
      STA(pout) = _popen(fName+1, "w");
      osfd = fileno(STA(pout));
      STA(pipdevout) = 1;
      if (O->filetyp == TYP_AIFF || O->filetyp == TYP_WAV) {
        char fmt_name[6];
        if (O->sndfileSampleSize == 8) {
          strcpy(fmt_name, "AU");
          O->filetyp = TYP_AU;
        }
        else {
          strcpy(fmt_name, "IRCAM");
          O->filetyp = TYP_IRCAM;
        }
        csound->Message(csound, Str("Output file type changed to %s "
                                    "for use in pipe\n"), fmt_name);
      }
    }
#endif
    else {
      csRtAudioParams   parm;
      /* check for real time audio output, and get device name/number */
      parm.devNum = check_rtaudio_name(fName, &(parm.devName), 1);
      if (parm.devNum >= 0) {
        /* set device parameters */
        parm.bufSamp_SW   = (uint32_t) O->outbufsamps / csound->nchnls;
        parm.bufSamp_HW   = O->oMaxLag;
        parm.nChannels    = csound->nchnls;
        parm.sampleFormat = O->outformat;
        parm.sampleRate   = (cs_float32) csound->esr;
        parm.ksmps = csound->ksmps;
        csound->spoutran  = spoutsf;
        /* open devaudio for output */
        if (UNLIKELY(csound->playopen_callback == NULL ||
                     csound->rtplay_callback == NULL ||
                     csound->playopen_callback(csound, &parm) != 0))
          csoundDie(csound, Str("Failed to initialise real time audio output\n"));
        /*  & redirect audio puts  */
        csound->audtran = csound->rtplay_callback;
        STA(outbufrem)  = parm.bufSamp_SW * parm.nChannels;
        STA(pipdevout)  = 2;      /* no backward seeks !   */
        if (O->realtime == 1)     /* set realtime priority mode */
          csound->realtime_audio_flag = 1;
        goto outset;              /* no header needed      */
      }
      else if (strcmp(fName, "null") == 0) {
        STA(outfile) = NULL;
        if (csound->dither_output && csound->oparms->outformat!=AE_FLOAT &&
            csound->oparms->outformat!=AE_DOUBLE) {
          if (csound->oparms->outformat==AE_SHORT)
            if (csound->dither_output==1)
              csound->audtran = writesf_dither_16;
            else
              csound->audtran = writesf_dither_u16;
          else if (csound->oparms->outformat==AE_CHAR)
            if (csound->dither_output==1)
              csound->audtran = writesf_dither_8;
            else
              csound->audtran = writesf_dither_u8;
          else
            csound->audtran = writesf;
        }
        else
          csound->audtran = writesf;
        goto outset;
      }
    }
    /* set format parameters */
    memset(&sfinfo, 0, sizeof(SFLIB_INFO));
    //sfinfo.frames     = 0;
    sfinfo.samplerate = (int32_t) CS_FLOAT2LRND(csound->esr);
    sfinfo.channels   = csound->nchnls;
    sfinfo.format     = TYPE2SF(O->filetyp) | FORMAT2SF(O->outformat);
    /* open file */
    if (STA(pipdevout)) {
      STA(outfile) = csound->SndfileOpenFd(csound,osfd, SFM_WRITE, &sfinfo, 0);
#ifdef PIPES
      if (STA(outfile) == NULL) {
        char fmt_name[6];
        if (O->sndfileSampleSize == 8) {
          if (UNLIKELY(O->filetyp == TYP_AU))
            csoundDie(csound, Str("sfinit: cannot open fd %d\n%s\n"), osfd,
                      Str(csound->SndfileStrError(csound,NULL)));
          strcpy(fmt_name, "AU");
          O->filetyp = TYP_AU;
        }
        else {
          if (UNLIKELY(O->filetyp == TYP_IRCAM))
            csoundDie(csound, Str("sfinit: cannot open fd %d\n%s\n"), osfd,
                      Str(csound->SndfileStrError(csound,NULL)));
          strcpy(fmt_name, "IRCAM");
          O->filetyp = TYP_IRCAM;
        }
        csound->Message(csound, Str("Output file type changed to %s "
                                    "for use in pipe\n"), fmt_name);
        sfinfo.format = TYPE2SF(O->filetyp) | FORMAT2SF(O->outformat);
        STA(outfile) = csound->SndfileOpenFd(csound,osfd, SFM_WRITE, &sfinfo, 0);
      }
#endif
      if (UNLIKELY(STA(outfile) == NULL))
        csoundDie(csound, Str("sfinit: cannot open fd %d\n%s\n"), osfd,
                  Str(csound->SndfileStrError(csound,NULL)));
      {
        cs_float64 quality = O->quality; /* libsndfile requires double. */
        csound->SndfileCommand(csound,STA(outfile), SFC_SET_VBR_ENCODING_QUALITY,
                              &quality, sizeof(quality));
      }
    }
    else {
      fullName = csoundFindOutputFile(csound, fName, "SFDIR");
      if (UNLIKELY(fullName == NULL))
        csoundDie(csound, Str("sfinit: cannot open %s\n"), fName);
      STA(sfoutname) = fullName;
      STA(outfile)   = csound->SndfileOpen(csound,fullName, SFM_WRITE, &sfinfo);
      if (UNLIKELY(STA(outfile) == NULL))
        csoundDie(csound, Str("sfinit: cannot open %s\n%s\n"),
                  fullName, csoundSndfileStrError (csound, NULL));
      {
        cs_float64 quality = O->quality; /* libsndfile requires double. */
        csound->SndfileCommand(csound,STA(outfile), SFC_SET_VBR_ENCODING_QUALITY,
                              &quality, sizeof(quality));
      }
      /* only notify the host if we opened a real file, not stdout or a pipe */
      csoundNotifyFileOpened(csound, fullName,
                              csoundType2CsfileType(O->filetyp, O->outformat), 1, 0);
    }

 #ifdef SNDFILE_MP3
    // VL: setting bitrate to constant improves quality
    if(O->filetyp == TYP_MPEG) {
      csound->Message(csound, Str("Setting MP3 bitrate to %s\n"), O->mp3_mode ? Str("variable") : Str("constant") );;
      sf_command(STA(outfile), SFC_SET_BITRATE_MODE,
                 &(O->mp3_mode), sizeof(int32_t));
    }
 #endif

    /* IV - Feb 22 2005: clip integer formats */
    if (O->outformat != AE_FLOAT && O->outformat != AE_DOUBLE)
      csound->SndfileCommand(csound,STA(outfile), SFC_SET_CLIPPING, NULL, SFLIB_TRUE);
    csound->SndfileCommand(csound,STA(outfile), SFC_SET_ADD_PEAK_CHUNK,
               NULL, (csound->peakchunks ? SFLIB_TRUE : SFLIB_FALSE));
#ifdef SOME_FINE_DAY
#ifdef USE_LIBSNDFILE
    if (csound->dither_output) {        /* This may not be written yet!! */
      SF_DITHER_INFO  ditherInfo;
      memset(&ditherInfo, 0, sizeof(SF_DITHER_INFO));
      ditherInfo.type  = SFD_TRIANGULAR_PDF | SFD_DEFAULT_LEVEL;
      ditherInfo.level = 1.0;
      ditherInfo.name  = (char*) NULL;
      csound->SndfileCommand(csound,STA(outfile), SFC_SET_DITHER_ON_WRITE,
                 &ditherInfo, sizeof(SF_DITHER_INFO));
    }
#endif
#endif
    if (!(O->outformat == AE_FLOAT || O->outformat == AE_DOUBLE) ||
        (O->filetyp == TYP_WAV || O->filetyp == TYP_AIFF ||
         O->filetyp == TYP_W64))
      csound->spoutran = spoutsf;       /* accumulate output */
    else
      csound->spoutran = spoutsf_noscale;
    if (csound->dither_output && csound->oparms->outformat!=AE_FLOAT &&
        csound->oparms->outformat!=AE_DOUBLE) {
      if (csound->oparms->outformat==AE_SHORT)
        csound->audtran = writesf_dither_16;
      else if (csound->oparms->outformat==AE_CHAR)
        csound->audtran = writesf_dither_8;
      else
        csound->audtran = writesf;
    }
    else
      csound->audtran = writesf;
    /* Write any tags. */
    if ((s = csound->SF_id_title) != NULL && *s != '\0')
      csound->SndfileSetString(csound,STA(outfile), SF_STR_TITLE, s);
    if ((s = csound->SF_csd_licence) == NULL || *s == '\0')
      s = csound->SF_id_copyright;
    if (s != NULL && *s != '\0')
      csound->SndfileSetString(csound,STA(outfile), SF_STR_COPYRIGHT, s);
    else if (csound->SF_id_scopyright>=0) {
      char buff[256];
      time_t tt = time(NULL);
      strftime(buff, 256, "Copyright %Y: ", gmtime(&tt));
      strncat(buff,copyrightcode(csound->SF_id_scopyright), 255);
      buff[255] = '\0';
      csound->SndfileSetString(csound,STA(outfile), SF_STR_COPYRIGHT, buff);
    }
    if ((s = csound->SF_id_software) != NULL && *s != '\0')
      csound->SndfileSetString(csound,STA(outfile), SF_STR_SOFTWARE, s);
    if ((s = csound->SF_id_artist) != NULL && *s != '\0')
      csound->SndfileSetString(csound,STA(outfile), SF_STR_ARTIST, s);
    if ((s = csound->SF_id_comment) != NULL && *s != '\0')
      csound->SndfileSetString(csound,STA(outfile), SF_STR_COMMENT, s);
    if ((s = csound->SF_id_date) != NULL && *s != '\0')
      csound->SndfileSetString(csound,STA(outfile), SF_STR_DATE, s);
    /* file is now open */
    STA(osfopen) = 1;


 outset:
    reset_output_fade(csound);
    O->sndfileSampleSize = (int32_t) sndfileSampleSize(FORMAT2SF(O->outformat));
    /* calc outbuf size & alloc bufspace */
    STA(outbufsiz) = O->outbufsamps * sizeof(cs_float);
    STA(outbufp)   = STA(outbuf) = csound->Malloc(csound, STA(outbufsiz));
    if (STA(pipdevout) == 2) {
      if(O->msglevel || O->odebug) {
        csound->Message(csound,
                        Str("writing %d sample blks of %lu-bit floats to %s\n"),
                        O->outbufsamps, (unsigned long) sizeof(cs_float)*8,
                        STA(sfoutname));
      }
    }
    else {
      csound->Message(csound, Str("writing %d-byte blks of %s to %s"),
                    O->outbufsamps * O->sndfileSampleSize,
                    csoundGetStrFormat(O->outformat), STA(sfoutname));

    if (O->filetyp == TYP_RAW)
      csound->Message(csound, Str(" (raw)\n"));
    else
      csound->Message(csound, " (%s)\n", csoundType2String(O->filetyp));
    }
    STA(osfopen)   = 1;
    STA(outbufrem) = O->outbufsamps;
}

void sf_close_in(CSOUND *csound)
{
    alloc_globals(csound);
    if (!STA(isfopen))
      return;
    if (STA(pipdevin) == 2 && (!STA(osfopen) || STA(pipdevout) != 2)) {
      /* close only if not open for output too */
      if (csound->rtclose_callback != NULL)
        csound->rtclose_callback(csound);
    }
    else if (STA(pipdevin) != 2) {
      if (STA(infile) != NULL)
        csound->SndfileClose(csound,STA(infile));
#ifdef PIPES
      if (STA(pin) != NULL) {
        _pclose(STA(pin));
        STA(pin) = NULL;
      }
#endif
      STA(infile) = NULL;
    }
    STA(isfopen) = 0;
}

void sf_close_out(CSOUND *csound)
{
   OPARMS  *O = csound->oparms;
    int32_t     nb;

    alloc_globals(csound);
    if (!STA(osfopen))
      return;
    if ((nb = (O->outbufsamps - STA(outbufrem)) * sizeof(cs_float)) > 0) {
      /* flush outbuffer */
      csound->nrecs++;
      csound->audtran(csound, STA(outbuf), nb);
    }
    if (STA(pipdevout) == 2 && (!STA(isfopen) || STA(pipdevin) != 2)) {
      /* close only if not open for input too */
      if (csound->rtclose_callback != NULL)
        csound->rtclose_callback(csound);
    }
    if (STA(pipdevout) == 2)
      goto report;
    if (STA(outfile) != NULL) {
      if (!STA(pipdevout) && O->outformat != AE_VORBIS)
        csound->SndfileCommand(csound,STA(outfile), SFC_UPDATE_HEADER_NOW, NULL, 0);
      csound->SndfileClose(csound,STA(outfile));
      STA(outfile) = NULL;
    }
#ifdef PIPES
    if (STA(pout) != NULL) {
      _pclose(STA(pout));
      STA(pout) = NULL;
    }
#endif

 report:
    if(O->msglevel || O->odebug) {
      if (STA(pipdevout) == 2) {
        csound->Message(csound,
                        "%"PRIi32" %d %s%lu%s%s\n",
                        csound->nrecs, O->outbufsamps, Str("sample blks of "),
                        (unsigned long)sizeof(cs_float)*8,Str("-bit floats written to "),
                        STA(sfoutname));
      }
      else {
        csound->Message(csound, Str("%"PRIi32" %d sample blks of %s written to %s"),
                        O->outbufsamps, O->outbufsamps * O->sndfileSampleSize,
                        csoundGetStrFormat(O->outformat), STA(sfoutname));
        if (O->filetyp == TYP_RAW)
          csound->Message(csound, Str(" (raw)\n"));
        else
          csound->Message(csound, " (%s)\n", csoundType2String(O->filetyp));

      }
    }
    STA(osfopen) = 0;
}

/* report soundfile write(osfd) error   */
/* called after chk of write() bytecnt  */

static void sndwrterr(CSOUND *csound, int32_t nret, int32_t nput)
{
    csound->ErrorMsg(csound,
                     Str("soundfile write returned bytecount of %d, not %d"),
                     nret, nput);
    csound->ErrorMsg(csound,
                     Str("(disk may be full...\n closing the file ...)"));
    STA(outbufrem) = csound->oparms->outbufsamps;  /* consider buf is flushed */
    sf_close_out(csound);                           /* & try to close the file */
    csound->Die(csound, Str("\t... closed\n"));
}

void sf_open_nosound(CSOUND *csound)
{
    alloc_globals(csound);
    csound->Message(csound, Str("not writing to sound disk\n"));

    /* init counter, though not writing */
    STA(outbufrem) = csound->oparms->outbufsamps;
}

static inline void sndfilein_(CSOUND *csound, cs_float scaleFac)
{
   OPARMS  *O = csound->oparms;
    int32_t     i, n, nsmps, bufpos;

    nsmps = csound->nspin;
    bufpos = (int32_t) O->inbufsamps - (int32_t) STA(inbufrem);
    for (i = 0; i<nsmps; i++) {
      if ((int32_t) STA(inbufrem) < 1) {
        STA(inbufrem) = 0U;
        do {
          n = ((int32_t) O->inbufsamps - (int32_t) STA(inbufrem)) * (int32_t) sizeof(cs_float);
          n = csound->audrecv(csound, STA(inbuf) + (int32_t) STA(inbufrem), n);
	  if(n < 0) return;
          STA(inbufrem) += (uint32_t) (n / (int32_t) sizeof(cs_float));
        } while ((int32_t) STA(inbufrem) < (int32_t) O->inbufsamps);
        bufpos = 0;
      }
      csound->spin[i] = STA(inbuf)[bufpos++] * scaleFac;
      STA(inbufrem)--;
    }
}

static void sndfilein(CSOUND *csound)
{
    sndfilein_(csound, csound->e0dbfs);
}

/* special version of sndfilein for "raw" floating point files */

static void sndfilein_noscale(CSOUND *csound)
{
    sndfilein_(csound, FL(1.0));
}

/* Matches the audio input callback signature. */
/* NOLINTNEXTLINE(readability-non-const-parameter) */
static int32_t audrecv_dummy(CSOUND *csound, cs_float *buf, int32_t nbytes)
{
    (void) csound; (void) buf;
    return nbytes;
}

static void audtran_dummy(CSOUND *csound, const cs_float *buf, int32_t nbytes)
{
    (void) csound; (void) buf; (void) nbytes;
}

/* direct recv & tran calls to the right audio formatter  */
/*                            & init its audio_io bufptr  */

void set_io_backend(CSOUND *csound)
{
   OPARMS  *O;

    csound->spinrecv = sndfilein;
    csound->spoutran = spoutsf;
    if (!csound->enableHostImplementedAudioIO)
      return;
    alloc_globals(csound);
    O               = csound->oparms;
    csound->audrecv = audrecv_dummy;
    csound->audtran = audtran_dummy;
    STA(inbufrem)   = (uint32_t) O->inbufsamps;
    STA(outbufrem)  = (uint32_t) O->outbufsamps;
    if (!csound->hostRequestedBufferSize) {
      O->sfread    = 0;
      O->sfwrite   = 0;
      STA(osfopen) = 0;
      return;
    }
    STA(inbufsiz)  = (uint32_t) (O->inbufsamps * (int32_t) sizeof(cs_float));
    STA(inbuf)     = (cs_float*) csound->Calloc(csound, STA(inbufsiz));
    STA(outbufsiz) = (uint32_t) (O->outbufsamps * (int32_t) sizeof(cs_float));
    STA(outbuf)    = (cs_float*) csound->Calloc(csound, STA(outbufsiz));
    STA(outbufp)   = STA(outbuf);
    O->sfread      = 1;
    O->sfwrite     = 1;
    STA(osfopen)   = 1;
}

cs_float *get_input_buffer(CSOUND *csound){
    return STA(inbuf);
}

 cs_float *get_output_buffer(CSOUND *csound){
    return STA(outbuf);
}
