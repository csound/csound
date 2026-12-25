/*
  str_ops.c:

  Copyright (C) 2005, 2006 Istvan Varga
  (C) 2005       Matt J. Ingalls, John ffitch
  (C) 2013   V Lazzarini (new string code)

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
#if defined(MSVC)
#include <intrin.h> /* for ATOMIC_SET_SIZE */
#endif
#define CSOUND_STR_OPS_C    1
#include "str_ops.h"
#include "csound_standard_types.h"
#include "arrays.h"
#include <ctype.h>
#ifdef HAVE_CURL
#include <curl/curl.h>
#include "corfile.h"
#endif

#define STRSMAX 8

// VL since sprintf() is deprecated in modern C
// we have to assume all SANE systems have snprintf()
// there was a check for HAVE_SNPRINTF in this file
// which was basically checking for C99.
// It was removed as nowhere else in the
// system we check for this.

static int32_t is_perf_thread(OPDS *p){
  return p->insdshead->init_done;
}


int32_t eqs(CSOUND *csound, EQS_OP *p) {
  *p->r = strcmp(p->a->data, p->b->data) ? 0 : 1;
  return OK;
}


int32_t s_opcode(CSOUND *csound, STRGET_OP *p){
  if (p->r->size < DEFAULT_STRING_SIZE){
    p->r->data = (char *) csound->ReAlloc(csound, p->r->data, DEFAULT_STRING_SIZE);
    p->r->size = DEFAULT_STRING_SIZE;
  }
  snprintf(p->r->data, p->r->size, "%f", *p->indx);
  return OK;
}

int32_t s_opcode_k(CSOUND *csound, STRGET_OP *p){
  snprintf(p->r->data, p->r->size, "%f", *p->indx);
  return OK;
}

/* strset by John ffitch */
static void str_set(CSOUND *csound, int32_t ndx, const char *s)
{
  if (UNLIKELY(csound->strsets == NULL)) {
    csound->strsmax = STRSMAX;
    csound->strsets = (char **) csound->Calloc(csound, (csound->strsmax + 1)
					       * sizeof(char*));
  }
  if (UNLIKELY(ndx > (int32_t) csound->strsmax)) {
    int32_t   i, newmax;
    /* assumes power of two STRSMAX */
    newmax = (ndx | (STRSMAX - 1)) + 1;
    csound->strsets = (char**) csound->ReAlloc(csound, csound->strsets,
					       (newmax + 1) * sizeof(char*));
    for (i = (csound->strsmax + 1); i <= newmax; i++)
      csound->strsets[i] = NULL;
    csound->strsmax = newmax;
  }
  if (UNLIKELY(ndx < 0))  {  /* -ve index */
    csound->InitError(csound, Str("illegal strset index\n"));
    return;
  }

  if (csound->strsets[ndx] != NULL) {
    if (strcmp(s, csound->strsets[ndx]) == 0)
      return;
    if (UNLIKELY(csound->oparms->msglevel & CS_WARNMSG)) {
      csound->Warning(csound, Str("strset index conflict at %d\n"), ndx);
      csound->Warning(csound, Str("previous value: '%s', replaced with '%s'\n"),
		      csound->strsets[ndx], s);
    }
    csound->Free(csound, csound->strsets[ndx]);
  }
  csound->strsets[ndx] = (char*) csound->Malloc(csound, strlen(s) + 1);
  strcpy(csound->strsets[ndx], s);
  if ((csound->oparms->msglevel & 7) == 7)
    csound->Message(csound, "Strsets[%d]: '%s'\n", ndx, s);
}

int32_t strset_init(CSOUND *csound, STRSET_OP *p)
{
  str_set(csound, (int32_t) CS_FLOAT2LRND(*p->indx), p->str->data);
  return OK;
}

/* for argdecode.c */

void strset_option(CSOUND *csound, char *s)
{
  int32_t indx = 0;

  if (UNLIKELY(!isdigit(*s))) {
    csound->Warning(csound, Str("--strset: invalid format\n"));
    return;
  }
  do {
    indx = (indx * 10) + (int32_t) (*s++ - '0');
  } while (isdigit(*s));
  if (UNLIKELY(*s++ != '=')){
    csound->Warning(csound, Str("--strset: invalid format\n"));
    return;
  }
  str_set(csound, indx, s);
}

int32_t strget_init(CSOUND *csound, STRGET_OP *p)
{
  int32_t   indx;
  if (IsStringCode(*(p->indx))) {
    char *ss = csound->init_event->strarg;
    if (ss == NULL)
      return OK;
    ss = csoundGetArgString(csound, *p->indx);
    size_t len = strlen(ss);
    if (len >= p->r->size) {
      char *temp = csound->ReAlloc(csound, p->r->data, len + 1);
      if (UNLIKELY(temp == NULL)) {
        return csoundInitError(csound, Str("strget_init: allocation failure\n"));
      }
      /* Only update the structure after successful reallocation */
      p->r->data = temp;
      p->r->size = len + 1;
    }
    if (p->r->data != NULL) {
      strNcpy(p->r->data, ss, p->r->size);
      p->r->data[p->r->size - 1] = '\0';
    }
    return OK;
  }
  indx = (int32_t)((cs_double)*(p->indx) + (*(p->indx) >= FL(0.0) ? 0.5 : -0.5));
  if (indx < 0 || indx > (int32_t) csound->strsmax ||
      csound->strsets == NULL || csound->strsets[indx] == NULL)
    return OK;
  if (UNLIKELY(strlen(csound->strsets[indx]) >= p->r->size)){
    int32_t size = (int32_t) strlen(csound->strsets[indx]);
    p->r->data = csound->ReAlloc(csound, p->r->data, size + 1);
    p->r->size = size + 1;
  }
  strcpy((char*) p->r->data, csound->strsets[indx]);
  return OK;
}

int32_t commandline_args_init(CSOUND *csound, ARGV_OP *p)
{
  int32_t count = csoundGetCommandLineArgCount(csound);

  if (UNLIKELY(tabinit(csound, p->args, count, p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  for (int32_t index = 0; index < count; index++) {
    const char *argument = csoundGetCommandLineArg(csound, index);
    STRINGDAT source = {
      .data = (char *) argument,
      .size = strlen(argument) + 1,
      .refcount = -1
    };
    char *destination = (char *) p->args->data +
      ((size_t) index * p->args->arrayMemberSize);
    p->args->arrayType->copyValue(csound, p->args->arrayType,
                                  destination, &source, p->h.insdshead);
  }
  return OK;
}

static CS_NOINLINE int32_t StrOp_ErrMsg(void *p, const char *msg)
{
  CSOUND      *csound = ((OPDS*) p)->insdshead->csound;
  const char  *opname = GetOpcodeName(p);

  if (UNLIKELY(opcode_execution_phase(csound) == OPCODE_INIT))
    return csound->InitError(csound, "%s: %s\n", opname, Str(msg));
  else if (UNLIKELY(((OPDS*) p)->insdshead->pds != NULL))
    return csound->PerfError(csound, (OPDS*)p,
			     "%s: %s\n", opname, Str(msg));
  else
    csound->Warning(csound, "%s: %s\n", opname, Str(msg));

  return NOTOK;
}

int32_t strcpy_opcode_S(CSOUND *csound, STRCPY_OP *p) {
  if(p->r != p->str) {
  const CS_TYPE *strType = GetTypeForArg(p->str);
  strType->copyValue(csound, strType, p->r, p->str,  p->h.insdshead);
  }
  return  OK;
}


/* The name a number gives a string, by StringArg2Name's rules: the strset
   string at the number rounded to the nearest integer, borrowed, or else
   soundin.N, written into buf. */
static const char *number_name(CSOUND *csound, cs_float value,
                               char *buf, size_t size)
{
  int32_t i = (int32_t) ((cs_double) value + (value >= FL(0.0) ? 0.5 : -0.5));
  if (i >= 0 && i <= (int32_t) csound->strsmax &&
      csound->strsets != NULL && csound->strsets[i] != NULL)
    return csound->strsets[i];
  snprintf(buf, size, "soundin.%d", i);
  return buf;
}

extern char* get_strarg(CSOUND *csound, cs_float p, char *strarg);
int32_t strcpy_opcode_p(CSOUND *csound, STRGET_OP *p)
{
  if (IsStringCode(*p->indx)) {
    char *ss;
    ss = csoundGetArgString(csound, *p->indx);
    if (ss == NULL){
      if (UNLIKELY(((OPDS*) p)->insdshead->pds != NULL))
        return csoundPerfError(csound, (OPDS*)p,
                               Str("NULL string\n"));
      else
        return csoundInitError(csound, Str("NULL string\n"));
    }
    size_t len = strlen(ss);
    if (len >= (size_t) p->r->size) {
      void *newp = csound->ReAlloc(csound, p->r->data, len + 1);
      if (newp == NULL) {
        /* ReAlloc failed, keep the original buffer and return error */
        if (UNLIKELY(((OPDS*) p)->insdshead->pds != NULL)) {
          return csoundPerfError(csound, (OPDS*)p,
                                 Str("strcpy_opcode_p: Memory allocation failed\n"));
        } else {
          return csoundInitError(csound, Str("strcpy_opcode_p: allocation failure\n"));
        }
      }
      /* Only update the structure after successful reallocation */
      p->r->data = newp;
      p->r->size = (int32_t)(len + 1);
    }

    strNcpy(p->r->data, ss, p->r->size);
    p->r->data[p->r->size - 1] = '\0';

  }
  else {
    /* StringArg2Name copies into a buffer it is given whatever its size, and
       a strset string can be longer. The string type's own copy keeps the
       variable's own buffer unless the text outgrows it. */
    char buf[32];
    STRINGDAT name = {
      .data = (char *) number_name(csound, *p->indx, buf, sizeof(buf)),
      .refcount = -1
    };
    CS_VAR_TYPE_S.copyValue(csound, &CS_VAR_TYPE_S, p->r, &name, p->h.insdshead);
  }
  return OK;
}

int32_t str_changed(CSOUND *csound, STRCHGD *p)
{
  if (p->mem != NULL)
    csound->Free(csound, p->mem);
  p->mem = csoundStrdup(csound, p->str->data);
  *p->r = 0;
  return OK;
}

int32_t str_changed_k(CSOUND *csound, STRCHGD *p)
{
    if (p->str->data && ( p->mem == NULL || strcmp(p->str->data, p->mem)!=0)) {
    csound->Free(csound, p->mem);
    p->mem = csoundStrdup(csound, p->str->data);
    *p->r = 1;
    }
    else *p->r = 0;
  return OK;
}

/* strcat */
/* rewritten VL Feb 22 */
int32_t strcat_opcode(CSOUND *csound, STRCAT_OP *p)
{
  size_t firstLength = strlen(p->str1->data);
  size_t size = firstLength + strlen(p->str2->data);
  if(size >= MAX_STRINGDAT_SIZE) {
     if(is_perf_thread(&p->h))
     return csound->PerfError(csound, &p->h,
		       Str("strcatk: requested alloc size exceeds max (%u bytes)\n"),
		       MAX_STRINGDAT_SIZE);
     else
     return csound->InitError(csound,
		       Str("strcat: requested alloc size exceeds max (%u bytes)\n"),
		       MAX_STRINGDAT_SIZE);
   }
  if(p->str1 != p->r && p->str2 != p->r) {
    // VL: simple case, inputs are not the output
    if (size >= p->r->size) {
      size_t alloc_size;
      if (size > (SIZE_MAX - 1) / 2) {
        if(is_perf_thread(&p->h))
          return csound->PerfError(csound, &p->h,
                         Str("strcatk: allocation size overflow\n"));
        else
          return csound->InitError(csound, Str("strcat: allocation size overflow\n"));
      }
      alloc_size = 2 * size + 1; // +1 for null terminator
      char *temp = csound->ReAlloc(csound, p->r->data, alloc_size);
      if (UNLIKELY(temp == NULL)) {
        if(is_perf_thread(&p->h))
          return csound->PerfError(csound, &p->h,
                         Str("strcatk: allocation failure\n"));
        else
          return csound->InitError(csound, Str("strcat: allocation failure\n"));
      }
      p->r->data = temp;
      p->r->size = alloc_size;
    }
    memcpy(p->r->data, p->str1->data, firstLength + 1);
    strcat(p->r->data, p->str2->data);
    return OK;
  }
  else if(p->str1 == p->r && p->str2 != p->r) {
     if(size >= p->r->size) {
       size_t alloc_size;
       if (size > SIZE_MAX / 2) {
         if(is_perf_thread(&p->h))
           return csound->PerfError(csound, &p->h,
                          Str("strcatk: allocation size overflow\n"));
         else
           return csound->InitError(csound, Str("strcat: allocation size overflow\n"));
       }
       alloc_size = 2 * size;
       char *temp = csound->ReAlloc(csound, p->r->data, alloc_size);
       if (UNLIKELY(temp == NULL)) {
         if(is_perf_thread(&p->h))
           return csound->PerfError(csound, &p->h,
                          Str("strcatk: allocation failure\n"));
         else
           return csound->InitError(csound, Str("strcat: allocation failure\n"));
       }
       p->r->data = temp;
       p->r->size = alloc_size;
    }
     strcat((char*) p->r->data, p->str2->data);
     return OK;
    }
  else if(p->str1 != p->r && p->str2 == p->r) {
    // the bad case where str2 == r
    char *ostr = csoundStrdup(csound, p->str2->data);
   if(size >= p->r->size) {
       size_t alloc_size;
       if (size > SIZE_MAX / 2) {
         if(is_perf_thread(&p->h))
           return csound->PerfError(csound, &p->h,
                          Str("strcatk: allocation size overflow\n"));
         else
           return csound->InitError(csound, Str("strcat: allocation size overflow\n"));
       }
       alloc_size = 2 * size;
       char *temp = csound->ReAlloc(csound, p->r->data, alloc_size);
       if (UNLIKELY(temp == NULL)) {
         if(is_perf_thread(&p->h))
           return csound->PerfError(csound, &p->h,
                          Str("strcatk: allocation failure\n"));
         else
           return csound->InitError(csound, Str("strcat: allocation failure\n"));
       }
       p->r->data = temp;
       p->r->size = alloc_size;
    }
     memcpy(p->r->data, p->str1->data, firstLength + 1);
     strcat(p->r->data,ostr);
     csound->Free(csound, ostr);
     return OK;
    }
  else {
    // the bad case where (str1 == str2) == r
   char *ostr = csoundStrdup(csound, p->str2->data);
   if (size >= p->r->size) {
        size_t alloc_size;
        if (size > SIZE_MAX / 2) {
          if(is_perf_thread(&p->h))
            return csound->PerfError(csound, &p->h,
                           Str("strcatk: allocation size overflow\n"));
          else
            return csound->InitError(csound, Str("strcat: allocation size overflow\n"));
        }
        alloc_size = 2 * size;
        char *temp = csound->ReAlloc(csound, p->r->data, alloc_size);
        if (UNLIKELY(temp == NULL)) {
          if(is_perf_thread(&p->h))
            return csound->PerfError(csound, &p->h,
                           Str("strcatk: allocation failure\n"));
          else
            return csound->InitError(csound, Str("strcat: allocation failure\n"));
        }
        p->r->data = temp;
        p->r->size = alloc_size;
    }
   strcat(p->r->data, ostr);
   csound->Free(csound, ostr);
   return OK;
  }
}

/* strcmp */
int32_t strcmp_opcode(CSOUND *csound, STRCMP_OP *p)
{
    int32_t     i;
    if (p->str1->data == NULL || p->str2->data == NULL){
      if (UNLIKELY(((OPDS*) p)->insdshead->pds != NULL))
        return csoundPerfError(csound, (OPDS*)p, Str("NULL string\n"));
      else return csoundInitError(csound, Str("NULL string\n"));
    }

    *(p->r) = FL(0.0);
    if (p->str1 == p->str2)
      return OK;
    i = strcmp((char*) p->str1->data, (char*) p->str2->data);
    if (i < 0)
      *(p->r) = FL(-1.0);
    else if (i > 0)
      *(p->r) = FL(1.0);

  return OK;
}

/* perform a sprintf-style format -- based on code by Matt J. Ingalls */

static CS_NOINLINE int32_t
sprintf_opcode_(CSOUND *csound, void *p, STRINGDAT *str, const char *fmt,
                cs_float **kvals, int32_t numVals)
{
  size_t len = 0, i = 0, maxChars;
  int32_t j = 0, n;
  const char *segwaiting = NULL, *error = NULL;
  char localSegment[256];
  char *strseg = localSegment;
  cs_float *parm;

  if (UNLIKELY(((OPDS*)p)->optext->t.inArgCount > 31))
    return StrOp_ErrMsg(p, Str("too many arguments"));
  /* Check all aliases before a write or reallocation can change an input. */
  if (UNLIKELY(fmt == str->data))
    return StrOp_ErrMsg(p, Str("output argument may not be "
                             "the same as any of the input args"));
  for (j = 0; j < numVals; j++) {
    if (UNLIKELY(IS_ASIG_ARG(kvals[j])))
      return StrOp_ErrMsg(p, Str("a-rate argument not allowed"));
    if (IS_STR_ARG(kvals[j]) &&
        UNLIKELY(((STRINGDAT*)kvals[j])->data == str->data))
      return StrOp_ErrMsg(p, Str("output argument may not be "
                               "the same as any of the input args"));
  }
  j = 0;

  /* Preserve literal copying when there are no format arguments. */
  size_t initialSize = numVals == 0 ? strlen(fmt) + 1 : 64;
  if (str->data == NULL || str->size < initialSize) {
    char *data = csound->ReAlloc(csound, str->data, initialSize);
    if (UNLIKELY(data == NULL))
      return StrOp_ErrMsg(p, Str("memory allocation failure"));
    str->data = data;
    str->size = initialSize;
  }
  if (numVals == 0) {
    strcpy(str->data, fmt);
    return OK;
  }

  /* A segment is never longer than the original format string. */
  size_t segmentSize = strlen(fmt) + 1;
  if (segmentSize > sizeof(localSegment)) {
    strseg = csound->Malloc(csound, segmentSize);
    if (UNLIKELY(strseg == NULL))
      return StrOp_ErrMsg(p, Str("memory allocation failure"));
  }
  while (1) {
    if (*fmt != '%' && *fmt != '\0') {
      strseg[i++] = *fmt++;
      continue;
    }
    if (fmt[0] == '%' && fmt[1] == '%') {
      strseg[i++] = *fmt++;
      strseg[i++] = *fmt++;
      continue;
    }

    if (segwaiting != NULL) {
      strseg[i] = '\0';
      if (UNLIKELY(numVals <= 0)) {
        error = Str("insufficient arguments for format");
        goto fail;
      }
      numVals--;
      parm = kvals[j++];
      if (UNLIKELY(IS_STR_ARG(parm) != (*segwaiting == 's'))) {
        error = Str("argument type inconsistent with format");
        goto fail;
      }
      while (1) {
        maxChars = str->size - len;
        switch (*segwaiting) {
        case 'd': case 'i': case 'c':
          n = snprintf(str->data + len, maxChars, strseg,
                       (int)CS_FLOAT2LRND(*parm));
          break;
        case 'o': case 'x': case 'X': case 'u':
          n = snprintf(str->data + len, maxChars, strseg,
                       (unsigned int)CS_FLOAT2LRND(*parm));
          break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
          n = snprintf(str->data + len, maxChars, strseg, (cs_double)*parm);
          break;
        case 's':
          n = snprintf(str->data + len, maxChars, strseg,
                       ((STRINGDAT*)parm)->data);
          break;
        default:
          error = Str("invalid format string");
          goto fail;
        }
        if (UNLIKELY(n < 0)) {
          error = Str("formatting failed");
          goto fail;
        }
        if ((size_t)n < maxChars)
          break;
        if (UNLIKELY((size_t)n >= SIZE_MAX - len)) {
          error = Str("formatted string is too long");
          goto fail;
        }
        size_t size = len + (size_t)n + 1;
        char *data = csound->ReAlloc(csound, str->data, size);
        if (UNLIKELY(data == NULL)) {
          error = Str("memory allocation failure");
          goto fail;
        }
        str->data = data;
        str->size = size;
        /* Retry this segment; snprintf's return value includes unwritten text. */
      }
      len += (size_t)n;
      i = 0;
    }

    if (*fmt == '\0')
      break;
    strseg[i++] = *fmt++;
    segwaiting = fmt;
    /* Only fixed widths/precisions are supported. Reject '*' and positional
       arguments rather than passing a mismatched argument list to snprintf. */
    while (*segwaiting != '\0' &&
           strchr("-+ #0.123456789", *segwaiting) != NULL)
      segwaiting++;
    if (*segwaiting == '\0' ||
        strchr("diouxXeEfFgGcs", *segwaiting) == NULL) {
      error = Str("invalid format string");
      goto fail;
    }
  }
  if (UNLIKELY(numVals > 0)) {
    error = Str("too many arguments for format");
    goto fail;
  }
  if (strseg != localSegment)
    csound->Free(csound, strseg);
  return OK;

 fail:
  if (strseg != localSegment)
    csound->Free(csound, strseg);
  return StrOp_ErrMsg(p, error);
}

int32_t sprintf_opcode(CSOUND *csound, SPRINTF_OP *p)
{
  if (UNLIKELY(sprintf_opcode_(csound, p, p->r,
			       (char*) p->sfmt->data, &(p->args[0]),
			       (int32_t) p->INOCOUNT - 1) == NOTOK)) {
    if (p->r->data != NULL) p->r->data[0] = '\0';
    return NOTOK;
  }
  return OK;
}

static CS_NOINLINE int32_t printf_opcode_(CSOUND *csound, PRINTF_OP *p)
{
  STRINGDAT buf;
  int32_t   err;
  buf.size = /*strlen(p->sfmt->data) +*/ 3072;
  buf.data = csound->Calloc(csound, buf.size);

  err = sprintf_opcode_(csound, p, &buf, (char*) p->sfmt->data, &(p->args[0]),
			(int32_t) p->INOCOUNT - 2);
  if (LIKELY(err == OK))
    csound->MessageS(csound, CSOUNDMSG_ORCH, "%s", buf.data);
  csound->Free(csound, buf.data);

  return err;
}

int32_t printf_opcode_init(CSOUND *csound, PRINTF_OP *p)
{
  if (*p->ktrig > FL(0.0))
    return (printf_opcode_(csound, p));
  return OK;
}

int32_t printf_opcode_set(CSOUND *csound, PRINTF_OP *p)
{
  (void) csound;
  p->prv_ktrig = FL(0.0);
  return OK;
}

int32_t printf_opcode_perf(CSOUND *csound, PRINTF_OP *p)
{
  cs_float ktrig = *p->ktrig;
  if (ktrig == p->prv_ktrig)
    return OK;
  p->prv_ktrig = ktrig;
  if (ktrig > FL(0.0))
    return (printf_opcode_(csound, p));
  return OK;
}

int32_t puts_opcode_init(CSOUND *csound, PUTS_OP *p)
{
    p->noNewLine = (*p->no_newline != FL(0.0));
    if (*p->ktrig > FL(0.0)) {
        if (!p->noNewLine)
          csound->Message(csound, "%s\n", (char*) p->str->data);
        else
          csound->Message(csound, "%s", (char*) p->str->data);
    }
    p->prv_ktrig = *p->ktrig;

    return OK;
}

int32_t puts_opcode_perf(CSOUND *csound, PUTS_OP *p)
{
  cs_float ktrig = *p->ktrig;
  if (ktrig != p->prv_ktrig && ktrig > FL(0.0)) {
    if (!p->noNewLine)
      csound->Message(csound, "%s\n", (char*) p->str->data);
    else
      csound->Message(csound, "%s", (char*) p->str->data);
  }
  p->prv_ktrig = ktrig;

  return OK;
}

int32_t strtod_opcode_p(CSOUND *csound, STRTOD_OP *p)
{
  char    *s = NULL, *tmp;
  cs_double  x;

  if (IsStringCode(*p->str))
    s = csoundGetArgString(csound, *p->str);
  else {
    int32_t ndx = (int32_t) CS_FLOAT2LRND(*p->str);
    if (ndx >= 0 && ndx <= (int32_t) csound->strsmax && csound->strsets != NULL)
      s = csound->strsets[ndx];
  }
  if (UNLIKELY(s == NULL))
    return StrOp_ErrMsg(p, Str("empty string"));
  while (isblank(*s)) s++;
  if (UNLIKELY(*s == '\0'))
    return StrOp_ErrMsg(p, Str("empty string"));
  x = csoundStrtod(s, &tmp);
  if (UNLIKELY(*tmp != '\0'))
    return StrOp_ErrMsg(p, Str("invalid format"));
  *p->indx = (cs_float) x;

  return OK;
}

int32_t strtod_opcode_S(CSOUND *csound, STRSET_OP *p)
{
  IGN(csound);
  char    *s = NULL, *tmp;
  cs_double  x;
  s = (char*) p->str->data;
  while (isblank(*s)) s++;
  if (UNLIKELY(*s == '\0'))
    return StrOp_ErrMsg(p, Str("empty string"));
  x = csoundStrtod(s, &tmp);
  if (UNLIKELY(*tmp != '\0'))
    return StrOp_ErrMsg(p, Str("invalid format"));
  *p->indx = (cs_float) x;

  return OK;
}

/* Keep the integer range the same on platforms with 32- or 64-bit long.
   Accumulate the magnitude so the negative limit cannot overflow int32_t. */
static int32_t parse_strtol(void *p, const char *s, cs_float *result)
{
  uint32_t value = 0, radix = 10, limit = INT32_MAX;
  int32_t negative = 0;

  if (UNLIKELY(s == NULL))
    return StrOp_ErrMsg(p, Str("empty string"));
  while (isblank((unsigned char)*s)) s++;
  if (UNLIKELY(*s == '\0'))
    return StrOp_ErrMsg(p, Str("empty string"));
  if (*s == '+') s++;
  else if (*s == '-') {
    negative = 1;
    limit++;
    s++;
  }
  if (*s == '0') {
    if (s[1] == 'x' || s[1] == 'X') {
      radix = 16;
      s += 2;
    } else
      radix = 8;
  }
  if (UNLIKELY(*s == '\0'))
    return StrOp_ErrMsg(p, Str("invalid format"));
  do {
    uint32_t digit;
    if (*s >= '0' && *s <= '9')
      digit = *s - '0';
    else if (*s >= 'A' && *s <= 'F')
      digit = *s - 'A' + 10;
    else if (*s >= 'a' && *s <= 'f')
      digit = *s - 'a' + 10;
    else
      return StrOp_ErrMsg(p, Str("invalid format"));
    if (UNLIKELY(digit >= radix))
      return StrOp_ErrMsg(p, Str("invalid format"));
    if (UNLIKELY(value > (limit - digit) / radix))
      return StrOp_ErrMsg(p, Str("integer out of range"));
    value = value * radix + digit;
  } while (*++s != '\0');
  *result = (cs_float)(negative ? -(int64_t)value : (int64_t)value);
  return OK;
}

int32_t strtol_opcode_S(CSOUND *csound, STRSET_OP *p)
{
  IGN(csound);
  return parse_strtol(p, p->str->data, p->indx);
}

int32_t strtol_opcode_p(CSOUND *csound, STRTOD_OP *p)
{
  const char *s = NULL;

  if (IsStringCode(*p->str))
    s = csoundGetArgString(csound, *p->str);
  else if (*p->str >= FL(0.0) && (cs_double)*p->str <= (INT32_MAX + 0.0)) {
    int32_t ndx = (int32_t) CS_FLOAT2LRND(*p->str);
    if (ndx <= (int32_t)csound->strsmax && csound->strsets != NULL)
      s = csound->strsets[ndx];
  }
  return parse_strtol(p, s, p->indx);
}

/**
 * Sdst    strsub      Ssrc[, istart[, iend]]
 * Sdst    strsubk     Ssrc, kstart, kend
 *
 * Extract a part of Ssrc, from istart to iend; if istart or iend is
 * less than 0, or greater than the length of the source string, it is
 * interpreted as the end of the source string. istart > iend will
 * reverse the string. The default parameters are istart = 0, iend = -1.
 */

int32_t strsub_opcode(CSOUND *csound, STRSUB_OP *p)
{
    const char  *src;
    char        *dst;
    int32_t    strt, end;
    size_t  rev = 0;
    size_t       len, i;

    if (p->Ssrc->data == NULL) return NOTOK;
    src = (char*) p->Ssrc->data;
    dst = (char*) p->Sdst->data;
    len = (int32_t) strlen(src);
#if defined(MSVC) || (defined(__GNUC__) && defined(__i386__))
    strt = (int32_t) CS_FLOAT2LRND(*(p->istart));
    end = (int32_t) CS_FLOAT2LRND(*(p->iend));
#else
    strt = (int32_t) (*(p->istart) + FL(1.5)) - 1;
    end = (int32_t) (*(p->iend) + FL(1.5)) - 1;
#endif
    if (strt < 0 || (size_t)strt > len)
      strt = (int32_t) len;
    if (end < 0 || (size_t)end > len)
      end = (int32_t) len;
    if (strt > end) {
      size_t   tmp = strt;
      /* reverse output */
      strt = (int32_t) end;
      end = (int32_t) tmp;
      rev = 1;
    }

    src += strt;
    len = end - strt;
    if (UNLIKELY(len >=  p->Sdst->size)) {
      char *temp = csound->ReAlloc(csound, p->Sdst->data, len+1);
      if (UNLIKELY(temp == NULL)) {
        /* ReAlloc failed, keep the original buffer and return error */
        return StrOp_ErrMsg(p, Str("memory allocation failure"));
      }
      p->Sdst->data = temp;
      p->Sdst->size = len+1;
      dst = (char*) p->Sdst->data;
    }
    if (len == 0) {
      /* Even an empty result needs space for its terminator. */
      dst[0] = '\0';
      return OK;
    }
    i = 0;
    if (!rev || p->Sdst->data == p->Ssrc->data) {
      /* copying in forward direction is safe */
      /* even if Ssrc and Sdst are the same */
      do {
        dst[i] = src[i];
      } while (++i < len);
      dst[i] = '\0';
      if (rev) {
        size_t   j;
        /* if the destination string variable is the same as the source, */
        /* reversing needs to be handled in a special way */
        i = 0;
        j = len - 1;
        while (i < j) {
          char  tmp = dst[i];
          dst[i++] = dst[j];
          dst[j--] = tmp;
        }
      }
    }
    else {
      /* reverse string out of place (Ssrc and Sdst are not the same) */
      size_t   j = len;
      do {
        dst[i] = src[--j];
      } while (++i < len);
      dst[i] = '\0';
    }
  return OK;
}

/**
 * ichr    strchar     Sstr[, ipos]
 * kchr    strchark    Sstr[, kpos]
 *
 * Return the ASCII code of the character in Sstr at ipos (defaults to 0).
 * If ipos is out of range, 0 is returned.
 */

int32_t strchar_opcode(CSOUND *csound, STRCHAR_OP *p)
{
  size_t     len = (int32_t) strlen((char*) p->Ssrc->data);
#if defined(MSVC) || (defined(__GNUC__) && defined(__i386__))
  int32_t     pos = (int32_t) CS_FLOAT2LRND(*(p->ipos));
#else
  int32_t     pos = (int32_t) (*(p->ipos) + FL(1.5)) - 1;
#endif

  (void) csound;
  if (pos < 0 || (size_t)pos >= len)
    *(p->ichr) = FL(0.0);
  else
    *(p->ichr) = (cs_float) ((int32_t)((unsigned char)((char*) p->Ssrc->data)[pos]));

  return OK;
}

/**
 * ilen    strlen      Sstr
 * klen    strlenk     Sstr
 *
 * Return the length of a string.
 */

int32_t strlen_opcode(CSOUND *csound, STRLEN_OP *p)
{
  (void) csound;
  if (p->Ssrc->size)
    *(p->ilen) = (cs_float) strlen(p->Ssrc->data);
  else *(p->ilen) = FL(0.0);
  return OK;
}

/**
 * Sdst    strupper    Ssrc
 * Sdst    strupperk   Ssrc
 * Sdst    strlower    Ssrc
 * Sdst    strlowerk   Ssrc
 *
 * Convert a string to upper or lower case.
 */

int32_t strupper_opcode(CSOUND *csound, STRUPPER_OP *p)
{
    const char  *src;
    char        *dst;
    int32_t         i;
    if (p->Ssrc->data == NULL) return NOTOK;
    if (p->Sdst->size < p->Ssrc->size) {
      size_t size = p->Ssrc->size;
      char *temp = csound->ReAlloc(csound, p->Sdst->data, size);
      if (UNLIKELY(temp == NULL)) {
        /* ReAlloc failed, keep the original buffer and return error */
        return csound->InitError(csound, Str("strupper: memory allocation failure\n"));
      }
      p->Sdst->data = temp;
      p->Sdst->size = size;
    }

    (void) csound;
    src = (char*) p->Ssrc->data;
    dst = (char*) p->Sdst->data;
    for (i = 0; src[i] != '\0'; i++) {
      unsigned char   tmp;
      tmp = (unsigned char) src[i];
      dst[i] = (char) (islower(tmp) ? (unsigned char) toupper(tmp) : tmp);
    }
    dst[i] = '\0';

  return OK;
}

int32_t strlower_opcode(CSOUND *csound, STRUPPER_OP *p)
{

    const char  *src;
    char        *dst;
    int32_t         i;
    if (p->Ssrc->data == NULL) return NOTOK;
    if (p->Sdst->size < p->Ssrc->size) {
      size_t size = p->Ssrc->size;
      char *temp = csound->ReAlloc(csound, p->Sdst->data, size);
      if (UNLIKELY(temp == NULL)) {
        /* ReAlloc failed, keep the original buffer and return error */
        return csound->InitError(csound, Str("strlower: memory allocation failure\n"));
      }
      p->Sdst->data = temp;
      p->Sdst->size = size;
    }

    (void) csound;
    src = (char*) p->Ssrc->data;
    dst = (char*) p->Sdst->data;
    for (i = 0; src[i] != '\0'; i++) {
      unsigned char   tmp;
      tmp = (unsigned char) src[i];
      dst[i] = (char) (isupper(tmp) ? (unsigned char) tolower(tmp) : tmp);
    }
    dst[i] = '\0';
  return OK;
}

/**
 * Sval    getcfg      iopt
 *
 * Returns the value of a global setting (e.g. input file name) as a
 * string.
 */

int32_t getcfg_opcode(CSOUND *csound, GETCFG_OP *p)
{
  const char  *s;
#if defined(MSVC) || (defined(__GNUC__) && defined(__i386__))
  int32_t         opt = (int32_t) CS_FLOAT2LRND(*(p->iopt));
#else
  int32_t         opt = (int32_t) (*(p->iopt) + FL(0.5));
#endif
  char        buf[32];

  if (p->Sdst->size < 32){
    char *temp = csound->ReAlloc(csound, p->Sdst->data, 32);
    if (UNLIKELY(temp == NULL)) {
      /* ReAlloc failed, keep the original buffer and return error */
      return csound->InitError(csound, Str("getcfg: memory allocation failure\n"));
    }
    p->Sdst->data = temp;
    p->Sdst->size = 32;
  }
  //((char*) p->Sdst->data)[0] = '\0';
  buf[0] = '\0';
  s = &(buf[0]);
  switch (opt) {
  case 1:             /* maximum length of variable */
    snprintf(&(buf[0]), 32, "%d", (int32_t) p->Sdst->size - 1);
    break;
  case 2:             /* input sound file name */
    s = (csound->oparms->sfread && !csound->initonly ?
	 csound->oparms->infilename : (char*) NULL);
    break;
  case 3:             /* output sound file name */
    s = (csound->oparms->sfwrite && !csound->initonly ?
	 csound->oparms->outfilename : (char*) NULL);
    break;
  case 4:             /* is real-time audio being used ? (0: no, 1: yes) */
    buf[0] = '0';
    buf[1] = '\0';
    if ((csound->oparms->sfread && !csound->initonly &&
	 check_rtaudio_name(csound->oparms->infilename, NULL, 0) >= 0) ||
	(csound->oparms->sfwrite && !csound->initonly &&
	 check_rtaudio_name(csound->oparms->outfilename, NULL, 1) >= 0))
      buf[0] = '1';
    break;
  case 5:             /* is beat mode being used ? (0: no, 1: yes) */
    buf[0] = (csound->oparms->Beatmode ? '1' : '0');
    buf[1] = '\0';
    break;
  case 6:             /* host OS name */
#ifdef LINUX
    s = "Linux";
#elif defined(WIN32)
    s = "Win32";
#elif defined(MACOSX)
    s = "MacOSX";
#else
    s = "unknown";
#endif
    break;
  case 7:             /* is the channel I/O callback set ? (0: no, 1: yes) */
    buf[0] = (csound->InputChannelCallback_ ||
              csound->OutputChannelCallback_ ? '1' : '0');
    buf[1] = '\0';
    break;
  default:
    return csound->InitError(csound, Str("invalid option code: %g\n"),
			     *(p->iopt));
  }
  if (s != NULL) {

    if (p->Sdst->data == NULL) {
      size_t size = strlen(s) + 1;
      p->Sdst->data = csound->Calloc(csound, size);
      p->Sdst->size = size;
    }
    else if (UNLIKELY(strlen(s) >=  p->Sdst->size)) {
      size_t len = strlen(s) + 1;
      char *temp = csound->ReAlloc(csound, p->Sdst->data, len);
      if (UNLIKELY(temp == NULL)) {
        /* ReAlloc failed, keep the original buffer and return error */
        return csound->InitError(csound, Str("getcfg: memory allocation failure\n"));
      }
      p->Sdst->data = temp;
      p->Sdst->size = len;
    }
    strcpy((char*) p->Sdst->data, s);
  }

  return OK;
}

enum {
  GETCFG_CMD_INVALID = -1,
  GETCFG_CMD_INPUT,
  GETCFG_CMD_OUTPUT,
  GETCFG_CMD_REALTIME,
  GETCFG_CMD_BEATMODE,
  GETCFG_CMD_OS,
  GETCFG_CMD_VERSION,
  GETCFG_CMD_APIVERSION,
  GETCFG_CMD_OUTPUTBUFFER,
  GETCFG_CMD_INPUTBUFFER
};

static int32_t getcfg_parse_command(const char *cmd)
{
  if (!strcmp(cmd, "input"))
    return GETCFG_CMD_INPUT;
  if (!strcmp(cmd, "output"))
    return GETCFG_CMD_OUTPUT;
  if (!strcmp(cmd, "realtime"))
    return GETCFG_CMD_REALTIME;
  if (!strcmp(cmd, "beatmode"))
    return GETCFG_CMD_BEATMODE;
  if (!strcmp(cmd, "os"))
    return GETCFG_CMD_OS;
  if (!strcmp(cmd, "version"))
    return GETCFG_CMD_VERSION;
  if (!strcmp(cmd, "apiversion"))
    return GETCFG_CMD_APIVERSION;
  if (!strcmp(cmd, "outputbuffer"))
    return GETCFG_CMD_OUTPUTBUFFER;
  if (!strcmp(cmd, "inputbuffer"))
    return GETCFG_CMD_INPUTBUFFER;
  return GETCFG_CMD_INVALID;
}

static int32_t getcfg_set_string(CSOUND *csound, STRINGDAT *dst, const char *s)
{
  size_t len = strlen(s);
  if (dst->data == NULL || dst->size <= len) {
    size_t size = len + 1;
    char *temp = csound->ReAlloc(csound, dst->data, size);
    if (UNLIKELY(temp == NULL)) {
      return csound->InitError(csound, Str("getcfg: memory allocation failure\n"));
    }
    dst->data = temp;
    dst->size = size;
  }
  memcpy(dst->data, s, len + 1);
  return OK;
}

int32_t getcfg_string_opcode(CSOUND *csound, GETCFG_S_OP *p)
{
  OPARMS *O = csound->oparms;
  const char *cmd = p->Scmd->data != NULL ? p->Scmd->data : "";
  const char *s = NULL;
  char buf[64];
  int32_t command = getcfg_parse_command(cmd);

  switch (command) {
  case GETCFG_CMD_INPUT:
    s = (O->sfread && !csound->initonly) ? O->infilename : NULL;
    break;
  case GETCFG_CMD_OUTPUT:
    s = (O->sfwrite && !csound->initonly) ? O->outfilename : NULL;
    break;
  case GETCFG_CMD_OS:
#ifdef LINUX
    s = "Linux";
#elif defined(WIN32)
    s = "Win32";
#elif defined(MACOSX)
    s = "MacOSX";
#else
    s = "unknown";
#endif
    break;
  case GETCFG_CMD_VERSION:
    snprintf(buf, sizeof(buf), "%d.%d.%d", CS_VERSION, CS_SUBVER,
             CS_PATCHLEVEL);
    s = buf;
    break;
  case GETCFG_CMD_APIVERSION:
    snprintf(buf, sizeof(buf), "%d.%d", CS_VERSION, CS_SUBVER);
    s = buf;
    break;
  case GETCFG_CMD_REALTIME:
  case GETCFG_CMD_BEATMODE:
  case GETCFG_CMD_OUTPUTBUFFER:
  case GETCFG_CMD_INPUTBUFFER:
    return csound->InitError(csound,
                             Str("getcfg: command '%s' requires an i output\n"),
                             cmd);
  default:
    return csound->InitError(csound, Str("getcfg: invalid command '%s'\n"),
                             cmd);
  }
  return getcfg_set_string(csound, p->Sdst, s != NULL ? s : "");
}

int32_t getcfg_int_opcode(CSOUND *csound, GETCFG_I_OP *p)
{
  OPARMS *O = csound->oparms;
  const char *cmd = p->Scmd->data != NULL ? p->Scmd->data : "";
  int32_t command = getcfg_parse_command(cmd);

  switch (command) {
  case GETCFG_CMD_REALTIME:
    *(p->idst) = (cs_float) (((O->sfread && !csound->initonly &&
                              check_rtaudio_name(O->infilename, NULL, 0) >= 0) ||
                             (O->sfwrite && !csound->initonly &&
                              check_rtaudio_name(O->outfilename, NULL, 1) >= 0))
                            ? FL(1.0) : FL(0.0));
    break;
  case GETCFG_CMD_BEATMODE:
    *(p->idst) = (cs_float) (O->Beatmode ? 1 : 0);
    break;
  case GETCFG_CMD_OUTPUTBUFFER:
  case GETCFG_CMD_INPUTBUFFER:
    if (!csound->io_initialised) {
      return csound->InitError(csound,
                               Str("getcfg: command '%s' requires audio I/O "
                                   "to be initialised\n"), cmd);
    }
    if (command == GETCFG_CMD_OUTPUTBUFFER)
      *(p->idst) = (cs_float) O->outbufsamps;
    else
      *(p->idst) = (cs_float) (O->inbufsamps *
                               (int32_t) sndfileSampleSize(FORMAT2SF(O->informat)));
    break;
  case GETCFG_CMD_INPUT:
  case GETCFG_CMD_OUTPUT:
  case GETCFG_CMD_OS:
  case GETCFG_CMD_VERSION:
  case GETCFG_CMD_APIVERSION:
    return csound->InitError(csound,
                             Str("getcfg: command '%s' requires an S output\n"),
                             cmd);
  default:
    return csound->InitError(csound, Str("getcfg: invalid command '%s'\n"),
                             cmd);
  }
  return OK;
}

/**
 * ipos    strindex    Sstr1, Sstr2
 * kpos    strindexk   Sstr1, Sstr2
 *
 * Return the position of the first occurrence of Sstr2 in Sstr1,
 * or -1 if not found. If Sstr2 is empty, 0 is returned.
 */

int32_t strindex_opcode(CSOUND *csound, STRINDEX_OP *p)
{
  const char  *s1 = (char*) p->Ssrc1->data;
  const char  *s2 = (char*) p->Ssrc2->data;
  const char  *match = strstr(s1, s2);

  (void) csound;
  *(p->ipos) = match != NULL ? (cs_float) (match - s1) : -FL(1.0);

  return OK;
}

/**
 * ipos    strrindex   Sstr1, Sstr2
 * kpos    strrindexk  Sstr1, Sstr2
 *
 * Return the position of the last occurrence of Sstr2 in Sstr1,
 * or -1 if not found. If Sstr2 is empty, the length of Sstr1 is
 * returned.
 */

int32_t strrindex_opcode(CSOUND *csound, STRINDEX_OP *p)
{
  const char  *s1 = (char*) p->Ssrc1->data;
  const char  *s2 = (char*) p->Ssrc2->data;
  size_t len1 = strlen(s1), len2 = strlen(s2);
  size_t pos;

  (void) csound;
  *(p->ipos) = -FL(1.0);
  if (len2 > len1)
    return OK;
  /* Visit every candidate from the right, including overlapping matches.
     An empty substring matches at the end of the source string. */
  pos = len1 - len2;
  do {
    if (memcmp(s1 + pos, s2, len2) == 0) {
      *(p->ipos) = (cs_float) pos;
      break;
    }
  } while (pos-- != 0);

  return OK;
}

#ifdef HAVE_CURL
int32_t str_from_url(CSOUND *csound, STRCPY_OP *p)
{
  char  *newVal = p->str->data;
  if (strstr(newVal, ":/")==NULL) return strcpy_opcode_S(csound, p);
  {
    CORFIL *mm = copy_url_corefile(csound, newVal,0);
    size_t len = corfile_length(mm);

    if (len >= p->r->size) {
      p->r->data = csound->ReAlloc(csound, p->r->data, len + 1);
      p->r->size = len + 1;
    }
    if (p->r->data != NULL)
      strcpy((char*) p->r->data, corfile_body(mm));

    return OK;
  }
}
#endif

#if !defined(HAVE_STRLCAT) && !defined(strlcat) && !defined(EMSCRIPTEN)
/* Direct from BSD sources */
/*
 * Copyright (c) 1998 Todd C. Miller <Todd.Miller@courtesan.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 */
size_t
strlcat(char *dst, const char *src, size_t siz)
{
  char *d = dst;
  const char *s = src;
  size_t n = siz;
  size_t dlen;

  /* Find the end of dst and adjust bytes left but don't go past end */
  while (n-- != 0 && *d != '\0')
    d++;
  dlen = d - dst;
  n = siz - dlen;

  if (n == 0)
    return (dlen + strlen(s));
  while (*s != '\0') {
    if (n != 1) {
      *d++ = *s;
      n--;
    }
    s++;
  }
  *d = '\0';

  return (dlen + (s - src));  /* count does not include NUL */
}
#endif

/* Modified from BSD sources for strlcpy */
/*
 * Copyright (c) 1998 Todd C. Miller <Todd.Miller@courtesan.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 */
/* modifed for speed -- JPff */
char *
strNcpy(char *dst, const char *src, size_t siz)
{
  char *d = dst;
  const char *s = src;
  size_t n = siz;

  /* Copy as many bytes as will fit or until NULL */
  if (n != 0) {
    while (--n != 0) {
      if ((*d++ = *s++) == '\0')
	break;
    }
  }

  /* Not enough room in dst, add NUL */
  if (n == 0) {
    if (siz != 0)
      *d = '\0';                /* NUL-terminate dst */

    //while (*s++) ;
  }
  return dst;        /* count does not include NUL */
}

/* Debugging opcode for testing runtime type identification */
int32_t print_type_opcode(CSOUND* csound, PRINT_TYPE_OP* p) {
  char *name = csoundFormatArgumentType(csound, p->inVar);
  csound->Message(csound, Str("Variable Type: %s\n"), name);
  csound->Free(csound, name);
  return OK;
}

 const char* csoundGetStringData(CSOUND *csound, STRINGDAT *sdata){
  return sdata->data;
}

 void csoundSetStringData(CSOUND *csound, STRINGDAT *sdata, const char *str){
  size_t bytes = strlen(str);
  if(sdata->size > bytes)
    strcpy(sdata->data, str);
  else {
    sdata->data = (char *) csound->ReAlloc(csound, (char *)
                                           sdata->data, bytes+1);
    ATOMIC_SET_SIZE(sdata->size, bytes + 1);
    strcpy(sdata->data, str);
  }
}
