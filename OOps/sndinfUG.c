/*
    sndinfUG.c:

    Copyright (C) 1999 matt ingalls, Richard Dobson
              (C) 2006 Istvan Varga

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

/* sndinfUG.c         -matt 7/25/99
             ugens to retrieve info about a sound file */

#include "csoundCore.h"
#include "soundfile.h"
#include "soundio.h"
#include "sndinfUG.h"
#include "pvfileio.h"
#include "convolve.h"
#include "strarg2name.h"

static int32_t getsndinfo(CSOUND *csound, SNDINFO *p, SFLIB_INFO *hdr, int32_t strin)
{
    char    *sfname, *s, soundiname[1024];
    SNDFILE *sf;
    SFLIB_INFO sfinfo;
    int32_t     csFileType;

    memset(hdr, 0, sizeof(SFLIB_INFO));
    /* leap thru std hoops to get the name */
    if (strin)
      strname_bounded(csound, soundiname, 1023, ((STRINGDAT*)p->ifilno)->data);
    else if (IsStringCode(*p->ifilno)){
      strname_bounded(csound, soundiname, 1023, csoundGetArgString(csound, *p->ifilno));
    }
    else strarg2name_bounded(csound, soundiname, sizeof(soundiname), p->ifilno, "soundin.",0);


    sfname = soundiname;
    if (strcmp(sfname, "-i") == 0) {    /* get info on the -i    */
      if (UNLIKELY(!csound->oparms->infilename)) {  /* commandline inputfile */
          csound->Message(csound, Str("no infile specified in the commandline"));
          return 0;
      }
      sfname = csound->oparms->infilename;
    }
    s = csoundFindInputFile(csound, sfname, "SFDIR;SSDIR");
    if (s == NULL) {                    /* open with full dir paths */
      s = csoundFindInputFile(csound, sfname, "SADIR");
      if (UNLIKELY(s == NULL)) {
        /* RWD 5:2001 better to exit in this situation ! */
        csound->Message(csound, Str("diskinfo cannot open %s"), sfname);
        return 0;
      }
    }
    sfname = s;                         /* & record fullpath filnam */
    csFileType = CSFTYPE_UNKNOWN;
    memset(&sfinfo, 0, sizeof(SFLIB_INFO));
    sf = csound->SndfileOpen(csound,sfname, SFM_READ, &sfinfo);
    if (sf == NULL) {
      /* open failed: maybe analysis or raw file ? */
      if (*(p->irawfiles) == FL(0.0)) {
        csound->Free(csound, sfname);
        return 0;
      }
      /* check for analysis files */
      memset(hdr, 0, sizeof(SFLIB_INFO));
      {                                 /* convolve */
        FILE      *f;
        CVSTRUCT  cvdata;

        f = fopen(sfname, "rb");
        if (f != NULL) {
          int32_t   n = (int32_t)fread(&cvdata, sizeof(CVSTRUCT), 1, f);
          fclose(f);
          if (n == 1) {
            if (cvdata.magic == (int32_t)CVMAGIC &&
                cvdata.dataFormat == (int32_t)CVMYFLT &&
                cvdata.Format == (int32_t)CVRECT) {
              hdr->frames = (sf_count_t)cvdata.Hlen;
              hdr->samplerate = (int32_t)(cvdata.samplingRate + FL(0.5));
              hdr->channels = (cvdata.channel == (int32_t)ALLCHNLS ?
                               (int32_t)cvdata.src_chnls : 1);
              csFileType = CSFTYPE_CVANAL;
            }
          }
        }
      }
      if (csFileType == CSFTYPE_UNKNOWN) {  /* PVOC */
        int32_t     fd;
        PVOCDATA pvdata;
        WAVEFORMATEX fmt;

        /* RWD: my prerogative: try pvocex file first! */
        fd = csound->PVOC_OpenFile(csound, sfname, &pvdata, &fmt);
        if (fd >= 0) {
          hdr->frames =
            (sf_count_t) (((int32_t)csound->PVOC_FrameCount(csound, fd)
                           / (int32_t)fmt.nChannels)*(sf_count_t)pvdata.dwOverlap);
          hdr->samplerate = (int32_t)fmt.nSamplesPerSec;
          hdr->channels = (int32_t)fmt.nChannels;
          csound->PVOC_CloseFile(csound, fd);
          csFileType = CSFTYPE_PVCEX;
        }
      }
      if (csFileType == CSFTYPE_UNKNOWN) {
        memset(&sfinfo, 0, sizeof(SFLIB_INFO));
        sfinfo.samplerate = (int32_t)(CS_ESR + FL(0.5));
        sfinfo.channels = 1;
        sfinfo.format = (int32_t)FORMAT2SF(csound->oparms->outformat)
                        | (int32_t)TYPE2SF(TYP_RAW);
        /* try again */
        sf = csound->SndfileOpen(csound,sfname, SFM_READ, &sfinfo);
      }
    }
    if (UNLIKELY(sf == NULL && csFileType == CSFTYPE_UNKNOWN)) {
      return csound->InitError(csound, Str("diskinfo cannot open %s\n"), sfname);
    }
    if (sf != NULL) {
      csFileType = csoundSndfileType2CsfileType(sfinfo.format);
      memcpy(hdr, &sfinfo, sizeof(SFLIB_INFO));
      csound->SndfileClose(csound,sf);
    }
    /* FIXME: PVOC_OpenFile has already notified since it calls
       FileOpen(), even if the file was not a PVOC file. */
    if (csFileType != CSFTYPE_PVCEX)
      csoundNotifyFileOpened(csound, sfname, csFileType, 0, 0);
    csound->Free(csound, sfname);
    return 1;
}

int32_t filelen(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t res = getsndinfo(csound, p, &hdr, 0);

    if (res)
      *(p->r1) = (cs_float)((int32_t)hdr.frames) / (cs_float)hdr.samplerate;
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }

    return OK;
}

int32_t filelen_S(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t res = getsndinfo(csound, p, &hdr, 1);

    if (res)
      *(p->r1) = (cs_float)((int32_t)hdr.frames) / (cs_float)hdr.samplerate;
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }


    return OK;
}

int32_t filenchnls_S(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t res = getsndinfo(csound, p, &hdr, 1);
    
    if (res)    
    *(p->r1) = (cs_float)hdr.channels;
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }
    return OK;
}

int32_t filesr_S(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t res = getsndinfo(csound, p, &hdr, 1);
    
    if (res)  
    *(p->r1) = (cs_float)hdr.samplerate;
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }
    return OK;
}

int32_t filebit_S(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t bits, format;
    int32_t res = getsndinfo(csound, p, &hdr, 1);
    
    if (res) {  
    format = TYPE2ENC(hdr.format);
    if (format < 5)
      bits = format*8 ;
    else if (format == 5) bits = 8;
    else if (format == 6) bits = -1;
    else if (format == 7) bits = -2;
    else bits = -format; /* non-PCM data */
    *(p->r1) = (cs_float) bits;
    }
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }    
    return OK;
}


int32_t filenchnls(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t res = getsndinfo(csound, p, &hdr, 0);
    
    if (res)    
    *(p->r1) = (cs_float)hdr.channels;
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }
    return OK;
}

int32_t filesr(CSOUND *csound, SNDINFO *p) {
    SFLIB_INFO hdr;
    int32_t res = getsndinfo(csound, p, &hdr, 0);
    
    if (res)  
    *(p->r1) = (cs_float)hdr.samplerate;
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }
    return OK;
}

int32_t filebit(CSOUND *csound, SNDINFO *p)
{
    SFLIB_INFO hdr;
    int32_t bits, format;
    int32_t res = getsndinfo(csound, p, &hdr, 0);
    
    if (res) {  
    format = TYPE2ENC(hdr.format);
    if (format < 5)
      bits = format*8 ;
    else if (format == 5) bits = 8;
    else if (format == 6) bits = -1;
    else if (format == 7) bits = -2;
    else bits = -format; /* non-PCM data */
    *(p->r1) = (cs_float) bits;
    }
    else {
      *(p->r1) = FL(0.0);
      return csound->InitError(csound, Str("error reading input file\n"));
    }    
    return OK;
}


/* RWD 8:2001: now supports all relevant files, */
/* and scans overall peak properly */



static int32_t filepeak_(CSOUND *csound, SNDINFOPEAK *p, char *soundiname)
{
    int32_t     channel = (int32_t)(*p->channel + FL(0.5));
    char    *sfname;
    void    *fd;
    SNDFILE *sf;
    cs_float64  peakVal = -1.0;
    int32_t     fmt, typ;
    SFLIB_INFO sfinfo;

    sfname = soundiname;
    if (strcmp(sfname, "-i") == 0) {        /* get info on the -i    */
      sfname = csound->oparms->infilename;  /* commandline inputfile */
      if (UNLIKELY(sfname == NULL))
        return csound->InitError(csound,
                    Str("no infile specified in the commandline\n"));
    }
    memset(&sfinfo, 0, sizeof(SFLIB_INFO));    /* open with full dir paths */
    fd = csound->FileOpen(csound, &sf, CSFILE_SND_R, sfname, &sfinfo,
                             "SFDIR;SSDIR", CSFTYPE_UNKNOWN_AUDIO, 0);
    if (UNLIKELY(fd == NULL)) {
      /* RWD 5:2001 better to exit in this situation ! */
      return csound->InitError(csound, Str("diskinfo cannot open %s: %s\n"),
                               sfname, Str(csound->SndfileStrError(csound,NULL)));
    }
    if (channel <= 0) {
      if (csound->SndfileCommand(csound,sf, SFC_GET_SIGNAL_MAX, &peakVal, sizeof(cs_float64))
          == SFLIB_FALSE) {
        csound->Warning(csound, Str("%s: no PEAK chunk was found, scanning "
                                    "file for maximum amplitude\n"), sfname);
        if (csound->SndfileCommand(csound,sf, SFC_CALC_NORM_SIGNAL_MAX,
                       &peakVal, sizeof(cs_float64)) != 0)
          peakVal = -1.0;
      }
    }
    else {
      cs_float64  *peaks;
      size_t  nBytes;
      if (UNLIKELY(channel > sfinfo.channels)) {
        csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
        return csound->InitError(csound,
                                 Str("Input channel for peak exceeds number "
                                "of channels in file\n"));
      }
      nBytes = sizeof(cs_float64)* sfinfo.channels;
      peaks = (cs_float64*)csound->Malloc(csound, nBytes);
      if (csound->SndfileCommand(csound,sf, SFC_GET_MAX_ALL_CHANNELS, peaks, (int32_t) nBytes) == SFLIB_FALSE) {
        csound->Warning(csound, Str("%s: no PEAK chunk was found, scanning "
                                    "file for maximum amplitude\n"), sfname);
        if (csound->SndfileCommand(csound,sf, SFC_CALC_NORM_MAX_ALL_CHANNELS, peaks, (int32_t) nBytes) == 0)
          peakVal = peaks[channel - 1];
      }
      else
        peakVal = peaks[channel - 1];
      csound->Free(csound, peaks);
    }
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
    if (UNLIKELY(peakVal < 0.0))
      return csound->InitError(csound, Str("filepeak: error getting peak value\n"));
    /* scale output consistently with soundin opcode (see diskin2.c) */
    fmt = TYPE2ENC(sfinfo.format);
    typ = SF2TYPE(sfinfo.format);
    if ((fmt != AE_FLOAT && fmt != AE_DOUBLE) ||
        (typ == TYP_WAV || typ == TYP_W64 || typ == TYP_AIFF))
      *p->r1 = (cs_float)(peakVal * (cs_float64)csound->e0dbfs);
    else
      *p->r1 = (cs_float)peakVal;
    return OK;
}


int32_t filepeak(CSOUND *csound, SNDINFOPEAK *p){

 char soundiname[1024];
 if (IsStringCode(*p->ifilno)){
      strname_bounded(csound, soundiname, 1023, csoundGetArgString(csound, *p->ifilno));
    }
  else strarg2name_bounded(csound, soundiname, sizeof(soundiname), p->ifilno,
                        "soundin.", 0);

 return filepeak_(csound, p, soundiname);
}

int32_t filepeak_S(CSOUND *csound, SNDINFOPEAK *p){

 char soundiname[1024];
 strname_bounded(csound, soundiname, 1023, ((STRINGDAT*)p->ifilno)->data);

 return filepeak_(csound, p, soundiname);
}

/* From matt ingalls */
static int32_t filevalid_(CSOUND *csound, FILEVALID *p, const char *soundiname)
{
    char *path;
    *p->r1 = 0;
    if (UNLIKELY(strcmp(soundiname, "-i") == 0)) {    /* get info on the -i    */
      if (csound->oparms->infilename)  /* commandline inputfile */
        *p->r1 = 1;
      return OK;
    }
    path = csound->FindInputFile(csound, soundiname, "SFDIR;SSDIR");
    if (LIKELY(path != NULL)) {
      *p->r1 = 1;
      csound->Free(csound, path);
    }
    return OK;
}

int32_t filevalid(CSOUND *csound, FILEVALID *p)
{
    char soundiname[1024];
    if (IsStringCode(*p->ifilno)){
      strname_bounded(csound, soundiname, 1023, csoundGetArgString(csound, *p->ifilno));
    }
    else strarg2name_bounded(csound, soundiname, sizeof(soundiname), p->ifilno,
                        "soundin.", 0);
    return filevalid_(csound, p, soundiname);
}

/* A string p-field can only be looked up at init, so at k-rate its name is
   read here; a strset number is looked up on the performance path as before. */
int32_t filevalid_k_set(CSOUND *csound, FILEVALID *p)
{
    if (IsStringCode(*p->ifilno))
      strname_bounded(csound, p->name, 1023, csoundGetArgString(csound, *p->ifilno));
    return OK;
}

int32_t filevalid_k(CSOUND *csound, FILEVALID *p)
{
    char soundiname[1024];
    if (IsStringCode(*p->ifilno))
      return filevalid_(csound, p, p->name);
    strarg2name_bounded(csound, soundiname, sizeof(soundiname), p->ifilno,
                        "soundin.", 0);
    return filevalid_(csound, p, soundiname);
}


int32_t filevalid_S(CSOUND *csound, FILEVALID *p)
{
    char soundiname[1024];
    strname_bounded(csound, soundiname, 1023, ((STRINGDAT*)p->ifilno)->data);
    return filevalid_(csound, p, soundiname);
}
