/*
  midifile.c:

  Copyright (C) 2005 Istvan Varga, (C) 2025 Victor Lazzarini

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
#include "engine_clock.h"
#include "midifile.h"
#include <errno.h>

static const char *midiFile_ID = "MThd";
static const char *midiTrack_ID = "MTrk";

/* default tempo in beats per minute */
static const cs_double default_tempo = 120.0;

typedef struct tempoEvent_s {
  unsigned long   kcnt;               /* time (in ticks while reading     */
  /*   MIDI file, will be converted   */
  /*   to kperiods once file is read) */
  cs_double          tempoVal;           /* tempo value in beats per minute  */
} tempoEvent_t;

typedef struct midiEvent_s {
  unsigned long   kcnt;               /* time (in ticks while reading     */
  /*   MIDI file, will be converted   */
  /*   to kperiods once file is read) */
#if 0
  unsigned char   *data;              /* pointer to sysex or meta event   */
  /*   data (currently not used)      */
#endif
  unsigned char   st;                 /* status byte (0x80-0xFF)          */
  unsigned char   d1;                 /* data byte 1 (0x00-0x7F)          */
  unsigned char   d2;                 /* data byte 2 (0x00-0x7F)          */
} midiEvent_t;

typedef struct midifile_s {
  /* static file data, not changed at performance */
  char            *name;
  cs_double          timeCode;           /* > 0: ticks per beat              */
  /* < 0: ticks per second            */
  unsigned long   totalKcnt;          /* total duration of file           */
  /*   (in ticks while reading file,  */
  /*   converted to kperiods)         */
  int32_t             nEvents;            /* number of events                 */
  int32_t             maxEvents;          /* event array size                 */
  int32_t             nTempo;             /* number of tempo changes          */
  int32_t             maxTempo;           /* tempo change array size          */
  midiEvent_t     *eventList;         /* array of MIDI events             */
  tempoEvent_t    *tempoList;         /* array of tempo changes           */
  /* performance time state variables */
  cs_double          currentTempo;       /* current tempo in BPM             */
  int32_t             eventListIndex;     /* index of next MIDI event in list */
  int32_t             tempoListIndex;     /* index of next tempo change       */
  int32_t         mute;                /* mute flag      */
  int32_t         pause;               /* pause flag     */
  int32_t          id;                 /* item id in list */
  int32_t           port;              /* MIDI port (internal) */
  cs_double           temposcal;          /* tempo scaling */
  cs_double           counter;            /* playback counter */
  uint64_t         global_kcounter;    /* local reference to global kcounter */
  int32_t          loop;               /* loop flag */
  struct midifile_s    *nxt;
  cs_double        length;             /* duration in kperiods, unrounded */
  int32_t          rewound;            /* at its start: the first cycle it */
                                       /*   plays in reads its tick 0      */
  int32_t          opener;             /* who opened it (below)            */
} midifile_t;

/* Who opened a file: a note's init, which opens it again on another pass
   of the score; code outside one (the orchestra's header, code it runs, or
   code a host compiles), which a rewind does not run again; or -F. */
enum { OPENED_BY_A_NOTE, OPENED_BY_THE_HEADER, OPENED_BY_F };

#define MIDIFILE    (csound->midiGlobals->midiFileData)
#define MF(x)       (midifile->x)

static cs_double initial_tempo(const midifile_t *midifile)
{
  cs_double tempo = default_tempo;
  int32_t i = 0;

  while (i < midifile->nTempo && midifile->tempoList[i].kcnt == 0UL) {
    tempo = midifile->tempoList[i].tempoVal;
    i++;
  }

  return tempo;
}

static cs_double tempo_at_position(const midifile_t *midifile, cs_double position,
                                int32_t *tempoListIndex)
{
  cs_double tempo = initial_tempo(midifile);
  int32_t index = 0;

  while (index < midifile->nTempo &&
         (cs_double) midifile->tempoList[index].kcnt <= position) {
    tempo = midifile->tempoList[index].tempoVal;
    index++;
  }

  if (tempoListIndex != NULL)
    *tempoListIndex = index;

  return tempo;
}

static int32_t getCh(CSOUND *csound, FILE *f, int32_t *bytesLeft)
{
  int32_t c;

  if (f == NULL)
    return -1;
  c = getc(f);
  if (UNLIKELY(c == EOF)) {
    csound->Message(csound, Str(" *** unexpected end of MIDI file\n"));
    return -1;
  }
  if (bytesLeft != NULL) {
    if (UNLIKELY(--(*bytesLeft) < 0)) {
      csound->Message(csound, Str(" *** unexpected end of MIDI track\n"));
      return -1;
    }
  }
  return (c & 0xFF);
}

static int32_t getVLenData(CSOUND *csound, FILE *f, int32_t *bytesLeft)
{
  int32_t c, n, cnt;

  n = cnt = 0;
  do {
    if (UNLIKELY(++cnt > 4)) {
      csound->Message(csound,
                      Str(" *** invalid dynamic length data in MIDI file\n"));
      return -1;
    }
    c = getCh(csound, f, bytesLeft);
    if (c < 0)
      return -1;
    n = (n << 7) | (c & 0x7F);
  } while (c & 0x80);
  return n;
}

/* return the number of bytes to read for status byte 'c' */
/* return value is 0, 1, 2, or -1 in the case of an unknown */
/* or special message */

static int32_t msgDataBytes(int32_t c)
{
  switch (c & 0xF0) {
  case 0x80:        /* note off */
  case 0x90:        /* note on */
  case 0xA0:        /* polyphonic pressure */
  case 0xB0:        /* control change */
  case 0xE0:        /* pitch bend */
    return 2;
  case 0xC0:        /* program change */
  case 0xD0:        /* channel pressure */
    return 1;
  case 0xF0:
    switch (c) {
    case 0xF2:    /* song position */
      return 2;
    case 0xF1:    /* MTC quarter frame */
    case 0xF3:    /* song select */
      return 1;
    case 0xF0:    /* system exclusive */
    case 0xF7:    /* escape sequence */
    case 0xFF:    /* meta event */
    case 0xF4:    /* unknown */
    case 0xF5:    /* unknown */
    case 0xF9:    /* unknown */
    case 0xFD:    /* unknown */
      return -1;
    default:      /* tune request, real time system messages */
      return 0;
    }
  }
  /* anything else is unknown */
  return -1;
}

static int32_t alloc_event(CSOUND *csound, midifile_t *midifile,
                           unsigned long kcnt, const unsigned char *data,
                           int32_t st, int32_t d1, int32_t d2)
{
  midiEvent_t *tmp;
  IGN(data);
  /* expand array if necessary */
  if (MF(nEvents) >= MF(maxEvents)) {
    MF(maxEvents) += (MF(maxEvents) >> 3);
    MF(maxEvents) = (MF(maxEvents) + 64) & (~63);
    tmp = (midiEvent_t*) csound->ReAlloc(csound, MF(eventList),
                                         sizeof(midiEvent_t) * MF(maxEvents));
    MF(eventList) = tmp;
    tmp = &(MF(eventList)[MF(nEvents)]);
    memset(tmp, 0, sizeof(midiEvent_t) * (MF(maxEvents) - MF(nEvents)));
  }
  /* store new event */
  tmp = &(MF(eventList)[MF(nEvents)]);
  MF(nEvents)++;
  tmp->kcnt = kcnt;
  /* tmp->data = data; */        /* not used yet */
  tmp->st = (unsigned char) st;
  tmp->d1 = (unsigned char) d1;
  tmp->d2 = (unsigned char) d2;
  /* done */
  return 0;
}

static int32_t alloc_tempo(CSOUND *csound,
                           midifile_t *midifile,
                           unsigned long kcnt, cs_double tempoVal)
{
  tempoEvent_t *tmp;
  /* expand array if necessary */
  if (MF(nTempo) >= MF(maxTempo)) {
    MF(maxTempo) += (MF(maxTempo) >> 3);
    MF(maxTempo) = (MF(maxTempo) + 64) & (~63);
    tmp = (tempoEvent_t*) csound->ReAlloc(csound, MF(tempoList),
                                          sizeof(tempoEvent_t) * MF(maxTempo));
    MF(tempoList) = tmp;
    tmp = &(MF(tempoList)[MF(nTempo)]);
    memset(tmp, 0, sizeof(tempoEvent_t) * (MF(maxTempo) - MF(nTempo)));
  }
  /* store new event */
  tmp = &(MF(tempoList)[MF(nTempo)]);
  MF(nTempo)++;
  tmp->kcnt = kcnt; tmp->tempoVal = tempoVal;
  /* done */
  return 0;
}

static int32_t readEvent(CSOUND *csound, FILE *f,
                         midifile_t *midifile, int32_t *tlen,
                         unsigned long tickCnt, int32_t st, int32_t *saved_st);

static int32_t checkRealTimeEvent(CSOUND *csound, FILE *f, midifile_t *midifile,
                                  int32_t *tlen, unsigned long tickCnt,
                                  int32_t st, int32_t *saved_st)
{
  if (st & 0x80) {
    if (UNLIKELY(st < 0xF8 || st > 0xFE)) {
      csound->Message(csound, Str(" *** unexpected event 0x%02X\n"),
                      (uint32_t) st);
      return -1;
    }
    /* handle real time message (return code -2) */
    if (readEvent(csound, f, midifile, tlen, tickCnt, st, saved_st) != 0)
      return -1;
    return -2;
  }
  return st;
}

static int32_t readEvent(CSOUND *csound, FILE *f, midifile_t *midifile,
                         int32_t *tlen,unsigned long tickCnt,
                         int32_t st, int32_t *saved_st)
{
  int32_t i, c, d, cnt, dataBytes[2];

  cnt = dataBytes[0] = dataBytes[1] = 0;
  if (st < 0x80) {
    /* repeat previous status byte */
    dataBytes[cnt++] = st;
    st = *saved_st;
    if (UNLIKELY(st < 0x80)) {
      csound->Message(csound, Str(" *** invalid MIDI file data\n"));
      return -1;
    }
  }
  c = msgDataBytes(st);
  if (c >= 0) {
    if (c > 0) {
      /* save status byte for repeat */
      *saved_st = st;
    }
    while (cnt < c) {
      /* read data byte(s) */
      d = getCh(csound, f, tlen);
      if (d < 0 || *tlen < 0) return -1;
      d = checkRealTimeEvent(csound, f, midifile, tlen, tickCnt, d, saved_st);
      if (d == -2)    /* read real time event: continue with reading data */
        continue;
      if (d < 0) return -1;
      dataBytes[cnt++] = d;
    }
    return alloc_event(csound, midifile, tickCnt, NULL, st,
                       dataBytes[0], dataBytes[1]);
  }
  /* message is of unknown or special type */
  if (st == 0xF0) {
    /* system exclusive */
    i = getVLenData(csound, f, tlen);
    if (i < 0 || *tlen < 0) return -1;
    /* read message */
    while (--i >= 0) {
      d = getCh(csound, f, tlen);
      if (d < 0 || *tlen < 0) return -1;
      if (d == 0xF7) {        /* EOX */
        if (LIKELY(!i))
          return 0;           /* should be at end of message */
        csound->Message(csound, Str(" *** unexpected end of system "
                                    "exclusive message\n"));
        return -1;
      }
      d = checkRealTimeEvent(csound, f, midifile, tlen, tickCnt, d, saved_st);
      if (d == -2)            /* if read real time event, */
        i++;                  /* continue with reading message bytes */
      else if (UNLIKELY(d < 0))
        return -1;            /* error */
    }
    /* zero length or EOX not found */
    csound->Message(csound, Str(" *** invalid system exclusive "
                                "message in MIDI file\n"));
    return -1;
  }
  else if (st == 0xF7) {
    /* escape sequence: skip message */
    i = getVLenData(csound, f, tlen);         /* message length */
    if (i < 0 || *tlen < 0) return -1;
    while (--i >= 0) {
      c = getCh(csound, f, tlen);
      if (c < 0 || *tlen < 0) return -1;
    }
    return 0;
  }
  else if (st == 0xFF) {
    /* meta event */
    st = getCh(csound, f, tlen);              /* message type */
    if (st < 0 || *tlen < 0) return -1;
    i = getVLenData(csound, f, tlen);         /* message length */
    if (i < 0 || *tlen < 0) return -1;
    if (i > 0 &&
        ((st >= 1 && st <= 5 && (csound->oparms->msglevel & 7) == 7) ||
         (st == 3 && csound->oparms->msglevel != 0))) {
      /* print non-empty text meta events, depending on message level */
      switch (st) {
      case 0x01: csound->Message(csound, Str("  Message: ")); break;
      case 0x02: csound->Message(csound, Str("  Copyright info: ")); break;
      case 0x03: csound->Message(csound, Str("  Track name: ")); break;
      case 0x04: csound->Message(csound, Str("  Instrument name: ")); break;
      case 0x05: csound->Message(csound, Str("  Song lyric: ")); break;
      }
      while (--i >= 0) {
        c = getCh(csound, f, tlen);
        if (c < 0 || *tlen < 0) return -1;
        csound->Message(csound, "%c", c);
      }
      csound->Message(csound, "\n");
      return 0;
    }
    switch (st) {
    case 0x51:                        /* tempo change */
      d = 0;
      while (--i >= 0) {
        c = getCh(csound, f, tlen);
        if (c < 0 || *tlen < 0) return -1;
        d = (d << 8) | c;
      }
      if (UNLIKELY(d < 1)) {
        csound->Message(csound, Str(" *** invalid tempo\n"));
        return -1;
      }
      return alloc_tempo(csound, midifile, tickCnt, (60000000.0 / (cs_double) d));
    case 0x2F:                        /* end of track */
      if (UNLIKELY(i)) {
        csound->Message(csound, Str(" *** invalid end of track event\n"));
        return -1;
      }
      if (UNLIKELY(*tlen > 0)) {
        csound->Message(csound, Str(" *** trailing garbage at end of "
                                    "MIDI track\n"));
        return -1;
      }
      /* update file length info */
      if (tickCnt > MF(totalKcnt))
        MF(totalKcnt) = tickCnt;
      return 0;
    default:                          /* skip any other meta event */
      while (--i >= 0) {
        c = getCh(csound, f, tlen);
        if (c < 0 || *tlen < 0) return -1;
      }
      return 0;
    }
  }
  csound->Message(csound, Str(" *** unknown MIDI message: 0x%02X\n"),
                  (uint32_t) st);
  return -1;
}

static int32_t readTrack(CSOUND *csound, FILE *f, midifile_t *midifile)
{
  uint32_t    tickCnt;
  int32_t     i, c, tlen, st, saved_st;

  /* check for track header */
  for (i = 0; i < 4; i++) {
    c = getCh(csound, f, NULL);
    if (c < 0)
      return -1;
    if (UNLIKELY(c != (int32_t) midiTrack_ID[i])) {
      csound->Message(csound, Str(" *** invalid MIDI track header\n"));
      return -1;
    }
  }
  /* read track length */
  tlen = 0;
  for (i = 0; i < 4; i++) {
    c = getCh(csound, f, NULL);
    if (c < 0)
      return -1;
    tlen = (tlen << 8) | c;
  }
  /* read track data */
  tickCnt = 0UL;
  saved_st = -1;
  while (tlen > 0) {
    /* get delta time */
    c = getVLenData(csound, f, &tlen);
    if (c < 0 || tlen < 0)
      return -1;
    tickCnt += (unsigned long) c;
    /* get status byte */
    st = getCh(csound, f, &tlen);
    if (st < 0 || tlen < 0)
      return -1;
    /* process event */
    if (readEvent(csound, f, midifile, &tlen, tickCnt, st, &saved_st) != 0)
      return -1;
  }
  /* successfully read track */
  return 0;
}

/**
 * Sorts an array of midiEvent_t structures using merge sort algorithm
 * so that the order of events at the same time is preserved.
 * 'p' is the array to be sorted, and 'cnt' is the number of elements
 * (should be > 1). 'tmp' is temporary space of the same length as 'p'.
 */

static CS_NOINLINE void midiEvent_sort(midiEvent_t *p, midiEvent_t *tmp,
                                       size_t cnt)
{
  size_t  p1, p2, dstp;
  size_t  n = cnt >> 1;

  if (n > (size_t) 1)
    midiEvent_sort(p, tmp, n);
  if (cnt > (size_t) 2)
    midiEvent_sort(&(p[n]), tmp, cnt - n);
  dstp = (size_t) 0;
  p1 = (size_t) 0;
  p2 = n;
  do {
    size_t  srcp;
    if (p2 >= cnt || (p1 < n && p[p1].kcnt <= p[p2].kcnt))
      srcp = p1++;
    else
      srcp = p2++;
    tmp[dstp] = p[srcp];
  } while (++dstp < cnt);
  /* copy result back to original array */
  memcpy(p, tmp, cnt * sizeof(midiEvent_t));
}

/**
 * Sorts an array of tempoEvent_t structures using merge sort algorithm
 * so that the order of events at the same time is preserved.
 * 'p' is the array to be sorted, and 'cnt' is the number of elements
 * (should be > 1). 'tmp' is temporary space of the same length as 'p'.
 */

static CS_NOINLINE void tempoEvent_sort(tempoEvent_t *p, tempoEvent_t *tmp,
                                        size_t cnt)
{
  size_t  p1, p2, dstp;
  size_t  n = cnt >> 1;

  if (n > (size_t) 1)
    tempoEvent_sort(p, tmp, n);
  if (cnt > (size_t) 2)
    tempoEvent_sort(&(p[n]), tmp, cnt - n);
  dstp = (size_t) 0;
  p1 = (size_t) 0;
  p2 = n;
  do {
    size_t  srcp;
    if (p2 >= cnt || (p1 < n && p[p1].kcnt <= p[p2].kcnt))
      srcp = p1++;
    else
      srcp = p2++;
    tmp[dstp] = p[srcp];
  } while (++dstp < cnt);
  /* copy result back to original array */
  memcpy(p, tmp, cnt * sizeof(tempoEvent_t));
}

/* sort event lists by time and convert tick times to Csound k-periods */

static void sortEventLists(CSOUND *csound, midifile_t *midifile)
{
  cs_double        timeVal, tempoVal;
  unsigned long prvTicks, curTicks, tickEvent, tickTempo;
  int32_t           i, j;

  /* sort events by time in ascending order */
  if (MF(nEvents) > 1 || MF(nTempo) > 1) {
    void    *tmp;
    size_t  nbytes;
    nbytes = (size_t) MF(nEvents) * sizeof(midiEvent_t);
    if (((size_t) MF(nTempo) * sizeof(tempoEvent_t)) > nbytes)
      nbytes = (size_t) MF(nTempo) * sizeof(tempoEvent_t);
    tmp = csound->Malloc(csound, nbytes);
    if (MF(nEvents) > 1)
      midiEvent_sort(MF(eventList), (midiEvent_t *) tmp,
                     (size_t) MF(nEvents));
    if (MF(nTempo) > 1)
      tempoEvent_sort(MF(tempoList), (tempoEvent_t *) tmp,
                      (size_t) MF(nTempo));
    csound->Free(csound, tmp);
  }
  if (MF(timeCode) > 0.0) {
    /* tick values are in fractions of a beat */
    timeVal = 0.0;
    tempoVal = default_tempo;
    /* prvTicks = */ curTicks = 0UL;
    /* k-periods per tick */
    tempoVal = (cs_double) csound->ekr / (tempoVal * MF(timeCode) / 60.0);
    i = j = 0;
    while (i < MF(nEvents) || j < MF(nTempo)) {
      prvTicks = curTicks;
      tickEvent = tickTempo = 0UL;
      tickEvent--; tickTempo--;   /* will be max value for unsigned long */
      if (i < MF(nEvents)) tickEvent = MF(eventList)[i].kcnt;
      if (j < MF(nTempo)) tickTempo = MF(tempoList)[j].kcnt;
      if (tickEvent < tickTempo) {
        curTicks = tickEvent;
        timeVal += ((cs_double) ((long) (curTicks - prvTicks)) * tempoVal);
        MF(eventList)[i++].kcnt = (unsigned long) (timeVal + 0.5);
      }
      else {
        curTicks = tickTempo;
        timeVal += ((cs_double) ((long) (curTicks - prvTicks)) * tempoVal);
        tempoVal = MF(tempoList)[j].tempoVal;     /* new tempo */
        /* k-periods per tick */
        tempoVal = (cs_double) csound->ekr / (tempoVal * MF(timeCode) / 60.0);
        MF(tempoList)[j++].kcnt = (unsigned long) (timeVal + 0.5);
      }
    }
    /* calculate total file length in k-periods */
    timeVal += ((cs_double) ((long) (MF(totalKcnt) - curTicks)) * tempoVal);
    MF(length) = timeVal;
    MF(totalKcnt) = (unsigned long) (timeVal + 0.5);
  }
  else {
    /* simple case: time based tick values */
    tempoVal = -(MF(timeCode));
    /* k-periods per tick */
    tempoVal = (cs_double) csound->ekr / tempoVal;
    i = -1;
    while (++i < MF(nEvents)) {
      curTicks = MF(eventList)[i].kcnt;
      timeVal = (cs_double) curTicks * tempoVal;
      curTicks = (unsigned long) (timeVal + 0.5);
      MF(eventList)[i].kcnt = curTicks;
    }
    i = -1;
    while (++i < MF(nTempo)) {
      curTicks = MF(tempoList)[i].kcnt;
      timeVal = (cs_double) curTicks * tempoVal;
      curTicks = (unsigned long) (timeVal + 0.5);
      MF(tempoList)[i].kcnt = curTicks;
    }
    /* calculate total file length in k-periods */
    MF(length) = (cs_double) MF(totalKcnt) * tempoVal;
    MF(totalKcnt) = (unsigned long) (MF(length) + 0.5);
  }
}

/* remove specific midifile from list */
static int32_t midi_file_close(CSOUND *csound, midifile_t *p) {
  midifile_t *midifile = MIDIFILE, *prv = NULL;
  while(midifile != NULL && midifile != p) {
    prv = midifile;
    midifile = midifile->nxt;
  }
  if(midifile == NULL)
    return 0;
  if(prv == NULL) // top of the list
    MIDIFILE = midifile->nxt;
  else prv->nxt = midifile->nxt;// patch up the list
  // no data struct deletion - this is done by reset()
  return 0;
}

/* open MIDI file, add to list, read all tracks,
   and create event list */
static int32_t midi_file_open(CSOUND *csound, const char *name, uint8_t port,
                              int32_t opener)
{
  FILE    *f = NULL;
  void    *fd = NULL;
  char    *m;
  // ID 0 is reserved for -F midifile
  int32_t  midifile_id = csound->oparms->FMidiname ? 0 : 1;
  int32_t  i, c, hdrLen, fileFormat, nTracks, timeCode, saved_nEvents;
  int32_t  mute_track;
  midifile_t **top = (midifile_t **) &MIDIFILE, *midifile = NULL;

  while (*top != NULL) { /* navigate down the list */
    top = &((*top)->nxt);
    midifile_id++;
  }

  /* open file */
  if (UNLIKELY(name == NULL || name[0] == '\0'))
    return -1;
  if (strcmp(name, "stdin") == 0)
    f = stdin;
  else {
    fd = csound->FileOpen(csound, &f, CSFILE_STD, name, "rb",
                          "SFDIR;SSDIR;MFDIR", CSFTYPE_STD_MIDI, 0);
    if (UNLIKELY(fd == NULL)) {
      csound->ErrorMsg(csound, Str(" *** error opening MIDI file '%s': %s\n"),
                       name, strerror(errno));
      return -1;
    }
  }
  // if(csound->oparms->msglevel & 7)
    csound->Message(csound, Str("Reading MIDI file '%s'...\n"), name);
  /* check header */
  for (i = 0; i < 4; i++) {
    c = getCh(csound, f, NULL);
    if (UNLIKELY(c < 0)) goto err_return;
    if (UNLIKELY(c != (int32_t) midiFile_ID[i])) {
      csound->Message(csound, Str(" *** invalid MIDI file header\n"));
      goto err_return;
    }
  }
  /* header length: must be 6 bytes */
  hdrLen = 0;
  for (i = 0; i < 4; i++) {
    c = getCh(csound, f, NULL);
    if (UNLIKELY(c < 0)) goto err_return;
    hdrLen = (hdrLen << 8) | c;
  }
  if (UNLIKELY(hdrLen != 6)) {
    csound->Message(csound, Str(" *** invalid MIDI file header\n"));
    goto err_return;
  }
  /* file format (only 0 and 1 are supported) */
  fileFormat = 0;
  for (i = 0; i < 2; i++) {
    c = getCh(csound, f, NULL);
    if (UNLIKELY(c < 0)) goto err_return;
    fileFormat = (fileFormat << 8) | c;
  }
  if (UNLIKELY(fileFormat != 0 && fileFormat != 1)) {
    csound->Message(csound,
                    Str(" *** MIDI file format %d is not supported\n"),
                    fileFormat);
    goto err_return;
  }
  /* number of tracks */
  nTracks = 0;
  for (i = 0; i < 2; i++) {
    c = getCh(csound, f, NULL);
    if (UNLIKELY(c < 0)) goto err_return;
    nTracks = (nTracks << 8) | c;
  }
  if (UNLIKELY(nTracks < 1)) {
    csound->Message(csound, Str(" *** invalid number of tracks\n"));
    goto err_return;
  }
  if (UNLIKELY(nTracks > 1 && !fileFormat)) {
    if(csound->oparms->msglevel & 7)
      csound->Message(csound, Str("WARNING: format 0 MIDI file with "
                                  "multiple tracks\n"));
  }
  /* time code */
  timeCode = 0;
  for (i = 0; i < 2; i++) {
    c = getCh(csound, f, NULL);
    if (UNLIKELY(c < 0)) goto err_return;
    timeCode = (timeCode << 8) | c;
  }
  /* allocate structure */
  *top = (void*) csound->Calloc(csound, sizeof(midifile_t));
  midifile = *top;
  MF(name) = csoundStrdup(csound, name);
  MF(id) = midifile_id;
  MF(port) = port;
  // set all to pause except for -F file
  if(MF(id) == 0)
    MF(pause) = 0;
  else MF(pause) = 1;

  /* calculate ticks per second or beat based on time code */
  if (UNLIKELY(timeCode < 1 || (timeCode >= 0x8000 && (timeCode & 0xFF) == 0))){
    csound->Message(csound, Str(" *** invalid time code: %d\n"), timeCode);
    goto err_return;
  }
  if (timeCode < 0x8000)
    MF(timeCode) = (cs_double) timeCode;
  else {
    switch (timeCode & 0xFF00) {
    case 0xE800:
    case 0xE700:
    case 0xE200:
      MF(timeCode) = (cs_double) ((timeCode >> 8) - 256);
      break;
    case 0xE300:
      MF(timeCode) = -29.97;
      break;
    default:
      csound->Message(csound,
                      Str(" *** invalid time code: %d\n"), timeCode);
      goto err_return;
    }
    MF(timeCode) *= (cs_double) (timeCode & 0xFF);
  }
  /* initialise structure data */
  MF(totalKcnt) = 0;
  MF(nEvents) = 0; MF(maxEvents) = 0;
  MF(nTempo) = 0; MF(maxTempo) = 0;
  MF(eventList) = (midiEvent_t*) NULL;
  MF(tempoList) = (tempoEvent_t*) NULL;
  MF(currentTempo) = default_tempo;
  MF(temposcal) = 1.;
  MF(counter) = 0.;
  MF(loop) = 0;
  MF(eventListIndex) = 0;
  MF(tempoListIndex) = 0;
  MF(rewound) = 1;
  MF(opener) = opener;
  /* read all tracks */
  m = &(csound->midiGlobals->muteTrackList[0]);
  for (i = 0; i < nTracks; i++) {
    saved_nEvents = MF(nEvents);
    mute_track = 0;
    if (*m != '\0') {             /* is this track muted ? */
      if (*m == '1')
        mute_track = 1;
      else if (UNLIKELY(*m != '0')) {
        if(csound->oparms->msglevel & 7)
          csound->Message(csound, Str(" *** invalid mute track list format\n"));
        goto err_return;
      }
      m++;
    }
    if (!mute_track && (csound->oparms->msglevel & 7))
      csound->Message(csound, Str(" Track %2d\n"), i);
    else if(csound->oparms->msglevel & 7)
      csound->Message(csound, Str(" Track %2d is muted\n"), i);
    if (readTrack(csound, f, midifile) != 0)
      goto err_return;
    if (mute_track)                   /* if track is muted, discard any */
      MF(nEvents) = saved_nEvents;    /* non-tempo events read */
  }
  if (fd != NULL)
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
  /* prepare event and tempo list for reading */
  sortEventLists(csound, midifile);
  MF(currentTempo) = initial_tempo(midifile);
  /* successfully read MIDI file */
  csound->Message(csound, Str("done.\n"));
  /* always zero in case of -F */
  return midifile_id;

  /* in case of error: clean up and report error */
 err_return:
  if (fd != NULL)
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
  midi_file_close(csound, midifile);
  return -1;
}

int32_t csoundMIDIFileOpen(CSOUND *csound, const char *name) {
  int32_t res = midi_file_open(csound, name, 0, OPENED_BY_F);
  return  res >= 0 ? 0 : res;
}
/* read MIDI file event data at performace time */
static int32_t midi_file_read(CSOUND *csound, midifile_t *midifile,
                       unsigned char *buf, int32_t nBytes)
{
  midifile_t  *mf;
  int32_t     i, j, n, nRead, mapped;
  uint8_t     port;


  mf = midifile;
  if (mf == NULL)
    return 0;

  // paused - just return nothing, also if tempo is zero
  if(mf->pause) {
    return 0;
  }

  port = (uint8_t) mf->port;
  i = mf->eventListIndex;
  j = mf->tempoListIndex;
  if (i >= mf->nEvents && j >= mf->nTempo) {
    if(!mf->loop) {
    /* there are no more events, */
    if ((unsigned long) mf->counter >= mf->totalKcnt) {
      if(csound->oparms->msglevel & 7) {
        csound->Message(csound, Str("end of midi track in '%s'\n"),
                        mf->name);
        csound->Message(csound, Str("%d forced decays, %d extra noteoffs\n"),
                        csound->Mforcdecs, csound->Mxtroffs);
      }
      mf->pause = 1;
      if(mf->id == 0){ // -F midifile mark stop track but data is kept.
        csound->MTrkend = 1;
        if (csound->oparms->ringbell && !(csound->oparms->termifend))
          csound->Message(csound, "\a");
      }
    }
    return 0;
    } else if (mf->counter <= 0 || mf->counter < mf->length) {
      // not at its end yet, or looped already in this cycle, where it
      // would never run dry
      return 0;
    } else {
      // don't stop - loop
      j = mf->eventListIndex = 0;
      i = mf->tempoListIndex = 0;
      mf->currentTempo = initial_tempo(mf);
      /* the time past the end goes into the next pass: one pass a cycle
         at most, however far past it is */
      mf->counter = mf->length > 0 ? fmod(mf->counter, mf->length) : 0;
    }
  }
  /* otherwise read any events with time less than or equal to */
  /* current orchestra time */
  while (j < mf->nTempo &&
         mf->counter >=
         mf->tempoList[j].kcnt) {
    mf->currentTempo = mf->tempoList[j++].tempoVal;
  }
  mf->tempoListIndex = j;
  nRead = 0;
  while (i < mf->nEvents &&
         mf->counter >=
         mf->eventList[i].kcnt) {
    n = msgDataBytes((int32_t) mf->eventList[i].st) + 1;
    if (n < 1 || mf->mute) {
      // if track is muted, we skip events;
      // also if number of databytes is less than 1
      i++; continue;
    }
    /* a port byte follows a channel message's status alone: the parser
       takes none after a system message */
    mapped = port != 0 && mf->eventList[i].st < 0xF0;
    nBytes -= n + mapped;
    if (UNLIKELY(nBytes < 0)) {
      csound->Message(csound, Str(" *** buffer overflow while reading "
                                  "MIDI file events\n"));
      break;      /* return with whatever has been read so far */
    }
    nRead += n;
    *buf++ = mf->eventList[i].st;
    if (mapped)  {
      // optional port mapping offset
      *buf++ = (uint8_t) (0x80 | port);
      nRead++;
    }
    if (n > 1) *buf++ = mf->eventList[i].d1;
    if (n > 2) *buf++ = mf->eventList[i].d2;
    i++;
  }
  mf->eventListIndex = i;
  /* return the number of bytes read */
  return nRead;
}

/* Reading bytes can wait for asynchronous note init. File time must continue
   to follow orchestra cycles while those bytes remain buffered. */
void csoundMIDIFileAdvance(CSOUND *csound)
{
  midifile_t *midifile = MIDIFILE;
  while (midifile != NULL) {
    if (!midifile->pause) {
      /* A file at its start reads its tick 0 in the cycle it starts in,
         then moves on once a cycle (not <: a rewind sets Csound's count
         back). */
      if (midifile->rewound)
        midifile->rewound = 0;
      else if (midifile->global_kcounter != engine_global_kcounter(csound))
        midifile->counter += 1. / midifile->temposcal;
      midifile->global_kcounter = engine_global_kcounter(csound);
    }
    midifile = midifile->nxt;
  }
}

/* this reads all MIDI files in the list headed by MIDIFILE
 */
int32_t csoundMIDIFileRead(CSOUND *csound, unsigned char *buf,
                           int32_t nbytes) {
  midifile_t *midifile = MIDIFILE;
  int32_t n = 0;

  csoundMIDIFileAdvance(csound);
  while(midifile != NULL) {
    n += midi_file_read(csound, midifile, buf+n, nbytes-n);
    midifile = midifile->nxt;
  }
  return n;
}

/* destroy the whole MIDI file list */
int32_t csoundMIDIFileClose(CSOUND *csound)
{
  midifile_t *midifile = MIDIFILE, *p;
  while(midifile != NULL) {
    p = midifile;
    midifile = midifile->nxt;
    csound->Free(csound, p);
  }
  return 0;
}

/* midirecv.c, resets MIDI controllers on a channel */
void midi_ctl_reset(CSOUND *csound, int16 chan);

/* back to its start: its first event and tempo, its clock in step */
static void midi_file_to_start(midifile_t *mf)
{
  mf->counter = 0;
  mf->currentTempo = initial_tempo(mf);
  mf->eventListIndex = 0;
  mf->tempoListIndex = 0;
  mf->rewound = 1;
}

/* a file read since it was at its start, that played to its end, which
   paused it */
static int32_t midi_file_ended(const midifile_t *mf)
{
  return mf->pause && !mf->rewound && mf->eventListIndex >= mf->nEvents &&
    mf->tempoListIndex >= mf->nTempo &&
    (unsigned long) mf->counter >= mf->totalKcnt;
}

/* called by csoundRewindScore() to reset performance to time zero: the -F
   file, and the files the orchestra's header opened, go back to their
   start */
void midifile_rewind_score(CSOUND *csound)
{
  int32_t i, found = 0, rewound = 0;
  OPARMS *O = csound->oparms;
  midifile_t *midifile = (midifile_t *) MIDIFILE;

  for (; midifile != NULL; midifile = midifile->nxt) {
    if (!found && MF(opener) == OPENED_BY_F) {
      found = 1;
      MF(pause) = 0;                    /* -F: as opened, if it had ended */
    }
    else if (MF(opener) == OPENED_BY_A_NOTE)
      continue;           /* opened as the score played: it opens a copy */
                          /*   again, if it plays that note again        */
    else if (midi_file_ended(midifile))
      MF(pause) = 0;      /* the header's play again if they had ended;  */
                          /*   one it paused stays paused                 */
    rewound = 1;
    midi_file_to_start(midifile);
    /* reset controllers on the channels of its port */
    for (i = 0; i < MAXCHAN; i++)
      midi_ctl_reset(csound, (int16_t) (i + MAXCHAN * MF(port)));
  }
  if (rewound) {
    MGLOBAL *p = csound->midiGlobals;
    /* the files' bytes not yet parsed, and their event if one waits for a
       note's init, are from before the rewind: drop them */
    if (p->bufp > p->filep)
      csound->midi_event_pending = 0;
    p->endatp = p->bufp > p->filep ? p->bufp : p->filep;
  }
  if (found)
    csound->MTrkend = csound->Mxtroffs = csound->Mforcdecs = 0;
  else if (O->FMidiname != NULL) {
    csound->MTrkend = 0;
    if (UNLIKELY(csoundMIDIFileOpen(csound, O->FMidiname) != 0))
      csound->Die(csound, Str("Failed to load MIDI file.\n"));
    O->FMidiin = 1;
  }
}

/* ------------------------------------------------------------------------ */
// midifile opcodes
int32_t midi_file_opcode(CSOUND *csound, void *p) {
  MFILE *pp = (MFILE *) p;
  // non-op if triggered by midi
  if(GetEventType(&(pp->h)) == 0) {
    if (UNLIKELY(!(*pp->port >= 0 && *pp->port < MIDIMAXPORTS)))
      return csound->InitError(csound, Str("midifileopen: port out of range\n"));
    /* the orchestra's header, or code it runs, outside the init of a note
       the score or MIDI started (or compiled by one: compilestr), which
       opens its files again on another pass */
    *pp->res = midi_file_open(csound, pp->mfile->data, (uint8_t) *pp->port,
                              note_init_runs(csound) ? OPENED_BY_A_NOTE :
                              OPENED_BY_THE_HEADER);
  }
  return OK;
}

static midifile_t *find_midifile(CSOUND *csound, int32_t id) {
  midifile_t *midifile = (midifile_t *) MIDIFILE;
  while(midifile != NULL && MF(id) != id)
    midifile = midifile->nxt;
  return midifile;
}

void AllNotesOff(CSOUND *csound, MCHNBLK *chn);

int32_t midi_file_mute(CSOUND *csound, void *p) {
  MFILE *pp = (MFILE *) p;
  if(GetEventType(&(pp->h)) == 0) {
    midifile_t *mf = find_midifile(csound, (int32_t) *pp->res);
    if(mf) {
      mf->mute = mf->mute ? 0 : 1;
      if(mf->mute) {
        for(int i = 0; i < 16; i++)
          AllNotesOff(csound, csound->m_chnbp[i + MAXCHAN * mf->port]);
      }
    }
  }
  return OK;
}


int32_t midi_file_pause(CSOUND *csound, void *p) {
  MFILE *pp = (MFILE *) p;
  if(GetEventType(&(pp->h)) == 0) {
    midifile_t *mf = find_midifile(csound, (int32_t) *pp->res);
    if(mf && mf->pause == 0)  {
      mf->pause = 1;
      for(int i = 0; i < 16; i++)
        AllNotesOff(csound, csound->m_chnbp[i + MAXCHAN * mf->port]);
    }
  }
  return OK;
}

int32_t midi_file_play(CSOUND *csound, void *p) {
  MFILE *pp = (MFILE *) p;
  if(GetEventType(&(pp->h)) == 0) {
    if(pp->h.insdshead->m_chnbp == NULL) {
      midifile_t *mf = find_midifile(csound, (int32_t) *pp->res);
      if(mf && mf->pause) {
        mf->pause = 0;
      }
    }
  }
  return OK;
}

int32_t midi_file_rewind(CSOUND *csound, void *p) {
  MFILE *pp = (MFILE *) p;
  if(GetEventType(&(pp->h)) == 0) {
    midifile_t *mf = find_midifile(csound, (int32_t) *pp->res);
    if (mf == NULL)
      return OK;
    if(mf->pause == 0) { // if not paused ...
      for(int i = 0; i < 16; i++)
        AllNotesOff(csound, csound->m_chnbp[i + MAXCHAN * mf->port]);
    }
    midi_file_to_start(mf);
  }
  return OK;
}

int32_t midi_file_len(CSOUND *csound, void *p) {
  MFILE *pp = (MFILE *) p;
  int32_t num = (int32_t) *((cs_float *)pp->mfile);
  midifile_t *mf = find_midifile(csound, (int32_t) num);
  if(mf)  /* not rounded to k-periods: a looped file keeps to it */
    *pp->res = mf->length/csoundGetKr(csound);
  else *pp->res = 0.0;
  return OK;
}

/* miditempo opcode: returns the current tempo of a
   MIDI file or score */
int32_t midi_tempo_opcode(CSOUND *csound, MIDITEMPO *p)
{
  int32_t num = (int32_t) *p->num;
  midifile_t *mf = find_midifile(csound, num);
  if (mf == NULL)
    *(p->kResult) = FL(60.0) *csound->esr / (cs_float)(csound->ibeatTime);
  else
    *(p->kResult) = mf->currentTempo*(1./mf->temposcal);
  return OK;
}

int32_t midi_file_loop(CSOUND *csound, MIDITEMPO *p){
  find_midifile(csound, (int32_t) *p->num);
   midifile_t *mf = find_midifile(csound, (int32_t) *p->num);
  if(mf) {
    mf->loop = (int) *p->kResult;
  }
  return OK;
}

int32_t midi_set_tempo(CSOUND *csound, void *pp)
{
  MIDITEMPO *p = (MIDITEMPO *) pp;
  if(GetEventType(&(p->h)) == 0) {
    int32_t num = (int32_t) *p->num;
    midifile_t *mf = find_midifile(csound, num);
    if (mf != NULL) {
      if(*p->kResult > 0 )
        mf->temposcal = mf->currentTempo / *p->kResult;
      else if(*p->kResult < 0)
        mf->temposcal = -1. / *p->kResult;
    }
  }
  return OK;
}

int32_t midi_set_pos(CSOUND *csound, void *p) {
  MIDITEMPO *pp = (MIDITEMPO *) p;
  if(GetEventType(&(pp->h)) == 0) {
    int32_t i;
    midifile_t *mf = find_midifile(csound, (int32_t) *pp->num);
    if(mf) {
      cs_double posk;
      cs_float pos = *(pp->kResult);
      if(pos < 0.) pos = 0.;
      posk = pos*csoundGetKr(csound);
      if(mf->pause == 0) { // if not paused ...
      for(i = 0; i < 16; i++)
        AllNotesOff(csound, csound->m_chnbp[i + MAXCHAN * mf->port]);
      }
      // wind up/down event list indices
      for(i = 0; i < mf->nEvents; i++)
        if(mf->eventList[i].kcnt > posk) break;
      mf->eventListIndex = i;

      mf->currentTempo = tempo_at_position(mf, posk, &i);
      mf->tempoListIndex = i;
      mf->counter = posk;
      mf->rewound = 0;  /* posk is played: the next read moves on */
    }
  }
  return OK;
}

int32_t midi_get_pos(CSOUND *csound, void *p) {
  MIDITEMPO *pp = (MIDITEMPO *) p;
  midifile_t *mf = find_midifile(csound, (int32_t) *pp->num);
  if(mf) {
    *pp->kResult = mf->counter/csoundGetKr(csound);
  } else *pp->kResult = 0;
  return OK;
}


int32_t midi_file_get_number_events(CSOUND *csound, void *p) {
  MIDITEMPO *pp = (MIDITEMPO *) p;
  midifile_t *mf = find_midifile(csound, (int32_t) *pp->num);
  if(mf) {
    *pp->kResult = mf->nEvents;
  } else *pp->kResult = 0;
  return OK;
}

int32_t midi_file_get_event(CSOUND *csound, void *pp) {
  MIDIFEVT *p = (MIDIFEVT *) pp;
  midifile_t *mf = find_midifile(csound, (int32_t) *p->num);
  if(mf) {
    int32_t i = (int32_t) *p->kevt;
    if(i >= 0 && i < mf->nEvents) {
      *p->kstat = mf->eventList[i].st & 0xF0;
      *p->kchn = (mf->eventList[i].st & 0x0F) + 1 + MAXCHAN * mf->port;
      *p->kdat1 = mf->eventList[i].d1;
      *p->kdat2 = mf->eventList[i].d2;
      *p->ktime = mf->eventList[i].kcnt/csoundGetKr(csound);
      return OK;
    }
  }
  *p->kstat = *p->kchn = *p->kdat1 = *p->kdat2 = *p->ktime = 0.f;
  return OK;
}



int32_t midi_file_status(CSOUND *csound, MIDITEMPO *p){
  find_midifile(csound, (int32_t) *p->num);
   midifile_t *mf = find_midifile(csound, (int32_t) *p->num);
  if(mf) {
    *p->kResult = mf->pause == 1 ? 0 : 1;
  } else *p->kResult = 0;
  return OK;
}
