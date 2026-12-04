/*
    memfiles.c:

    Copyright (C) 1991, 2001 Barry Vercoe, John ffitch, Richard Dobson
              (C) 2005 Istvan Varga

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

#include "csoundCore.h"     /*                              MEMFILES.C      */
#include "soundfile.h"
#include "soundio.h"
#include "pvfileio.h"
#include "convolve.h"
#include "lpc.h"
#include "pstream.h"
#include "namedins.h"
#include <string.h>
#include <inttypes.h>

static int32_t load_het_file(CSOUND *csound, const char *filnam,
                          char **allocp, int32 *len)
{
    FILE *f;
    int32_t length = 1024;
    int32_t i = 0;
    int32_t cc;
    int16 x;
    char *all;
    char buffer[16];
    //void *dummy = 0;
    f = fopen(filnam, "r");
    if (f==NULL) {
      csound->Warning(csound, Str("failed to open file %s\n"), filnam);
      return NOTOK;
    }
    csoundNotifyFileOpened(csound, filnam, CSFTYPE_HETRO, 0, 0);
    all = (char *)csound->Malloc(csound, (size_t) length);
    if (6!=fread(buffer, 1, 6, f)) { /* Skip HETRO */
      csound->Warning(csound, Str("failed to read file %s\n"), filnam);
      fclose(f);
      return NOTOK;
    }
    //for (i=0; i<6; i++) getc(f); /* Skip HETRO */
    ignore_value(fgets(buffer, 10, f));         /* number of partials */
    x = atoi(buffer);
    memcpy(&all[0], &x, sizeof(int16));
    /* Read data until end, pack as int16 */
    for (i=sizeof(int16);;i+=sizeof(int16)) {
      int32_t p = 0;
      while ((cc=getc(f))!=',' && cc!='\n' && p<15) {
        if (cc == EOF) {
          goto out;
        }
        buffer[p++] = cc;
      }
      buffer[p]='\0';
      /* Expand as necessary */
      if (UNLIKELY(i>=length-4)) all = csound->ReAlloc(csound, all, length+=1024);
      x = atoi(buffer);
      memcpy(&all[i], &x, sizeof(int16));
    }
 out:
    fclose(f);                                  /*   and close it      */
    *len = i;
    all = csound->ReAlloc(csound, all, i);
    *allocp = all;
    return 0;                                   /*   return 0 for OK   */
}

static cs_float read_ieee(FILE* f, int32_t *end)
{
    char buff[120];
    cs_double x;
    char *p = fgets(buff, 120, f);

    if (p==NULL) {
      *end = 1;
      return FL(0.0);
    }
    x = csoundStrtod(buff, NULL);
    return (cs_float)x;
}

static int32_t load_cv_file(CSOUND *csound, const char *filnam,
                          char **allocp, int32 *len)
{
    FILE *f;
    int32_t length = 4096;
    uint32_t i = 0;
    int32_t          j = 0;
    cs_float x;
    char *all;
    CVSTRUCT cvh = {0,0,0,0,0.0,0,0,0,0,{0}};
    char buff[120];
    char *p;

    f = fopen(filnam, "r");
    if (UNLIKELY(f == NULL))
      return 1;
    csoundNotifyFileOpened(csound, filnam, CSFTYPE_CVANAL, 0, 0);
    all = (char *)csound->Malloc(csound, (size_t) length);
    ignore_value(fgets(buff, 120, f)); /* Skip CVANAL */
    cvh.magic = CVMAGIC;
    p = fgets(buff, 120, f);
    if (UNLIKELY(p==NULL)) {
      csound->Free(csound, all);
      fclose(f);
      return csoundInitError(csound, Str("Ill-formed CV file\n"));
    }
    cvh.headBsize = (int32_t) strtol(p, &p, 10);
    cvh.dataBsize = (int32_t) strtol(p, &p, 10);
    cvh.dataFormat = (int32_t) strtol(p, &p, 10);
    cvh.samplingRate = (cs_float)csoundStrtod(p, &p);
    cvh.src_chnls = (int32_t) strtol(p, &p, 10);
    cvh.channel = (int32_t) strtol(p, &p, 10);
    cvh.Hlen = (int32_t) strtol(p, &p, 10);
    cvh.Format = (int32_t) strtol(p, &p, 10);
    cvh.headBsize = sizeof(CVSTRUCT);
    memcpy(&all[0], &cvh, sizeof(CVSTRUCT));

    /* Read data until end, pack as cs_float values */
    for (i=sizeof(CVSTRUCT);;i+=sizeof(cs_float)) {
      /* Expand as necessary */
      if (UNLIKELY(i>=length-sizeof(cs_float)-4)) {
        if (UNLIKELY(length > INT32_MAX - 4096)) {
          csound->Free(csound, all);
          fclose(f);
          return csoundInitError(csound, Str("CV file is too large\n"));
        }
        //printf("expanding from %p[%d] to\n", all, length);
        all = csound->ReAlloc(csound, all, length+=4096);
        //printf("i=%d                     %p[%d]\n", i, all, length);
      }      x = read_ieee(f, &j);
      if (j) break;
      memcpy(&all[i], &x, sizeof(cs_float));
    }
    if (UNLIKELY(ferror(f))) {
      csound->Free(csound, all);
      fclose(f);
      return csoundInitError(csound, Str("Error reading CV file\n"));
    }
    fclose(f);
    *len = i;
    all = csound->ReAlloc(csound, all, i);
    *allocp = all;
    return 0;                                   /*   return 0 for OK   */
}

static int32_t load_lp_file(CSOUND *csound, const char *filnam,
                          char **allocp, int32 *len)
{
    FILE *f;
    int32_t length = 4096;
    uint32_t i = 0;
    int32_t          j = 0;
    cs_float x;
    char *all, *p;
    LPHEADER lph = {0,0,0,0,0.0,0.0,0.0,{0}};
    char buff[120];
    //void *dummy = 0;

    f = fopen(filnam, "r");
    if (UNLIKELY(f == NULL))
      return 1;
    csoundNotifyFileOpened(csound, filnam, CSFTYPE_LPC, 0, 0);
    all = (char *)csound->Malloc(csound, (size_t) length);
    for (i=0; i<6; i++) fgetc(f); /* Skip LPANAL */
    if (UNLIKELY(4!=fscanf(f, "%u %u %u %u\n",
                       &lph.headersize, &lph.lpmagic, &lph.npoles, &lph.nvals))) {
      csound->Free(csound, all);
      fclose(f);
      return csound->InitError(csound, Str("Ill-formed LPC file\n"));
    }
    if (UNLIKELY(fgets(buff, 120, f) == NULL)) {
      csound->Free(csound, all);
      fclose(f);
      return csound->InitError(csound, Str("Ill-formed LPC file\n"));
    }
    lph.framrate = (cs_float)csoundStrtod(buff, &p);
    lph.srate = (cs_float)csoundStrtod(p, &p);
    lph.duration = (cs_float)csoundStrtod(p, &p);
    // This needs surgery if in/out different cs_float sizes *** FIX ME ***
    lph.headersize = sizeof(int32)*4+sizeof(cs_float)*3;
    memcpy(&all[0], &lph, lph.headersize);

    /* Read data until end, pack as cs_float values */
    for (i=lph.headersize;;i+=sizeof(cs_float)) {
      /* Expand as necessary */
      if (UNLIKELY(i>=length-sizeof(cs_float)-8)) {
        if (UNLIKELY(length > INT32_MAX - 4096)) {
          csound->Free(csound, all);
          fclose(f);
          return csound->InitError(csound, Str("LPC file is too large\n"));
        }
        //printf("expanding from %p[%d] to\n", all, length);
        all = csound->ReAlloc(csound, all, length+=4096);
        //printf("i=%d                     %p[%d]\n", i, all, length);
      }
      x = read_ieee(f, &j);
      if (j) break;
      memcpy(&all[i], &x, sizeof(cs_float));
    }
    if (UNLIKELY(ferror(f))) {
      csound->Free(csound, all);
      fclose(f);
      return csound->InitError(csound, Str("Error reading LPC file\n"));
    }
    fclose(f);
    *len = i;
    all = csound->ReAlloc(csound, all, i);
    *allocp = all;
    return 0;                                   /*   return 0 for OK   */
}

static int32_t load_file(CSOUND *csound, const char *filnam,
                       char **allocp, int32 *len, int32_t csFileType)
{
    FILE *f;
    //void *dummy = 0;
    *allocp = NULL;
    f = fopen(filnam, "rb");
    if (UNLIKELY(f == NULL))                    /* if cannot open the file */
      return 1;                                 /*    return 1             */
    if (csFileType==CSFTYPE_HETRO) {
      char buff[8];
      if (fgets(buff, 6, f) != NULL && strcmp(buff, "HETRO")==0) {
        fclose(f);
        return load_het_file(csound, filnam, allocp, len);
      }
    }
    else if (csFileType==CSFTYPE_CVANAL) {
      char buff[8];
      if (fgets(buff, 7, f) != NULL && strcmp(buff, "CVANAL")==0) {
        fclose(f);
        return load_cv_file(csound, filnam, allocp, len);
      }
    }
    else if (csFileType==CSFTYPE_LPC) {
      char buff[8];
      if (fgets(buff, 7, f) != NULL && strcmp(buff, "LPANAL")==0) {
        fclose(f);
        return load_lp_file(csound, filnam, allocp, len);
      }
    }
    /* notify the host if it asked */
    csoundNotifyFileOpened(csound, filnam, csFileType, 0, 0);
    fseek(f, 0L, SEEK_END);                     /* then get its length     */
    *len = (int32) ftell(f);
    fseek(f, 0L, SEEK_SET);
    if (UNLIKELY(*len < 1L))
      goto err_return;
    *allocp = csound->Malloc(csound, (size_t) (*len + 1)); /*   alloc as reqd     */
    if (UNLIKELY(fread(*allocp, (size_t) 1,     /*   read file in      */
                       (size_t) (*len), f) != (size_t) (*len)))
      goto err_return;
    fclose(f);                                  /*   and close it      */
    (*allocp)[*len] = '\0';                     /*   add sentinel      */
    return 0;                                   /*   return 0 for OK   */
 err_return:
    if (*allocp != NULL) {
      csound->Free(csound, *allocp);
      *allocp = NULL;
    }
    fclose(f);
    return 1;
}

/* This version of ldmemfile2 allows you to specify a callback procedure
   to process the file's data after it is loaded.  This method ensures that
   your procedure is only called once even if the file is "loaded" multiple
   times by several opcodes.  callback can be NULL.

   Callback signature:     int32_t myfunc(CSOUND* csound, MEMFIL* mfp)
   Callback return value:  OK (0) or NOTOK (-1)

   A file is shared by its name, kept in MEMFIL's filename, so a name too
   long for it is refused with a warning and NULL: cut, it would be shared
   with the file its first characters name.
 */
MEMFIL *csoundLoadMemoryfile(CSOUND *csound, const char *filnam, int32_t csFileType,
                         int32_t (*callback)(CSOUND*, MEMFIL*))
{                               /* read an entire file into memory and log it */
    MEMFIL  *mfp, *last = NULL; /* share the file with all subsequent requests*/
    char    *allocp = NULL;     /* if not fullpath, look in current directory,*/
    int32    len = 0;           /*   then SADIR (if defined).                 */
    char    *pathnam;           /* Used by adsyn, pvoc, and lpread            */

    if (UNLIKELY(strlen(filnam) >= sizeof(mfp->filename))) {
      csoundWarning(csound, Str("string too long, name refused: at most %d "
                                "characters fit: %.40s...\n"),
                    (int32_t) sizeof(mfp->filename) - 1, filnam);
      return NULL;
    }
    mfp = csound->memfiles;
    while (mfp != NULL) {                               /* Checking chain */
      if (strcmp(mfp->filename, filnam) == 0)           /*   if match     */
        return mfp;                                     /*   we have it   */
      last = mfp;
      mfp = mfp->next;
    }
    /* Add new file description */
    mfp = (MEMFIL*) csound->Calloc(csound, sizeof(MEMFIL));
    if (last != NULL)
      last->next = mfp;
    else
      csound->memfiles = mfp;
    mfp->next = NULL;
    strNcpy(mfp->filename, filnam, 256);

    pathnam = csoundFindInputFile(csound, filnam, "SADIR");
    if (UNLIKELY(pathnam == NULL)) {
      csoundMessage(csound, Str("cannot load %s\n"), filnam);
      delete_memfile(csound, filnam);
      return NULL;
    }
    if (UNLIKELY(load_file(csound, pathnam, &allocp, &len, csFileType) != 0)) {
      /* loadfile */
      csoundMessage(csound, Str("cannot load %s, or SADIR undefined\n"),
                            pathnam);
      csound->Free(csound, pathnam);
      delete_memfile(csound, filnam);
      return NULL;
    }
    /* init the struct */
    mfp->beginp = allocp;
    mfp->endp = allocp + len;
    mfp->length = len;
    if (callback != NULL) {
      if (callback(csound, mfp) != OK) {
        csoundMessage(csound, Str("error processing file %s\n"), filnam);
        csound->Free(csound, pathnam);
        delete_memfile(csound, filnam);
        return NULL;
      }
    }
    csoundMessage(csound, Str("file %s (%ld bytes) loaded into memory\n"),
                  pathnam, (long) len);
    csound->Free(csound, pathnam);
    return mfp;                                          /* rtn new slotadr */
}

/* clear the memfile array, & free all allocated space */

void free_memfiles(CSOUND *csound)
{
    MEMFIL  *mfp = csound->memfiles, *nxt;

    while (mfp != NULL) {
      nxt = mfp->next;
      csound->Free(csound, mfp->beginp);       /*   free the space */
      csound->Free(csound, mfp);
      mfp = nxt;
    }
    csound->memfiles = NULL;
}

int32_t delete_memfile(CSOUND *csound, const char *filnam)
{
    MEMFIL  *mfp, *prv;

    prv = NULL;
    mfp = csound->memfiles;
    while (mfp != NULL) {
      if (strcmp(mfp->filename, filnam) == 0)
        break;
      prv = mfp;
      mfp = mfp->next;
    }
    if (mfp == NULL)
      return -1;
    if (prv == NULL)
      csound->memfiles = mfp->next;
    else
      prv->next = mfp->next;
    csound->Free(csound, mfp->beginp);
    csound->Free(csound, mfp);
    return 0;
}

 /* ------------------------------------------------------------------------ */

/*  despite basic parity in analysis and synthesis,
    we still have to rescale the amplitudes
    by 32768 to fit Csound's notion of 0dBFS.
    Note we do NOT try to rescale to match the old .pv format.
*/

/* custom version of ldmemfile();
   enables pvfileio funcs to apply byte-reversal if needed.
   NB: filename size in MEMFIL struct was only 64; now 256...
*/

/* RWD NB PVOCEX format always 32bit, so no cs_float values here! */

static int32_t pvx_err_msg(CSOUND *csound, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    csound->ErrMsgV(csound, Str("error loading PVOCEX file:\n    "), fmt, args);
    va_end(args);
    return -1;
}

int32_t csoundPVOCEX_LoadFile(CSOUND *csound, const char *fname, PVOCEX_MEMFILE *p)
{
    PVOCDATA      pvdata;
    WAVEFORMATEX  fmt;
    PVOCEX_MEMFILE  *pp;
    int32_t           i, j, rc = 0, pvx_id;
    int32          totalframes, framelen;
    size_t         fname_size, hdr_size, name_size;
    size_t         mem_wanted, header_bytes, alloc_size;
    cs_float32         *pFrame;

    if (UNLIKELY(fname == NULL || fname[0] == '\0')) {
      memset(p, 0, sizeof(PVOCEX_MEMFILE));
      return pvx_err_msg(csound, Str("Empty or NULL file name\n"));
    }
    /* is this file already loaded ? */
    pp = csound->pvx_memfiles;
    while (pp != NULL && strcmp(pp->filename, fname) != 0)
      pp = pp->nxt;
    if (pp != NULL) {
      memcpy(p, pp, sizeof(PVOCEX_MEMFILE));
      return 0;
    }

    fname_size = strlen(fname);
    if (UNLIKELY(fname_size > SIZE_MAX - 8U))
      return pvx_err_msg(csound, Str("pvoc-ex file name is too large\n"));
    hdr_size = (sizeof(PVOCEX_MEMFILE) + 7U) & ~(size_t) 7U;
    name_size = (fname_size + 8U) & ~(size_t) 7U;
    memset(p, 0, sizeof(PVOCEX_MEMFILE));
    memset(&pvdata, 0, sizeof(PVOCDATA));
    memset(&fmt, 0, sizeof(WAVEFORMATEX));
    pvx_id = csound->PVOC_OpenFile(csound, fname, &pvdata, &fmt);
    if (UNLIKELY(pvx_id < 0)) {
      return pvx_err_msg(csound, Str("unable to open pvocex file %s: %s\n"),
                                 fname, csound->PVOC_ErrorString(csound));
    }
    if (UNLIKELY(pvdata.nAnalysisBins < 2U ||
                 pvdata.nAnalysisBins > (uint32_t) INT32_MAX / 2U)) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s has invalid frame size\n"),
                                 fname);
    }
    framelen = 2 * pvdata.nAnalysisBins;
    /* also, accept only 32bit floats for now */
    if (UNLIKELY(pvdata.wWordFormat != PVOC_IEEE_FLOAT)) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s is not 32bit floats\n"),
                                 fname);
    }
    /* FOR NOW, accept only PVOC_AMP_FREQ: later, we can convert */
    /* NB Csound knows no other: frameFormat is not read anywhere! */
    if (UNLIKELY(pvdata.wAnalFormat != PVOC_AMP_FREQ)) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s not in AMP_FREQ format\n"),
                                 fname);
    }
    /* ignore the window spec until we can use it! */
    totalframes = csound->PVOC_FrameCount(csound, pvx_id);
    if (UNLIKELY(totalframes <= 0)) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s is empty!\n"), fname);
    }
    if (UNLIKELY((size_t) totalframes >
                 SIZE_MAX / (size_t) framelen / sizeof(cs_float32))) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s is too large\n"), fname);
    }
    mem_wanted = (size_t) totalframes * (size_t) framelen * sizeof(cs_float32);
    if (UNLIKELY(hdr_size > SIZE_MAX - name_size)) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s is too large\n"), fname);
    }
    header_bytes = hdr_size + name_size;
    if (UNLIKELY(header_bytes > SIZE_MAX - mem_wanted)) {
      csound->PVOC_CloseFile(csound, pvx_id);
      return pvx_err_msg(csound, Str("pvoc-ex file %s is too large\n"), fname);
    }
    alloc_size = header_bytes + mem_wanted;
    /* try for the big block first! */
    pp = (PVOCEX_MEMFILE*) csound->Malloc(csound, alloc_size);
    memset((void*) pp, 0, header_bytes);
    pp->filename = (char*) ((uintptr_t) pp + (uintptr_t) hdr_size);
    pp->nxt = csound->pvx_memfiles;
    pp->data = (cs_float32*) ((uintptr_t) pp + (uintptr_t) header_bytes);
    strcpy(pp->filename, fname);
    /* despite using pvocex infile, and pvocex-style resynth, we ~still~
       have to rescale to Csound's internal range! This is because all pvocex
       calculations assume +-1 floatsam i/o.
       It seems preferable to do this here, rather than force the user
       to do so. Csound might change one day...
     */
    for (pFrame = pp->data, i = 0; i < totalframes; i++) {
      rc = csound->PVOC_GetFrames(csound, pvx_id, pFrame, 1);
      if (UNLIKELY(rc != 1))
        break;          /* read error, but may still have something to use */
      /* scale amps to Csound range, to fit fsig */
      for (j = 0; j < framelen; j += 2) {
        pFrame[j] *= (cs_float32) csound->e0dbfs;
      }
      pFrame += framelen;
    }
    csound->PVOC_CloseFile(csound, pvx_id);
    if (UNLIKELY(rc < 0)) {
      csound->Free(csound, pp);
      return pvx_err_msg(csound, Str("error reading pvoc-ex file %s\n"), fname);
    }
    if (UNLIKELY(i < totalframes)) {
      csound->Free(csound, pp);
      return pvx_err_msg(csound, Str("error reading pvoc-ex file %s "
                                     "after %d frames\n"), fname, i);
    }
    pp->srate = (cs_float) fmt.nSamplesPerSec;
    if (UNLIKELY(pp->srate != csound->esr)) {             /* & chk the data */
      csound->Warning(csound, Str("%s's srate = %8.0f, orch's srate = %8.0f\n"),
                              fname, pp->srate, csound->esr);
    }
    pp->nframes = (uint32) totalframes;
    pp->format  = PVS_AMP_FREQ;
    pp->fftsize = 2 * (pvdata.nAnalysisBins - 1);
    pp->overlap = pvdata.dwOverlap;
    pp->winsize = pvdata.dwWinlen;
    pp->chans   = fmt.nChannels;
    switch ((pv_wtype) pvdata.wWindowType) {
      case PVOC_HAMMING:
        pp->wintype = PVS_WIN_HAMMING;
        break;
      case PVOC_HANN:
        pp->wintype = PVS_WIN_HANN;
        break;
      case PVOC_KAISER:
        pp->wintype = PVS_WIN_KAISER;
        break;
      default:
        /* deal with all other possibilities later! */
        pp->wintype = PVS_WIN_HAMMING;
        break;
    }

    /* link into PVOC-EX memfile chain */
    csound->pvx_memfiles = pp;
    csound->Message(csound, Str("file %s (%zu bytes) loaded into memory\n"),
                    fname, mem_wanted);

    memcpy(p, pp, sizeof(PVOCEX_MEMFILE));
    return 0;
}

 /* ------------------------------------------------------------------------ */

/**
 * Load an entire sound file into memory.
 * 'fileName' is the file name (searched in the current directory first,
 * then search path defined by SSDIR, then SFDIR), and sfinfo (optional,
 * may be NULL) stores the default parameters for opening a raw file.
 * On success, a pointer to an SNDMEMFILE structure (see csoundCore.h) is
 * returned, and sound file parameters are stored in sfinfo (assuming that
 * it is not NULL).
 * Multiple calls of csoundLoadSoundFile() with the same file name will
 * share the same SNDMEMFILE structure, and the file is loaded only once
 * from disk.
 * The return value is NULL if an error occurs (the contents of sfinfo may
 * be undefined in this case).
 */

SNDMEMFILE *csoundLoadSoundFile(CSOUND *csound, const char *fileName, void *sfi)
{
    SFLIB_INFO    *sfinfo = sfi;
    SNDFILE       *sf;
    void          *fd;
    SNDMEMFILE    *p = NULL;
    SFLIB_INFO       tmp;
    size_t nSamples;


    if (UNLIKELY(fileName == NULL || fileName[0] == '\0'))
      return NULL;

    /* check if file is already loaded */
    if (csound->sndmemfiles != NULL) {
      p = cs_hash_table_get(csound, csound->sndmemfiles, (char*)fileName);
    }
    else {
      csound->sndmemfiles = cs_hash_table_create(csound);
    }

    if (p != NULL) {
      /* if file was loaded earlier: */
      if (sfinfo != NULL) {
        memset(sfinfo, 0, sizeof(SFLIB_INFO));
        sfinfo->frames = (sf_count_t) p->nFrames;
        sfinfo->samplerate = ((int32_t) p->sampleRate + 0.5);
        sfinfo->channels = p->nChannels;
        sfinfo->format = FORMAT2SF(p->sampleFormat) | TYPE2SF(p->fileType);
      }
      return p;
    }
    /* open file */
    if (sfinfo == NULL) {
      memset(&tmp, 0, sizeof(SFLIB_INFO));
      sfinfo = &tmp;
    }
    fd = csound->FileOpen(csound, &sf, CSFILE_SND_R, fileName, sfinfo,
                            "SFDIR;SSDIR", CSFTYPE_UNKNOWN_AUDIO, 0);
    if (UNLIKELY(fd == NULL)) {
      csound->ErrorMsg(csound,
                       Str("csoundLoadSoundFile(): failed to open '%s' %s"),
                       fileName, Str(csound->SndfileStrError(csound,NULL)));
      return NULL;
    }
    if (UNLIKELY(sfinfo->frames < 0 || sfinfo->channels < 1 ||
                 sfinfo->samplerate < 1 ||
                 (uint64_t)sfinfo->frames >
                   (SIZE_MAX - sizeof(SNDMEMFILE)) / sizeof(cs_float) /
                   (size_t)sfinfo->channels)) {
      csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
      csound->ErrorMsg(csound, Str("csoundLoadSoundFile(): invalid or oversized file '%s'"),
                       fileName);
      return NULL;
    }
    nSamples = (size_t)sfinfo->frames * (size_t)sfinfo->channels;
    p = (SNDMEMFILE*) csound->Malloc(csound, sizeof(SNDMEMFILE)
                                    + nSamples * sizeof(cs_float));
    /* set parameters */
    p->name = (char*) csound->Malloc(csound, strlen(fileName) + 1);
    strcpy(p->name, fileName);
    p->fullName = (char*) csound->Malloc(csound,
                                         strlen(csound->GetFileName(fd)) + 1);
    strcpy(p->fullName, csound->GetFileName(fd));
    p->sampleRate = (cs_double) sfinfo->samplerate;
    p->nFrames = (size_t) sfinfo->frames;
    p->nChannels = sfinfo->channels;
    p->sampleFormat = SF2FORMAT(sfinfo->format);
    p->fileType = SF2TYPE(sfinfo->format);
    /* set defaults for sampler information */
    p->loopMode = 0;
    p->startOffs = 0.0;
    p->loopStart = 0.0;
    p->loopEnd = 0.0;
    p->baseFreq = 1.0;
    p->scaleFac = 1.0;
    {
      SFLIB_INSTRUMENT lpd;
      if (csound->SndfileCommand(csound,sf, SFC_GET_INSTRUMENT, &lpd, sizeof(SFLIB_INSTRUMENT))
          != 0) {
        if (lpd.loop_count > 0 && lpd.loops[0].mode != SF_LOOP_NONE) {
          /* set loop mode and loop points */
          p->loopMode = (lpd.loops[0].mode == SF_LOOP_FORWARD ?
                         2 : (lpd.loops[0].mode == SF_LOOP_BACKWARD ? 3 : 4));
          p->loopStart = (cs_double) lpd.loops[0].start;
          p->loopEnd = (cs_double) lpd.loops[0].end;
        }
        else {
          /* loop mode: off */
          p->loopMode = 1;
        }
        p->baseFreq = pow(2.0, (cs_double) (((int32_t) lpd.basenote - 69) * 100
                                         + (int32_t) lpd.detune) / 1200.0) * csound->A4;
        p->scaleFac = pow(10.0, (cs_double) lpd.gain * 0.05);
      }
    }
    if (UNLIKELY((size_t) csound->SndfileRead(csound, sf, &(p->data[0]), (sf_count_t) p->nFrames)
                 != p->nFrames)) {
      csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
      csound->Free(csound, p->name);
      csound->Free(csound, p->fullName);
      csound->Free(csound, p);
      csound->ErrorMsg(csound, Str("csoundLoadSoundFile(): error reading '%s'"),
                               fileName);
      return NULL;
    }
    p->data[nSamples] = FL(0.0);
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
    csound->Message(csound, "%s '%s' (sr = %d Hz, %d %s, %" PRId64 " %s) %s",
                    Str("File"), p->fullName, sfinfo->samplerate,
                    sfinfo->channels, Str("channel(s)"), (int64_t)sfinfo->frames,
                    Str("sample frames"),
                    Str("loaded into memory\n"));

    /* link into database */
    cs_hash_table_put(csound, csound->sndmemfiles, (char*)fileName, p);

    /* return with pointer to file structure */
    return p;
}
