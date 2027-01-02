/*
  jit.h: experimental JIT compiler for UDOs and instruments
  (USE_JIT).
  Design: docs/jit-compiler.md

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

#ifndef JIT_H
#define JIT_H

#include "csoundCore.h"
#include "csound_orc_semantics.h"
#include "csound_orc_compile.h"
#include "engine_clock.h"
#include "udo.h"
#include <stddef.h>

/* Values of JIT_STATE.mode. */
enum {
  JIT_OFF = 0,
  JIT_ON = 1,
  JIT_NO_MEMORY = 2 /* tests: executable memory cannot be had */
};

/* How many places outside the instance one piece of code can use, and how many
   counters it can have. */
enum { JIT_MAX_BASES = 48 };
/* How many bodies can be inside each other, counting that of the caller. */
enum { JIT_MAX_DEPTH = 8 };

/* What compiled code needs from one run. Its layout is known to that code. */
typedef struct {
  CSOUND *csound;
  UOPCODE *udo;        /* NULL for an instrument */
  INSDS *ip;
  cs_float *lclbas;
  int32_t error;       /* what the failing opcode returned */
  /* JIT_SAMPLE_LOOP */
  cs_float **ar;       /* the caller's arguments */
  uint64_t sample;     /* in: the first to run. out: the last one started */
  uint64_t end;        /* must be above sample */
  uint64_t spinStep;   /* bytes of spin in one sample */
  /* JIT_ANY_BLOCK: the active part of the block, in bytes */
  uint64_t firstByte;
  uint64_t endByte;
  uint64_t blockBytes;
  uint64_t edges;      /* not 0 if part of the block is inactive */
  /* For code with inlined UDOs that call opcodes. Only call is always set. */
  const struct jit_code *code;
  OPCODE_EXECUTION *execution; /* the current one */
  int32_t depth;       /* how many scopes are in use */
  int64_t call;        /* the JIT_BASE of the innermost of them that is running,
                          or 0. Not 0 on return if the code left it. */
  /* For code with inlined UDOs, by JIT_BASE from 1 on. The first is lclbas.
     These and the counts are only set as far as the code needs them. */
  char *bases[JIT_MAX_BASES + 1];
  cs_float counts[JIT_MAX_BASES];
  /* Of the bodies that are running, each around the next, as the interpreter has
     them. What an opcode does to a note depends on being inside that note. */
  OPCODE_EXECUTION scopes[JIT_MAX_DEPTH - 1];
} JIT_FRAME;

enum {
  JIT_DONE = 0,
  /* An opcode moved ip->pds or stopped the instance. The interpreter must
     finish this cycle, from ip->pds->nxtp on. */
  JIT_RESUME = 1,
  JIT_ERROR = 2 /* an opcode failed, which ends this cycle's chain */
};
typedef int32_t (*JIT_FN)(JIT_FRAME *frame);
/* The same samples of several calls, each with a frame. */
typedef void (*JIT_VOICES_FN)(JIT_FRAME *frames);
/* There is code for 2, 4 and 8 voices. */
enum { JIT_VOICE_SIZES = 3, JIT_MOST_LANES = 8 };
/* How many notes one group can have. */
enum { JIT_MAX_VOICES = 64 };

/* What a piece of code runs. */
enum {
  /* Every sample of the caller's block, for setksmps 1. For a UDO it also
     reads the caller's inputs and writes its audio outputs. */
  JIT_SAMPLE_LOOP,
  /* The opcode chain once, for a block of one sample. */
  JIT_ONE_SAMPLE,
  /* The opcode chain once, for a block of any size. */
  JIT_ANY_BLOCK,
  JIT_SHAPES
};

/* An argument pointer in an opcode struct that the code relies on. */
typedef struct {
  int32_t slot;    /* offset of the pointer from lclbas, in bytes */
  int32_t offset;  /* the pointer must be lclbas plus this, unless it is -1 */
  int32_t leader;  /* the binding it must equal, which can be itself */
  int32_t written; /* the code writes through it */
  /* In code with inlined UDOs, the places that these offsets count from */
  int32_t slotBase, base;
} JIT_BINDING;

/* A place that code with inlined UDOs finds its variables from. */
typedef enum {
  JIT_BASE_CALL,    /* lclbas of the UDO called by the opcode at offset */
  JIT_BASE_POINTER, /* where the pointer at offset leads */
  JIT_BASE_OFFSET,  /* that offset itself, for what is far away */
  JIT_BASE_COUNTS   /* the frame's counts */
} JIT_BASE_KIND;

typedef struct {
  JIT_BASE_KIND kind;
  int32_t from, offset; /* offset bytes from an earlier base, or from lclbas */
  /* For a call: */
  uint64_t serial;     /* of the code of its body */
  int32_t byReference; /* how the UDO must be called */
  int32_t copiesInputs; /* and a by-reference call must copy some, or none */
  int32_t counter;     /* what counts the runs, or -1 if each run of the code
                          runs it */
  int32_t enters;      /* it calls opcodes, so its clock runs as it does */
  int32_t gives;       /* as in the template of the body, when it was compiled */
} JIT_BASE;

typedef struct jit_code {
  JIT_FN fn;         /* NULL if this shape was not compiled */
  int32_t loop;      /* it is a JIT_SAMPLE_LOOP */
  int32_t calls;     /* it calls opcodes */
  int32_t instructions; /* in fn */
  int32_t work;      /* how many of its ops are arithmetic */
  int32_t arrays;    /* it has ops that can fail, as array ops can */
  int32_t bindingCount;
  JIT_BINDING *bindings;
  /* For a loop, unless its body needs one voice at a time */
  JIT_VOICES_FN voices[JIT_VOICE_SIZES];
  /* The same with the bodies of UDOs in place of calls to them, or NULL. It can
     only run where jit_inlined says so. */
  struct jit_code *inlined;
  int32_t baseCount, counterCount;
  JIT_BASE *bases;
  int32_t reaches;   /* an inlined UDO can call an opcode */
  /* This inlined code is not to be used any more. A merge can set it while the
     performance looks. */
  volatile int32_t retired;
} JIT_CODE;

/* A part of an instrument that notes run one after another, and then a UDO
   call that they run together. */
typedef struct {
  JIT_CODE code;    /* its fn is NULL if there is nothing to do */
  int32_t call;     /* offset of the opcode from lclbas in bytes, or -1 */
} JIT_STEP;

/* Why a note ran by itself. */
enum {
  JIT_ALONE_ALWAYS,  /* see JIT_COUNTS.why */
  JIT_ALONE_SINGLE,  /* no other note could join it */
  JIT_ALONE_KSMPS,   /* its block size is not the global one, or that is 1 */
  JIT_ALONE_REDEFINED, /* a UDO is not the one its code was made for */
  JIT_ALONE_REASONS
};

/* With --verbose=0x200, how the notes of one instrument ran. A note counts
   once for each control period. The counts start again when printed. */
typedef struct jit_counts {
  struct jit_counts *next;
  const INSTRTXT *instr; /* NULL once that is freed */
  char name[128];
  char code[256];   /* why there is no code that others could share */
  char why[1024];   /* for an instrument: what keeps calls from being shared */
  uint64_t together;
  uint64_t alone[JIT_ALONE_REASONS];
  uint64_t beside; /* alone, but next to another note of the instrument */
  /* of the UDO calls in notes that ran together, those that ran by 1, 2, 4
     and 8 */
  uint64_t calls[JIT_VOICE_SIZES + 1];
} JIT_COUNTS;

enum { JIT_LOCAL_INLINED = 2 };

/* Code for the template of one UDO or instrument, see jit_of. */
typedef struct jit_template {
  struct jit_template *next; /* all that the engine has */
  INSTRTXT *instr;
  uint64_t serial;   /* no other template of the engine has had it */
  int32_t poolSize;
  /* Which of its opcodes the code performs, one for each up to endin or endop.
     A merge can change the rate of a UDO that the template calls, so an instance
     can only run the code if it has linked the same ones: see jit_link. */
  int32_t opcodeCount;
  uint8_t *performs;
  JIT_CODE shapes[JIT_SHAPES];
  void *code;
  size_t codeSize;   /* bytes mapped */
  int32_t planned;   /* inlining has been tried */
  int32_t gives;     /* for a UDO: a call by copy can hand on its outputs in the
                        init pass, as the last note with its instance left
                        them. So all code for it has to leave them in memory. */
  void *inlinedCode;
  size_t inlinedSize;
  JIT_COUNTS *counts; /* NULL unless notes are counted */
  /* For a UDO: it touches nothing outside its instance. If this is
     JIT_LOCAL_INLINED, that holds while its inlined code can run. */
  int32_t local;
  /* For an instrument whose notes can run together, see jit_voices.c */
  int32_t stepCount;
  JIT_STEP *steps;
  int32_t localCallCount;
  int32_t *localCalls; /* offsets of the UDO calls, which must be local */
  void *stepMemory;
  size_t stepMemorySize;
} JIT_TEMPLATE;

/* What makes an opcode one of Csound's own, whatever its name. */
typedef struct {
  SUBR init, perf;
} JIT_BUILTIN;

struct jit_ahead; /* see jit_compile_ahead */

/* The "__jit" engine variable. */
typedef struct {
  int32_t mode;
  int32_t inlining; /* --enable-jit-udo-inline */
  int32_t alwaysTogether; /* for tests: run notes together even if it is slower */
  uint64_t templates; /* how many there have been */
  uint64_t adopted;   /* how often the merge used what was compiled before it,
                         also where that is no code */
  JIT_TEMPLATE *all;
  JIT_BUILTIN *builtins; /* those that the compiler knows by name, sorted */
  size_t builtinCount;
  JIT_COUNTS *counts;
  struct jit_ahead *ahead; /* all that wait for a merge */
  /* For the lists of templates and of those that wait: threads can compile side
     by side, and one can remove an instrument while another merges. */
  spin_lock_t lock;
} JIT_STATE;

/* Create the engine variable. Call when all of Csound's own opcodes have been
   registered, and before a plugin or a host can add any. */
void jit_create(CSOUND *csound);

/* The code of a template, or NULL. All templates but the anchor of their list
   are a COMPILED_INSTR, which plugins do not see. */
static inline JIT_TEMPLATE *jit_of(const INSTRTXT *instr) {
  return (JIT_TEMPLATE *)LOAD_LINK(((const COMPILED_INSTR *)instr)->jit);
}

/* The same for an instance, if the code performs the opcodes that it has
   linked. insert.c has this first in the instance's private data. */
static inline JIT_TEMPLATE *jit_of_instance(const INSDS *ip) {
  return ip->private_data != NULL ? *(JIT_TEMPLATE **)ip->private_data : NULL;
}

/* Find that code. Call when the chain at ip->nxtp has been linked. */
void jit_link(INSDS *ip);

/* The code for an initialised UDO call, or NULL if it must be interpreted.
   loop is 1 if its perf function is useropcd_local_ksmps. The arguments of
   the opcodes must not be rewired after this. */
const JIT_CODE *jit_bind(const INSDS *ip, int32_t loop);

/* Check a new instance of an instrument, whose arguments never move, against
   the code of its template. Discards code that does not fit. */
void jit_instr_check(const INSDS *ip);

/* Set up a frame, all but what is only for inlined UDOs. This runs for every
   call, and compilers have a slow way to clear much more than this. */
static inline void jit_frame_init(JIT_FRAME *frame, CSOUND *csound,
                                  UOPCODE *udo, INSDS *ip) {
  memset(frame, 0, offsetof(JIT_FRAME, code));
  frame->call = 0;
  frame->csound = csound;
  frame->udo = udo;
  frame->ip = ip;
  frame->lclbas = ip->lclbas;
}

/* The code to run in place of this code, which has some, or the same code if
   that doesn't fit now. With its bases in the frame. */
const JIT_CODE *jit_find_inlined(const JIT_CODE *code, JIT_FRAME *frame);
void jit_add_counts(const JIT_CODE *code, const JIT_FRAME *frame,
                    uint64_t runs);

/* The inlined code to run in place of this code, or the same code. */
static inline const JIT_CODE *jit_inlined(const JIT_CODE *code,
                                          JIT_FRAME *frame) {
  return code->inlined != NULL ? jit_find_inlined(code, frame) : code;
}

/* If the code left the bodies of inlined UDOs in the middle, have the
   interpreter finish them. Returns the status of the code without them. */
int32_t jit_finish_bodies(JIT_FRAME *frame, int32_t status);

/* After running what jit_inlined gave, with this status: let the clocks of
   inlined UDOs pass this many runs of the code, and finish what it left.
   Returns the status to go by. */
static inline int32_t jit_end_inlined(const JIT_CODE *code, JIT_FRAME *frame,
                                      uint64_t runs, int32_t status) {
  if (code->baseCount > 0)
    jit_add_counts(code, frame, runs);
  return frame->call != 0 ? jit_finish_bodies(frame, status) : status;
}

/* Run the opcode chain of ip once. Returns the error of the opcode that
   failed. *next is the opcode for the interpreter to go on from, or NULL if
   the chain is over. */
int32_t jit_run(CSOUND *csound, const JIT_CODE *code, UOPCODE *udo,
                INSDS *ip, OPDS **next);

/* Run an instrument's opcode chain, if there is code for it. At most cycles
   local blocks are left, counting this one. Returns how many more were begun,
   and moves ip's clock and channels on by as many. *last is the opcode that
   the interpreter goes on after, or NULL if the chain is over. */
int32_t jit_instr_run(CSOUND *csound, INSDS *ip, int32_t cycles,
                      OPDS **last, int32_t *error);

/* The notes from ip on that can run together for this control period, at most
   JIT_MAX_VOICES. Returns how many, which can be 0 or 1. They are shown as
   rendered until note_group_render_end(). */
int32_t jit_voices_find(CSOUND *csound, INSDS *ip, INSDS **voices);

/* Run the opcode chains of these notes once. The result is that of running
   them one after another. execution is the current one. */
void jit_voices_run(CSOUND *csound, INSDS **voices, int32_t count,
                    OPCODE_EXECUTION *execution);
void jit_voices_free(CSOUND *csound, JIT_TEMPLATE *jit);

/* Count a note that is about to run by itself where it could have run with
   others. before is what the note before it is an instance of, or NULL. Call
   only if messages are on, with DEBUG_OPTIMIZER. */
void jit_count_alone(CSOUND *csound, INSDS *ip, const INSTRTXT *before);
/* Print the counts, if there are any. */
void jit_counts_print(CSOUND *csound);

/* Call once the template's variable offsets are final. Does nothing unless
   the option is on, and leaves what it cannot compile to the interpreter. */
void jit_compile(CSOUND *csound, INSTRTXT *instr);

/* What jit_compile does, before the template is merged into a running engine,
   and on any thread. jit_of(instr) stays as it is. The arguments must be
   connected, but a global only needs a variable with the right type and name,
   and a constant its value. rates has those of the UDOs that are to be merged
   with it. Returns NULL if jit_compile has to do it all. */
typedef struct jit_ahead JIT_AHEAD;
int32_t jit_wants_ahead(CSOUND *csound); /* 0 if it does that for all */
JIT_AHEAD *jit_compile_ahead(CSOUND *csound, INSTRTXT *instr,
                             const struct udo_rates *rates);
/* In the merge, in place of jit_compile. holds is 0 if an argument turned out
   to be something else. If so, or if an opcode of the template has changed
   since, this compiles it again. Frees ahead, which can be NULL. */
void jit_adopt(CSOUND *csound, INSTRTXT *instr, JIT_AHEAD *ahead,
               int32_t holds);
/* For one that is not merged. The engine frees those it still has at the end. */
void jit_ahead_free(CSOUND *csound, JIT_AHEAD *ahead);
/* Call after that with the list of these templates, when all are compiled. */
void jit_plan(CSOUND *csound, INSTRTXT *instr);
void jit_free_template(CSOUND *csound, const INSTRTXT *instr);
void jit_free_all(CSOUND *csound);

/* C for the same IR, as a function named jit_code, or NULL. Free the
   result with csound->Free. The tests use it as a reference. */
char *jit_c_source(CSOUND *csound, INSTRTXT *instr, int32_t shape);
/* The same for its code with inlined UDOs. */
char *jit_c_source_inlined(CSOUND *csound, INSTRTXT *instr, int32_t shape);

#endif
