/*
    srconvert.c

    Copyright (C) 2024 Victor Lazzarini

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

#include "srconvert.h"

// sample rate conversion
// src_init() - allocate and initialise converters
// src_convert() - convert
// src_deinit() - deallocate converters
// Upwards: integer convertion ratios are used
// Input is read on first of N calls to src_convert(), N = ratio.
// Output is split into N blocks, taking N calls to drain.
// Downwards: an input of size N is taken and N/ratio
// samples are output.
// With different block sizes (undersample), convert one whole block per call.
// The control rate stays unchanged in that case.
// Basic linear converter
static SR_CONVERTER *src_linear_init(CSOUND *csound, int32_t mode,
                                     cs_float32 ratio, CS_VARIABLE *var,
                                     const void *value, INSDS *ip,
                                     int32_t in_ksmps, int32_t out_ksmps) {
  int32_t n = 1,  i, size;
  const CS_TYPE *typ = var->varType;
  SR_CONVERTER *pp = (SR_CONVERTER *) csound->Calloc(csound,
                                                     sizeof(SR_CONVERTER));
  pp->var = var;
  pp->csound = csound;
  pp->ip = ip;
  if(typ == &CS_VAR_TYPE_ARRAY) {
    const ARRAYDAT *array = (const ARRAYDAT *) value;
    typ = var->subType;
    for(i = 0; i < array->dimensions; i++)
     n *= array->sizes[i];
  }

  if(typ->userDefinedType) { // UDTs currently unsupported
    csound->Free(csound, pp);
    csound->Message(csound, Str("Support for local sampling rate and "
                    "user-defined types not currently available\n"));
    return NULL;
  }
  
  pp->blocks = 1;
  if(typ == &CS_VAR_TYPE_A ||
     (typ == &CS_VAR_TYPE_K && in_ksmps == out_ksmps && mode < SRC_HELD_K)) {
    size = typ == &CS_VAR_TYPE_K ? 1 : in_ksmps;
    pp->insize = size;
    pp->outsize = typ == &CS_VAR_TYPE_K ? 1 : out_ksmps;
    if (pp->insize == pp->outsize) {
      cs_float factor = ratio > 1.f ? ratio : 1.f / ratio;
      int32_t blocks;
      if (!(factor > 0.f) || !isfinite(factor) ||
          (cs_double) factor > (cs_double) INT32_MAX) {
        csound->Free(csound, pp);
        csound->InitError(csound,
                          Str("linear sample rate converter: "
                              "invalid conversion ratio\n"));
        return NULL;
      }
      blocks = (int32_t) ceilf(factor);
      if (blocks < 1) blocks = 1;
      if (size < 1 || blocks > INT32_MAX / size) {
        csound->Free(csound, pp);
        csound->InitError(csound,
                          Str("linear sample rate converter: "
                              "conversion buffer too large\n"));
        return NULL;
      }
      pp->blocks = blocks;
    }
    pp->dat = (CVTDAT *) csound->Calloc(csound, sizeof(CVTDAT)*n);
    for(i = 0; i < n; i++) { // one cvt per array item or per asig/ksig var
      pp->dat[i].data = csound->Calloc(csound, sizeof(cs_float));
      if (pp->insize == pp->outsize)
        pp->dat[i].bufferin =
          csound->Calloc(csound, (size_t) size * pp->blocks *
                         sizeof(cs_float));
    }
    if (typ == &CS_VAR_TYPE_A && n > 0)
      pp->silence = csound->Calloc(csound, (size_t) size * sizeof(cs_float));
    pp->ncvt = n;
    pp->ratio = ratio;
    pp->mode = 4;
  } else // bypass conversion
    pp->ncvt = 0;
  
  return pp;
}

static void src_linear_deinit(CSOUND *csound, SR_CONVERTER *pp) {
  for(int i = 0; i < pp->ncvt; i++) {
   csound->Free(csound, pp->dat[i].bufferin);
   csound->Free(csound, pp->dat[i].data);
  }
  if(pp->ncvt) csound->Free(csound, pp->dat);
  csound->Free(csound, pp->silence);
  csound->Free(csound, pp);
}

static inline cs_double mod1(cs_double x){
  cs_double r;
  r = x - CS_FLOAT2LRND(x) ;
  if (r < 0.0) return r + 1.0 ;
  return r;
}

static
void src_linear_process(SR_CONVERTER *pp, const cs_float *in, cs_float *out,
                        cs_float *data, int32_t outsamps, int32_t insamps){

  int32_t outcnt, incnt;
  cs_float start = *data, frac;
  cs_float ratio = pp->ratio, fac = FL(0.0);
  for(incnt = 0, outcnt = 0; outcnt < outsamps; outcnt++) {
    int32_t index = incnt < insamps ? incnt : insamps - 1;
    out[outcnt] = start + fac*(in[index] - start);
    fac += 1./ratio;
    frac = mod1(fac);
    incnt += CS_FLOAT2LRND(fac - frac);
    fac = frac;
    if(incnt >= 1)
      start = in[(incnt <= insamps ? incnt : insamps) - 1];
  }
  /* Phase rounding can leave incnt at zero after a whole block has been
     consumed. The last input sample is then the history for the next call. */
  if(incnt < 1) incnt = 1;
  *data = in[(incnt < insamps ? incnt : insamps) - 1];
}

/* A whole input block covers the same time as a whole output block.
   Use integer positions so rounded local ksmps cannot cause phase drift. */
static void src_linear_block(SR_CONVERTER *pp, const cs_float *in, cs_float *out,
                             cs_float *previous)
{
  int32_t insize = pp->insize, outsize = pp->outsize;
  int64_t position = 0;
  cs_float scale = FL(1.0) / outsize;
  for (int32_t n = 0; n < outsize; n++, position += insize) {
    int32_t index = (int32_t) (position / outsize);
    cs_float fraction = (position % outsize) * scale;
    cs_float start = index ? in[index - 1] : *previous;
    out[n] = start + fraction * (in[index] - start);
  }
  *previous = in[insize - 1];
}

static
int32_t src_linear_convert(CSOUND *csound, SR_CONVERTER *pp,
                           cs_float *argin, cs_float *argout){
  IGN(csound);
  int32_t i = pp->ncvt;
  if(i > 0) { // convert
    for(int n = 0; n < i; n++) {
      int32_t size = pp->insize, cnt = pp->dat[n].cnt;
      cs_float ratio = pp->ratio;
      cs_float *buff = (cs_float *)(pp->dat[n].bufferin),
        *in = argin != NULL ? argin : pp->silence, *out = argout;
      const CS_TYPE *typ = pp->var->varType;

      if(typ == &CS_VAR_TYPE_ARRAY) {
        ARRAYDAT *arg = (ARRAYDAT *) argin;
        if (arg != NULL)
          in = arg->data + n*(arg->arrayMemberSize / sizeof(cs_float));
        arg = (ARRAYDAT *) argout;
        out = arg->data + n*(arg->arrayMemberSize / sizeof(cs_float));
      }   
      
      if (pp->insize != pp->outsize) {
        src_linear_block(pp, in, out, (cs_float *) pp->dat[n].data);
      } else if(ratio > 1) {
        if(!cnt) {
          src_linear_process(pp, in, buff,
                             (cs_float *) pp->dat[n].data,
                             size*pp->blocks, size);
        }
        memcpy(out,buff+cnt*size, sizeof(cs_float)*size);
        cnt = cnt < pp->blocks - 1 ? cnt + 1 : 0;
      } else {
        memcpy(buff+cnt*size,in,sizeof(cs_float)*size);
        cnt = cnt < pp->blocks - 1 ? cnt + 1 : 0;
        if(!cnt) src_linear_process(pp,buff, out,
                                    (cs_float *) pp->dat[n].data,
                                    size, size*pp->blocks);
      }
      pp->dat[n].cnt = cnt;
    }
  } else // bypass
    pp->var->varType->copyValue(pp->csound,pp->var->varType,
                                argout, argin, pp->ip); 
  return 0;
}

#ifndef USE_SRC
// fallback to linear conversion
SR_CONVERTER *src_init(CSOUND *csound, int32_t mode,
                       cs_float32 ratio, CS_VARIABLE *var, const void *value,
                       INSDS *ip, int32_t in_ksmps, int32_t out_ksmps) {
  return src_linear_init(csound, mode, ratio, var, value, ip,
                         in_ksmps, out_ksmps);
}
int32_t src_convert(CSOUND *csound, SR_CONVERTER *pp,
                    cs_float *in, cs_float *out){
  return src_linear_convert(csound, pp, in, out);
}

void src_deinit(CSOUND *csound, SR_CONVERTER *pp) {
  src_linear_deinit(csound, pp);
}

#else // Use Secret Rabbit Code
#include <samplerate.h>
typedef struct {
  SRC_STATE* stat;
  SRC_DATA cvt;
  long pending; // input samples retained between whole-block conversions
} SRC;

/*  SRC modes
    SRC_SINC_BEST_QUALITY       = 0,
    SRC_SINC_MEDIUM_QUALITY     = 1,
    SRC_SINC_FASTEST            = 2,
    SRC_ZERO_ORDER_HOLD         = 3,
    SRC_LINEAR                  = 4
    NB - linear uses the code above, avoiding extra copying
    and implementing ksig conversion correctly
    (SRC linear converter has a bug for single-sample conversion)
*/
SR_CONVERTER *src_init(CSOUND *csound, int32_t mode,
                       cs_float32 ratio, CS_VARIABLE *var, const void *value,
                       INSDS *ip, int32_t in_ksmps, int32_t out_ksmps) {
  int32_t cvt = mode < SRC_HELD_K ? mode : mode - SRC_HELD_K;
  if(cvt < 4) {
    int32_t err = 0;
    int32_t n = 1, size;
    int i;
    const CS_TYPE *typ = var->varType;
    SR_CONVERTER *pp = (SR_CONVERTER *)
      csound->Calloc(csound, sizeof(SR_CONVERTER));
  
    if(typ == &CS_VAR_TYPE_ARRAY) {
      const ARRAYDAT *array = (const ARRAYDAT *) value;
      typ = var->subType;
      for(i = 0; i < array->dimensions; i++)
         n *= array->sizes[i];
    }

    if(typ->userDefinedType) { // UDTs currently unsupported
      csound->Free(csound, pp);
      csound->Message(csound, Str("Support for local sampling rate and "
                               "user-defined types not currently available\n"));
      return NULL;
    }
    
    if(typ == &CS_VAR_TYPE_A ||
       (typ == &CS_VAR_TYPE_K && in_ksmps == out_ksmps &&
        mode < SRC_HELD_K)) {
      // src conversion
      size = typ == &CS_VAR_TYPE_K ? 1 : in_ksmps;
      pp->dat = (CVTDAT *) csound->Calloc(csound, sizeof(CVTDAT)*n);
      pp->insize = size;
      pp->outsize = typ == &CS_VAR_TYPE_K ? 1 : out_ksmps;
      for(i = 0; i < n; i++) { // one cvt per array item or per asig/ksig var
        SRC_STATE* stat = src_new(cvt > 0 ? cvt : 0, 1, &err);
        if(!err) {
          SRC *p = (SRC *) csound->Calloc(csound, sizeof(SRC));
          p->stat = stat;
          p->cvt.src_ratio = ratio;
          if (pp->insize != pp->outsize) {
            p->cvt.src_ratio = (cs_double) pp->outsize / pp->insize;
            p->cvt.input_frames = pp->insize;
            p->cvt.output_frames = pp->outsize;
          } else if (ratio > 1) {
            p->cvt.input_frames = size;
            p->cvt.output_frames = size*ratio;
          }  else {
            p->cvt.input_frames = size/ratio;
            p->cvt.output_frames = size;
          }
          pp->dat[i].bufferin = (cs_float32 *)
            csound->Calloc(csound, sizeof(cs_float32)*p->cvt.input_frames *
                           (pp->insize != pp->outsize ? 2 : 1));
          p->cvt.data_in = pp->dat[i].bufferin;
          pp->dat[i].bufferout = (cs_float32 *)
            csound->Calloc(csound, sizeof(cs_float32)*p->cvt.output_frames);
          p->cvt.data_out = pp->dat[i].bufferout;
          p->cvt.end_of_input = 0;
          pp->dat[i].data = (void *)  p;
          pp->dat[i].cnt = 0;
        }
        else {
          // init fail - free memory
          pp->ncvt = i; // set count to last allocated
          src_deinit(csound, pp); // call deinit to free all memory
          return NULL;
        } 
      }
      pp->ncvt = n;
      if (typ == &CS_VAR_TYPE_A && n > 0)
        pp->silence = csound->Calloc(csound, (size_t) size * sizeof(cs_float));
    } else pp->ncvt = 0;
    pp->ratio = ratio;      
    pp->mode = cvt;
    pp->var = var;
    pp->csound = csound;
    pp->ip = ip;           
    return pp;
  } else
    return src_linear_init(csound, mode, ratio, var, value, ip,
                           in_ksmps, out_ksmps);
}

/* this routine on upsampling feeds a buffer, converts, then outputs it in blocks;
   on downsampling, it feeds a buffer, when full converts and outputs
*/
int32_t src_convert(CSOUND *csound, SR_CONVERTER *pp, cs_float *argin, cs_float *argout){
  int32_t k = pp->ncvt;
  if(k) {
    // src conversion
    if(pp->mode < 4){
      for(int n = 0; n < k; n++) {
        int32_t i, cnt = pp->dat[n].cnt, size = pp->insize;
        cs_float32 ratio = pp->ratio;
        cs_float *in = argin != NULL ? argin : pp->silence, *out = argout;
        SRC *p = (SRC *) pp->dat[n].data;
        const CS_TYPE *typ = pp->var->varType;
        if(typ == &CS_VAR_TYPE_ARRAY) {
          ARRAYDAT *arg = (ARRAYDAT *) argin;
          if (arg != NULL)
            in = arg->data + n*(arg->arrayMemberSize / sizeof(cs_float));
          arg = (ARRAYDAT *) argout;
          out = arg->data + n*(arg->arrayMemberSize / sizeof(cs_float));
        }   
        if (pp->insize != pp->outsize) {
          if (UNLIKELY(p->pending > pp->insize))
            return NOTOK;
          for (i = 0; i < pp->insize; i++)
            pp->dat[n].bufferin[p->pending + i] = in[i];
          p->cvt.input_frames = p->pending + pp->insize;
          int32_t err = src_process(p->stat, &p->cvt);
          if (UNLIKELY(err != 0))
            return err;
          p->pending = p->cvt.input_frames - p->cvt.input_frames_used;
          memmove(pp->dat[n].bufferin,
                  pp->dat[n].bufferin + p->cvt.input_frames_used,
                  p->pending * sizeof(cs_float32));
          /* Put startup silence before the first filtered samples. */
          long silence = pp->outsize - p->cvt.output_frames_gen;
          for (i = 0; i < silence; i++)
            out[i] = FL(0.0);
          for (; i < pp->outsize; i++)
            out[i] = pp->dat[n].bufferout[i - silence];
        } else if(ratio > 1) {
          // oversample
          if(!cnt) {
            for(i = 0; i < size; i++) {
              pp->dat[n].bufferin[i] = in[i];
            }
            src_process(p->stat, &p->cvt);
          }
          for(i = 0; i < size; i++)
            out[i] = pp->dat[n].bufferout[i+size*cnt];
          cnt = cnt < ratio - 1 ? cnt + 1 : 0;
        } else {
          // undersample
          for(i = 0; i < size; i++)
            pp->dat[n].bufferin[i+size*cnt] = in[i];
          cnt = cnt < 1/ratio - 1 ? cnt + 1 : 0;
          if(!cnt) {
            src_process(p->stat, &p->cvt);
            for(i = 0; i < size; i++)
              out[i] = pp->dat[n].bufferout[i];
          }
        }
        pp->dat[n].cnt = cnt;
      }   
    } else // bypass
      return src_linear_convert(csound, pp, argin, argout);
  } else pp->var->varType->copyValue(pp->csound, pp->var->varType,
                                     argout, argin, pp->ip);  
  return 0;
}
void src_deinit(CSOUND *csound, SR_CONVERTER *pp) {
  if(pp->mode < 4) {
    for(int i = 0; i < pp->ncvt; i++) {
     SRC *p = (SRC *) pp->dat[i].data;
     src_delete(p->stat);
     csound->Free(csound, p);
     csound->Free(csound, pp->dat[i].bufferin);
     csound->Free(csound, pp->dat[i].bufferout);
    }
    if(pp->ncvt > 0) csound->Free(csound, pp->dat);
    csound->Free(csound, pp->silence);
    csound->Free(csound, pp);
  }
  else src_linear_deinit(csound, pp);
}
#endif  // ifndef USE_SRC
