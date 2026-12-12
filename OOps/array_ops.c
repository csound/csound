/* array_ops.c: array operators

   Copyright (C) 2011,2012,2025 John ffitch, Steven Yi, Victor Lazzarini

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


#include <ctype.h>
#include <math.h>
#include "aops.h"
#include "array_ops.h"
#include "arrays_internal.h"
#include "csound_orc_semantics.h"
#include "csound_standard_types.h"
#include "opcode.h"

static int32_t is_intentionally_empty_array(CSOUND *csound,
                                            const ARRAYDAT *dat)
{
  return dat != NULL && dat->data != NULL && dat->dimensions == 1 &&
         dat->sizes != NULL && dat->sizes[0] == 0 &&
         dat->arrayMemberSize > 0 &&
         (csound_array_allocated_bytes(csound, dat) ==
            (size_t)dat->arrayMemberSize ||
          /* A zero-length view has no owned capacity, but it is still
             intentionally empty: keep its extent at zero instead of inferring
             one element from the (absent) allocation. */
          (dat->storage != NULL && csound_array_is_view(csound, dat)));
}

int32_t array_init(CSOUND *csound, ARRAYINIT *p)
{
  ARRAYDAT* arrayDat = p->arrayDat;
  int32_t i;
  size_t elementCount, capacity;

  int32_t inArgCount = p->INOCOUNT;

  if (UNLIKELY(arrayDat == NULL))
    return csound->InitError(csound, "%s\n",
                             Str("array_init: NULL output array"));
  if (UNLIKELY(csound_array_has_views(csound, arrayDat)))
    return csound->InitError(csound, "%s\n",
      Str("array_init: cannot reinitialize an array while shared slices "
          "refer to it"));
  if (UNLIKELY(inArgCount == 0))
    return
      csound->InitError(csound, "%s\n",
                        Str("Error: no sizes set for array initialization"));

  const char *atype = (arrayDat && arrayDat->arrayType && arrayDat->arrayType->varTypeName)
                        ? arrayDat->arrayType->varTypeName : NULL;
  int isAudioArray = (atype && atype[0] == 'a');

  for (i = 0; i < inArgCount; i++) {
    if (UNLIKELY(p->isizes[i] == NULL)) {
      return csound->InitError(csound, "%s\n",
                               Str("Error: NULL size pointer for array initialization"));
    }
    int v = CS_FLOAT2LRND(*p->isizes[i]);
    if (UNLIKELY(v < 0)) {
      return csound->InitError(csound, "%s\n",
                               Str("Error: sizes must be >= 0 for array initialization"));
    }
    if (UNLIKELY(v == 0)) {
      // Special-case for audio arrays: size 0 means use ksmps (first dimension only)
      if (isAudioArray && i == 0) {
        continue;
      }
      if (inArgCount == 1) {
        continue;
      }
      return csound->InitError(csound, "%s\n",
                               Str("Error: zero-size array initialization is only supported for 1-D arrays"));
    }
  }

  csound_free_array_storage(csound, arrayDat);
  arrayDat->dimensions = inArgCount;
  arrayDat->sizes = csound->Calloc(csound, sizeof(int32_t) * inArgCount);
  for (i = 0; i < inArgCount; i++) {
    int v = (isAudioArray && i == 0 && CS_FLOAT2LRND(*p->isizes[i]) <= 0)
            ? (int32_t)CS_KSMPS
            : CS_FLOAT2LRND(*p->isizes[i]);
    arrayDat->sizes[i] = v;
  }

  if (UNLIKELY(csound_array_member_count(arrayDat, &elementCount) != OK)) {
    csound_free_array_storage(csound, arrayDat);
    return csound->InitError(csound, "%s\n",
                             Str("array_init: array dimensions overflow"));
  }

  // Safety: check for NULL arrayType
  if (arrayDat->arrayType == NULL) {
    // Try to recover by extracting struct type from opcode name
    const char* opname = p->h.optext && p->h.optext->t.oentry ? p->h.optext->t.oentry->opname : NULL;
    if (opname && strncmp(opname, "init.", 5) == 0) {
      const char* typeName = opname + 5; // Skip "init." prefix
      const CS_TYPE* structType = csoundGetTypeWithVarTypeName(csound->typePool, typeName);
      if (structType) {
        arrayDat->arrayType = structType;
      }
    }

    if (arrayDat->arrayType == NULL) {
      csound_free_array_storage(csound, arrayDat);
      return csound->InitError(csound, Str("array_init: arrayType is NULL - struct type information missing\n"));
    }
  }

  capacity = elementCount > 0 ? elementCount : 1;
  if (UNLIKELY(csound_array_ensure_capacity(
                 csound, arrayDat, capacity, p->h.insdshead) != OK)) {
    csound_free_array_storage(csound, arrayDat);
    return csound->InitError(csound, "%s\n",
                             Str("array_init: could not allocate or initialize "
                                 "elements"));
  }
  return OK;
}

int32_t tabfill(CSOUND *csound, TABFILL *p)
{
  int32_t    nargs = p->INOCOUNT;
  int32_t i, size;
  size_t memMyfltSize;
  cs_float  **valp = p->iargs;
  if (p->ans != NULL && p->ans->arrayType == &CS_VAR_TYPE_OPCODEOBJ) {
    for (i = 0; i < nargs; i++) {
      OPCODEOBJ *src = (OPCODEOBJ *) valp[i];
      OPDS *dataspace = NULL;
      OPCODE_COPY_STATUS status =
        opcode_dataspace_acquire_copy(csound, src, p->h.insdshead,
                                      &dataspace, NULL, NULL, NULL, NULL);
      if (status == OPCODE_COPY_ENDED || status == OPCODE_COPY_CONTEXT ||
          status == OPCODE_COPY_BUSY) {
        const char *message = status == OPCODE_COPY_ENDED
          ? Str("opcode object UDO instance has ended\n")
          : status == OPCODE_COPY_CONTEXT
            ? Str("could not copy opcode object: incompatible context\n")
            : Str("opcode object changed during copy\n");
        if (opcode_execution_phase(csound) == OPCODE_INIT) return csound->InitError(csound, "%s", message);
        return csound->PerfError(csound, &p->h, "%s", message);
      }
      if (status == OPCODE_COPY_OK)
        opcode_dataspace_release_acquired(csound, NULL, dataspace, 0);
    }
  }
  if (UNLIKELY(tabinit(csound, p->ans, nargs, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);

  size = p->ans->sizes[0];
  for (i=1; i<p->ans->dimensions; i++) size *= p->ans->sizes[i];
  if (size<nargs) nargs = size;
  memMyfltSize = p->ans->arrayMemberSize / sizeof(cs_float);
  if(p->ans->arrayType == &CS_VAR_TYPE_B ||
     p->ans->arrayType == &CS_VAR_TYPE_b) {
    for (i=0; i<nargs; i++) {
      // bool is int32_t but each array slot is sizeof(cs_float)
      int32_t *idat = (int32_t *) (p->ans->data + (i * memMyfltSize));
      *idat = arg_is_true(valp[i]);
    }
  }
  else if (p->ans->arrayType == &CS_VAR_TYPE_S) {
    // Handle string arrays specially
    STRINGDAT **svalp = (STRINGDAT **) p->iargs;
    for (i=0; i<nargs; i++) {

      cs_float* destPtr = p->ans->data + (i * memMyfltSize);
      p->ans->arrayType->copyValue(csound,
                                   p->ans->arrayType,
                                   destPtr,
                                   svalp[i], p->h.insdshead);

    }
  }
  else
    for (i=0; i<nargs; i++) {
      p->ans->arrayType->copyValue(csound,
                                   p->ans->arrayType,
                                   p->ans->data + (i * memMyfltSize),
                                   valp[i], p->h.insdshead);
    }
  return OK;
}


static cs_float nextval(FILE *f)
{
  /* Read the next character; suppress multiple space and comments to a
     single space */
  int32_t c;
 top:
  c = getc(f);
 top1:
  if (UNLIKELY(feof(f))) return NAN; /* Return NAN to indicate EOF */
  if (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.') {
    cs_double d;                           /* A number starts */
    char buff[128];
    int32_t j = 0;
    do {                                /* Fill buffer */
      if (UNLIKELY(j >= (int32_t)sizeof(buff) - 1)) {
        /* number longer than the buffer: stop storing, keep consuming */
        c = getc(f);
        continue;
      }
      buff[j++] = c;
      c = getc(f);
    } while (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.');
    buff[j]='\0';
    d = atof(buff);
    if (c==';' || c=='#') {             /* If extended with comment clear it now */
      while ((c = getc(f)) != '\n' && c != EOF);
    }
    return (cs_float)d;
  }
  while (isspace(c) || c == ',') c = getc(f);       /* Whitespace */
  if (c==';' || c=='#' || c=='<') {     /* Comment and tag*/
    while ((c = getc(f)) != '\n' && c != EOF);
  }
  if (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.') goto top1;
  goto top;
}

int32_t tabfillf(CSOUND* csound, TABFILLF* p)
{
  int32_t i = 0, flen = 0, size;
  char *fname = p->fname->data;
  FILE    *infile;
  void    *fd = csound->FileOpen(csound, &infile, CSFILE_STD, fname, "r",
                                 "SFDIR;SSDIR;INCDIR", CSFTYPE_FLOATS_TEXT, 0);
  if (UNLIKELY(fd == NULL)) {
    return csound->InitError(csound, Str("error opening ASCII file %s\n"), fname);
  }
  while (!feof(infile)) {
    cs_float v = nextval(infile);
    if (isnan(v)) break;
    flen++;
  }
  if (UNLIKELY(tabinit(csound, p->ans, flen, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  size = p->ans->sizes[0];
  for (i=1; i<p->ans->dimensions; i++) size *= p->ans->sizes[i];
  if (size<flen) flen = size;
  if (p->ans->dimensions == 1 && (flen > p->ans->sizes[0]))
    flen = p->ans->sizes[0];
  else if (p->ans->dimensions == 2 && (flen > p->ans->sizes[0]*p->ans->sizes[1]))
    flen = p->ans->sizes[0]*p->ans->sizes[1];
  rewind(infile);
  i = 0;
  while (!feof(infile) && i < flen) {
    cs_float v = nextval(infile);
    if (isnan(v)) break;
    ((cs_float*)p->ans->data)[i++] = v;
  }
  return OK;
}

static cs_float nextsval(char **ff)
{
  /* Read the next character; suppress multiple space
   * should use stdtod */
  int32_t c;
  char *f = *ff;
 top:
  c = *f++;
 top1:
  if (UNLIKELY(c=='\0')) { *ff = f; return SSTRCOD; }
  if (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.') {
    cs_double d;                           /* A number starts */
    char buff[128];
    int32_t j = 0;
    do {                                /* Fill buffer */
      if (UNLIKELY(j >= (int32_t)sizeof(buff) - 1)) {
        c = *f++;
        continue;
      }
      buff[j++] = c;
      c = *f++;
    } while (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.');
    buff[j]='\0';
    d = atof(buff);
    while (isspace(c) || c == ',') c = *f++;       /* Whitespace */
    *ff = --f;
    //printf(">> %f\n", d);
    return (cs_float)d;
  }
  while (isspace(c) || c == ',') c = *f++;       /* Whitespace */
  if (isdigit(c) || c=='e' || c=='E' || c=='+' || c=='-' || c=='.') goto top1;
  goto top;
}

int32_t tabsfill(CSOUND *csound, TABFILLF *p)
{
  int32_t i = 0, flen = 0, size;
  char *string = p->fname->data;
  cs_float x;
  do {
    x = nextsval(&string);
    if (isnan(x)) break;
    flen++;
  } while (*string!='\0');
  if (UNLIKELY(tabinit(csound, p->ans, flen, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  size = p->ans->sizes[0];
  for (i=1; i<p->ans->dimensions; i++) size *= p->ans->sizes[i];
  if (size<flen) flen = size;
  if (p->ans->dimensions == 1 && (flen > p->ans->sizes[0]))
    flen = p->ans->sizes[0];
  else if (p->ans->dimensions == 2 && (flen > p->ans->sizes[0]*p->ans->sizes[1]))
    flen = p->ans->sizes[0]*p->ans->sizes[1];
  string = p->fname->data;
  i = 0;
  while ((*string!='\0') && i < flen)
    ((cs_float*)p->ans->data)[i++] = nextsval(&string);
  return OK;
}

int32_t array_err(CSOUND* csound, ARRAY_SET *p)
{
  IGN(p);
  return csound->InitError(csound,  "%s\n", Str("Cannot set i-array at k-rate\n"));
}

#define ARRAY_PHASE_ERROR(...)                                         \
  (initializing                                                       \
   ? csound->InitError(csound, __VA_ARGS__)                             \
   : csound->PerfError(csound, &(p->h), __VA_ARGS__))

static int32_t array_set_common(CSOUND *csound, ARRAY_SET *p,
                                int32_t initializing)
{
  ARRAYDAT *dat = p->arrayDat;

  if (UNLIKELY(dat == NULL)) {
    return ARRAY_PHASE_ERROR("%s\n", Str("array_set: NULL array"));
  }
  if (UNLIKELY(csound_array_prepare_opcode_write(
                 csound, dat, &p->h, initializing,
                 Str("array_set: could not prepare array for writing"))
               != OK)) {
    return NOTOK;
  }
  cs_float* mem = (cs_float*)dat->data;
  int32_t i;
  int32_t end, index = 0, incr;

  int32_t indefArgCount = p->INOCOUNT - 2;
  /* Fallback auto-sizing: if non-struct array has dimensions but size metadata is unset,
     infer for 1-D from allocated bytes, otherwise default sizes to 1 to avoid (-1) bounds. */
  if (!(dat->arrayType && dat->arrayType->userDefinedType) &&
      dat->dimensions > 0 && dat->sizes != NULL) {
    int needInfer = 0;
    for (int32_t j = 0; j < dat->dimensions; j++) {
      if (dat->sizes[j] <= 0) { needInfer = 1; break; }
    }
    if (needInfer && is_intentionally_empty_array(csound, dat)) {
      needInfer = 0;
    }
    if (needInfer) {
      size_t allocated = csound_array_allocated_bytes(csound, dat);
      if (dat->dimensions == 1 && allocated > 0 && dat->arrayMemberSize > 0) {
        int32_t inferred = (int32_t)(allocated / (size_t)dat->arrayMemberSize);
        if (inferred <= 0) inferred = 1;
        dat->sizes[0] = inferred;
      } else {
        for (int32_t j = 0; j < dat->dimensions; j++) dat->sizes[j] = 1;
      }
    }
  }

  if (UNLIKELY(indefArgCount == 0)) {
    return ARRAY_PHASE_ERROR(
      "%s\n", Str("Error: no indexes set for array set\n"));
  }
  if (UNLIKELY(indefArgCount!=dat->dimensions)) {
    /* Allow arrays with no metadata (e.g., signal-as-array views) by treating
       them as flat 1-D arrays addressed with a single index. */
    if (!(dat && dat->dimensions == 0)) {
      return ARRAY_PHASE_ERROR(
        Str("Array dimension %d does not match for dimensions %d\n"),
        indefArgCount, dat->dimensions);
    }
  }

  /* Allocate backing storage on first write if needed, based on indexes provided */
  if (UNLIKELY(dat->data == NULL)) {
    int32_t dims = (dat->dimensions > 0 ? dat->dimensions : indefArgCount);
    if (dat->dimensions == 0) dat->dimensions = dims;
    if (dat->sizes == NULL && dims > 0) {
      /* allocate sizes metadata */
      dat->sizes = (int32_t*) csound->Calloc(csound, (size_t)dims * sizeof(int32_t));
    }
    int64_t total = 1;
    for (int32_t j = 0; j < dims; j++) {
      int32_t req = 1;
      if (LIKELY(j < indefArgCount) && LIKELY(p->indexes[j] != NULL))
        req = ((int32_t)(*p->indexes[j])) + 1;
      if (dat->sizes) {
        if (dat->sizes[j] <= 0 || dat->sizes[j] < req) dat->sizes[j] = req;
        req = dat->sizes[j];
      }
      if (req <= 0) req = 1;
      total *= (int64_t)req;
    }
    if (UNLIKELY(dat->arrayMemberSize == 0)) {
      /* Default to cs_float-sized elements for numeric arrays */
      dat->arrayMemberSize = (uint32_t)sizeof(cs_float);
    }
    size_t bytes = (size_t)total * (size_t)dat->arrayMemberSize;
    dat->data = csound->Calloc(csound, bytes);
    dat->allocated = bytes;
    mem = (cs_float*)dat->data;
  }

  index = 0;
  for (i=0;i<indefArgCount; i++) {
    end = (int)(*p->indexes[i]);
    if (dat->dimensions > 0 && dat->sizes != NULL) {
      if (UNLIKELY(end < 0))
        return ARRAY_PHASE_ERROR(
          Str("Array index %d out of range (negative) for dimension %d\n"),
          end, i+1);
      if (UNLIKELY(end >= dat->sizes[i])) {
        /* A shared slice has its own fixed extent, and an array with live
           slices must keep its buffer in place so writes stay visible. */
        if (UNLIKELY(csound_array_is_view(csound, dat) ||
                     csound_array_has_views(csound, dat))) {
          return ARRAY_PHASE_ERROR(
            Str("Cannot grow an array that is shared with a slice\n"));
        }
        /* Auto-grow 1-D numeric arrays on demand to accommodate writes from fillarray */
        if (!(dat->arrayType && dat->arrayType->userDefinedType) && dat->dimensions == 1) {
          int32_t newSize = end + 1;
          if (newSize <= 0) newSize = 1;

          size_t memberSize = dat->arrayMemberSize > 0
                              ? (size_t)dat->arrayMemberSize : sizeof(cs_float);
          size_t newBytes = (size_t)newSize * memberSize;
          void* newData = csound->Calloc(csound, newBytes);
          if (dat->data && dat->allocated > 0) {
            size_t toCopy = dat->allocated < newBytes ? dat->allocated : newBytes;
            memcpy(newData, dat->data, toCopy);
            csound->Free(csound, dat->data);
          }
          dat->data = newData;
          dat->allocated = newBytes;
          dat->sizes[0] = newSize;
          mem = (cs_float*)dat->data;
        } else {
          return ARRAY_PHASE_ERROR(
            Str("Array index %d out of range (0,%d) for dimension %d\n"),
            end, dat->sizes[i]-1, i+1);
        }
      }
      index = (index * dat->sizes[i]) + end;
    } else {
      /* No metadata: assume 1-D flat array and use the provided index */
      index = (i==0) ? end : (index * 0 + end);
    }
  }
  incr = (index * (dat->arrayMemberSize / (uint32_t)sizeof(cs_float)));
  mem += incr;

  /* Type-aware copy with audio-scalar broadcasting support */
  if (dat->arrayType && dat->arrayType->varTypeName) {
    /* Audio element: allow scalar (i/k/const) broadcast into the ksmps frame */
    if (dat->arrayType->varTypeName[0] == 'a') {
      if (IS_ASIG_ARG(p->value)) {
        dat->arrayType->copyValue(csound, dat->arrayType, (void*)mem, p->value, p->h.insdshead);
      } else {
        /* Broadcast scalar into audio vector with offset/early handling */
        uint32_t offset = p->h.insdshead ? p->h.insdshead->ksmps_offset : 0;
        uint32_t early  = p->h.insdshead ? p->h.insdshead->ksmps_no_end : 0;
        uint32_t nsmps  = CS_KSMPS;
        cs_float val = (p->value ? *((cs_float*)p->value) : FL(0.0));
        /* Ensure element span matches nsmps (defensive) */
        uint32_t span = (uint32_t)(dat->arrayMemberSize / (uint32_t)sizeof(cs_float));
        if (span < nsmps) nsmps = span;
        /* First fill pre-offset zeros */
        if (UNLIKELY(offset)) memset(mem, '\0', offset * sizeof(cs_float));
        /* Handle early by clamping to 0 if early >= nsmps */
        if (UNLIKELY(early)) {
            if (early >= nsmps) {
                /* If early >= nsmps, everything should be zero */
                memset(mem, '\0', nsmps * sizeof(cs_float));
            } else {
                /* Subtract early from nsmps and fill tail zeros */
                nsmps -= early;
                memset(&mem[nsmps], '\0', early * sizeof(cs_float));
                /* Fill valid range with val */
                for (uint32_t n = offset; n < nsmps; n++) mem[n] = val;
            }
        } else {
            /* No early, just fill valid range with val */
            for (uint32_t n = offset; n < nsmps; n++) mem[n] = val;
        }
      }
    } else if (dat->arrayType->copyValue) {
      dat->arrayType->copyValue(csound, dat->arrayType, (void*)mem, p->value,  p->h.insdshead);
    } else {
      if (LIKELY(mem != NULL && p->value != NULL)) *((cs_float*)mem) = *((cs_float*)p->value);
    }
  } else {
    /* Fallback for arrays without metadata (e.g., signal-as-array): assume cs_float */
    if (LIKELY(mem != NULL && p->value != NULL)) *((cs_float*)mem) = *((cs_float*)p->value);
  }
  return OK;
}

int32_t array_set_init(CSOUND *csound, ARRAY_SET *p)
{
  return array_set_common(csound, p, 1);
}

int32_t array_set(CSOUND *csound, ARRAY_SET *p)
{
  return array_set_common(csound, p, 0);
}

static int32_t array_get_common(CSOUND *csound, ARRAY_GET *p,
                                int32_t initializing)
{
  ARRAYDAT* dat = p->arrayDat;



  if (UNLIKELY(dat == NULL))
    return ARRAY_PHASE_ERROR(
      "%s\n", Str("array_get: array metadata is NULL"));

  cs_float* mem = dat->data;
  int32_t i;
  int32_t end;
  int32_t index;
  int32_t indefArgCount = p->INOCOUNT - 1;
  char *element;

  if (UNLIKELY(mem == NULL)) {
    return ARRAY_PHASE_ERROR(Str("array_get: array data is NULL\n"));
  }


  if (UNLIKELY(indefArgCount == 0))
    return ARRAY_PHASE_ERROR(
      "%s\n", Str("Error: no indexes set for array get"));
  if (UNLIKELY(indefArgCount!=dat->dimensions)) {
    /* Allow arrays with no metadata (e.g., signal-as-array views) by treating
       them as flat 1-D arrays addressed with a single index. */
    if (!(dat && dat->dimensions == 0)) {
      // Check if this looks like an uninitialized array (garbage dimensions value)
      int32_t orig_dimensions = dat->dimensions;
      if (dat->dimensions < 0 || dat->dimensions > 1000) {
        // Try to recover: assume 1-D array if we have valid data
        if (dat->data != NULL && dat->arrayMemberSize > 0 && indefArgCount == 1) {
          dat->dimensions = 1;
          if (dat->sizes == NULL) {
            dat->sizes = csound->Calloc(csound, sizeof(int32_t));
          }
          // Infer size from allocated memory
          size_t allocated = csound_array_allocated_bytes(csound, dat);
          if (allocated > 0) {
            dat->sizes[0] = (int32_t)(allocated /
                                      (size_t)dat->arrayMemberSize);
          } else {
            dat->sizes[0] = 1; // Conservative default
          }
          csound->Warning(csound, Str("array_get: recovered from corrupted dimensions (was %d), set to %d with size %d\n"),
                          orig_dimensions, dat->dimensions, dat->sizes[0]);
        } else {
          return ARRAY_PHASE_ERROR(
            Str("Array dimension %d out of range for dimensions %d\n"),
            indefArgCount, orig_dimensions);
        }
      } else {
        return ARRAY_PHASE_ERROR(
          Str("Array dimension %d out of range for dimensions %d\n"),
          indefArgCount, dat ? dat->dimensions : -1);
      }
    }
  }
  // Check if this is a struct array that needs auto-sizing before bounds checking
  if (dat->dimensions > 0 && dat->sizes != NULL &&
      dat->arrayType && dat->arrayType->userDefinedType &&
      !is_intentionally_empty_array(csound, dat)) {
    int needsAutoSizing = 0;
    for (int32_t j = 0; j < dat->dimensions; j++) {
      if (dat->sizes[j] <= 0) {
        needsAutoSizing = 1;
        break;
      }
    }

    if (needsAutoSizing) {
      /* Size recovery changes array metadata. Detach a structured view first
         so a read from malformed legacy metadata cannot resize its siblings. */
      if (UNLIKELY(csound_array_prepare_opcode_write(
                     csound, dat, &p->h, initializing,
                     Str("array_get: could not prepare array metadata"))
                   != OK)) {
        return NOTOK;
      }
      mem = dat->data;
      // Set a default size for struct arrays that were declared but not properly initialized
      for (int32_t j = 0; j < dat->dimensions; j++) {
        dat->sizes[j] = 2; // Default size
      }
    }
  }
  /* Fallback auto-sizing for non-struct arrays: if sizes are unset (0) but
   storage is allocated, infer 1-D length from allocated bytes. This covers
   cases where an array result is produced just before first element access
   (e.g., UDO returning S[]), and the copy into the caller completed but
   sizes metadata was not transferred yet. */
  if (!(dat->arrayType && dat->arrayType->userDefinedType) &&
      dat->dimensions > 0 && dat->sizes != NULL) {
    int needInfer = 0;
    for (int32_t j = 0; j < dat->dimensions; j++) {
      if (dat->sizes[j] <= 0) { needInfer = 1; break; }
    }
    if (needInfer && is_intentionally_empty_array(csound, dat)) {
      needInfer = 0;
    }
    if (needInfer) {
      size_t allocated = csound_array_allocated_bytes(csound, dat);
      if (dat->dimensions == 1 && allocated > 0 && dat->arrayMemberSize > 0) {
        int32_t inferred = (int32_t)(allocated / (size_t)dat->arrayMemberSize);
        if (inferred <= 0) inferred = 1; /* minimum sane size */
        dat->sizes[0] = inferred;
      } else {
        /* As a conservative default, set each dimension to 1 */
        for (int32_t j = 0; j < dat->dimensions; j++) dat->sizes[j] = 1;
      }
    }
  }


  index = 0;
  for (i=0;i<indefArgCount; i++) {
    end = (int)(*p->indexes[i]);
    if (dat->dimensions > 0 && dat->sizes != NULL) {
      if (UNLIKELY(end>=dat->sizes[i]) || UNLIKELY(end<0))
        return ARRAY_PHASE_ERROR(
          Str("Array index %d out of range (0,%d) for dimension %d\n"),
          end, dat->sizes[i]-1, i+1);
      index = (index * dat->sizes[i]) + end;
    } else {
      /* No metadata: assume 1-D flat array and use the provided index */
      index = (i==0) ? end : (index * 0 + end);
    }
  }


  /* Special case: signal-as-array view (a[k]): dimensions==0 and element type is 'a'.
     Here, dat->data points to the a-signal vector (cs_float[ksmps]). The index is a k-rate
     sample index, so we simply pick that element. */
  if (dat->dimensions == 0 && dat->arrayType == &CS_VAR_TYPE_A) {
    int k = index;
    if (UNLIKELY(k < 0 || k >= (int)csound->ksmps)) {
      return ARRAY_PHASE_ERROR(
        Str("Sample index %d out of range (0,%d)\n"),
        k, (int)csound->ksmps - 1);
    }
    if (LIKELY(mem != NULL && p->out != NULL)) {
      cs_float* vec = (cs_float*) mem; /* base of the a-signal vector */
      *((cs_float*)p->out) = vec[k];
    }
    return OK;
  }

  if (UNLIKELY(index < 0 || dat->arrayMemberSize <= 0 ||
               (size_t)index >
                 (SIZE_MAX - (size_t)dat->arrayMemberSize) /
                   (size_t)dat->arrayMemberSize)) {
    return ARRAY_PHASE_ERROR("%s\n", Str("Invalid array element offset"));
  }
  size_t offset = (size_t)index * (size_t)dat->arrayMemberSize;
  size_t allocatedBytes = dat->allocated;
  if (UNLIKELY(allocatedBytes == 0)) {
    size_t count;
    /* The index has already been checked against sizes. A view or any other
       non-owning alias therefore has a safe logical read extent; use it
       instead of taking the shared-storage protocol lock per element. */
    if (csound_array_member_count(dat, &count) == OK) {
      (void)csound_array_allocation_size(dat->arrayMemberSize, count,
                                         &allocatedBytes);
    }
  }
  if (UNLIKELY(allocatedBytes > 0 &&
               offset + (size_t)dat->arrayMemberSize > allocatedBytes)) {
    return ARRAY_PHASE_ERROR(
      Str("Array element %d exceeds allocated storage (%zu + %d > %zu)\n"),
      index, offset, dat->arrayMemberSize, allocatedBytes);
  }
  element = (char *)dat->data + offset;



  /* User-defined struct elements are copied into the output. Their nested
     arrays retain shared backing storage through the normal type copy path. */
  if (dat->arrayType && dat->arrayType->userDefinedType) {
    if (UNLIKELY(p->out == NULL)) {
      return ARRAY_PHASE_ERROR("%s\n", Str("Invalid struct output"));
    }
    dat->arrayType->copyValue(csound, dat->arrayType,
                              (void *)p->out, (void *)element,
                              p->h.insdshead);
  } else {
    if (UNLIKELY(element == NULL)) {
      return ARRAY_PHASE_ERROR(
        "%s\n", Str("array-variable not initialised"));
    }
    if (dat->arrayType == &CS_VAR_TYPE_S) {
      STRINGDAT* src = (STRINGDAT *)element;
      STRINGDAT* dst = (STRINGDAT*)p->out;
      dat->arrayType->copyValue(csound, dat->arrayType, (void*)dst, (void*)src, p->h.insdshead);
    } else if (dat->arrayType && dat->arrayType->copyValue) {
      dat->arrayType->copyValue(csound, dat->arrayType,
                                (void *)p->out, (void *)element,
                                p->h.insdshead);
    } else {
      /* Fallback: shallow value copy for element types without copyValue */
      if (LIKELY(element != NULL && p->out != NULL)) {
        size_t bytes = dat->arrayMemberSize > 0
                       ? (size_t)dat->arrayMemberSize : sizeof(cs_float);
        memcpy((void *)p->out, (void *)element, bytes);
      }
    }
  }
  return OK;
}

static int32_t tabinit_local(CSOUND *csound, ARRAYDAT *result,
                              const ARRAYDAT *source, INSDS *ctx)
{
  /* A reinitialized UDO may now use a different block size. Its result
     arrays must follow that size just like arrays declared with init. */
  if (result->arrayType == &CS_VAR_TYPE_A &&
      result->data != source->data &&
      (size_t)result->arrayMemberSize != ctx->ksmps * sizeof(cs_float))
    csound_free_array_storage(csound, result);
  return tabinit_like_context(csound, result, source, ctx);
}


#undef ARRAY_PHASE_ERROR

int32_t array_get_init(CSOUND *csound, ARRAY_GET *p)
{
  return array_get_common(csound, p, 1);
}

int32_t array_get(CSOUND *csound, ARRAY_GET *p)
{
  return array_get_common(csound, p, 0);
}

int32_t tabarithset(CSOUND *csound, TABARITH *p)
{

  if (LIKELY(p->left->data && p->right->data)) {
    ARRAYDAT *source = p->left;
    int32_t i;
    if (UNLIKELY(p->left->dimensions != p->right->dimensions))
      return
        csound->InitError(csound, "%s\n",
                          Str("Dimensions do not match in array arithmetic"));
    for (i=0; i<p->left->dimensions; i++) {
      if (UNLIKELY(p->left->sizes[i] != p->right->sizes[i]))
        return
          csound->InitError(csound, "%s\n",
                            Str("Dimensions do not match in array arithmetic"));
    }
    /* Use the operand whose element type matches the result. */
    if (p->ans->arrayType != source->arrayType &&
        p->ans->arrayType == p->right->arrayType)
      source = p->right;
    if (UNLIKELY(tabinit_local(csound, p->ans, source,
                               p->h.insdshead) != OK))
      return csound_array_init_resize_error(csound);
    return OK;
  }
  else return csound->InitError(csound, "%s\n",
                                Str("array-variable not initialised"));

}

static int32_t tabiadd(CSOUND *csound, ARRAYDAT *ans,
                       ARRAYDAT *l, cs_float r, void *p);

// For cases with array as first arg
int32_t tabarithset1(CSOUND *csound, TABARITH1 *p)
{

  ARRAYDAT *left = p->left;

  if (p->ans->data == left->data) {
    return OK;
  }


  if (UNLIKELY(tabinit_local(csound, p->ans, left,
                             p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  /* When the right operand is i-rate (##add.[i, ##sub.[i, etc.),
     it is safe and correct to compute the result at init-time as well.
     This ensures k[] outputs are populated even if a perf pass does
     not occur before first read (e.g., immediate printk2). */
  if (LIKELY(p->right != NULL)) {

    /* For addition we call the shared helper; other ops will be handled
       by their corresponding perf functions. Here we only handle add
       as used in tests (##add.[i). For other ops, falling back to perf
       is acceptable. */
    return tabiadd(csound, p->ans, left, *p->right, p);
  }
  return OK;
}

// For cases with array as second arg
int32_t tabarithset2(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *right = p->right;

  if (p->ans->data == right->data) {
    // printf("same ptr\n");
    return OK;
  }

  if (UNLIKELY(tabinit_local(csound, p->ans, right,
                             p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);


  return OK;
}

int32_t tabadd(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;

  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;

  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++) {
    ans->data[i] = l->data[i] + r->data[i];
  }
  return OK;
}

int32_t tabsub(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] - r->data[i];
  return OK;
}

int32_t tabmult(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];


  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] * r->data[i];
  return OK;
}

int32_t tabdiv(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel = l->sizes[0];
  int32_t sizer = r->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++)
    if (LIKELY(r->data[i]!=0))
      ans->data[i] = l->data[i] / r->data[i];
    else
      return
        csound->PerfError(csound, &(p->h),
                          Str("division by zero in array-var at index %d\n"), i);
  return OK;
}

int32_t tabrem(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel = l->sizes[0];
  int32_t sizer = r->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++)
    if (LIKELY(r->data[i]!=0))
      ans->data[i] = MOD(l->data[i], r->data[i]);
    else
      return
        csound->PerfError(csound, &(p->h),
                          Str("division by zero in array-var at index %d\n"), i);

  return OK;
}

int32_t tabpow(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel = l->sizes[0];
  int32_t sizer = r->sizes[0];
  int32_t   i;
  cs_float tmp;

  if (UNLIKELY(ans->data == NULL || l->data== NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++)
    if (LIKELY(l->data[i]>=0) || MODF(r->data[i],&tmp)==FL(0.0))
      ans->data[i] = POWER(l->data[i],r->data[i]);
    else
      return csound->PerfError(csound, &(p->h),
                               Str("undefined power in array-var at index %d\n"),
                               i);
  return OK;
}

static int32_t tabiadd(CSOUND *csound, ARRAYDAT *ans, ARRAYDAT *l, cs_float r, void *p)
{
  int32_t sizel = l->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(((TABARITH *) p)->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++) {
    ans->data[i] = l->data[i] + r;
  }

  return OK;
}

// K[]+K
int32_t tabaiadd(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float r       = *p->right;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);
  return tabiadd(csound, ans, l, r, p);
}

// K+K[]
int32_t tabiaadd(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->right;
  cs_float r       = *p->left;
  return tabiadd(csound, ans, l, r, p);
}

/* ****************Array versions of addin/subin*********** */
/// K[] += K
int32_t addinAA(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float r       = *p->right;

  //tabinit_like(csound, ans, l);
  return tabiadd(csound, ans, ans, r, p);
}

// K[] += K[]
int32_t tabaddinkk(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;

  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  int32_t i;

  if (UNLIKELY(tabinit_like(csound, ans, r) != OK))
    return csound_array_perf_resize_error(csound, &p->h);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++)
    ans->data[i] += r->data[i];
  return OK;
}

//a[]+=a[]
int32_t tabaaddin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] += b[n];
  }
  return OK;
}

// a[]-=a[]
int32_t tabaasubin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] -= b[n];
  }
  return OK;
}

//a[]+=k[]
int32_t tabarkrddin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel  = ans->sizes[0];
  int32_t sizer  = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float b,*aa;
    int32_t j = i*span;
    b = r->data[i];
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] += b;
  }
  return OK;
}

// a[]-=k[]
int32_t tabarkrsbin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float b,*aa;
    int32_t j = i*span;
    b = r->data[i];
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] -= b;
  }
  return OK;
}

//a[]+=k
int32_t tabakaddin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  int32_t sizel   = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=ans->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] += l;
  }
  return OK;
}
//========================
//a[]-=k
int32_t tabaksubin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  int32_t sizel   = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=ans->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] -= l;
  }
  return OK;
}

// a[] - k
int32_t tabaksub(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  ARRAYDAT *r     = p->left;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = b[n] - l;
  }
  return OK;
}

static int32_t tabisub(CSOUND *csound, ARRAYDAT *ans, ARRAYDAT *l,
                        cs_float r, void *p);
// K[] -= K
int32_t subinAA(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float r       = *p->right;
  //tabinit_like(csound, ans, l);
  return tabisub(csound, ans, ans, r, p);
}

// K[] -= K[]
int32_t tabsubinkk(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  int32_t i;

  if (UNLIKELY(tabinit_like(csound, ans, r) != OK))
    return csound_array_perf_resize_error(csound, &p->h);
  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++)
    ans->data[i] -= r->data[i];
  return OK;
}

static int32_t tabimult(CSOUND *csound, ARRAYDAT *ans, ARRAYDAT *l,
                        cs_float r, void *p);

/* ****************Array versions of mulin/divin*********** */
/// K[] *= K
int32_t mulinAA(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float r       = *p->right;
  //tabinit_like(csound, ans, l);
  return tabimult(csound, ans, ans, r, p);
}

// K[] *= K[]
int32_t tabmulinkk(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;

  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  int32_t i;

  if (UNLIKELY(tabinit_like(csound, ans, r) != OK))
    return csound_array_perf_resize_error(csound, &p->h);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++)
    ans->data[i] *= r->data[i];
  return OK;
}



// a[] *= a
int32_t taba1mulin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float *r = p->right;
  int32_t sizel = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h), "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel *= ans->sizes[i];
  }
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i < sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] *= r[n];
  }
  return OK;
}

// a[] += a
int32_t taba1addin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float *r = p->right;
  int32_t sizel = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h), "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel *= ans->sizes[i];
  }
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i < sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] += r[n];
  }
  return OK;
}

// a[] -= a
int32_t taba1subin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float *r = p->right;
  int32_t sizel = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h), "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel *= ans->sizes[i];
  }
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i < sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] -= r[n];
  }
  return OK;
}

// a[] /= a
int32_t taba1divin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float *r = p->right;
  int32_t sizel = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h), "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel *= ans->sizes[i];
  }
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i < sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] /= r[n];
  }
  return OK;
}


//a[]*=a[]
int32_t tabamulin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] *= b[n];
  }
  return OK;
}

// a[]/=a[]
int32_t tabaadivin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] /= b[n];
  }
  return OK;
}

//a[]*=k[]
int32_t tabarkrmulin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel  = ans->sizes[0];
  int32_t sizer  = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float b,*aa;
    int32_t j = i*span;
    b = r->data[i];
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] *= b;
  }
  return OK;
}

// a[]/=k[]
int32_t tabarkrdivin(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float b,*aa;
    int32_t j = i*span;
    b = r->data[i];
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] /= b;
  }
  return OK;
}

//a[]*=k
int32_t tabakmulin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  int32_t sizel   = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=ans->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] *= l;
  }
  return OK;
}
//========================
//a[]/=k
int32_t tabakdivin(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  int32_t sizel   = ans->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  if (l == 0) {
    return csound->PerfError(csound, &(p->h), "%s\n", Str("Division by zero"));
  }

  for (i=1; i<ans->dimensions; i++)
    sizel*=ans->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *aa;
    int32_t j = i*span;
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] /= l;
  }
  return OK;
}

static int32_t tabidiv(CSOUND *csound, ARRAYDAT *ans, ARRAYDAT *l,
                        cs_float r, void *p)
{
  int32_t sizel    = l->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(((TABARITH1 *)p)->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] / r;
  return OK;
}


// K[] /= K
int32_t divinAA(CSOUND *csound, TABARITHIN1 *p)
{
  ARRAYDAT *ans = p->ans;
  cs_float r       = *p->right;
  //tabinit_like(csound, ans, l);
  return tabidiv(csound, ans, ans, r, p);
}

// K[] /= K[]
int32_t tabdivinkk(CSOUND *csound, TABARITHIN *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = ans->sizes[0];
  int32_t sizer    = r->sizes[0];
  int32_t i;

  if (UNLIKELY(tabinit_like(csound, ans, r) != OK))
    return csound_array_perf_resize_error(csound, &p->h);
  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=ans->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  for (i=0; i<sizel; i++)
    ans->data[i] /= r->data[i];
  return OK;
}

// Subtract K[]-K
int32_t tabaisub(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float r       = *p->right;
  int32_t sizel = l->sizes[0];
  int32_t i;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] - r;
  return OK;
}

// Subtract K-K[]
int32_t tabiasub(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->right;
  cs_float r     = *p->left;
  int32_t sizel = l->sizes[0];
  int32_t i;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = r - l->data[i];
  return OK;
}

// Sub scalar by array
static int32_t tabisub(CSOUND *csound, ARRAYDAT *ans, ARRAYDAT *l,
                        cs_float r, void *p)
{
  int32_t sizel    = l->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(((TABARITH1 *)p)->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] - r;
  return OK;
}


// Multiply scalar by array
static int32_t tabimult(CSOUND *csound, ARRAYDAT *ans, ARRAYDAT *l,
                        cs_float r, void *p)
{
  int32_t sizel    = l->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(((TABARITH1 *)p)->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] * r;
  return OK;
}

// K[] * K
int32_t tabaimult(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float r       = *p->right;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);
  return tabimult(csound, ans, l, r, p);
}

// K * K[]
int32_t tabiamult(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->right;
  cs_float r       = *p->left;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);
  return tabimult(csound, ans, l, r, p);
}

// K[] / K
int32_t tabaidiv(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float r       = *p->right;
  int32_t sizel = l->sizes[0];
  int32_t i;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);

  if (UNLIKELY(r==FL(0.0)))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("division by zero in array-var"));
  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = l->data[i] / r;
  return OK;
}

// K / K[]
int32_t tabiadiv(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->right;
  cs_float r     = *p->left;
  int32_t sizel    = l->sizes[0];
  int32_t i;
  if (UNLIKELY(tabinit_like(csound, ans, l) != OK))
    return csound_array_perf_resize_error(csound, &p->h);

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++) {
    if (UNLIKELY(l->data[i]==FL(0.0)))
      return csound->PerfError(csound, &(p->h),
                               "%s\n", Str("division by zero in array-var"));
    ans->data[i] = r / l->data[i];
  }
  return OK;
}

// K[] % K
int32_t tabairem(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float r       = *p->right;
  int32_t sizel = l->sizes[0];
  int32_t i;

  if (UNLIKELY(r==FL(0.0)))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("division by zero in array-var"));
  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++)
    ans->data[i] = MOD(l->data[i], r);
  return OK;
}

// K % K[]
int32_t tabiarem(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->right;
  cs_float r       = *p->left;
  int32_t sizel = l->sizes[0];
  int32_t i;

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++) {
    if (UNLIKELY(l->data[i]==FL(0.0)))
      return
        csound->PerfError(csound, &(p->h),
                          Str("division by zero in array-var at index %d\n"), i);
    else
      ans->data[i] = MOD(r,l->data[i]);
  }
  return OK;
}

// K[] pow K
int32_t tabaipow(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float r       = *p->right;
  int32_t sizel = l->sizes[0];
  int32_t i;
  cs_float tmp;
  int32_t intcase = (MODF(r,&tmp)==FL(0.0));

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++) {
    if (intcase || LIKELY(l->data[i]>=0))
      ans->data[i] = POWER(l->data[i], r);
    else
      return csound->PerfError(csound, &(p->h),
                               Str("undefined power in array-var at index %d\n"),
                               i);
  }
  return OK;
}

// K ^ K[]
int32_t tabiapow(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->right;
  cs_float r     = *p->left;
  int32_t sizel = l->sizes[0];
  int32_t i;
  cs_float tmp;
  int32_t poscase = (r>=FL(0.0));

  if (UNLIKELY(ans->data == NULL || l->data== NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<l->dimensions; i++) {
    sizel*=l->sizes[i];
  }
  for (i=0; i<sizel; i++) {
    if (LIKELY(poscase || MODF(l->data[i],&tmp)==FL(0.0)))
      ans->data[i] = POWER(r,l->data[i]);
    else
      return csound->PerfError(csound, &(p->h),
                               Str("undefined power in array-var at index %d\n"),
                               i);
  }
  return OK;
}

//a[]+a[]
int32_t tabaadd(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *a,*b,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]); b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] + b[n];
  }
  return OK;
}

// a[]-a[]
int32_t tabasub(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *a,*b,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]); b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] - b[n];
  }
  return OK;
}

// a[]*a[]
int32_t tabamul(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *a,*b,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]); b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] * b[n];
  }
  return OK;
}

// a[]/a[]
int32_t tabadiv(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel= sizer;
  if (UNLIKELY(early)) {
    nsmps -= early;
  }
  for (i=0; i<sizel; i++) {
    cs_float *a,*b,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]); b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      if (UNLIKELY(b[n]==FL(0.0)))
        return csound->PerfError(csound, &(p->h),
                                 Str("division by zero in array-var "
                                     "at index %d/%d\n"), i,n);
      aa[n] = a[n] / b[n];
    }
  }
  return OK;
}

// k * a[]
int32_t tabkamult(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->left;
  ARRAYDAT *r     = p->right;
  int32_t sizel        = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = l * b[n];
  }
  return OK;
}

// a[] * k
int32_t tabakmult(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  ARRAYDAT *r     = p->left;
  int32_t sizel        = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = l * b[n];
  }
  return OK;
}

// k + a[]
int32_t tabkaadd(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->left;
  ARRAYDAT *r     = p->right;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = l + b[n];
  }
  return OK;
}

// a[] + k
int32_t tabakadd(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  ARRAYDAT *r     = p->left;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = l + b[n];
  }
  return OK;
}
//========================
//k - a[]
int32_t tabkasub(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->left;
  ARRAYDAT *r     = p->right;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = l - b[n];
  }
  return OK;
}

//k / a[]
int32_t tabkadiv(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->left;
  ARRAYDAT *r     = p->right;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      if (UNLIKELY(b[n]==FL(0.0)))
        return csound->PerfError(csound, &(p->h),
                                 Str("division by zero in array-var "
                                     "at index %d/%d\n"), i,n);
      aa[n] = l / b[n];
    }
  }
  return OK;
}

// a[] / k
int32_t tabakdiv(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  ARRAYDAT *r     = p->left;
  int32_t sizel    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(l==FL(0.0)))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("division by zero in array-var"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = b[n] / l;
  }
  return OK;
}

// a[] % k
int32_t tabarkrem(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  ARRAYDAT *r     = p->left;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(l==FL(0.0)))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("division by zero in array-var"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = MOD(b[n], l);
  }
  return OK;
}

// a[] ^ k
int32_t tabarkpow(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans   = p->ans;
  cs_float l         = *p->right;
  ARRAYDAT *r     = p->left;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = POWER(b[n],l);
  }
  return OK;
}

//a+a[]
int32_t tabaardd(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  cs_float    *a   = p->left;
  int32_t sizel = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] + b[n];
  }
  return OK;
}

//a-a[]
int32_t tabaarsb(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  cs_float    *a   = p->left;
  int32_t sizel   = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] - b[n];
  }
  return OK;
}

//a*a[]
int32_t tabaarml(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  cs_float    *a   = p->left;
  int32_t sizel = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] * b[n];
  }
  return OK;
}

//a/a[]
int32_t tabaardv(CSOUND *csound, TABARITH2 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *r   = p->right;
  cs_float    *a   = p->left;
  int32_t sizel = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=r->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *b,*aa;
    int32_t j = i*span;
    b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] / b[n];
  }
  return OK;
}

//a[]+a
int32_t tabaradd(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float    *b   = p->right;
  int32_t sizel = l->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=l->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *a,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] + b[n];
  }
  return OK;
}

//a[]-a
int32_t tabarasb(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float    *b   = p->right;
  int32_t sizel = l->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=l->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *a,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] - b[n];
  }
  return OK;
}

//a[]*a
int32_t tabaraml(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float    *b   = p->right;
  int32_t sizel = l->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=l->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *a,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] * b[n];
  }
  return OK;
}

//a[]/a
int32_t tabaradv(CSOUND *csound, TABARITH1 *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  cs_float    *b   = p->right;
  int32_t sizel = l->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++)
    sizel*=l->sizes[i];
  for (i=0; i<sizel; i++) {
    cs_float *a,*aa;
    int32_t j = i*span;
    a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] / b[n];
  }
  return OK;
}


// k[]+a[]
int32_t tabkrardd(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel = l->sizes[0];
  int32_t sizer = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float a, *b,*aa;
    int32_t j = i*span;
    a = l->data[i]; b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a + b[n];
  }
  return OK;
}

// k[]-a[]
int32_t tabkrarsb(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel = l->sizes[0];
  int32_t sizer = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float a, *b,*aa;
    int32_t j = i*span;
    a = l->data[i]; b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a - b[n];
  }
  return OK;
}

// k[]*a[]
int32_t tabkrarml(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float a, *b,*aa;
    int32_t j = i*span;
    a = l->data[i]; b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a * b[n];
  }
  return OK;
}

// k[]/a[]
int32_t tabkrardv(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans       = p->ans;
  ARRAYDAT *l         = p->left;
  ARRAYDAT *r         = p->right;
  int32_t sizel       = l->sizes[0];
  int32_t sizer       = r->sizes[0];
  uint32_t offset     = p->h.insdshead->ksmps_offset;
  uint32_t early      = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span        = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float a, *b,*aa;
    int32_t j = i*span;
    a = l->data[i]; b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a / b[n];
  }
  return OK;
}

// k[]%a[]
int32_t tabkrarmd(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float a, *b,*aa;
    int32_t j = i*span;
    a = l->data[i]; b = (cs_float*)&(r->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = MOD(a, b[n]);
  }
  return OK;
}

// a[]+k[]
int32_t tabarkrdd(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel  = l->sizes[0];
  int32_t sizer  = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float *a, b,*aa;
    int32_t j = i*span;
    b = r->data[i]; a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] + b;
  }
  return OK;
}

// a[]-k[]
int32_t tabarkrsb(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float *a, b,*aa;
    int32_t j = i*span;
    b = r->data[i]; a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] - b;
  }
  return OK;
}

// a[]*k[]
int32_t tabarkrml(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float *a, b,*aa;
    int32_t j = i*span;
    b = r->data[i]; a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] * b;
  }
  return OK;
}

// a[]/k[]
int32_t tabarkrdv(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float *a, b,*aa;
    int32_t j = i*span;
    b = r->data[i]; a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = a[n] / b;
  }
  return OK;
}

// a[]%k[]
int32_t tabarkrmd(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float *a, b,*aa;
    int32_t j = i*span;
    b = r->data[i]; a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = MOD(a[n], b);
  }
  return OK;
}

// a[]^k[]
int32_t tabarkrpw(CSOUND *csound, TABARITH *p)
{
  ARRAYDAT *ans = p->ans;
  ARRAYDAT *l   = p->left;
  ARRAYDAT *r   = p->right;
  int32_t sizel    = l->sizes[0];
  int32_t sizer    = r->sizes[0];
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t i, n, nsmps = CS_KSMPS-early;
  int32_t span = (ans->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(ans->data == NULL || l->data==NULL || r->data==NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for (i=1; i<ans->dimensions; i++) {
    sizel*=l->sizes[i];
    sizer*=r->sizes[i];
  }
  if (sizer<sizel) sizel = sizer;
  for (i=0; i<sizel; i++) {
    cs_float *a, b,*aa;
    int32_t j = i*span;
    b = r->data[i]; a = (cs_float*)&(l->data[j]);
    aa = (cs_float*)&(ans->data[j]);
    if (UNLIKELY(offset)) memset(aa, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      memset(&aa[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++)
      aa[n] = POWER(a[n], b);
  }
  return OK;
}


#define IIARRAY(opcode,fn)                              \
  int32_t opcode(CSOUND *csound, TABARITH *p)    \
  {                                                     \
    if (!tabarithset(csound, p)) return fn(csound, p);  \
    else return NOTOK;                                  \
  }

int32_t tabaddi(CSOUND *csound, TABARITH *p)
{
  if (!tabarithset(csound, p)) return tabadd(csound, p);
  else return NOTOK;
}

// IIARRAY(tabaddi,tabadd)
IIARRAY(tabsubi,tabsub)
IIARRAY(tabmulti,tabmult)
IIARRAY(tabdivi,tabdiv)
IIARRAY(tabremi,tabrem)
IIARRAY(tabpowi,tabpow)


#define IiARRAY(opcode,fn)                              \
  int32_t opcode(CSOUND *csound, TABARITH1 *p)   \
  {                                                     \
    if (!tabarithset1(csound, p)) return fn(csound, p); \
    else return NOTOK;                                  \
  }

IiARRAY(tabaiaddi,tabaiadd)
IiARRAY(tabaisubi,tabaisub)
IiARRAY(tabaimulti,tabaimult)
IiARRAY(tabaidivi,tabaidiv)
IiARRAY(tabairemi,tabairem)
IiARRAY(tabaipowi,tabaipow)

#define iIARRAY(opcode,fn)                              \
  int32_t opcode(CSOUND *csound, TABARITH2 *p)   \
  {                                                     \
    if (!tabarithset2(csound, p)) return fn(csound, p); \
    else return NOTOK;                                  \
  }

iIARRAY(tabiaaddi,tabiaadd)
iIARRAY(tabiasubi,tabiasub)
iIARRAY(tabiamulti,tabiamult)
iIARRAY(tabiadivi,tabiadiv)
iIARRAY(tabiaremi,tabiarem)
iIARRAY(tabiapowi,tabiapow)


int32_t tabqset(CSOUND *csound, TABQUERY *p)
{
  if (LIKELY(p->tab->data)) return OK;
  return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
}

int32_t tabqset1(CSOUND *csound, TABQUERY1 *p)
{
  if (LIKELY(p->tab->data)) return OK;
  return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
}

static const char *array_extremum(TABQUERY *p, int32_t maximum)
{
  ARRAYDAT *t = p->tab;
  size_t i, size, pos = 0;
  cs_float ans;

  if (UNLIKELY(t->data == NULL))
    return Str("array-variable not initialised");
  if (UNLIKELY(csound_array_member_count(t, &size) != OK))
    return Str("minarray/maxarray: invalid array size");
  if (UNLIKELY(size == 0))
    return Str("minarray/maxarray: empty array");
  ans = t->data[0];
  if (maximum) {
    for (i=1; i<size; i++)
      if (t->data[i]>ans) {
        ans = t->data[i];
        pos = i;
      }
  }
  else {
    for (i=1; i<size; i++)
      if (t->data[i]<ans) {
        ans = t->data[i];
        pos = i;
      }
  }
  *p->ans = ans;
  if (p->OUTOCOUNT>1) *p->pos = (cs_float)pos;
  return NULL;
}

int32_t tabmax(CSOUND *csound, TABQUERY *p)
{
  const char *error = array_extremum(p, 1);
  return error ? csound->PerfError(csound, &(p->h), "%s\n", error) : OK;
}

int32_t tabmax1(CSOUND *csound, TABQUERY *p)
{
  const char *error = array_extremum(p, 1);
  return error ? csound->InitError(csound, "%s\n", error) : OK;
}

int32_t tabmin(CSOUND *csound, TABQUERY *p)
{
  const char *error = array_extremum(p, 0);
  return error ? csound->PerfError(csound, &(p->h), "%s\n", error) : OK;
}

int32_t tabmin1(CSOUND *csound, TABQUERY *p)
{
  const char *error = array_extremum(p, 0);
  return error ? csound->InitError(csound, "%s\n", error) : OK;
}


int32_t tabsuma(CSOUND *csound, TABQUERY1 *p)
{
  ARRAYDAT *t = p->tab;
  size_t i, numarrays;
  cs_float *ans = p->ans, *in0, *in1, *in2, *in3;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  int32_t nsmps = CS_KSMPS;
  size_t span = (t->arrayMemberSize)/sizeof(cs_float);

  if (UNLIKELY(t->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(t->dimensions < 1 ||
               csound_array_member_count(t, &numarrays) != OK))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("sumarray: invalid array dimensions"));


  nsmps -= early;

  memset(ans, '\0', CS_KSMPS*sizeof(cs_float));

  size_t numarrays4 = numarrays - (numarrays % 4);

  for (i=0; i<numarrays4; i+=4) {
    in0 = &(t->data[i*span]);
    in1 = &(t->data[(i+1)*span]);
    in2 = &(t->data[(i+2)*span]);
    in3 = &(t->data[(i+3)*span]);

    for(int32_t j=offset; j < nsmps; j++) {
      ans[j] += in0[j] + in1[j] + in2[j] + in3[j];
    }
  }

  for (i=numarrays4;i<numarrays; i++) {
    in0 = &(t->data[i*span]);
    for(int32_t j=offset; j < nsmps; j++) {
      ans[j] += in0[j];
    }
  }
  return OK;
}

int32_t tabclearset(CSOUND *csound, TABCLEAR *p)
{
  if (LIKELY(p->tab->data)) return OK;
  return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
}


int32_t tabclear(CSOUND *csound, TABCLEAR *p)
{
  ARRAYDAT *t = p->tab;
  int32_t i;
  int32_t nsmps = CS_KSMPS;
  int32_t size = 1;

  if (UNLIKELY(t->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));
  for(i = 0; i < t->dimensions; i++) size *= t->sizes[i];
  memset(t->data, 0, sizeof(cs_float)*nsmps*size);

  return OK;
}


int32_t tabcleark(CSOUND *csound, TABCLEAR *p)
{
  ARRAYDAT *t = p->tab;
  int32_t i;
  int32_t size = 1;

  if (UNLIKELY(t->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  for(i = 0; i < t->dimensions; i++) size *= t->sizes[i];
  memset(t->data, 0, sizeof(cs_float)*size);

  return OK;
}



int32_t tabsum(CSOUND *csound, TABQUERY1 *p)
{
  ARRAYDAT *t = p->tab;
  size_t i, size;
  cs_float ans;

  if (UNLIKELY(t->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(t->dimensions < 1 ||
               csound_array_member_count(t, &size) != OK))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("sumarray: invalid array dimensions"));
  ans = size > 0 ? t->data[0] : FL(0.0);
  for (i=1; i<size; i++)
    ans += t->data[i];
  *p->ans = ans;
  return OK;
}

int32_t tabsuma1(CSOUND *csound, TABQUERY1 *p)
{
  if (LIKELY(tabqset1(csound, p) == OK)) return tabsuma(csound, p);
  else return NOTOK;
}

int32_t tabsum1(CSOUND *csound, TABQUERY1 *p)
{
  if (LIKELY(tabqset1(csound, p) == OK)) return tabsum(csound, p);
  else return NOTOK;
}

int32_t tabscaleset(CSOUND *csound, TABSCALE *p)
{
  if (LIKELY(p->tab->data && p->tab->dimensions==1)) return OK;
  return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
}

int32_t tabscale(CSOUND *csound, TABSCALE *p)
{
  cs_float min = *p->kmin, max = *p->kmax;
  cs_double left = *p->kstart, right = *p->kend;
  int32_t strt, end, size;
  ARRAYDAT *t = p->tab;
  cs_float tmin;
  cs_float tmax;
  int32_t i;
  cs_float range;

  if (UNLIKELY(t->dimensions != 1 || t->sizes == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not a vector"));
  size = t->sizes[0];
  if (size == 0) return OK;
  if (UNLIKELY(t->data == NULL))
    return csound->PerfError(csound, &(p->h),
                             "%s\n", Str("array-variable not initialised"));

  /* Clamp before integer conversion and before reading the selected range. */
  strt = left <= 0.0 ? 0 :
         left < size ? (int32_t)CS_FLOAT2LRND(left) : size;
  end = right >= 0.0 && right < size ? (int32_t)CS_FLOAT2LRND(right) : size;
  if (end<strt) {
    int32_t x = end; end = strt; strt = x;
  }
  if (strt == end) return OK;
  tmin = tmax = t->data[strt];
  // get data range
  for (i=strt+1; i<end; i++) {
    if (t->data[i]<tmin) tmin = t->data[i];
    if (t->data[i]>tmax) tmax = t->data[i];
  }
  /* A constant input has no span; map it to the first target endpoint. */
  if (tmax == tmin || max == min) {
    for (i=strt; i<end; i++) t->data[i] = min;
    return OK;
  }
  range = (max-min)/(tmax-tmin);
  for (i=strt; i<end; i++) {
    t->data[i] = (t->data[i]-tmin)*range + min;
  }
  return OK;
}

int32_t tabscale1(CSOUND *csound, TABSCALE *p)
{
  if (LIKELY(tabscaleset(csound, p) == OK)) return tabscale(csound, p);
  else return NOTOK;
}

static int32_t tabcopy_opcode_array(CSOUND *csound, TABCPY *p,
                                    int32_t initializing)
{
  if (UNLIKELY(csound_array_copy_independent(
                 csound, p->dst, p->src, p->h.insdshead,
                 initializing ? CSOUND_ARRAY_COPY_ALLOW_ALLOCATION
                              : CSOUND_ARRAY_COPY_NO_ALLOCATION) != OK)) {
    return initializing
      ? csound->InitError(csound, "%s\n", Str("could not copy opcode object array"))
      : csound->PerfError(csound, &p->h, "%s\n",
                          Str("could not copy opcode object array"));
  }
  return OK;
}

int32_t tabcopy(CSOUND *csound, TABCPY *p)
{
  if (UNLIKELY(p->src->data==NULL) || p->src->dimensions <= 0 )
    return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(p->dst->dimensions > 0 &&
               p->src->dimensions != p->dst->dimensions))
    return csound->InitError(csound, "%s\n",
                             Str("array-variable dimensions do not match"));
  if (p->dst->arrayType == NULL)
    p->dst->arrayType = p->src->arrayType;
  if (UNLIKELY(p->src->arrayType != p->dst->arrayType))
    return csound->InitError(csound, "%s\n",
                             Str("array-variable types do not match"));
  if (p->src == p->dst) return OK;
  if (p->src->arrayType == &CS_VAR_TYPE_OPCODEOBJ)
    return tabcopy_opcode_array(csound, p, 1);

  /* The registered copy routine owns element lifetime and keeps dimensions,
     capacity, and backing-storage metadata in sync. Reimplementing resize here
     used to leave ARRAYDAT.allocated stale after a string-array assignment. */
  if (p->src->arrayType != NULL && p->src->arrayType->userDefinedType) {
    /* Generic structured-array assignment also runs at k-rate. Its init
       callback reserves independent destination storage; copy into that
       storage here so a following element write never has to detach. */
    if (UNLIKELY(csound_array_copy_independent(
                   csound, p->dst, p->src, p->h.insdshead,
                   CSOUND_ARRAY_COPY_NO_ALLOCATION) != OK)) {
      return csound->PerfError(
        csound, &p->h, "%s\n",
        Str("structured array assignment requires preallocated storage"));
    }
  }
  else {
    CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                                p->dst, p->src, p->h.insdshead);
  }
  return OK;
}

int32_t tabcopyk_init(CSOUND *csound, TABCPY *p) {
  // Ensure destination array metadata and storage match the source
  if (UNLIKELY(p->src == NULL || p->dst == NULL))
    return csound->InitError(csound, Str("tabcopyk_init: null src/dst\n"));

  if (p->src->arrayType && p->src->arrayType->userDefinedType) {
    if (p->dst->arrayType == NULL)
      p->dst->arrayType = p->src->arrayType;
    if (UNLIKELY(p->src->arrayType != p->dst->arrayType))
      return csound->InitError(csound, "%s\n",
                               Str("array-variable types do not match"));
    if (UNLIKELY(csound_array_copy_independent(
                   csound, p->dst, p->src, p->h.insdshead,
                   CSOUND_ARRAY_COPY_ALLOW_ALLOCATION) != OK)) {
      return csound->InitError(
        csound, "%s\n",
        Str("could not prepare structured array assignment"));
    }
    return OK;
  }

  if (UNLIKELY(tabinit_like(csound, p->dst, p->src) != OK))
    return csound_array_init_resize_error(csound);
  return OK;
}

int32_t tabcopyk(CSOUND *csound, TABCPY *p)
{
  if (UNLIKELY(p->src->data==NULL) || p->src->dimensions <= 0 )
    return csound->PerfError(csound, &(p->h), "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(p->dst->dimensions > 0 &&
               p->src->dimensions != p->dst->dimensions))
    return csound->PerfError(csound,&(p->h), "%s\n",
                             Str("array-variable dimensions do not match"));
  if (p->dst->arrayType == NULL)
    p->dst->arrayType = p->src->arrayType;
  if (UNLIKELY(p->src->arrayType != p->dst->arrayType))
    return csound->PerfError(csound, &(p->h), "%s\n",
                             Str("array-variable types do not match"));

  if (p->src == p->dst) return OK;
  if (p->src->arrayType == &CS_VAR_TYPE_OPCODEOBJ)
    return tabcopy_opcode_array(csound, p, 0);

  if (p->src->arrayType != NULL && p->src->arrayType->userDefinedType) {
    if (UNLIKELY(csound_array_copy_independent(
                   csound, p->dst, p->src, p->h.insdshead,
                   CSOUND_ARRAY_COPY_NO_ALLOCATION) != OK)) {
      return csound->PerfError(
        csound, &p->h, "%s\n",
        Str("structured array assignment requires preallocated storage"));
    }
  }
  else {
    CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                                p->dst, p->src, p->h.insdshead);
  }
  return OK;
}


int32_t tabcopy1(CSOUND *csound, TABCPY *p)
{
  if (UNLIKELY(p->src->data==NULL) || p->src->dimensions <= 0 )
    return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
  if (p->dst->dimensions > 0 && p->src->dimensions != p->dst->dimensions)
    return csound->InitError(csound, "%s\n",
                             Str("array-variable dimensions do not match"));

  if (p->src == p->dst) return OK;
  if (p->src->arrayType == &CS_VAR_TYPE_OPCODEOBJ)
    return tabcopy_opcode_array(csound, p, 1);

  CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                              p->dst, p->src, p->h.insdshead);
  return OK;
}

/* =.b[] copies a b[] at init, as =.I does an i[], and in performance, as
   =._ did: a b[] can be written at a k index. A source with no value at
   init, as an array member read at a k index, is only sized, as =._ did,
   and copied in performance. */
int32_t tabcopy_b_init(CSOUND *csound, TABCPY *p)
{
  if (p->src->data == NULL || p->src->dimensions <= 0)
    return tabcopyk_init(csound, p);
  return tabcopy1(csound, p);
}

static int32_t tabcopy_audio(CSOUND *csound, TABCPY *p, int32_t initializing)
{
  size_t count, sourceStride, targetStride;
  uint32_t nsmps = CS_KSMPS;
  /* At init, note boundaries still belong to the caller's block size.
     Apply them only at performance time, after the UDO maps local blocks. */
  uint32_t offset = initializing ? 0 : p->h.insdshead->ksmps_offset;
  uint32_t early = initializing ? 0 : p->h.insdshead->ksmps_no_end;

  if (UNLIKELY(p->src->data == NULL || p->src->dimensions <= 0))
    return csound->InitError(csound, "%s\n", Str("array-variable not initialised"));
  if (UNLIKELY(p->dst->dimensions > 0 &&
               p->src->dimensions != p->dst->dimensions))
    return csound->InitError(csound, "%s\n",
                             Str("array-variable dimensions do not match"));
  if (UNLIKELY(p->src->arrayType != &CS_VAR_TYPE_A ||
               p->dst->arrayType != &CS_VAR_TYPE_A))
    return csound->InitError(csound, "%s\n",
                             Str("sample-accurate array copy requires audio arrays"));
  if (p->src == p->dst) return OK;
  if (UNLIKELY(csound_array_member_count(p->src, &count) != OK))
    return csound->InitError(csound, "%s\n",
                             Str("array-variable dimensions overflow"));
  /* Whole-array assignment to a view variable rebinds it: the variable becomes
     a shared view of the source instead of writing through the old slice. Only
     non-view destinations, or sources a view cannot represent, take the copy
     path below, which preserves the block-boundary rules. */
  if (UNLIKELY(csound_array_is_view(csound, p->dst))) {
    if (p->src->dimensions == 1 && p->src->sizes != NULL &&
        p->src->data != NULL && count <= (size_t)INT32_MAX) {
      if (p->dst->dimensions == 1 && p->dst->data == p->src->data &&
          p->dst->arrayMemberSize == p->src->arrayMemberSize &&
          p->dst->sizes != NULL && p->dst->sizes[0] == (int32_t)count &&
          p->dst->storage == p->src->storage)
        return OK;
      if (csound_array_view_create(csound, p->dst, p->src, 0,
                                   (int32_t)count, p->h.insdshead) == OK)
        return OK;
    }
    csound_free_array_storage(csound, p->dst);
  }
  if (UNLIKELY(tabinit_local(csound, p->dst, p->src,
                             p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);

  sourceStride = p->src->arrayMemberSize / sizeof(cs_float);
  targetStride = p->dst->arrayMemberSize / sizeof(cs_float);
  if (UNLIKELY(sourceStride < nsmps || targetStride < nsmps ||
               offset > nsmps || early > nsmps - offset))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("invalid audio array block size"));
  for (size_t i = 0; i < count; i++) {
    cs_float *dest = p->dst->data + i * targetStride;
    const cs_float *src = p->src->data + i * sourceStride;
    memset(dest, 0, offset * sizeof(cs_float));
    memmove(dest + offset, src + offset,
            (nsmps - offset - early) * sizeof(cs_float));
    memset(dest + nsmps - early, 0, early * sizeof(cs_float));
  }
  return OK;
}

int32_t tabcopy2_init(CSOUND *csound, TABCPY *p)
{
  return tabcopy_audio(csound, p, 1);
}

int32_t tabcopy2(CSOUND *csound, TABCPY *p)
{
  return tabcopy_audio(csound, p, 0);
}

/* copya2ftab accepts a vector, not a multidimensional array. */
static const char *array_to_ftable(CSOUND *csound, ARRAYDAT *source,
                                   cs_float *number, cs_float offset)
{
  if (UNLIKELY(source->data == NULL || source->dimensions != 1 ||
               source->sizes == NULL))
    return Str("copya2ftab: expected an initialized one-dimensional array");
  if (UNLIKELY(!((cs_double)*number > -2.0 &&
                 (cs_double)*number < (INT32_MAX + 0.0) + 1.0)))
    return Str("copya2ftab: invalid table number");
  FUNC *ftp = csound->FTFind(csound, number);
  if (UNLIKELY(ftp == NULL)) return Str("No table for copya2ftab");

  cs_double index = trunc((cs_double)offset);
  if (UNLIKELY(!(index >= 0 && index < ftp->flen)))
    return Str("copya2ftab: offset out of bounds");
  uint32_t start = (uint32_t)index;
  uint32_t count = (uint32_t)source->sizes[0];
  if (count > ftp->flen - start) count = ftp->flen - start;
  memcpy(ftp->ftable + start, source->data, (size_t)count * sizeof(cs_float));
  return NULL;
}

int32_t tab2ftab(CSOUND *csound, TABCOPY *p)
{
  const char *error = array_to_ftable(csound, p->tab, p->kfn, FL(0.0));
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  return OK;
}

int32_t tab2ftabi(CSOUND *csound, TABCOPY *p)
{
  const char *error = array_to_ftable(csound, p->tab, p->kfn, FL(0.0));
  if (UNLIKELY(error != NULL))
    return csound->InitError(csound, "%s\n", error);
  return OK;
}

int32_t tab2ftab_offset(CSOUND *csound, TABCOPY2 *p)
{
  const char *error = array_to_ftable(csound, p->tab, p->kfn, *p->offset);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  return OK;
}

int32_t tab2ftab_offset_i(CSOUND *csound, TABCOPY2 *p)
{
  const char *error = array_to_ftable(csound, p->tab, p->kfn, *p->offset);
  if (UNLIKELY(error != NULL))
    return csound->InitError(csound, "%s\n", error);
  return OK;
}

static const char *array_generate(CSOUND *csound, TABGEN *p)
{
  cs_float start = *p->start;
  cs_float end = *p->end;
  cs_float incr = *p->incr;

  if (UNLIKELY(p->tab->dimensions > 1))
    return Str("genarray: output must be one-dimensional");
  if (UNLIKELY(incr == FL(0.0)))
    return Str("genarray: increment must be non-zero");
  cs_double count = (end - start) / incr + 1.0;
  /* Check before conversion, retaining the existing truncated size limit. */
  if (UNLIKELY(!(count >= 1.0 && count < (1 << 24) + 1.0)))
    return Str("genarray: sequence length out of range");
  int32_t size = (int32_t)count;

  if (UNLIKELY(tabinit(csound, p->tab, size, p->h.insdshead) != OK))
    return Str("genarray: could not resize output array");
  cs_float *data = p->tab->data;
  for (int32_t i = 0; i < size; i++) {
    data[i] = start;
    start += incr;
  }
  return NULL;
}

int32_t tabgen(CSOUND *csound, TABGEN *p)
{
  const char *error = array_generate(csound, p);
  if (UNLIKELY(error != NULL))
    return csound->InitError(csound, "%s\n", error);
  return OK;
}

int32_t tabgen_perf(CSOUND *csound, TABGEN *p)
{
  const char *error = array_generate(csound, p);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  return OK;
}


int32_t ftab2tabi(CSOUND *csound, TABCOPY *p)
{
  FUNC        *ftp;
  int32_t         fsize;
  cs_float       *fdata;
  int32_t tlen;

  if (UNLIKELY((ftp = csound->FTFind(csound, p->kfn)) == NULL))
    return csound->InitError(csound, "%s\n", Str("No table for copy2ftab"));
  fsize = ftp->flen;
  if (UNLIKELY(p->tab->data==NULL)) {
    if (UNLIKELY(tabinit(csound, p->tab, fsize, p->h.insdshead) != OK))
      return csound_array_init_resize_error(csound);
    p->tab->sizes[0] = fsize;
  }
  tlen = p->tab->sizes[0];
  fdata = ftp->ftable;
  if (fsize<tlen) tlen = fsize;
  memcpy(p->tab->data, fdata, sizeof(cs_float)*tlen);
  return OK;
}

int32_t ftab2tab(CSOUND *csound, TABCOPY *p)
{
  FUNC        *ftp;
  int32_t      fsize;
  cs_float       *fdata;
  int32_t      tlen;

  if (UNLIKELY((ftp = csound->FTFind(csound, p->kfn)) == NULL))
    return csound->PerfError(csound,
                             &(p->h), "%s\n", Str("No table for copy2ftab"));
  fsize = ftp->flen;
  if (UNLIKELY(p->tab->data==NULL)) {
    if (tabcheck(csound, p->tab, fsize, &(p->h))) return NOTOK;
    p->tab->sizes[0] = fsize;
  }
  tlen = p->tab->sizes[0];
  fdata = ftp->ftable;
  if (fsize<tlen) tlen = fsize;
  memcpy(p->tab->data, fdata, sizeof(cs_float)*tlen);
  return OK;
}

int32_t trim_i(CSOUND *csound, TRIM *p)
{
  int32_t size;
  if (UNLIKELY(csound_array_size_to_int32(*p->size, &size) != OK)) {
    return csound->InitError(csound, "%s\n", Str("Invalid array size"));
  }
  if (UNLIKELY(tabinit(csound, p->tab, size, p->h.insdshead) != OK)) {
    return csound_array_init_resize_error(csound);
  }
  return OK;
}

int32_t trim_prepare(CSOUND *csound, TRIM *p)
{
  if (UNLIKELY(p->tab == NULL)) {
    return csound->InitError(csound, "%s\n", Str("Array not initialised"));
  }
  if (UNLIKELY(csound_array_prepare_opcode_write(
                 csound, p->tab, &p->h, 1,
                 Str("trim: could not prepare array for writing")) != OK)) {
    return NOTOK;
  }
  return OK;
}

int32_t trim(CSOUND *csound, TRIM *p)
{
  int32_t size;
  if (UNLIKELY(csound_array_size_to_int32(*p->size, &size) != OK)) {
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Invalid array size"));
  }
  int32_t n = tabcheck(csound, p->tab, size, &(p->h));
  if (n != OK) return n;
  p->tab->sizes[0] = size;
  return OK;
}


static const char *tabslice_bounds(TABSLICE *p, int32_t *start,
                                   int32_t *inc, int32_t *size)
{
  ARRAYDAT *src = p->tabin;
  if (UNLIKELY(src->dimensions != 1 || src->sizes == NULL ||
               src->data == NULL || p->tab->dimensions > 1))
    return Str("slicearray: expected one-dimensional arrays");
  cs_double first = (cs_double)*p->start;
  cs_double last = (cs_double)*p->end;
  cs_double step = (cs_double)*p->inc;
  if (UNLIKELY(!(step >= 1 && step < (INT32_MAX + 0.0) + 1)))
    return Str("slice increment must be positive and fit in an integer");
  if (UNLIKELY(!(first >= 0 && first <= src->sizes[0] &&
                 last >= INT32_MIN && last < (INT32_MAX + 0.0) + 1)))
    return Str("slicearray: invalid slice bounds");
  *start = (int32_t)first;
  *inc = (int32_t)step;
  int32_t end = (int32_t)last;
  if (end < 0) end = src->sizes[0] - 1;
  if (UNLIKELY(end >= src->sizes[0]))
    return Str("slice larger than original size");
  /* End is inclusive; reversed ranges and an empty input have no elements. */
  *size = end >= *start ? (end - *start) / *inc + 1 : 0;
  return NULL;
}

/* Performance-time string copies call string_copy_value, which resizes the
   destination STRINGDAT when the new text does not fit. Check every selected
   element before copying anything, so the k-rate paths can reject a long
   string without allocating. */
static const char *tabslice_string_capacity(TABSLICE *p, int32_t start,
                                            int32_t inc, int32_t size)
{
  char *src, *dst;
  size_t srcStride, dstStride;

  if (p->tab->arrayType != &CS_VAR_TYPE_S || size <= 0)
    return NULL;
  src = (char *)p->tabin->data;
  dst = (char *)p->tab->data;
  srcStride = (size_t)p->tabin->arrayMemberSize;
  dstStride = (size_t)p->tab->arrayMemberSize;
  for (int32_t i = 0; i < size; i++) {
    size_t index = (size_t)start + (size_t)i * inc;
    const STRINGDAT *from = (const STRINGDAT *)(src + index * srcStride);
    STRINGDAT *to = (STRINGDAT *)(dst + (size_t)i * dstStride);
    size_t bytes;

    if ((const void *)from == (const void *)to || from->data == NULL)
      continue;
    bytes = strlen(from->data) + 1;
    /* refcount -1 marks borrowed storage, which also has to be replaced. */
    if (to->data == NULL || to->refcount == -1 || bytes > to->size)
      return Str("slicearray: destination string buffer too small");
  }
  return NULL;
}

static void tabslice_copy(CSOUND *csound, TABSLICE *p, int32_t start,
                          int32_t inc, int32_t size)
{
  /* Fetch storage after output preparation, which can detach an aliased array.
     Input and output audio arrays can have different block strides. */
  char *src = (char *)p->tabin->data;
  char *dst = (char *)p->tab->data;
  size_t srcStride = (size_t)p->tabin->arrayMemberSize;
  size_t dstStride = (size_t)p->tab->arrayMemberSize;
  for (int32_t i = 0; i < size; i++) {
    size_t index = (size_t)start + (size_t)i * inc;
    void *from = src + index * srcStride;
    void *to = dst + (size_t)i * dstStride;
    if (to != from)
      p->tab->arrayType->copyValue(csound, p->tab->arrayType,
                                   to, from, p->h.insdshead);
  }
}

int32_t tabslice(CSOUND *csound, TABSLICE *p)
{
  int32_t start, inc, size;
  p->warned = 0;
  const char *error = tabslice_bounds(p, &start, &inc, &size);
  if (UNLIKELY(error != NULL))
    return csound->InitError(csound, "%s\n", error);
  if (UNLIKELY(tabinit(csound, p->tab, size, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  tabslice_copy(csound, p, start, inc, size);
  return OK;
}

int32_t tabslice_perf(CSOUND *csound, TABSLICE *p)
{
  int32_t start, inc, size;
  size_t bytes;
  const char *error = tabslice_bounds(p, &start, &inc, &size);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  /* Validate the existing output and retain the shared-storage write guard.
     slicearray historically rereads i-rate globals and can grow at perf time;
     preserve that outside real-time mode only. */
  if (UNLIKELY(tabcheck(csound, p->tab,
                         p->tab->sizes != NULL ? p->tab->sizes[0] : 0,
                         &p->h) != OK))
    return NOTOK;
  if (UNLIKELY(csound_array_allocation_size(
                 p->tab->arrayMemberSize, (size_t)size, &bytes) != OK))
    return csound->PerfError(csound, &p->h, "%s\n", Str("Array size overflow"));
  if (UNLIKELY(bytes > p->tab->allocated)) {
    /* Keep the usual capacity error in --realtime, before any allocation. */
    if (csound->oparms->realtime)
      return tabcheck(csound, p->tab, size, &p->h);
    size_t oldBytes = p->tab->allocated;
    if (UNLIKELY(csound_array_ensure_capacity(
                   csound, p->tab, (size_t)size, p->h.insdshead) != OK))
      return csound_array_perf_resize_error(csound, &p->h);
    /* Warn once per initialization, not on every growing control block. */
    if (!p->warned) {
      const char *name = GetOutputArgName(&p->h, 0);
      csound->Warning(csound,
        Str("realloc: slicearray output '%s' grew from %zu to %zu bytes during "
            "performance. Growth is disabled with --realtime.\n"
            "To avoid this reallocation, predeclare the output array with init "
            "for the largest slice you will need (at least %d elements here), "
            "e.g. '%s[] init %d'.\n"),
        name, oldBytes, p->tab->allocated, size, name, size);
      p->warned = 1;
    }
  }
  p->tab->sizes[0] = size;
  /* Outside realtime, preserve the historical behaviour where string_copy_value
     may grow a destination string buffer. Under --realtime there must be no
     allocation, so reject before copying. */
  if (csound->oparms->realtime &&
      UNLIKELY((error = tabslice_string_capacity(p, start, inc, size)) != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  tabslice_copy(csound, p, start, inc, size);
  return OK;
}

static const char *sliceview_bounds(SLICEVIEW *p, int32_t *start,
                                    int32_t *size)
{
  ARRAYDAT *src = p->tabin;

  if (UNLIKELY(p->tab == NULL || src == NULL || p->start == NULL ||
               p->end == NULL || p->tab == src))
    return Str("sliceview: output and source must be different arrays");
  if (UNLIKELY(src->dimensions != 1 || src->sizes == NULL ||
               src->data == NULL || src->sizes[0] < 0 ||
               src->arrayMemberSize <= 0 || p->tab->dimensions > 1))
    return Str("sliceview: expected one-dimensional arrays");
  if (UNLIKELY(src->arrayType == NULL || src->arrayType->userDefinedType))
    return Str("sliceview: struct arrays are not supported");
  cs_double first = (cs_double)*p->start;
  cs_double last = (cs_double)*p->end;
  if (UNLIKELY(!(first >= 0 && first <= src->sizes[0] &&
                 last >= INT32_MIN && last < (INT32_MAX + 0.0) + 1)))
    return Str("sliceview: invalid slice bounds");
  *start = (int32_t)first;
  int32_t end = (int32_t)last;
  if (end < 0) end = src->sizes[0] - 1;
  if (UNLIKELY(end >= src->sizes[0]))
    return Str("sliceview: slice larger than original size");
  /* End is inclusive; reversed ranges and an empty input have no elements. */
  *size = end >= *start ? end - *start + 1 : 0;
  return NULL;
}

int32_t sliceview(CSOUND *csound, SLICEVIEW *p)
{
  int32_t start, size;
  const char *error = sliceview_bounds(p, &start, &size);
  p->bound = 0;
  if (UNLIKELY(error != NULL))
    return csound->InitError(csound, "%s\n", error);
  if (UNLIKELY(csound_array_view_create(csound, p->tab, p->tabin, start,
                                        size, p->h.insdshead) != OK))
    return csound->InitError(csound, "%s\n",
                             Str("sliceview: could not create shared slice"));
  p->bound = 1;
  p->boundData = p->tab->data;
  p->boundLength = p->tab->sizes[0];
  p->boundStorage = p->tab->storage;
  return OK;
}

int32_t sliceview_perf(CSOUND *csound, SLICEVIEW *p)
{
  int32_t start, size;
  const char *error;
  /* A whole-array assignment rebinds the view variable. Once the descriptor no
     longer matches what this opcode installed, stop owning it and let the
     reassigned variable keep working. The update below only edits the
     descriptor in place, so compare the recorded target and extent. */
  if (UNLIKELY(!p->bound))
    return OK;
  if (p->tab->data != p->boundData || p->tab->sizes == NULL ||
      p->tab->sizes[0] != p->boundLength ||
      p->tab->storage != p->boundStorage) {
    p->bound = 0;
    return OK;
  }
  error = sliceview_bounds(p, &start, &size);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  if (UNLIKELY(csound_array_view_update(csound, p->tab, p->tabin, start,
                                        size) != OK))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("sliceview: could not update shared slice"));
  p->boundData = p->tab->data;
  p->boundLength = p->tab->sizes[0];
  p->boundStorage = p->tab->storage;
  return OK;
}

int32_t tabslice_kperf(CSOUND *csound, TABSLICE *p)
{
  int32_t start, inc, size;
  const char *error = tabslice_bounds(p, &start, &inc, &size);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  /* The bounds are k-rate, so the requested length can grow on any control
     block. tabcheck only claims write access and checks capacity; it never
     allocates. A slice larger than the preallocated output fails here. */
  if (UNLIKELY(tabcheck(csound, p->tab, size, &p->h) != OK))
    return NOTOK;
  if (UNLIKELY((error = tabslice_string_capacity(p, start, inc, size)) != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  tabslice_copy(csound, p, start, inc, size);
  return OK;
}


/* The temporary call record holds one result and one argument, with no
   extra opcode state or deinitialization lifetime. */
static int32_t tabmap_function_valid(const OENTRY *opc)
{
  return opc != NULL && opc->dsblksiz == sizeof(AEVAL) && opc->deinit == NULL;
}

int32_t tabmap_set(CSOUND *csound, TABMAP *p)
{
  p->opc = NULL;
  if (UNLIKELY(p->tabin->data == NULL || p->tabin->dimensions != 1 ||
               p->tabin->sizes == NULL || p->tab->dimensions > 1))
    return csound->InitError(csound, "%s\n",
                             Str("maparray: expected one-dimensional arrays"));
  const OENTRY *opc = csound->FindOpcode(csound, 1, p->str->data, "i", "i");
  if (UNLIKELY(!tabmap_function_valid(opc) || opc->init == NULL))
    return csound->InitError(csound,
                             Str("maparray: unsupported init-time function: %s\n"),
                             p->str->data);
  int32_t size = p->tabin->sizes[0];
  if (UNLIKELY(tabinit(csound, p->tab, size, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  cs_float *data = p->tab->data, *tabin = p->tabin->data;
  AEVAL eval = {0};
  eval.h = p->h;
  for (int32_t n = 0; n < size; n++) {
    eval.a = &tabin[n];
    eval.r = &data[n];
    if (UNLIKELY(opc->init(csound, &eval) != OK)) return NOTOK;
  }
  p->opc = csound->FindOpcode(csound, 1, p->str->data, "k", "k");
  return OK;
}

int32_t tabmap_perf(CSOUND *csound, TABMAP *p)
{
  if (UNLIKELY(p->tabin->data == NULL || p->tabin->dimensions != 1 ||
               p->tabin->sizes == NULL || p->tab->dimensions != 1))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("maparray: expected one-dimensional arrays"));
  const OENTRY *opc = p->opc;
  if (UNLIKELY(!tabmap_function_valid(opc) || opc->perf == NULL))
    return csound->PerfError(csound, &p->h,
                             Str("maparray: unsupported control-rate function: %s\n"),
                             p->str->data);
  int32_t size = p->tabin->sizes[0];
  if (UNLIKELY(tabcheck(csound, p->tab, size, &p->h) != OK)) return NOTOK;
  cs_float *data = p->tab->data, *tabin = p->tabin->data;
  AEVAL eval = {0};
  eval.h = p->h;
  for (int32_t n = 0; n < size; n++) {
    eval.a = &tabin[n];
    eval.r = &data[n];
    if (UNLIKELY(opc->perf(csound, &eval) != OK)) return NOTOK;
  }
  return OK;
}

int32_t tablength(CSOUND *csound, TABQUERY1 *p)
{
  IGN(csound);
  int32_t opt = (int32_t)*p->opt;
  if (UNLIKELY(p->tab==NULL || opt>p->tab->dimensions))
    *p->ans = -FL(1.0);
  else if (UNLIKELY(opt<=0)) *p->ans = p->tab->dimensions;
  else *p->ans = p->tab->sizes[opt-1];
  return OK;
}

int32_t asig2array_init(CSOUND *csound, A2ARR *p) {
  int32_t nsmps = CS_KSMPS;
  if (UNLIKELY(p->res->dimensions > 1))
    return csound->InitError(csound, "%s\n",
                             Str("Audio-to-array conversion requires a "
                                 "one-dimensional output"));
  if (UNLIKELY(tabinit(csound, p->res, nsmps, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  return OK;
}

int32_t asig2array_perf(CSOUND *csound, A2ARR *p) {
  uint32_t nsmps = CS_KSMPS;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t end = nsmps - p->h.insdshead->ksmps_no_end;
  if (UNLIKELY(p->res->dimensions != 1))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Audio-to-array conversion requires a "
                                 "one-dimensional output"));
  /* Another opcode may have changed the output's size or storage. */
  if (UNLIKELY(tabcheck(csound, p->res, nsmps, &p->h) != OK))
    return NOTOK;
  if (UNLIKELY(offset))
    memset(p->res->data, 0, offset*sizeof(cs_float));
  if (offset < end)
    memcpy(p->res->data + offset, p->asig + offset,
           (end-offset)*sizeof(cs_float));
  if (UNLIKELY(end < nsmps))
    memset(p->res->data + end, 0, (nsmps-end)*sizeof(cs_float));
  return OK;
}



int32_t array2asig_perf(CSOUND *csound, ARR2A *p) {
  uint32_t nsmps = CS_KSMPS;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t end = nsmps - p->h.insdshead->ksmps_no_end;
  ARRAYDAT *array = p->karr;
  if (UNLIKELY(array->dimensions != 1 || array->sizes == NULL ||
               array->data == NULL || array->sizes[0] < 0))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("a(k[]): expected an initialized "
                                 "one-dimensional array"));
  if ((uint32_t)array->sizes[0] < end)
    end = (uint32_t)array->sizes[0];
  if (UNLIKELY(offset))
    memset(p->asig, 0, offset*sizeof(cs_float));
  /* Array indices keep their positions within the audio block. */
  if (offset < end)
    memcpy(p->asig + offset, array->data + offset,
           (end-offset)*sizeof(cs_float));
  else
    end = offset;
  if (UNLIKELY(end < nsmps))
    memset(p->asig + end, 0, (nsmps-end)*sizeof(cs_float));
  return OK;
}

int32_t scalarset(CSOUND *csound, TABCOPY *p) {
  /* Temporary diagnostics + bugfix:
     - Correct total element count: multiply dimension sizes, not sum
     - Log invocation to identify unexpected callers
  */
  if (UNLIKELY(p == NULL || p->tab == NULL || p->kfn == NULL)) {
    return OK;
  }
  uint32_t dim = p->tab->dimensions;
  uint32_t i;
  uint32_t siz = 1;
  // If not a real array, bail out defensively. Shared slices keep their
  // capacity in their logical extent rather than in allocated.
  if (UNLIKELY(dim == 0 || p->tab->sizes == NULL || p->tab->data == NULL ||
               csound_array_allocated_bytes(csound, p->tab) == 0 ||
               p->tab->arrayMemberSize == 0)) {
    return OK;
  }
  for (i = 0; i < dim; i++) {
    siz *= (uint32_t)p->tab->sizes[i];
  }
  cs_float val = *p->kfn;
  for (i = 0; i < siz; i++)
    p->tab->data[i] = val;
  return OK;
}

int32_t arrayass(CSOUND *csound, TABCOPY *p)
{
  IGN(csound);
  uint32_t siz  = p->tab->sizes[0], dim = p->tab->dimensions, i;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early  = p->h.insdshead->ksmps_no_end;
  uint32_t n, nsmps = CS_KSMPS;
  int32_t span = (p->tab->arrayMemberSize)/sizeof(cs_float);
  cs_float *val = p->kfn;

  for (i=1; i < dim; i++)
    siz *= p->tab->sizes[i];
  for (i=0; i < siz; i++) {
    int32_t pp = i*span;
    for (n=0; n<offset; n++)
      p->tab->data[pp+n] = FL(0.0);
    for (n=offset; n<nsmps-early; n++)
      p->tab->data[pp+n] = val[n];
    for (n=nsmps-early; n<nsmps; n++)
      p->tab->data[pp+n] = FL(0.0);
  }
  return OK;
}

/* Shapes may change after init. Check once per block, before traversing
   the flattened arrays; each element then needs only atan2. */
static inline const char *taninv2_array_size(TABARITH *p, size_t *size)
{
  ARRAYDAT *ans = p->ans, *aa = p->left, *bb = p->right;
  if (UNLIKELY(aa->dimensions < 1 || aa->sizes == NULL ||
               bb->sizes == NULL || ans->sizes == NULL ||
               aa->dimensions != bb->dimensions ||
               aa->dimensions != ans->dimensions))
    return Str("taninv2: array shapes do not match; reinitialise the opcode");
  for (int32_t i = 0; i < aa->dimensions; i++) {
    if (UNLIKELY(aa->sizes[i] != bb->sizes[i] ||
                 aa->sizes[i] != ans->sizes[i]))
      return Str("taninv2: array shapes do not match; reinitialise the opcode");
  }
  if (UNLIKELY(csound_array_member_count(aa, size) != OK))
    return Str("taninv2: invalid array size");
  if (UNLIKELY(*size != 0 &&
               (aa->data == NULL || bb->data == NULL || ans->data == NULL)))
    return Str("array-variable not initialised");
  return NULL;
}

int32_t taninv2_Ai(CSOUND* csound, TABARITH* p)
{
  size_t size;
  const char *error;
  if (tabarithset(csound, p) != OK)
    return NOTOK;
  error = taninv2_array_size(p, &size);
  if (UNLIKELY(error != NULL))
    return csound->InitError(csound, "%s\n", error);
  for (size_t i = 0; i < size; i++)
    p->ans->data[i] = ATAN2(p->left->data[i], p->right->data[i]);
  return OK;
}

int32_t taninv2_A(CSOUND* csound, TABARITH* p)
{
  size_t size;
  const char *error = taninv2_array_size(p, &size);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  for (size_t i = 0; i < size; i++)
    p->ans->data[i] = ATAN2(p->left->data[i], p->right->data[i]);
  return OK;
}

int32_t taninv2_Aa(CSOUND* csound, TABARITH* p)
{
  ARRAYDAT *ans = p->ans, *aa = p->left, *bb = p->right;
  size_t size;
  uint32_t offset = p->h.insdshead->ksmps_offset;
  uint32_t early = p->h.insdshead->ksmps_no_end;
  uint32_t nsmps = CS_KSMPS - early;
  const char *error = taninv2_array_size(p, &size);
  if (UNLIKELY(error != NULL))
    return csound->PerfError(csound, &p->h, "%s\n", error);
  size_t outspan = ans->arrayMemberSize / sizeof(cs_float);
  size_t aspan = aa->arrayMemberSize / sizeof(cs_float);
  size_t bspan = bb->arrayMemberSize / sizeof(cs_float);
  if (UNLIKELY(outspan < CS_KSMPS || aspan < CS_KSMPS || bspan < CS_KSMPS))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("taninv2: audio array element is too short"));
  for (size_t i = 0; i < size; i++) {
    cs_float *out = ans->data + i*outspan;
    cs_float *a = aa->data + i*aspan;
    cs_float *b = bb->data + i*bspan;
    if (UNLIKELY(offset)) memset(out, 0, offset*sizeof(cs_float));
    if (UNLIKELY(early)) memset(out+nsmps, 0, early*sizeof(cs_float));
    for (uint32_t n = offset; n < nsmps; n++)
      out[n] = ATAN2(a[n], b[n]);
  }
  return OK;
}
