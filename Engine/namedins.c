/*
    namedins.c:

    Copyright (C) 2002, 2005, 2006 Istvan Varga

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
#include "csound_data_structures_internal.h"
#include "namedins.h"
#include "csound_orc_semantics.h"
#include "opcode.h"
#include <ctype.h>

typedef struct named_instr_number {
  struct named_instr_number *next;
  int32_t number;
  char name[];
} NAMED_INSTR_NUMBER;

/* The compiler's hash table can rehash during a live edit. Render callers
   instead read immutable entries, retained until reset. A replacement keeps
   its number and does not allocate another entry. Fixed buckets never move. */
static NAMED_INSTR_NUMBER *published_number(NAMED_INSTR_NUMBER **bucket)
{
#if defined(MSVC)
  return (NAMED_INSTR_NUMBER *)InterlockedCompareExchangePointer(
      (void *volatile *)bucket, NULL, NULL);
#elif defined(HAVE_ATOMIC_BUILTIN)
  return __atomic_load_n(bucket, __ATOMIC_ACQUIRE);
#else
  return *bucket;
#endif
}

static void publish_number(NAMED_INSTR_NUMBER **bucket, NAMED_INSTR_NUMBER *entry)
{
#if defined(MSVC)
  InterlockedExchangePointer((void *volatile *)bucket, entry);
#elif defined(HAVE_ATOMIC_BUILTIN)
  __atomic_store_n(bucket, entry, __ATOMIC_RELEASE);
#else
  *bucket = entry;
#endif
}

static uint32_t number_bucket(const char *name, size_t length)
{
  uint32_t hash = 5381;
  for (size_t i = 0; i < length; i++)
    hash = hash * 33 + (unsigned char)name[i];
  return hash % 64;
}

/* Called only after successful publication, with the compiler/init lock held
   during playback. Readers need neither a mutex nor a retry on the audio path. */
void named_instr_publish_numbers(CSOUND *csound)
{
  ENGINE_STATE *state = &csound->engineState;
  CS_HASH_TABLE *names = state->instrumentNames;
  if (names == NULL) return;
  for (int32_t i = 0; i < names->table_size; i++) {
    for (CS_HASH_TABLE_ITEM *item = names->buckets[i]; item; item = item->next) {
      INSTRNAME *name = (INSTRNAME *)item->value;
      size_t length = strlen(name->name);
      NAMED_INSTR_NUMBER **bucket =
          &state->instrumentNumbers[number_bucket(name->name, length)];
      NAMED_INSTR_NUMBER *head = published_number(bucket), *entry = head;
      for (; entry != NULL; entry = entry->next) {
        if (strcmp(entry->name, name->name) == 0) break;
      }
      /* named_instr_alloc preserves the assigned number on replacement. */
      if (entry != NULL) continue;
      entry = csound->Malloc(csound, sizeof(*entry) + length + 1);
      entry->number = name->instno;
      memcpy(entry->name, name->name, length + 1);
      entry->next = head;
#ifdef CSOUND_WASI_REALTIME
      /* A later global-init error must not free a published lookup entry. */
      csoundWasiReleaseAllocation(csound, entry);
#endif
      publish_number(bucket, entry);
    }
  }
}

const char *named_instr_name(CSOUND *csound, int32_t number)
{
  ENGINE_STATE *state = &csound->engineState;
  if (!csound->realtime_locks_initialized)
    return state->instrumentNames == NULL ? "" :
      cs_inverse_hash_get(csound, state->instrumentNames, number);
  for (int32_t i = 0; i < 64; i++) {
    NAMED_INSTR_NUMBER *entry = published_number(&state->instrumentNumbers[i]);
    for (; entry != NULL; entry = entry->next) {
      if (entry->number == number) return entry->name;
    }
  }
  return "";
}

/* check if the string s is a valid instrument or opcode name */
/* return value is zero if the string is not a valid name */

int32_t check_instr_name(char *s)
{
    char    *c = s;

    if (UNLIKELY(!*c)) return 0;  /* empty */
    if (UNLIKELY(!isalpha(*c) &&
                 *c != '_')) return 0;    /* chk if 1st char is valid */
    while (*++c)
      if (UNLIKELY(!isalnum(*c) && *c != '_')) return 0;
    return 1;   /* no errors */
}


cs_float  named_instr_find_in_engine(CSOUND *csound, char *s,
                                  ENGINE_STATE *engineState) {

  INSTRNAME     *inm;
    int32_t ss = (*s=='-'?1:0);
    char *tt;
    if (!engineState->instrumentNames)
      return 0L;                              /* no named instruments defined */
    if ((tt=strchr(s, '.'))==NULL) {
      /* now find instrument */
      inm = cs_hash_table_get(csound, engineState->instrumentNames, s+ss);
      return (inm == NULL) ? 0L : (ss ? -inm->instno : inm->instno);
    }
    else {                     /* tagged instrument */
      char buff[MAXNAME], *name = buff;
      size_t len = (size_t) (tt-s-ss);
      cs_float frac;
      if (len >= sizeof(buff))
        name = csound->Malloc(csound, len + 1);
      memcpy(name, s+ss, len);
      name[len] = '\0';
      inm = cs_hash_table_get(csound, engineState->instrumentNames, name);
      if (name != buff)
        csound->Free(csound, name);
      frac = atof(tt);
      // printf("** fraction found %f\n", frac);
      return (inm == NULL) ? 0L : (ss ? -(inm->instno+frac) : inm->instno+frac);
    }
}
/* find the instrument number for the specified name */
/* return value is zero if none was found */

cs_float named_instr_find(CSOUND *csound, char *s)
{
  /* A later compile changes the name table, on any thread. Until the first
     one is done, which runs alone, the names are only there. */
  if (ATOMIC_GET(csound->firstCompileDone)) {
    int32_t negative = *s == '-';
    const char *name = s + negative;
    const char *tag = strchr(name, '.');
    size_t length = tag != NULL ? (size_t)(tag - name) : strlen(name);
    NAMED_INSTR_NUMBER *entry = published_number(
        &csound->engineState.instrumentNumbers[number_bucket(name, length)]);
    for (; entry != NULL; entry = entry->next) {
      if (strncmp(entry->name, name, length) == 0 && entry->name[length] == '\0') {
        cs_float number = entry->number + (tag != NULL ? atof(tag) : FL(0.0));
        return negative ? -number : number;
      }
    }
    return FL(0.0);
  }
  return named_instr_find_in_engine(csound, s, &csound->engineState);
}


/* convert opcode string argument to instrument number */
/* return value is -1 if the instrument cannot be found */
/* (in such cases, csoundInitError() is also called) */
int32 csoundStringArg2Insno(CSOUND *csound, void *p, int32_t is_string)
{
    int32    insno;

    if (is_string) {
      if (UNLIKELY(p == NULL))
        return NOT_AN_INSTRUMENT;
      if (UNLIKELY((insno = named_instr_find(csound, (char*) p)) <= 0)) {
        csound->Message(csound, Str("WARNING: instr %s not found\n"), (char*) p);
        return NOT_AN_INSTRUMENT;
      }
    }
    else {      /* numbered instrument */
      insno = (int32) *((cs_float*) p);
      if (UNLIKELY(insno < 1 || !instr_is_defined(csound, insno))) {
        csound->Warning(csound, Str("Cannot Find Instrument %d\n"), (int32_t) insno);
        return NOT_AN_INSTRUMENT;
      }
    }
    return insno;
}

/* same as strarg2insno, but runs at perf time, */
/* and does not support numbered instruments */
/* (used by opcodes like event or schedkwhen) */
int32 csoundStringArg2Insno_p(CSOUND *csound, char *s)
{
    int32    insno;

    if (UNLIKELY(s == NULL))
      return NOT_AN_INSTRUMENT;
    if (UNLIKELY(!(insno = named_instr_find(csound, s)))) {
      csound->ErrorMsg(csound, Str("instr %s not found"), s);
      return NOT_AN_INSTRUMENT;
    }
    return insno;
}

/* convert opcode string argument to instrument number */
/* (also allows user defined opcode names); if the integer */
/* argument is non-zero, only opcode names are searched */
/* return value is -1 if the instrument cannot be found */
/* (in such cases, csoundInitError() is also called) */
int32 string_arg_to_opcno(CSOUND *csound, void *p, int32_t is_string, int32_t force_opcode)
{
    int32    insno = 0;

    if (UNLIKELY(is_string && p == NULL))
      return NOT_AN_INSTRUMENT;
    if (!force_opcode) {        /* try instruments first, if enabled */
      if (is_string) {
        insno = named_instr_find(csound, (char*) p);
      }
      else {      /* numbered instrument */
        insno = (int32) *((cs_float*) p);
        if (UNLIKELY(insno < 1 || !instr_is_defined(csound, insno))) {
          csound->InitError(csound, Str("Cannot Find Instrument %d\n"), (int32_t) insno);
          return NOT_AN_INSTRUMENT;
        }
      }
    }
    if (!insno && is_string) {              /* if no instrument was found, */
      int32_t state = live_tables_lock(csound);
      OPCODINFO *inm = csound->opcodeInfo;  /* search for user opcode */
      live_tables_unlock(csound, state);
      while (inm && (inm->ip == NULL || sCmp(inm->name, (char*) p)))
        inm = inm->prv;
      if (inm) insno = (int32) inm->instno;
    }
    if (UNLIKELY(insno < 1)) {
      csound->InitError(csound,
                        Str("cannot find the specified instrument or opcode\n"));
      insno = NOT_AN_INSTRUMENT;
    }
    return insno;
}

/* create file name from opcode argument (string or cs_float)      */
/*   CSOUND *csound:                                            */
/*      pointer to Csound instance                              */
/*   char *s:                                                   */
/*      output buffer, should have enough space; if NULL, the   */
/*      required amount of memory is allocated and returned     */
/*   void *p:                                                   */
/*      opcode argument, is interpreted as char* or cs_float*,     */
/*      depending on the 'is_string' parameter                  */
/*   const char *baseName:                                      */
/*      name prefix to be used if the 'p' argument is cs_float,    */
/*      and it is neither SSTRCOD, nor a valid index to strset  */
/*      space.                                                  */
/*      For example, if "soundin." is passed as baseName, file  */
/*      names in the format "soundin.%d" will be generated.     */
/*      baseName may be an empty string, but should not be NULL */
/*   int32_t is_string:                                             */
/*      if non-zero, 'p' is interpreted as a char* pointer and  */
/*      is used as the file name. Otherwise, it is expected to  */
/*      point to a cs_float value, and the following are tried:    */
/*        1. if the value is SSTRCOD, the string argument of    */
/*           the current score event is used (string p-field)   */
/*        2. if the value, rounded to the nearest integer, is a */
/*           valid index to strset space, the strset string is  */
/*           used                                               */
/*        3. the file name is generated using baseName and the  */
/*           value rounded to the nearest integer, as described */
/*           above                                              */
/*   return value:                                              */
/*      pointer to the output string; if 's' is not NULL, it is */
/*      always the same as 's', otherwise it is allocated with  */
/*      csound->Malloc() and the caller is responsible for      */
/*      freeing the allocated memory with csound->Free() or     */
/*      csound->Free()                                          */

char *csoundStringArg2Name(CSOUND *csound, char *s, void *p, const char *baseName,
                                  int32_t is_string)
{
    if (is_string) {
      /* opcode string argument */
      if (p == NULL)
        p = (char *)"";
      if (s == NULL)
        s = csound->Malloc(csound, strlen((char*) p) + 1);
      strcpy(s, (char*) p);
    }
    else if (IsStringCode(*((cs_float*) p))) {
      /* p-field string, unquote and copy */
      const char *s2 = csoundGetArgString(csound, *((cs_float*)p));
      int32_t   i = 0;
      if (s2 == NULL)
        s2 = "";
      if (s == NULL)
        s = csound->Malloc(csound, strlen(s2) + 1);
      if (*s2 == '"')
        s2++;
      while (*s2 != '"' && *s2 != '\0')
        s[i++] = *(s2++);
      s[i] = '\0';
    }
    else {
      int32_t   i = (int32_t) ((cs_double) *((cs_float*) p)
                       + (*((cs_float*) p) >= FL(0.0) ? 0.5 : -0.5));
      if (i >= 0 && i <= (int32_t) csound->strsmax &&
          csound->strsets != NULL && csound->strsets[i] != NULL) {
        if (s == NULL)
          s = csound->Malloc(csound, strlen(csound->strsets[i]) + 1);
        strcpy(s, csound->strsets[i]);
      }
      else {
        int32_t n;
        if (s == NULL) {
          /* allocate +20 characters, assuming sizeof(int32_t) <= 8 */
          s = csound->Malloc(csound, n = (int32_t) strlen(baseName) + 21);
          snprintf(s, n, "%s%d", baseName, i);
        }
        else 
          /* need enough memory as per requirements set above */
          snprintf(s, strlen(baseName) + 21,
                      "%s%d", baseName, i); 
      }
    }
    return s;
}

/* API function for instrument numbers
 */
int32 csoundGetInstrNumber(CSOUND *csound, const char *str) {
  return csoundStringArg2Insno(csound, (void *) str, 1);
}

/* -------- IV - Jan 29 2005 -------- */


/**
 * Allocate nbytes bytes of memory that can be accessed later by calling
 * csoundQueryGlobalVariable() with the specified name; the space is
 * cleared to zero.
 * Returns CSOUND_SUCCESS on success, CSOUND_ERROR in case of invalid
 * parameters (zero nbytes, invalid or already used name), or
 * CSOUND_MEMORY if there is not enough memory.
 */
int32_t csoundCreateGlobalVariable(CSOUND *csound,
                                      const char *name, size_t nbytes)
{
    void* p;
    /* create new empty database if it does not exist yet */
    if (UNLIKELY(csound->namedGlobals == NULL)) {
      csound->namedGlobals = cs_hash_table_create(csound);
      if (UNLIKELY(csound->namedGlobals == NULL))
        return CSOUND_MEMORY;
    }
    /* check for valid parameters */
    if (UNLIKELY(name == NULL))
      return CSOUND_ERROR;
    if (UNLIKELY(name[0] == '\0'))
      return CSOUND_ERROR;
    if (UNLIKELY(nbytes < (size_t) 1 || nbytes >= (size_t) 0x7F000000L))
      return CSOUND_ERROR;

    if (cs_hash_table_get(csound, csound->namedGlobals, (char*)name) != NULL)
      return CSOUND_ERROR;

    p = csound->Calloc(csound, nbytes);
    if (UNLIKELY(p == NULL))
      return CSOUND_MEMORY;

    cs_hash_table_put(csound, csound->namedGlobals, (char*)name, p);
    return CSOUND_SUCCESS;
}

/**
 * Get pointer to space allocated with the name "name".
 * Returns NULL if the specified name is not defined.
 */
void *csoundQueryGlobalVariable(CSOUND *csound, const char *name)
{
    /* check if there is an actual database to search */
    if (csound->namedGlobals == NULL) return NULL;

    /* check for a valid name */
    if (UNLIKELY(name == NULL)) return NULL;
    if (UNLIKELY(name[0] == '\0')) return NULL;

    return cs_hash_table_get(csound, csound->namedGlobals, (char*) name);
}

/**
 * This function is the same as csoundQueryGlobalVariable(), except the
 * variable is assumed to exist and no error checking is done.
 * Faster, but may crash or return an invalid pointer if 'name' is
 * not defined.
 */
void *csoundQueryGlobalVariableNoCheck(CSOUND *csound, const char *name)
{
    return cs_hash_table_get(csound, csound->namedGlobals, (char*) name);
}

/**
 * Free memory allocated for "name" and remove "name" from the database.
 * Return value is CSOUND_SUCCESS on success, or CSOUND_ERROR if the name is
 * not defined.
 */
int32_t csoundDestroyGlobalVariable(CSOUND *csound, const char *name)
{
    if (UNLIKELY(csound == NULL || csound->namedGlobals == NULL || name == NULL))
      return CSOUND_ERROR;
    void *p = cs_hash_table_get(csound, csound->namedGlobals, (char*)name);
    if (UNLIKELY(p == NULL))
      return CSOUND_ERROR;

    cs_hash_table_remove_owned(csound, csound->namedGlobals, name);
    csound->Free(csound, p);

    return CSOUND_SUCCESS;
}

/**
 * Free entire global variable database. This function is for internal use
 * only (e.g. by RESET routines).
 */
void csoundDeleteAllGlobalVariables(CSOUND *csound)
{
    if (csound == NULL || csound->namedGlobals == NULL) return;

    cs_hash_table_mfree_complete(csound, csound->namedGlobals);
    csound->namedGlobals = NULL;
}
