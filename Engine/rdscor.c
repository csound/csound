/*
    rdscor.c:

    Copyright (C) 2011 John ffitch (after Barry Vercoe)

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

#include "csoundCore.h"         /*                  RDSCORSTR.C */
#include "corfile.h"
#include "udo.h"

/* Old single-string events sometimes leave scnt at zero. EVTBLK has
   no byte length, so the caller must supply a NUL for each string. */
int32_t evtblk_string_count(const EVTBLK *evt)
{
    if (evt == NULL || evt->strarg == NULL || evt->scnt < 0 ||
        evt->scnt > UINT16_MAX + 1)
      return 0;
    return evt->scnt == 0 ? 1 : evt->scnt;
}

size_t evtblk_strarg_size(const EVTBLK *evt)
{
    int32_t count = evtblk_string_count(evt);
    if (count == 0)
      return 0;
    const char *end = evt->strarg;
    while (count-- > 0)
      end += strlen(end) + 1;
    return (size_t)(end - evt->strarg);
}

int32_t pfield_string_index(cs_float code)
{
    if (!IsStringCode(code))
      return -1;
    int32_t index = csound_decode_sstrcod(code);
    /* IsStringCode alone also accepts other NaNs and, in float builds,
       infinity. C and C++ can give NAN opposite signs, so compare every
       bit except the sign. NaNs never compare equal as numbers. */
    cs_float encoded = csound_encode_sstrcod(index);
#ifdef USE_DOUBLE
    uint64_t actual_bits, encoded_bits;
    memcpy(&actual_bits, &code, sizeof(code));
    memcpy(&encoded_bits, &encoded, sizeof(encoded));
    return ((actual_bits ^ encoded_bits) &
            UINT64_C(0x7fffffffffffffff)) == 0 ? index : -1;
#else
    uint32_t actual_bits, encoded_bits;
    memcpy(&actual_bits, &code, sizeof(code));
    memcpy(&encoded_bits, &encoded, sizeof(encoded));
    return ((actual_bits ^ encoded_bits) &
            UINT32_C(0x7fffffff)) == 0 ? index : -1;
#endif
}

static char *lookup_string(char *text, int32_t count, cs_float code)
{
    int32_t index = pfield_string_index(code);
    if (text == NULL || index < 0 || index >= count)
      return NULL;
    while (index-- > 0)
      text += strlen(text) + 1;
    return text;
}

char* csoundGetArgString(CSOUND *csound, cs_float p)
{
    INSDS *ip = opcode_execution_instrument(csound);
    while (ip != NULL && ip->opcod_iobufs != NULL)
      ip = ((OPCOD_IOBUFS*)ip->opcod_iobufs)->parent_ip;
    return instance_string_arg(ip, pfield_string_index(p));
}

char* get_string_arg_from_evt(CSOUND *csound, cs_float p, const EVTBLK *evt)
{
    IGN(csound);
    return evt == NULL ? NULL :
      lookup_string(evt->strarg, evtblk_string_count(evt), p);
}


void set_evt_strarg(CSOUND *csound, EVTBLK *e, int32_t pcnt, const
                    char *str) {
  int32_t scnt = e->scnt;
  size_t strsiz = strlen(str) + 1;
  if (e->strarg == NULL) {
    e->strarg = csound->Malloc(csound, strsiz);
    memcpy(e->strarg, str, strsiz);
  }
  else {
    size_t offset = 0;
    int32_t i;
    /* String codes index a list of NUL-terminated strings. */
    for (i = 0; i < scnt; ++i)
      offset += strlen(e->strarg + offset) + 1;
    e->strarg = csound->ReAlloc(csound, e->strarg, offset + strsiz);
    memcpy(e->strarg + offset, str, strsiz);
  }

  e->p[pcnt] = csound_encode_sstrcod(scnt++); /* set as string with count */
  e->scnt = scnt;
}



static void dumpline(CSOUND *);

static void flushline(CSOUND *csound)   /* flush scorefile to next newline */
{
    int32_t     c;
    while ((c = corfile_getc(csound->scstr)) != EOF && c != '\0' && c != '\n')
        ;
}

static int32_t scanflt(CSOUND *csound, cs_float *pfld)
{   /* read a cs_float from scorefile; return 1 if OK, else 0 */
    int32_t     c;

    while ((c = corfile_getc(csound->scstr)) == ' ' ||
           c == '\t')  /* skip leading white space */
        ;
    if (UNLIKELY(c == ';')) {             /* Comments terminate line */
      flushline(csound);
      return 0;
    }
    if (c == '"') {                             /* if find a quoted string  */
      char *sstrp;
      int32_t n = csound->scnt;
      if ((sstrp = csound->sstrbuf) == NULL)
        sstrp = csound->sstrbuf = csound->Malloc(csound, csound->strsiz=SSTRSIZ);
      while (n--!=0) sstrp += strlen(sstrp)+1;
      n = (int32_t) (sstrp-csound->sstrbuf);
      if (n > csound->strsiz-10) {      /* an empty string grows it nowhere */
        csound->sstrbuf = csound->ReAlloc(csound, csound->sstrbuf,
                                          csound->strsiz+=SSTRSIZ);
        sstrp = csound->sstrbuf+n;
      }
      while ((c = corfile_getc(csound->scstr)) != '"' && c != EOF) {
        if (c=='\\') {
          c = corfile_getc(csound->scstr);
          if (UNLIKELY(c == EOF))
            break;
          switch (c) {
          case '"': c = '"'; break;
          case '\'': c = '\''; break;
          case '\\': c = '\\'; break;
          case 'a': c = '\a'; break;
          case 'b': c = '\b'; break;
          case 'f': c = '\f'; break;
          case 'n': c = '\n'; break;
          case 'r': c = '\r'; break;
          case 't': c = '\t'; break;
          case 'v': c = '\v'; break;
          }
        }
        *sstrp++ = c;
        n++;
        if (n > csound->strsiz-10) {
          csound->sstrbuf = csound->ReAlloc(csound, csound->sstrbuf,
                                            csound->strsiz+=SSTRSIZ);
          sstrp = csound->sstrbuf+n;
        }
      }
      if (UNLIKELY(c != '"')) {
        csound->ErrorMsg(csound, Str("ERROR: unterminated string in scoreline\n"));
        return(0);
      }
      *sstrp++ = '\0';
      *pfld = csound_encode_sstrcod(csound->scnt++); /* set as string with count */
      csound->sstrlen = (int32_t) (sstrp - csound->sstrbuf);  /*    & overall length  */
      //printf("csound->sstrlen = %d\n", csound->sstrlen);
      return(1);
    }
    if (UNLIKELY(c == EOF))
      return(0);
    if (UNLIKELY(!((c>='0' && c<='9') || c=='+' || c=='-' || c=='.'))) {
      corfile_ungetc(csound->scstr);
      csound->Message(csound,
                      Str("ERROR: illegal character %c(%.2x) in scoreline: "),
                      c, c);
      dumpline(csound);
      return(0);
    }
    corfile_ungetc(csound->scstr);
    {
      cs_float ans = corfile_get_flt(csound->scstr);
      *pfld = ans;
      //printf("%s(%d):%lf %lf\n", __FILE__, __LINE__, ans, *pfld);
    }
    return(1);
}

static void dumpline(CSOUND *csound)    /* print the line while flushing it */
{
    int32_t     c;
    while ((c = corfile_getc(csound->scstr)) != EOF && c != '\0' && c != '\n') {
      csound->Message(csound, "%c", c);
    }
    csound->Message(csound, Str("\n\tremainder of line flushed\n"));
}


/* Keep one buffer for the engine's working event. Threaded note init
   copies the p-fields into its own event before this buffer is reused. */
static size_t prepare_pfields(CSOUND *csound, EVTBLK *e, int32_t has_score)
{
  size_t capacity = has_score ? PMAX + 1U : 3U;
  if (e == &csound->evt) {
    if (e->p != NULL && csound->Free == csoundFree) {
      capacity = csound_allocated_bytes(e->p) / sizeof(cs_float);
      memset(e->p, 0, capacity * sizeof(cs_float));
      return capacity;
    }
    capacity = 16;
  }
  /* Other callers own each returned allocation. */
  e->p = csound->Calloc(csound, capacity * sizeof(cs_float));
  return capacity;
}

static cs_float *grow_pfields(CSOUND *csound, EVTBLK *e, const cs_float *field,
                              size_t *capacity)
{
  const size_t offset = (size_t)(field - e->p);
  size_t max_capacity = (size_t)INT32_MAX + 1;
  if (max_capacity > SIZE_MAX / sizeof(cs_float))
    max_capacity = SIZE_MAX / sizeof(cs_float);
  if (UNLIKELY(*capacity >= max_capacity)) {
    csound->Die(csound, Str("Out of Memory\n"));
    return NULL;
  }
  size_t next = *capacity <= max_capacity / 2 ? *capacity * 2 : max_capacity;
  cs_float *fields = csound->ReAlloc(csound, e->p, next * sizeof(cs_float));
  if (UNLIKELY(fields == NULL)) {
    csound->Die(csound, Str("Out of Memory\n"));
    return NULL;
  }
  memset(fields + *capacity, 0, (next - *capacity) * sizeof(cs_float));
  e->p = fields;
  *capacity = next;
  return fields + offset;
}

int32_t rdscor(CSOUND *csound, EVTBLK *e) /* read next score-line from scorefile */
/*  & maintain section warped status   */
{                                     /*      presumes good format if warped */
  cs_float   *pp, *plim;
  int32_t c;
  const int32_t has_score = csound->scstr != NULL &&
                            csound->scstr->body[0] != '\0';
  size_t capacity = prepare_pfields(csound, e, has_score);
  e->pinstance = NULL;
  e->strarg = NULL;
  e->scnt = 0;
  if (!has_score) {
    e->opcod = 'f';             /*     return an 'f 0 3600'    */
    e->p[1] = FL(0.0);
    e->p[2] = FL(INF);
    e->p2orig = FL(INF);
    e->pcnt = 2;

    return(1);
  }
  /* else read the real score */
  while ((c = corfile_getc(csound->scstr)) != '\0') {
    csound->scnt = 0;
    switch (c) {
    case ' ':
    case '\t':
    case '\n':
      continue;               /* skip leading white space */
    case ';':
      flushline(csound);
      continue;
    case 's':
    case 't':
    case 'y':
      csound->warped = 0;
      goto unwarped;
    case 'w':
      csound->warped = 1;     /* w statement is itself unwarped */
    unwarped:
      e->opcod = c;         /*  UNWARPED scorefile:         */
      pp = &e->p[0];
      plim = e->p + capacity - 1;
      while (1) {
        while ((c = corfile_getc(csound->scstr))==' ' ||
               c=='\t'); /* eat whitespace */
        if (c == ';') { flushline(csound); break; } /* comments? skip */
        if (c == '\n' || c == '\0' || c == EOF) break; /* newline? done */
        corfile_ungetc(csound->scstr);          /* pfld:  back up */
        if (!scanflt(csound, ++pp))  break;     /*   & read value */
        if (UNLIKELY(pp >= plim)) {
          pp = grow_pfields(csound, e, pp, &capacity);
          if (UNLIKELY(pp == NULL)) return 0;
          plim = e->p + capacity - 1;
        }
      }
      e->p2orig = e->p[2];                 /* now go count the pfields */
      e->p3orig = e->p[3];
      goto setp;
    case 'e':
      e->opcod = c;
      e->pcnt = 0;
      return(1);
    case EOF:                          /* necessary for cscoreGetEvent */
      return(0);
    default:                                /* WARPED scorefile:       */
      if (!csound->warped) goto unwarped;
      e->opcod = c;                                       /* opcod */
      pp = &e->p[0];
      plim = e->p + capacity - 1;
      if ((c = corfile_getc(csound->scstr)) != '\n' && c != EOF &&
          scanflt(csound, ++pp))         /* p1      */
        if ((c = corfile_getc(csound->scstr)) != '\n' && c != EOF &&
            scanflt(csound, &e->p2orig)) /* p2 orig */
          if ((c = corfile_getc(csound->scstr)) != '\n' && c != EOF &&
              scanflt(csound, ++pp))     /* p2 warp */
            if ((c = corfile_getc(csound->scstr)) != '\n' && c != EOF &&
                scanflt(csound, &e->p3orig)) /* p3  */
              if ((c = corfile_getc(csound->scstr)) != '\n' && c != EOF &&
                  scanflt(csound, ++pp)) /* p3 warp */
                while ((c = corfile_getc(csound->scstr)) != '\n' && c != EOF &&
                       scanflt(csound, ++pp)) { /* p4....  */
                  if(pp >= plim) {
                    pp = grow_pfields(csound, e, pp, &capacity);
                    if (UNLIKELY(pp == NULL)) return 0;
                    plim = e->p + capacity - 1;
                  }
                }
    setp:
      if (!csound->csoundIsScorePending_ && e->opcod == 'i') {
        /* FIXME: should pause and not mute */
        csound->sstrlen = 0;
        e->opcod = 'f'; e->p[1] = FL(0.0); e->pcnt = 2; e->scnt = 0;
        return 1;
      }
      e->pcnt = (int32_t) (pp - e->p);                   /* count the pfields */
      if (csound->sstrlen) {        /* if string arg present, save it */
        /* Like p[], the score reader's buffer can be reused once the
           queue or the note has copied it. Other callers take ownership. */
        e->strarg = csound->sstrbuf;
        if (e != &csound->evt)
          csound->sstrbuf = NULL;
        e->scnt = csound->scnt;
        csound->sstrlen = 0;
      }
      else { e->strarg = NULL; e->scnt = 0; } /* is this necessary?? */
      return 1;
    }
  }
  corfile_rm(csound, &(csound->scstr));
  return 0;
}
