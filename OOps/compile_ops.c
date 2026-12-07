/*  compile_ops.c: compilation and internal OSC server opcodes

    Copyright (c) 2013 Victor Lazzarini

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

#include "compile_ops.h"
#include <limits.h>
#include <stdio.h>
#ifndef WIN32
#include <sys/stat.h>
#endif
int32_t csound_compile_orc(CSOUND *csound, const char *str, int32_t async);
int32_t csoundReadScore(CSOUND *csound, const char *str);

int32_t compile_orc_i(CSOUND *csound, COMPILE *p){
  FILE *fp;
  size_t size=0;
  long sz;
  char *orc, *name;

  *p->res = (cs_float)(CSOUND_ERROR);
  name = ((STRINGDAT *)p->str)->data;
  fp = fopen(name, "rb");

  if (fp == NULL) {
    csound->Warning(csound, Str("compileorc: could not open %s\n"), name);
    return OK;
  }

#ifndef WIN32
  {
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode))
      goto read_error;
  }
#endif
  if (fseek(fp, 0, SEEK_END) != 0)
    goto read_error;
  sz = ftell(fp);
  if (sz <= 0 || sz == LONG_MAX || fseek(fp, 0, SEEK_SET) != 0)
    goto read_error;
  size = (size_t)sz;

  orc = (char *) csound->Calloc(csound, size+1);
  if (UNLIKELY(fread(orc,1,size,fp)!=size)) {
    csound->Free(csound,orc);
    goto read_error;
  }
  *p->res = (cs_float)(csound_compile_orc(csound, orc, 0));
  fclose(fp);
  csound->Free(csound,orc);
  return OK;

read_error:
  fclose(fp);
  csound->Warning(csound, Str("compileorc: could not read %s\n"), name);
  return OK;
}

int32_t compile_csd_i(CSOUND *csound, COMPILE *p){
  *p->res = (cs_float) csoundCompileCSD(csound, ((STRINGDAT *)p->str)->data, 0, 0);
  return OK;
}

int32_t compile_str_i(CSOUND *csound, COMPILE *p){
  //void csp_orc_sa_print_list(CSOUND*);
  //printf("START\n");
  *p->res = (cs_float)(csound_compile_orc(csound,
                                       ((STRINGDAT *)p->str)->data, 0));
  //printf("END\n");
  //csp_orc_sa_print_list(csound);
  return OK;
}

/* Compile a single instrument definition in a free slot. */
int32_t compile_instr(CSOUND *csound, CINSTR *p) {
  INSTRTXT **instrs = csound->GetInstrumentList(csound);
  int32_t num = 1;
  size_t siz;
  char *code;
  const char *endin = "\n endin \n";
  // look for a free slot
  while(num <= csound->engineState.maxinsno && instrs[num] != NULL) num++;
  siz = strlen(p->code->data) + strlen(endin) + sizeof("instr 2147483647\n");
  code = csound->Calloc(csound, siz);
  snprintf(code, siz,"instr %d\n%s%s", num, p->code->data, endin);

  if(csound->GetDebug(csound) & DEBUG_OPCODES) csound->Message(csound, "%s \n", code);
  // compile code
  if(csound_compile_orc(csound, code, 0) == CSOUND_SUCCESS) {
    /* Compilation can grow and relocate the instrument table. */
    p->instr->instr = csound->GetInstrumentList(csound)[num];
    ATOMIC_SET(p->instr->number, num);
    csound->Free(csound, code);
    return OK;
  }
  csound->Free(csound, code);
  return csound->InitError(csound, Str("failed to compile instr\n"));
}


int32_t read_score_i(CSOUND *csound, COMPILE *p){
  *p->res = (cs_float)(csoundReadScore(csound,((STRINGDAT *)p->str)->data));
  return OK;
}

int32_t eval_str_i(CSOUND *csound, COMPILE *p){
  *p->res = csoundEvalCode(csound, ((STRINGDAT *)p->str)->data);
  return OK;
}

int32_t eval_str_k(CSOUND *csound, COMPILE *p){
  if (*p->ktrig)
    *p->res = csoundEvalCode(csound, ((STRINGDAT *)p->str)->data);
  return OK;
}


int32_t retval_i(CSOUND *csound, RETVAL *p){
  IGN(csound);
  INSDS *ip = p->h.insdshead;
  ip->retval = *p->ret;
  return OK;
}

/** Read OSC message from linked list
 */
static OSC_MESS *csoundReadOSCMessage(CSOUND *csound, const char *address,
                               const char *type){  
  OSC_MESS *p = &csound->osc_message_anchor;
  spin_lock_t *lock = &csound->osc_spinlock;
  csoundSpinLock(lock);
  do {
    if(ATOMIC_GET(p->flag) &&
      !strcmp(p->address, address)
       && !strcmp(p->type, type)) break;
  } while((p = p->nxt) != NULL);
  csoundSpinUnLock(lock);
  return p;
}

/** Clear flag for OSC message so its slot can be reused.
 */
static void csoundClearOSCMessage(OSC_MESS *mess){
  ATOMIC_SET(mess->flag, 0);
}

/* Copy numeric values out of byte storage before swapping. OSC only aligns
   arguments to four bytes, so a double or int64_t may not be aligned for
   direct indirection; typed reads also impose aliasing rules. */

/** Get float from Osc Message data 
    returns pointer to next datum
*/
static const char *csoundOSCMessageGetFloat(const char *buf, cs_float *mf) {
  cs_float32 f;
  memcpy(&f, buf, sizeof(f));
  byteswap((char*)&f,4);
  *mf = (cs_float) f;
  return buf + 4;
}

static const char *csoundOSCMessageGetDouble(const char *buf, cs_float *mf) {
  cs_float64 f; /* OSC type d is always 64 bits. */
  memcpy(&f, buf, sizeof(f));
  byteswap((char*)&f,8);
  *mf = (cs_float) f;
  return buf + 8;
}


/** Get int32_t from Osc Message data 
    returns pointer to next datum
*/
static const char *csoundOSCMessageGetInt32(const char *buf, cs_float *mf) {
  int32_t i;
  memcpy(&i, buf, sizeof(i));
  byteswap((char*)&i,4);
  *mf = (cs_float) i;
  return buf + 4;
}

/** Get int64 from Osc Message data 
    returns pointer to next datum
*/
static const char *csoundOSCMessageGetInt64(const char *buf, cs_float *mf) {
  int64_t i;
  memcpy(&i, buf, sizeof(i));
  byteswap((char*)&i,8);
  *mf = (cs_float) i;
  return buf + 8;
}

/** Get char from Osc Message data 
    returns pointer to next datum
*/
static const char *csoundOSCMessageGetChar(const char *buf, cs_float *mf) {
  return csoundOSCMessageGetInt32(buf, mf);
}

/** Get stringdata from Osc Message data 
    returns pointer to next datum
*/
const char *csoundOSCMessageGetString(const char *data, STRINGDAT *sdat) {
  size_t len = strlen(data)+1;
  if (sdat->data != NULL && sdat->size > 0) {
    size_t size = len < (size_t)sdat->size ? len : (size_t)sdat->size;
    memcpy(sdat->data, data, size-1);
    sdat->data[size-1] = '\0';
  }
  /* Skip the full input, including padding, even if the output was truncated. */
  return data+((len+3) & ~(size_t)3);
}

/** Get a number according to type 
    returns pointer to the next datum or NULL on failure
*/
const char *OSC_message_get_number(const char *buf,
                                      char type, cs_float *out) {
  switch(type){
  case 'f':
    buf = csoundOSCMessageGetFloat(buf,out);
    break;
  case 'd':
    buf = csoundOSCMessageGetDouble(buf,out);
    break;
  case 'i':
    buf = csoundOSCMessageGetInt32(buf,out);
    break;
  case 'h':
    buf = csoundOSCMessageGetInt64(buf,out);
    break;
  case 'c':
    buf = csoundOSCMessageGetChar(buf,out);
    break;
  default:  
    return NULL;
  }
  return buf;
}

int32_t readOSC_perf(CSOUND *csound, ROSC *p) {
  int32_t cnt = p->OUTOCOUNT - 1, i;
  *p->kstatus = 0;
  if(cnt > 32)
    return csound->PerfError(csound, &(p->h),
                             Str("OSCRead exceeded max output args (>32)\n"));
  OSC_MESS *mess = csoundReadOSCMessage(csound, p->address->data,
                                        p->type->data);
  if(mess != NULL) {
    if ((size_t)cnt != strlen(p->type->data)) {
      csoundClearOSCMessage(mess);
      return csound->PerfError(csound, &p->h,
                               Str("osclisten: output count does not match type string\n"));
    }
    cs_float **out = p->out;
    const char *buf = mess->data;
    const char *type = p->type->data;
    for(i = 0; i < cnt; i++) {
      if(type[i] == 's' &&
         IS_STR_ARG(out[i])) {
        buf = csoundOSCMessageGetString(buf, (STRINGDAT *) out[i]);
      }
      else if(IS_KSIG_ARG(p->out[i])){
        buf = OSC_message_get_number(buf, type[i], out[i]);
        if(buf == NULL) {
          csoundClearOSCMessage(mess);
          return csound->PerfError(csound, &(p->h),  
                                   Str("unsupported OSC type %c\n"), type[i]);
        }
      }
      else {
        csoundClearOSCMessage(mess);
        return csound->PerfError(csound, &(p->h), Str("wrong output argument "
                                 "for OSC type %c\n"), type[i]);
      }
    }
    *p->kstatus = 1;
    csoundClearOSCMessage(mess);
  }
  return OK;
}

#include "arrays.h"

int32_t readOSCarray_init(CSOUND *csound, ROSCA *p) {
  if (UNLIKELY(tabinit(csound, p->out,
                       (int32_t)strlen(p->type->data),
                       p->h.insdshead) != OK))
    return csound_array_init_resize_error(csound);
  return OK;
}

int32_t readOSCarray_perf(CSOUND *csound, ROSCA *p) {
  int32_t cnt, i;
  *p->kstatus = 0;
  OSC_MESS *mess = csoundReadOSCMessage(csound, p->address->data,
                                        p->type->data);
  if(mess != NULL) {
    if (p->out->dimensions != 1 ||
        (size_t)p->out->sizes[0] != strlen(p->type->data)) {
      csoundClearOSCMessage(mess);
      return csound->PerfError(csound, &p->h,
                               Str("osclisten: array size does not match type string\n"));
    }
    cnt = p->out->sizes[0];
    cs_float *out = p->out->data;
    const char *buf = mess->data;
    const char *type = p->type->data;
    for(i = 0; i < cnt; i++) {
      buf = OSC_message_get_number(buf, type[i], &out[i]);
      if(buf == NULL) {
        csoundClearOSCMessage(mess);
        return csound->PerfError(csound, &(p->h),  
                                 Str("unsupported OSC type %c\n"),
                                 type[i]);
      }
    }
    *p->kstatus = 1;
    csoundClearOSCMessage(mess);
  }
  return OK;
}

#include "aops.h"
int32_t myflt_size(CSOUND *csound, ASSIGN *p) {
  *p->r = FL(sizeof(cs_float));
  return OK;
}


// Csound Type & Opcodes
typedef struct {
  int32_t refcount;
  CSOUND *csound;
  int32_t nsmps;
  cs_float  *bufferout;
  cs_float  *bufferin;
} CS_OBJ_STATE;

typedef struct {
  CS_OBJ_STATE *state;
} CS_OBJ;

static CS_OBJ_STATE *csobj_get_state(const CS_OBJ *csobj, CSOUND **engineOut) {
  CS_OBJ_STATE *state = csobj != NULL ? csobj->state : NULL;
  if (engineOut != NULL) {
    *engineOut = state != NULL ? state->csound : NULL;
  }
  return state;
}

static void csobj_destroy_state_resources(CSOUND *parent, CS_OBJ_STATE *state) {
  if (state == NULL) return;
  if (state->bufferout != NULL) {
    if (parent != NULL) {
      csoundFree(parent, state->bufferout);
    }
    state->bufferout = NULL;
  }
  if (state->bufferin != NULL) {
    if (parent != NULL) {
      csoundFree(parent, state->bufferin);
    }
    state->bufferin = NULL;
  }
  if (state->csound != NULL) {
    csoundDestroy(state->csound);
    state->csound = NULL;
  }
  state->nsmps = 0;
}

static void csobj_release_state(CSOUND *parent, CS_OBJ *csobj) {
  CS_OBJ_STATE *state;
  if (csobj == NULL || csobj->state == NULL) return;
  state = csobj->state;
  csobj->state = NULL;
  if (--state->refcount <= 0) {
    csobj_destroy_state_resources(parent, state);
    free(state);
  }
}

static void csobj_var_init_memory(CSOUND *csound, CS_VARIABLE* var, cs_float* memblock) {
  IGN(csound);
  memset(memblock, 0, var->memBlockSize);
}

static void csobj_copy_value(CSOUND* csound, const CS_TYPE* cstype, void* dest,
                             const void* src, INSDS *ctx) {
  CS_OBJ *destObj = (CS_OBJ *)dest;
  const CS_OBJ *srcObj = (const CS_OBJ *)src;
  CS_OBJ_STATE *srcState;
  IGN(cstype);
  IGN(ctx);
  if (destObj == NULL || destObj == srcObj) {
    return;
  }
  srcState = srcObj != NULL ? srcObj->state : NULL;
  if (destObj->state == srcState) {
    return;
  }
  csobj_release_state(csound, destObj);
  if (srcState != NULL) {
    srcState->refcount++;
    destObj->state = srcState;
  }
}

static void csobj_free_var_memory(void *cs, void *varMem) {
  csobj_release_state((CSOUND *)cs, (CS_OBJ *)varMem);
}

static CS_VARIABLE* create_csobj_var(void* cs, const CS_TYPE *type,
                                     const void *typeArg, INSDS *ctx) {
  CSOUND* csound = (CSOUND*) cs;
  IGN(type);
  IGN(typeArg);
  CS_VARIABLE* var = (CS_VARIABLE *)
    csound->Calloc(csound, sizeof(CS_VARIABLE));
  var->memBlockSize = CS_FLOAT_ALIGN(sizeof(CS_OBJ));
  var->initializeVariableMemory = &csobj_var_init_memory;
  var->ctx = ctx;
  return var;
}

static int32_t create_csobj(CSOUND *csound, ASSIGN *p) {
  CS_OBJ *csobj = (CS_OBJ *) p->r;
  CS_OBJ_STATE *state;
  /* not started: a reused instance still holds the last object */
  csobj_release_state(csound, csobj);
  state = (CS_OBJ_STATE *)calloc(1, sizeof(CS_OBJ_STATE));
  if (UNLIKELY(state == NULL)) {
    return csound->InitError(csound, "%s\n",
                             Str("Csound create: out of memory"));
  }
  state->csound = csoundCreate(NULL, NULL);
  if (state->csound == NULL) {
    free(state);
    return OK;
  }
  state->refcount = 1;
  csobj->state = state;
  return OK;
}

static int32_t setoption_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  csobj_get_state((const CS_OBJ *)p->a, &engine);
  STRINGDAT *code = (STRINGDAT *) p->b;
  if (UNLIKELY(engine == NULL)) {
    *p->r = (cs_float)CSOUND_ERROR;
    return csound->InitError(csound, "%s\n",
                             Str("Csound setoption: invalid or destroyed Csound object"));
  }
  *p->r = csoundSetOption(engine, code->data);
  return OK;
}

static int32_t compile_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  csobj_get_state((const CS_OBJ *)p->a, &engine);
  STRINGDAT *code = (STRINGDAT *) p->b;
  if (UNLIKELY(engine == NULL)) {
    *p->r = (cs_float)CSOUND_ERROR;
    return csound->InitError(csound, "%s\n",
                             Str("Csound compilestr: invalid or destroyed Csound object"));
  }
  *p->r = csoundCompileOrc(engine, code->data, 0);
  return OK;
}

static int32_t start_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  CS_OBJ_STATE *state = csobj_get_state((const CS_OBJ *)p->a, &engine);
  if (UNLIKELY(engine == NULL)) {
    *p->r = (cs_float)CSOUND_ERROR;
    return csound->InitError(csound, "%s\n",
                             Str("Csound start: invalid or destroyed Csound object"));
  }
  *p->r = csoundStart(engine);
  if (*p->r != CSOUND_SUCCESS) return OK;
  size_t bsiz = (size_t)(CS_KSMPS < engine->ksmps ?
                         engine->ksmps : CS_KSMPS)*sizeof(cs_float);
  state->nsmps = engine->ksmps;

  if (state->bufferout != NULL) {
    csoundFree(csound, state->bufferout);
    state->bufferout = NULL;
  }
  if (state->bufferin != NULL) {
    csoundFree(csound, state->bufferin);
    state->bufferin = NULL;
  }
  state->bufferout = (cs_float *) csoundCalloc(csound,bsiz*engine->nchnls);
  state->bufferin = (cs_float *) csoundCalloc(csound,bsiz*engine->inchnls);
  return OK;
}


static int32_t compilecsd_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  csobj_get_state((const CS_OBJ *)p->a, &engine);
  STRINGDAT *code = (STRINGDAT *) p->b;
  if (UNLIKELY(engine == NULL)) {
    *p->r = (cs_float)CSOUND_ERROR;
    return csound->InitError(csound, "%s\n",
                             Str("Csound compilecsd: invalid or destroyed Csound object"));
  }
  *p->r = csoundCompileCSD(engine, code->data, 0, 0);
  return OK;
}

static int32_t perform_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  CS_OBJ_STATE *state = csobj_get_state((const CS_OBJ *)p->a, &engine);
  if (UNLIKELY(engine == NULL)) {
    *p->r = (cs_float)CSOUND_ERROR;
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Csound perf: invalid or destroyed Csound object"));
  }
  uint32 ksmps = CS_KSMPS;
  uint32 esmps = engine->ksmps;
  int32_t nchnls = engine->nchnls, inc;
  int32_t inchnls = engine->inchnls;
  cs_float *spout = engine->spout;
  cs_float *bufferout = state->bufferout;
  cs_float *spin = engine->spin;
  cs_float *bufferin = state->bufferin;

  /* start allocates the buffers once the object has started */
  if (UNLIKELY(bufferout == NULL))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Csound perf: the Csound object has not started"));
  if(esmps >= ksmps) {
   for(uint32_t i=0; i < ksmps; i++) {
    if((uint32_t)state->nsmps == esmps) {
      *p->r = csoundPerformKsmps(engine);             
      state->nsmps = 0;
    }
    inc = state->nsmps*inchnls;
    memcpy(spin+inc,bufferin+inc,
            sizeof(cs_float)*inchnls);
    inc = state->nsmps*nchnls;
    memcpy(bufferout+inc,
           spout+inc,
           sizeof(cs_float)*nchnls);
    state->nsmps += 1;
   }
  } else {
    for(uint32_t j = 0; j < ksmps; j++) {
      if((uint32_t)state->nsmps == esmps) {
      *p->r = csoundPerformKsmps(engine);
       state->nsmps = 0;
      }
      inc = (state->nsmps*inchnls);
      memcpy(spin+inc,bufferin+j*inchnls,sizeof(cs_float)*inchnls);
      inc = (state->nsmps*nchnls);
      memcpy(bufferout+j*nchnls,spout+inc,sizeof(cs_float)*nchnls);
      state->nsmps += 1;
    }
   }
  return OK;
}

static int32_t chnset_scalar_csobj(CSOUND *csound, AOP *p) {
    CSOUND *engine = NULL;
    csobj_get_state((const CS_OBJ *)p->r, &engine);
    if (UNLIKELY(engine == NULL)) {
      const char *msg = Str("Csound chnset: invalid or destroyed Csound object");
      return (opcode_execution_phase(csound) == OPCODE_INIT)
        ? csound->InitError(csound, "%s\n", msg)
        : csound->PerfError(csound, &p->h, "%s\n", msg);
    }
    cs_float  val = *p->a;
    STRINGDAT *channel = (STRINGDAT *) p->b;
    csoundSetControlChannel(engine, channel->data, val);
    return OK;
}

static int32_t chnset_vector_csobj(CSOUND *csound, AOP *p) {
    CSOUND *engine = NULL;
    csobj_get_state((const CS_OBJ *)p->r, &engine);
    if (UNLIKELY(engine == NULL)) {
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("Csound chnset: invalid or destroyed Csound object"));
    }
    cs_float  *val = p->a;
    STRINGDAT *channel = (STRINGDAT *) p->b;
    if(engine->ksmps == CS_KSMPS)
     csoundSetAudioChannel(engine, channel->data, val);
    else return csound->PerfError(csound,  &p->h,Str("ksmps do not match:\n"
                                  "csound obj (%d), instr (%d)\n"),
                                  engine->ksmps, CS_KSMPS);
    return OK;
}

static int32_t chnget_scalar_csobj(CSOUND *csound, AOP *p) {
    CSOUND *engine = NULL;
    csobj_get_state((const CS_OBJ *)p->a, &engine);
    if (UNLIKELY(engine == NULL)) {
      const char *msg = Str("Csound chnget: invalid or destroyed Csound object");
      *p->r = FL(0.0);
      return (opcode_execution_phase(csound) == OPCODE_INIT)
        ? csound->InitError(csound, "%s\n", msg)
        : csound->PerfError(csound, &p->h, "%s\n", msg);
    }
    int32_t  err; 
    STRINGDAT *channel = (STRINGDAT *) p->b;
    *p->r = csoundGetControlChannel(engine, channel->data, &err);
    if(err != CSOUND_SUCCESS) return NOTOK;
    return OK;
}

static int32_t chnget_vector_csobj(CSOUND *csound, AOP *p) {
    CSOUND *engine = NULL;
    csobj_get_state((const CS_OBJ *)p->a, &engine);
    if (UNLIKELY(engine == NULL)) {
      return csound->PerfError(csound, &p->h, "%s\n",
                               Str("Csound chnget: invalid or destroyed Csound object"));
    }
    cs_float  *val = p->r;
    STRINGDAT *channel = (STRINGDAT *) p->b;
    if(engine->ksmps == CS_KSMPS)
     csoundGetAudioChannel(engine, channel->data, val);
    else return csound->PerfError(csound,  &p->h, Str("ksmps do not match:\n"
                                  "csound obj (%d), instr (%d)\n"),
                                  engine->ksmps, CS_KSMPS);
    return OK;
}


static int32_t getochn_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  CS_OBJ_STATE *state = csobj_get_state((const CS_OBJ *)p->a, &engine);
  if (UNLIKELY(engine == NULL))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Csound inch: invalid or destroyed Csound object"));
  int32_t chn;
  int32_t nchnls = engine->nchnls;
  uint32_t ksmps = CS_KSMPS;
  uint32_t esmps = engine->ksmps;
  cs_float *out = p->r;
  cs_float *in = state->bufferout;

  if (UNLIKELY(in == NULL))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Csound inch: the Csound object has not started"));
  if(UNLIKELY(!(*p->b >= FL(1.0) &&
                 (cs_double)*p->b < (cs_double)nchnls + 1))) {
    return csound->PerfError(csound, &p->h,
                             "%s\n", Str("Csound inch: channel out of range"));
  }
  chn = (int32_t)*p->b - 1;

  if(esmps >= ksmps) {
    int start = state->nsmps-ksmps;
    if(start < 0) start += esmps;
    start *= nchnls;
    esmps *= nchnls;
    int i = start+chn;
    for(uint32_t j = 0; j < ksmps; i+=nchnls, j++)
      out[j] = in[i%esmps];
  } else {
    int i = chn;
    for(uint32_t j = 0; j < ksmps; i+=nchnls, j++)
      out[j] = in[i];
  }
  return OK;
}

static int32_t setichn_csobj(CSOUND *csound, AOP *p) {
  CSOUND *engine = NULL;
  CS_OBJ_STATE *state = csobj_get_state((const CS_OBJ *)p->r, &engine);
  if (UNLIKELY(engine == NULL))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Csound outch: invalid or destroyed Csound object"));
  int32_t chn;
  int32_t nchnls = engine->inchnls;
  uint32_t ksmps = CS_KSMPS;
  uint32_t esmps = engine->ksmps;
  cs_float *in = p->b;
  cs_float *out = state->bufferin;
  if (UNLIKELY(out == NULL))
    return csound->PerfError(csound, &p->h, "%s\n",
                             Str("Csound outch: the Csound object has not started"));
  if(UNLIKELY(!(*p->a >= FL(1.0) &&
                 (cs_double)*p->a < (cs_double)nchnls + 1))) {
    return csound->PerfError(csound, &p->h,
                             "%s\n", Str("Csound outch: channel out of range"));
  }
  chn = (int32_t)*p->a - 1;
   
  if(esmps >= ksmps) {
    int start = state->nsmps;
    start *= nchnls;
    esmps *= nchnls;
    int i = start+chn;
    for(uint32_t j = 0; j < ksmps; i+=nchnls, j++)
      out[i%esmps] = in[j];
  } else {
    int i = chn;
    for(uint32_t j = 0; j < ksmps; i+=nchnls, j++)
      out[i] = in[j];
  }

  return OK;
}

static int32_t destroy_csobj(CSOUND *csound, ASSIGN *p) {
  CS_OBJ *csobj = (CS_OBJ *) p->r;
  if (csobj != NULL && csobj->state != NULL) {
    csobj_destroy_state_resources(csound, csobj->state);
    csobj_release_state(csound, csobj);
  }
  return OK;
}

const CS_TYPE CS_VAR_TYPE_CSOBJ = {
  "Csound", "Csound", CS_ARG_TYPE_BOTH,
  create_csobj_var, csobj_copy_value,
  csobj_free_var_memory, NULL, 0
};

/** Add Csound type and opcodes
 */
void add_csobj(CSOUND *csound, TYPE_POOL *pool) {
  csoundAddVariableType(csound, pool,
                        &CS_VAR_TYPE_CSOBJ);
  csoundAppendOpcode(csound, "create", sizeof(ASSIGN), 0,
                       ":Csound;", "", (SUBR) create_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "setoption", sizeof(AOP), 0,
                       "i", ":Csound;S", (SUBR) setoption_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "compilestr", sizeof(AOP), 0,
                       "i", ":Csound;S", (SUBR) compile_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "compilecsd", sizeof(AOP), 0,
                       "i", ":Csound;S", (SUBR) compilecsd_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "start", sizeof(AOP), 0,
                       "i", ":Csound;", (SUBR) start_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "chnset", sizeof(AOP), 0,
                       "", ":Csound;iS", (SUBR) chnset_scalar_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "chnset", sizeof(AOP), 0,
                       "", ":Csound;kS", NULL, (SUBR) chnset_scalar_csobj, NULL);
  csoundAppendOpcode(csound, "chnget", sizeof(AOP), 0,
                       "i", ":Csound;S", (SUBR) chnget_scalar_csobj, NULL, NULL);
  csoundAppendOpcode(csound, "chnget", sizeof(AOP), 0,
                       "k", ":Csound;S", NULL, (SUBR) chnget_scalar_csobj, NULL);  
  csoundAppendOpcode(csound, "chnset", sizeof(AOP), 0,
                       "", ":Csound;aS", NULL, (SUBR) chnset_vector_csobj, NULL);
  csoundAppendOpcode(csound, "chnget", sizeof(AOP), 0,
                       "a", ":Csound;S", NULL, (SUBR) chnget_vector_csobj, NULL);
  csoundAppendOpcode(csound, "perf", sizeof(AOP), 0,
                       "k", ":Csound;", NULL, (SUBR) perform_csobj, NULL);
  csoundAppendOpcode(csound, "inch", sizeof(AOP), 0,
                       "a", ":Csound;k", NULL, (SUBR) getochn_csobj, NULL);
  csoundAppendOpcode(csound, "outch", sizeof(AOP), 0,
                       "", ":Csound;ka", NULL, (SUBR) setichn_csobj, NULL);
  csoundAppendOpcode(csound, "delete", sizeof(ASSIGN), 0,
                       "", ":Csound;", NULL, NULL, (SUBR) destroy_csobj);
  csoundAppendOpcode(csound, "destroy", sizeof(ASSIGN), 0,
                       "", ":Csound;", (SUBR) destroy_csobj, NULL, NULL);
  
}
