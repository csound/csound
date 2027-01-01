/*
  cs_internal.h: csound internal data structures

  Copyright (C) 1991-2024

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

#ifndef _CS_INTERNAL_H_
#define _CS_INTERNAL_H_
#ifdef __cplusplus
extern "C" {
#endif
#define EXTRA_TIME (1)

  typedef struct CSFILE_ {
    struct CSFILE_  *nxt;
    struct CSFILE_  *prv;
    struct CSFILE_  *retired_nxt;
    uint64_t io_pass;
    int32_t io_readers;
    int32_t retired;
    int32_t type;
    int32_t  fd;
    FILE *f;
    SNDFILE *sf;
    void *cb;
    int32_t async_flag;
    int32_t items;
    int32_t pos;
    cs_float *buf;
    int32_t bufsize;
    char fullName[1];
  } CSFILE;

  typedef struct orc_delimiter_scan {
    int32_t mode;
    int32_t rawDepth;
    int32_t macroStep;
    char previous;
    uint16_t condDepth;      /* #ifdef and #ifndef groups open */
    unsigned char resync;    /* a conditional directive line closes what a
                                string, comment or macro body left open */
    unsigned char lineStart; /* nothing but blanks so far on this line */
    unsigned char condMatch; /* where the look for such a line is */
    signed char condPending; /* its keyword's step, then what its directive
                                does to condDepth */
  } ORC_DELIMITER_SCAN;

  typedef struct CORFIL {
    char    *body;
    uint32_t     len;
    uint32_t     p;
  } CORFIL;

#define MARGS   (3)
#define MAX_INCLUDE_DEPTH 100

  typedef struct MACRO {          /* To store active macros */
    char          *name;        /* Use is by name */
    int32_t           acnt;         /* Count of arguments */
    char          *body;        /* The text of the macro */
    struct MACRO  *next;        /* Chain of active macros */
    int32_t           margs;        /* amount of space for args */
    char          *arg[MARGS];  /* With these arguments */
  } MACRO;

  typedef struct MACRON {
    int32_t             n;
    uint32_t    line;
    struct MACRO    *s;
    char            *path;
    int32_t             included;
  } MACRON;

  typedef struct in_stack_s {     /* Stack of active inputs */
    int16       is_marked_repeat;     /* 1 if this input created by 'n' stmnt */
    int16       args;                 /* Argument count for macro */
    MACRO       *mac;
    int32_t         line;
    int32       oposit;
  } IN_STACK;

  typedef struct marked_sections {
    char        *name;
    int32       posit;
    int32_t         line;
  } MARKED_SECTIONS;

  typedef struct namelst {
    char           *name;
    struct namelst *next;
  } NAMELST;

  typedef struct NAME__ {
    char          *namep;
    struct NAME__  *nxt;
    int32_t           type, count;
  } NAME;


  /* A message as midiin and its kin read it. The channel counts from 1,
     and port-mapped input takes it past 255. */
  typedef struct {
    unsigned char status, data1, data2;
    int16         chan;
  } MIDIMESSAGE;

  /* How far a MIDI source has got with its next message. A device and a MIDI
     file each have their own: either can stop in the middle of a message. */
  typedef struct {
    MEVENT  event;
    int32_t sexp;
    int16   datreq, datcnt;
  } MIDIPARSER;

  /* MIDI globals */

  typedef struct midiglobals {
    MEVENT  *Midevtblk;
    int32_t     MIDIoutDONE;
    int32_t     MIDIINbufIndex;
    MIDIMESSAGE MIDIINbuffer2[MIDIINBUFMAX];
    int32_t     (*MidiInOpenCallback)(CSOUND *, void **, const char *);
    int32_t     (*MidiReadCallback)(CSOUND *, void *, unsigned char *, int32_t);
    int32_t     (*MidiInCloseCallback)(CSOUND *, void *);
    int32_t     (*MidiOutOpenCallback)(CSOUND *, void **, const char *);
    int32_t     (*MidiWriteCallback)(CSOUND *, void *, const unsigned char *, int32_t);
    int32_t     (*MidiOutCloseCallback)(CSOUND *, void *);
    const char *(*MidiErrorStringCallback)(int32_t);
    void    *midiInUserData;
    void    *midiOutUserData;
    void    *midiFileData;
    void    *midiOutFileData;
    int32_t     rawControllerMode;
    char    muteTrackList[256];
    unsigned char mbuf[MBUFSIZ];
    unsigned char *bufp, *filep, *endatp;
    MIDIPARSER device, file;
    int32_t devbytes;     /* what the device has given this k-cycle */
  } MGLOBAL;

  typedef struct osc_mess {
    char *address;
    char *type;
    char *data;
    int32_t size;
    int32_t flag;
    struct osc_mess *nxt;
  } OSC_MESS;

/* Common numeric events fit here, including the unused p[0] element. */
#define RT_EVENT_INLINE_PFIELDS 8

  typedef struct eventnode {
    struct eventnode  *nxt;
    uint32     start_kcnt;
    EVTBLK            evt;
    uint64_t          turnoff_ticket;  /* a waiting turnoff's, see       */
    int32_t           turnoff_waiting; /*   alloc_queue_turnoff_waits()  */
    size_t            pfield_capacity;
    cs_float          pfields[RT_EVENT_INLINE_PFIELDS];
  } EVTNODE;

  typedef struct instance_output {
    struct instance_output *next;
    struct instance_output *handle_hash_next;
    struct instance_output *dest_hash_next;
    INSDS       *parent;
    INSTANCEREF *dest;
    volatile int32_t pending;
    volatile int32_t cancelled;
  } INSTANCE_OUTPUT;

  typedef struct {
    OPDS    h;
    cs_float   *ktempo, *istartempo;
    cs_float   prvtempo;
  } TEMPO;

  typedef struct names {
    char    *mac;
    struct names *next;
  } NAMES;

  typedef struct threadInfo {
    struct threadInfo *next;
    void * threadId;
  } THREADINFO;

#include "sort.h"
#include "text.h"
#include "prototyp.h"
#include "cwindow.h"
#include "filesys.h"
#include "environ.h"
#include "remote.h"

  /* Holds UDO information, when an instrument is
     defined as a UDO
  */
  typedef struct pbr_rewire_entry {
    size_t  opcode_mem_offset;
    int32_t arg_index;
    int32_t ar_index;
    char    *structPath;
  } PBR_REWIRE_ENTRY;

  typedef struct pbr_seed_entry {
    int32_t output_ar_index;   /* xout position to materialise */
    int32_t input_ar_index;    /* xin slot to seed from and write back to */
    int32_t work_ar_index;     /* canonical mutable output slot; duplicates share it */
    char    *input_struct_path;
  } PBR_SEED_ENTRY;

  typedef struct pbr_alias_entry {
    char    *name;             /* owned copy of the UDO-local variable name */
    int32_t ar_index;          /* slot in UOPCODE.ar holding caller storage */
  } PBR_ALIAS_ENTRY;

  typedef struct pbr_rewire_plan {
    int32_t init_count;
    int32_t perf_count;
    int32_t seed_count;
    int32_t alias_count;
    PBR_REWIRE_ENTRY *init_entries;
    PBR_REWIRE_ENTRY *perf_entries;
    PBR_SEED_ENTRY   *seed_entries;
    PBR_ALIAS_ENTRY  *aliases;
    unsigned char    *input_written;   /* per input: the body writes it */
  } PBR_REWIRE_PLAN;

  typedef struct opcodinfo {
    int32    instno;
    char    *name, *intypes, *outtypes;
    int16   inchns, outchns;
    bool newStyle;
    bool passByRef;
    CS_VAR_POOL* out_arg_pool;
    CS_VAR_POOL* in_arg_pool;
    struct instr *ip; /* NULL until the engine has it: set by a merge */
    int32_t recurse_depth;
    OENTRY *oentry;
    PBR_REWIRE_PLAN *pbr_plan;
    struct opcodinfo *prv;
    struct opcodinfo *latest; /* the newest in service with this signature */
    volatile long parse; /* the one that defined it */
    struct opcodinfo *newer; /* reverse traversal under the registry mutex */
    int32_t id; /* counts up along the list, and stays: instno can change */
  } OPCODINFO;


  /**
   * This struct will hold the current engine state after compilation
   */
  typedef struct engine_state {
    CS_VAR_POOL    *varPool;  /* global variable pool */
    CS_HASH_TABLE  *constantsPool;
    CS_HASH_TABLE  *stringPool;
    int32_t            maxopcno;
    INSTRTXT      **instrtxtp; /* instrument list      */
    INSTRTXT      instxtanchor;
    CS_HASH_TABLE *instrumentNames; /* instrument names */
    int32_t           maxinsno;
    OPCODINFO     *opcodeInfo;
    struct instrument_reference *instrumentRefs; /* pending merge publication */
    /* Fixed buckets of immutable name/number entries for render-side lookup. */
    struct named_instr_number *instrumentNumbers[64];
  } ENGINE_STATE;


  /**
   * plugin module info
   */
  typedef struct {
    char module[12];
    char type[12];
  } MODULE_INFO;

#define MAX_ALLOC_QUEUE 1024
#define ALLOC_DATA_SCORE_EVENT 0
#define ALLOC_DATA_MIDI_EVENT 1
#define ALLOC_DATA_INIT_PASS 2
#define ALLOC_DATA_REINIT_PASS 3
#define ALLOC_DATA_MERGE_STATE 4
  typedef struct _alloc_data_ {
    int32_t type;
    int32_t insno;
    EVTBLK blk;
    MCHNBLK *chn;
    union {
      MEVENT mep;
      struct {
        uint32_t offset;
        uint32_t no_end;
      } reinit_bounds;
    };
    INSDS *ip;
    OPDS *ids;
    ENGINE_STATE *engine_state;
    struct type_table *type_table;
    long rewinds;               /* score_rewinds when it was queued */
    uint64_t seq;               /* its place among those queued, from 1 */
    cs_float pfields[RT_EVENT_INLINE_PFIELDS];
  } ALLOC_DATA;

#define MAX_MESSAGE_STR 1024
#define MAX_MESSAGE_QUEUE 64
  typedef struct {
    int32_t attr;
    char str[MAX_MESSAGE_STR];
  } message_string_t;
  typedef struct _message_queue_t_ {
    volatile long published[MAX_MESSAGE_QUEUE];   /* the slot can be read */
    message_string_t messages[MAX_MESSAGE_QUEUE];
    void (*output)(CSOUND *, int32_t, const char *);
    void (*saved_string_callback)(CSOUND *, int32_t, const char *);
    void (*saved_callback)(CSOUND *, int32_t, const char *, va_list);
  } message_string_queue_t;

   struct sread__ {
      SRTBLK  *bp, *prvibp;           /* current srtblk,  prev w/same int(p1) */
      char    *sp, *nxp;              /* string pntrs into srtblk text        */
      int32_t  op;                     /* opcode of current event              */
      int32_t  warpin;                 /* input format sensor                  */
      int32_t  linpos;                 /* line position sensor                 */
      int32_t  lincnt;                 /* count of lines/section in scorefile  */
      cs_float   prvp2 /* = -FL(1.0) */;     /* Last event time                  */
      cs_float   clock_base /* = FL(0.0) */;
      cs_float   warp_factor /* = FL(1.0) */;
      char    *curmem;
      char    *memend;                /* end of cur memblk                    */
      void    *prs;                   /* the preprocessor's PRS_PARM, while
                                         it reads                             */
      int32_t  last_name /* = -1 */;
      IN_STACK *inputs, *str;
      int32_t  input_size, input_cnt;
      int32_t  unused_int3;
      int32_t  unused_int2;
      int32_t  linepos;                /* unused: a place is counted in the text */
      MARKED_SECTIONS unused_names[30]; /* kept for the layout: the marks
                                           are CSOUND's marked_sections       */
      char    unused_char0[RPTDEPTH][NAMELEN];
      int32_t unused_int4[RPTDEPTH];
      int32   unused_int7[RPTDEPTH];
      int32_t  unused_int5;
      MACRO   *unused_ptr0[RPTDEPTH];
      int32_t  unused_int6;
      /* Variable for repeat sections */
      char    unused_char1[NAMELEN];
      int32_t unused_int8;
      int32   unused_int9;
      int32_t unused_intA;
      CORFIL  *sorted;                /* scsortstr's output, until returned   */
      int32_t  nocarry;
   };

   struct onefileStatics__ {
      NAMELST *toremove;
      char    *orcname;
      char    *sconame;
      char    *midname;
      int32_t     midiSet;
      int32_t     csdlinecount;
   };

   struct lineventStatics__ {
      char    *Linep, *Linebufend;
      int32_t   stdmode;
      EVTBLK    prve;
      char      *Linebuf;
      int32_t   linebufsiz;
      char      *orchestra, *orchestrab;
      int32_t   oflag;
      cs_float     *pfields;
     int32_t   msize;
   };

   struct musmonStatics__ {
      int32   srngcnt[MAXCHNLS], orngcnt[MAXCHNLS];
      int16   srngflg;
      int16   sectno;
      int32_t     lplayed;
      int32_t     segamps, sormsg;
      int32_t     score_segment_polling;
   };

   struct libsndStatics__ {
      void       *outfile;
      void       *infile;
      char       *sfoutname;           /* soundout filename            */
      cs_float      *inbuf;
      cs_float      *outbuf;              /* contin sndio buffers         */
      cs_float      *outbufp;             /* cs_float pntr                   */
      uint32     inbufrem;
      uint32     outbufrem;            /* in monosamps                 */
                                          /* (see openin, iotranset)      */
      uint32_t inbufsiz,  outbufsiz; /* alloc in sfopenin/out        */
      int32_t isfopen;              /* (real set in sfopenin)       */
      int32_t osfopen;              /* (real set in sfopenout)      */
      int32_t pipdevin, pipdevout;  /* 0: file, 1: pipe, 2: rtaudio */
      uint32  nframes               /* = 1UL */;
      FILE    *pin, *pout;
      int32_t dither;
      uint32_t outputFadeFrames;
      uint32_t outputFadePos;
   };

  typedef struct evt_cb_func {
  void    (*func)(CSOUND *, void *);
  void    *userData;
  struct evt_cb_func  *nxt;
} EVT_CB_FUNC;

  /* Internal-only helper: returns non-zero when 'thread' is the thread handle
     returned by csoundCreateThread() for the calling thread.

     NOTE: this is internal because there is currently no public API to compare
     thread identities. csoundGetCurrentThreadId() returns a freshly allocated
     id that the caller must free and that cannot be compared with '==', and
     csoundCreateThread() returns an opaque handle whose layout is platform
     specific. Should a public API for this be added later, this function can
     be promoted. */
  int32_t csoundIsCurrentThread(void *thread);

#ifdef CSOUND_WASI_REALTIME
  /* Set by the WASI pthread entry wrapper, before calling engine code. */
  int32_t csoundWasiIsWorkerThread(void);

  /* A compiler worker may recover parser errors only on its own stack.
     Merge/global init disables this target before taking engine locks. */
  typedef struct {
    CSOUND *csound;
    jmp_buf target;
    int32_t enabled;
    struct opcode_execution_s *execution;
  } CSOUND_WASI_COMPILE_JUMP;
  CSOUND_WASI_COMPILE_JUMP *csoundWasiCompileJumpContext(CSOUND *csound);
  CSOUND_WASI_COMPILE_JUMP *csoundWasiSwapCompileJumpContext(
      CSOUND_WASI_COMPILE_JUMP *context);
  /* Only explicitly owned parser storage belongs to this thread-local scope.
     Engine definitions and concurrent render allocations never enter it. */
  typedef struct {
    CSOUND *csound;
    void *allocations;
  } CSOUND_WASI_ALLOC_SCOPE;
  CSOUND_WASI_ALLOC_SCOPE *csoundWasiSwapAllocScope(
      CSOUND_WASI_ALLOC_SCOPE *scope);
  int32_t csoundWasiHasAllocScope(CSOUND *csound);
  void *csoundWasiOwnAllocation(CSOUND *csound, void *ptr,
                              void (*dispose)(CSOUND *, void *));
  void csoundWasiReleaseAllocation(CSOUND *csound, void *ptr);
  void csoundWasiTransferAllocScope(CSOUND_WASI_ALLOC_SCOPE *source,
                                   CSOUND_WASI_ALLOC_SCOPE *destination);
  void csoundWasiFinishAllocScope(CSOUND_WASI_ALLOC_SCOPE *scope,
                                 int32_t discard);
#ifdef CSOUND_WASI_BROWSER
  void csoundRealtimeApiStopWasi(CSOUND *csound);
#endif
#endif


#ifdef __cplusplus
}
#endif /*  __cplusplus */

#endif // _CS_INTERNAL
