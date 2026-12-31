/*
    ugens5.c:

    Copyright (C) 1991 Barry Vercoe, John ffitch, Gabriel Maldonado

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

#include "csoundCore.h"         /*                      UGENS5.C        */
#include "ugens5.h"
#include "filter_math.h"
#include <math.h>
#include <float.h>
#include <inttypes.h>
#include <stddef.h>
#include "strarg2name.h"

/*
 * LPC storage slots
 */

#define MAX_LPC_SLOT 20

#define LPC_INSTANCE "csound.lpc.sources"

typedef struct {
    int32_t current_slot, slot_limit;
    LPC_SOURCE *sources;
} LPC_STATE;

static LPC_STATE *lpc_state(CSOUND *csound, INSDS *owner)
{
    return (LPC_STATE *)csound->QueryInstanceVariable(csound, owner,
                                                    LPC_INSTANCE);
}

/* Slot selection may precede its reader. Keep the old slot range rules,
   but store only sources that exist, rather than an array up to the limit. */
static LPC_STATE *lpc_prepare_slot(CSOUND *csound, INSDS *owner, int32_t slot)
{
    LPC_STATE *state;
    if (UNLIKELY(slot < 0 || slot > INT32_MAX - MAX_LPC_SLOT)) {
      csound->InitError(csound, Str("LPC slot out of range\n"));
      return NULL;
    }
    state = lpc_state(csound, owner);
    if (state == NULL) {
      if (csound->CreateInstanceVariable(csound, owner, LPC_INSTANCE,
                                        sizeof(LPC_STATE)) != OK) {
        csound->InitError(csound, Str("could not allocate LPC instance state\n"));
        return NULL;
      }
      state = lpc_state(csound, owner);
    }
    if (slot >= state->slot_limit)
      state->slot_limit = slot + MAX_LPC_SLOT;
    return state;
}

static LPREAD *lpc_get_slot(LPC_STATE *state, int32_t slot)
{
    if (state != NULL)
      for (LPC_SOURCE *source = state->sources; source != NULL;
           source = source->next)
        if (source->slot == slot)
          return source->analysis;
    return NULL;
}

static LPREAD *lpc_current_analysis(CSOUND *csound, INSDS *owner)
{
    LPC_STATE *state = lpc_state(csound, owner);
    return state != NULL ? lpc_get_slot(state, state->current_slot) : NULL;
}

/* Links live in the producing opcode. Remove only that producer, so ending
   an older source cannot erase a newer source registered in the same slot. */
static void lpc_remove_source(CSOUND *csound, INSDS *owner, LPC_SOURCE *source)
{
    LPC_STATE *state = lpc_state(csound, owner);
    if (state != NULL) {
      LPC_SOURCE **link = &state->sources;
      while (*link != NULL) {
        if (*link == source) {
          *link = source->next;
          source->next = NULL;
          return;
        }
        link = &(*link)->next;
      }
    }
}

static int32_t lpc_publish_source(CSOUND *csound, INSDS *owner,
                                 LPC_SOURCE *source, LPREAD *analysis)
{
    LPC_STATE *state = lpc_state(csound, owner);
    if (state == NULL)
      state = lpc_prepare_slot(csound, owner, 0);
    if (state == NULL)
      return NOTOK;
    LPC_SOURCE **link = &state->sources;
    while (*link != NULL) {
      if ((*link)->slot == state->current_slot) {
        LPC_SOURCE *previous = *link;
        *link = previous->next;
        previous->next = NULL;
        break;
      }
      link = &(*link)->next;
    }
    source->slot = state->current_slot;
    source->analysis = analysis;
    source->next = state->sources;
    state->sources = source;
    return OK;
}

int32_t lprd_deinit(CSOUND *csound, LPREAD *p)
{
    lpc_remove_source(csound, p->h.insdshead, &p->source);
    return OK;
}

int32_t lpitp_deinit(CSOUND *csound, LPINTERPOL *p)
{
    lpc_remove_source(csound, p->h.insdshead, &p->source);
    return OK;
}


int32_t porset(CSOUND *csound, PORT *p)
{
   IGN(csound);
    p->c2 = pow(0.5, (cs_double)CS_ONEDKR / *p->ihtim);
    p->c1 = 1.0 - p->c2;
    if (LIKELY(*p->isig >= FL(0.0)))
      p->yt1 = (cs_double)(*p->isig);
    p->ihtim_old = *p->ihtim;
    return OK;
}

int32_t port(CSOUND *csound, PORT *p)
{
    IGN(csound);
    p->yt1 = p->c1 * (cs_double)*p->ksig + p->c2 * p->yt1;
    *p->kr = (cs_float)p->yt1;
    return OK;
}

int32_t kport(CSOUND *csound, PORT *p)
{
    IGN(csound);
    if (p->ihtim_old != *p->ihtim) {
      p->c2 = pow(0.5, (cs_double)CS_ONEDKR / *p->ihtim);
      p->c1 = 1.0 - p->c2;
      p->ihtim_old = *p->ihtim;
    }
    p->yt1 = p->c1 * (cs_double)*p->ksig + p->c2 * p->yt1;
    *p->kr = (cs_float)p->yt1;
    return OK;
}

int32_t tonset(CSOUND *csound, TONE *p)
{
    cs_double omega = IS_ASIG_ARG(p->ar) ? CS_TPIDSR : CS_ONEDKR * TWOPI;
    p->prvhp = (cs_double)*p->khp;
    TONE_COEFFICIENTS(p->prvhp * omega, p->c1, p->c2);

    if (LIKELY(!(*p->istor)))
      p->yt1 = 0.0;
    return OK;
}

int32_t ktone(CSOUND *csound, TONE *p)
{
    IGN(csound);
    cs_double      c1 = p->c1, c2 = p->c2;
    cs_double      yt1 = p->yt1;

    if (*p->khp != (cs_float)p->prvhp) {
      p->prvhp = (cs_double)*p->khp;
      TONE_COEFFICIENTS(p->prvhp * CS_ONEDKR * TWOPI, p->c1, p->c2);
      c1 = p->c1;
      c2 = p->c2;
    }
    yt1 = c1 * (cs_double)(*p->asig) + c2 * yt1;
    *p->ar = (cs_float)yt1;
    p->yt1 = yt1;
    return OK;
}

int32_t tone(CSOUND *csound, TONE *p)
{
    IGN(csound);
    cs_float       *ar, *asig;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_double      c1 = p->c1, c2 = p->c2;
    cs_double      yt1 = p->yt1;

    if (*p->khp != (cs_float)p->prvhp) {
      p->prvhp = (cs_double)*p->khp;
      TONE_COEFFICIENTS(p->prvhp * CS_TPIDSR, p->c1, p->c2);
      c1 = p->c1;
      c2 = p->c2;
    }
    ar = p->ar;
    asig = p->asig;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      yt1 = c1 * (cs_double)(asig[n]) + c2 * yt1;
      ar[n] = (cs_float)yt1;
    }
    p->yt1 = yt1;
    return OK;
}

int32_t tonsetx(CSOUND *csound, TONEX *p)
{                   /* From Gabriel Maldonado, modified for arbitrary order */
    cs_double order = (cs_double)*p->ord;
    size_t state_size;
    int32_t clear_state = !*p->istor;
    int32_t new_loop;

    p->prvhp = *p->khp;
    TONE_COEFFICIENTS(p->prvhp * CS_TPIDSR, p->c1, p->c2);
    if (UNLIKELY(!isfinite(order) || order > (INT32_MAX + 0.0) - 0.5))
      return csound->InitError(csound, Str("tonex: invalid order %f\n"),
                               *p->ord);
    new_loop = order < 0.5 ? 4 : (int32_t)(order + 0.5);
    if (UNLIKELY((size_t)new_loop > SIZE_MAX / sizeof(cs_double)))
      return csound->InitError(csound, Str("tonex: order is too large\n"));
    clear_state |= p->aux.auxp == NULL || p->loop != new_loop;
    p->loop = new_loop;
    state_size = (size_t)p->loop * sizeof(cs_double);
    if (p->aux.auxp == NULL || state_size > p->aux.size) {
      csound->AuxAlloc(csound, state_size, &p->aux);
      clear_state = 1;
    }
    p->yt1 = (cs_double*)p->aux.auxp;
    if (clear_state)
      memset(p->yt1, 0, state_size); /* Punning zero and 0.0 */
    return OK;
}

int32_t tonex(CSOUND *csound, TONEX *p)      /* From Gabriel Maldonado, modified */
{
    cs_float       *ar = p->ar;
    cs_double      c2 = p->c2, *yt1 = p->yt1,c1 = p->c1;
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    n, nsmps = CS_KSMPS;
    int32_t     j, lp = p->loop;

    if (*p->khp != p->prvhp) {
      p->prvhp = (cs_double)*p->khp;
      TONE_COEFFICIENTS(p->prvhp * CS_TPIDSR, p->c1, p->c2);
      c1 = p->c1;
      c2 = p->c2;
    }

    memmove(ar,p->asig,sizeof(cs_float)*nsmps);
    if (UNLIKELY(offset))  memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (j=0; j< lp; j++) {
      /* Should *yt1 be reset to something?? */
      for (n=offset; n<nsmps; n++) {
        cs_double x = c1 * ar[n] + c2 * yt1[j];
        yt1[j] = x;
        ar[n] = (cs_float)x;
      }
    }
    return OK;
}

int32_t katone(CSOUND *csound, TONE *p)
{
    IGN(csound);
    cs_double     sig, x;
    cs_double      c1 = p->c1, yt1 = p->yt1;

    if (*p->khp != p->prvhp) {
      p->prvhp = *p->khp;
      TONE_COEFFICIENTS(p->prvhp * CS_ONEDKR * TWOPI, p->c1, p->c2);
      c1 = p->c1;
    }
      sig = *p->asig;
      yt1 -= c1 * (yt1 + sig);
      x = yt1 + sig;
      *p->ar = (cs_float)x;

    p->yt1 = yt1;
    return OK;
}


int32_t atone(CSOUND *csound, TONE *p)
{
    cs_float       *ar, *asig;
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    n, nsmps = CS_KSMPS;
    cs_double      c1 = p->c1, yt1 = p->yt1;

    if (*p->khp != p->prvhp) {
      p->prvhp = *p->khp;
      TONE_COEFFICIENTS(p->prvhp * CS_TPIDSR, p->c1, p->c2);
      c1 = p->c1;
    }
    ar = p->ar;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    asig = p->asig;
    for (n=offset; n<nsmps; n++) {
      cs_double sig = (cs_double)asig[n];
      /* Keep the small state update instead of subtracting x and sig. */
      yt1 -= c1 * (yt1 + sig);
      cs_double x = yt1 + sig;
      ar[n] = (cs_float)x;
    }
    p->yt1 = yt1;
    return OK;
}

int32_t atonex(CSOUND *csound, TONEX *p)      /* Gabriel Maldonado, modified */
{
    cs_float       *ar = p->ar;
    cs_double      c1 = p->c1, *yt1 = p->yt1;
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    n, nsmps = CS_KSMPS;
    int32_t     j, lp = p->loop;

    if (*p->khp != p->prvhp) {
      p->prvhp = *p->khp;
      TONE_COEFFICIENTS(p->prvhp * CS_TPIDSR, p->c1, p->c2);
      c1 = p->c1;
    }

    memmove(ar,p->asig,sizeof(cs_float)*nsmps);
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (j=0; j<lp; j++) {
      for (n=offset; n<nsmps; n++) {
        cs_double sig = (cs_double)ar[n];
        yt1[j] -= c1 * (yt1[j] + sig);
        cs_double x = yt1[j] + sig;
        ar[n] = (cs_float)x;
      }
    }
    return OK;
}

static void tonela_coefficients(TONELA *p)
{
    cs_double a, b, a2;

    TONE_COEFFICIENTS(p->prvhp * CS_TPIDSR, p->c1, p->c2);
    a = p->c2;
    b = p->c1;
    a2 = a * a;
    p->a4 = a2 * a2;
    p->g[0] = b;
    p->g[1] = b * a;
    p->g[2] = p->g[1] * a;
    p->g[3] = p->g[2] * a;
}

int32_t tonelaset(CSOUND *csound, TONELA *p)
{
    p->prvhp = (cs_double)*p->khp;
    tonela_coefficients(p);
    if (LIKELY(!(*p->istor))) {
      memset(p->yh, 0, sizeof(p->yh));
      memset(p->uh, 0, sizeof(p->uh));
      p->settle = 4;
    } else {
      p->settle = 0;
    }
    csound->AuxAlloc(csound, (size_t)CS_KSMPS * sizeof(cs_float), &p->aux);
    if (UNLIKELY(p->aux.auxp == NULL))
      return csound->InitError(csound, Str("tonela: insufficient memory\n"));
    return OK;
}

static int32_t tonela_process(CSOUND *csound, TONELA *p, int32_t highpass)
{
    cs_float       *ar = p->ar;
    const cs_float *asig = p->asig, *in;
    uint32_t       offset = p->h.insdshead->ksmps_offset;
    uint32_t       early = p->h.insdshead->ksmps_no_end;
    uint32_t       n, nsmps = CS_KSMPS;
    int32_t        r;
    cs_double      c1, c2, a4, g[4], y[4], win[7];
    cs_double      *yh = p->yh, *uh = p->uh;

    if (*p->khp != (cs_float)p->prvhp) {
      p->prvhp = (cs_double)*p->khp;
      tonela_coefficients(p);
      p->settle = 0;
    }
    c1 = p->c1;
    c2 = p->c2;
    a4 = p->a4;
    for (r = 0; r < 4; r++)
      g[r] = p->g[r];
    if (UNLIKELY(nsmps == 0))
      return OK;
    if (UNLIKELY(ar == asig)) {
      size_t bytes = (size_t)nsmps * sizeof(cs_float);
      if (UNLIKELY(p->aux.auxp == NULL || p->aux.size < bytes))
        return csound->PerfError(csound, &(p->h),
                                 Str("tonela: insufficient memory\n"));
      in = (const cs_float*)p->aux.auxp;
      memcpy((void*)in, asig, bytes);
    } else {
      in = asig;
    }
    if (UNLIKELY(offset))
      memset(ar, '\0', offset * sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early * sizeof(cs_float));
    }
    n = offset;
    while (p->settle < 4 && n < nsmps) {
      cs_double u = (cs_double)in[n];
      cs_double out = c1 * u + c2 * yh[3];

      yh[0] = yh[1];
      yh[1] = yh[2];
      yh[2] = yh[3];
      yh[3] = out;
      uh[0] = uh[1];
      uh[1] = uh[2];
      uh[2] = u;
      ar[n] = (cs_float)(highpass ? u - out : out);
      p->settle++;
      n++;
    }
    while (n + 4u <= nsmps) {
      if (UNLIKELY(n - offset < 3)) {
        win[0] = uh[0];
        win[1] = uh[1];
        win[2] = uh[2];
        for (r = 0; r < 4; r++)
          win[3+r] = (cs_double)in[n+r];
        for (r = 0; r < 4; r++)
          y[r] = a4 * yh[r] + g[0] * win[3+r] + g[1] * win[2+r]
               + g[2] * win[1+r] + g[3] * win[0+r];
      } else {
        for (r = 0; r < 4; r++)
          y[r] = a4 * yh[r] + g[0] * (cs_double)in[n+r]
               + g[1] * (cs_double)in[n+r-1]
               + g[2] * (cs_double)in[n+r-2]
               + g[3] * (cs_double)in[n+r-3];
      }
      for (r = 0; r < 4; r++) {
        cs_double u = (cs_double)in[n+r];
        ar[n+r] = (cs_float)(highpass ? u - y[r] : y[r]);
      }
      for (r = 0; r < 4; r++)
        yh[r] = y[r];
      uh[0] = (cs_double)in[n+1];
      uh[1] = (cs_double)in[n+2];
      uh[2] = (cs_double)in[n+3];
      n += 4;
    }
    while (n < nsmps) {
      cs_double u = (cs_double)in[n];
      cs_double out = a4 * yh[0] + g[0] * u + g[1] * uh[2]
                    + g[2] * uh[1] + g[3] * uh[0];

      yh[0] = yh[1];
      yh[1] = yh[2];
      yh[2] = yh[3];
      yh[3] = out;
      uh[0] = uh[1];
      uh[1] = uh[2];
      uh[2] = u;
      ar[n] = (cs_float)(highpass ? u - out : out);
      n++;
    }
    return OK;
}

int32_t tonela(CSOUND *csound, TONELA *p)
{
    return tonela_process(csound, p, 0);
}

int32_t atonela(CSOUND *csound, TONELA *p)
{
    return tonela_process(csound, p, 1);
}

int32_t rsnset(CSOUND *csound, RESON *p)
{
    cs_double scale_value = (cs_double)*p->iscl;
    int32_t scale;
    if (UNLIKELY(!isfinite(scale_value) || scale_value < (cs_double)INT32_MIN ||
                 scale_value > (INT32_MAX + 0.0))) {
      return csound->InitError(csound, Str("illegal reson iscl value, %f\n"),
                               *p->iscl);
    }
    p->scale = scale = (int32_t)scale_value;
    if (UNLIKELY(scale && scale != 1 && scale != 2)) {
      return csound->InitError(csound, Str("illegal reson iscl value, %f\n"),
                                       *p->iscl);
    }
    p->prvcf = p->prvbw = -100.0;
    if (!(*p->istor))
      p->yt1 = p->yt2 = 0.0;
    p->asigf = IS_ASIG_ARG(p->kcf);
    p->asigw = IS_ASIG_ARG(p->kbw);

    return OK;
}

int32_t krsnset(CSOUND *csound, RESON *p){ return rsnset(csound,p); }

CS_FILTER_FUNCTION
int32_t kreson(CSOUND *csound, RESON *p)
{
    CS_FILTER_ORDERED
    uint32_t flag = 0;
    cs_double      c3p1, c3t4, omc3, c2sqr;
    cs_double      yt0, yt1, yt2, c1 = p->c1, c2 = p->c2, c3 = p->c3;
    IGN(csound);

    if (*p->kcf != (cs_float)p->prvcf) {
      p->prvcf = (cs_double)*p->kcf;
      p->cosf = cos(p->prvcf * (cs_double)(CS_ONEDKR *TWOPI));
      flag = 1;                 /* Mark as changed */
    }
    if (*p->kbw != (cs_float)p->prvbw) {
      p->prvbw = (cs_double)*p->kbw;
      c3 = p->c3 = exp(p->prvbw * (cs_double)(-CS_ONEDKR *TWOPI));
      flag = 1;                /* Mark as changed */
    }
    if (flag) {
      c3p1 = c3 + 1.0;
      c3t4 = c3 * 4.0;
      omc3 = 1.0 - c3;
      c2 = p->c2 = c3t4 * p->cosf / c3p1;               /* -B, so + below */
      c2sqr = c2 * c2;
      if (p->scale == 1)
        c1 = p->c1 = omc3 * sqrt(1.0 - c2sqr / c3t4);
      else if (p->scale == 2)
        c1 = p->c1 = sqrt((c3p1*c3p1-c2sqr) * omc3/c3p1);
      else c1 = p->c1 = 1.0;
    }

    yt1 = p->yt1; yt2 = p->yt2;
    yt0 = CS_RESON_STEP((cs_double)*p->asig, yt1, yt2, c1, c2, c3);
    *p->ar = (cs_float)yt0;
    p->yt1 = yt0; p->yt2 = yt1; /* Write back for next cycle */
    return OK;
}


CS_FILTER_FUNCTION
int32_t reson(CSOUND *csound, RESON *p)
{
    CS_FILTER_ORDERED
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    flag = 0, n, nsmps = CS_KSMPS;
    cs_float       *ar, *asig;
    cs_double      c3p1, c3t4, omc3, c2sqr;
    cs_double      yt1, yt2, c1 = p->c1, c2 = p->c2, c3 = p->c3;
    int32_t     asigf = p->asigf;
    int32_t     asigw = p->asigw;
    IGN(csound);

    asig = p->asig;
    ar = p->ar;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    yt1 = p->yt1; yt2 = p->yt2;
    for (n=offset; n<nsmps; n++) {
      cs_double yt0;
      cs_float cf = asigf ? p->kcf[n] : *p->kcf;
      cs_float bw = asigw ? p->kbw[n] : *p->kbw;
      if (cf != (cs_float)p->prvcf) {
        p->prvcf = (cs_double)cf;
        p->cosf = cos(cf * (cs_double)(CS_TPIDSR));
        flag = 1;                 /* Mark as changed */
      }
      if (bw != (cs_float)p->prvbw) {
        p->prvbw = (cs_double)bw;
        c3 = p->c3 = exp(bw * (cs_double)(CS_MTPIDSR));
        flag = 1;                /* Mark as changed */
      }
      if (flag) {
        c3p1 = c3 + 1.0;
        c3t4 = c3 * 4.0;
        omc3 = 1.0 - c3;
        c2 = p->c2 = c3t4 * p->cosf / c3p1;               /* -B, so + below */
        c2sqr = c2 * c2;
        if (p->scale == 1)
          c1 = p->c1 = omc3 * sqrt(1.0 - c2sqr / c3t4);
        else if (p->scale == 2)
          c1 = p->c1 = sqrt((c3p1*c3p1-c2sqr) * omc3/c3p1);
        else c1 = p->c1 = 1.0;
        flag = 0;
      }
      yt0 = CS_RESON_STEP((cs_double)asig[n], yt1, yt2, c1, c2, c3);
      ar[n] = (cs_float)yt0;
      yt2 = yt1;
      yt1 = yt0;
    }
    p->yt1 = yt1; p->yt2 = yt2; /* Write back for next cycle */
    return OK;
}

int32_t rsnsetx(CSOUND *csound, RESONX *p)
{                               /* Gabriel Maldonado, modifies for arb order */
    cs_double order = (cs_double)*p->ord;
    cs_double scale_value = (cs_double)*p->iscl;
    size_t state_size;
    int32_t clear_state = !*p->istor;
    int32_t new_loop, scale;
    if (UNLIKELY(!isfinite(scale_value) || scale_value < (cs_double)INT32_MIN ||
                 scale_value > (INT32_MAX + 0.0))) {
      return csound->InitError(csound, Str("illegal reson iscl value, %f\n"),
                               *p->iscl);
    }
    p->scale = scale = (int32_t)scale_value;
    if (UNLIKELY(scale && scale != 1 && scale != 2)) {
      return csound->InitError(csound, Str("illegal reson iscl value, %f\n"),
                                       *p->iscl);
    }
    if (UNLIKELY(!isfinite(order) || order > (INT32_MAX + 0.0) - 0.5))
      return csound->InitError(csound, Str("resonx: invalid order %f\n"),
                               *p->ord);
    new_loop = order < 0.5 ? 4 : (int32_t)(order + 0.5);
    if (UNLIKELY((size_t)new_loop > SIZE_MAX / (2 * sizeof(cs_double))))
      return csound->InitError(csound, Str("resonx: order is too large\n"));
    clear_state |= p->aux.auxp == NULL || p->loop != new_loop;
    p->loop = new_loop;
    state_size = (size_t)p->loop * 2 * sizeof(cs_double);
    if (p->aux.auxp == NULL || state_size > p->aux.size) {
      csound->AuxAlloc(csound, state_size, &p->aux);
      clear_state = 1;
    }
    p->yt1 = (cs_double*)p->aux.auxp;
    p->yt2 = p->yt1 + p->loop;
    p->prvcf = p->prvbw = -100.0;

    if (clear_state)
      memset(p->yt1, 0, state_size);
    return OK;
}

CS_FILTER_FUNCTION
int32_t resonx(CSOUND *csound, RESONX *p)   /* Gabriel Maldonado, modified  */
{
    CS_FILTER_ORDERED
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    flag = 0, n, nsmps = CS_KSMPS;
    int32_t     j;
    cs_float       *ar;
    cs_double      c3p1, c3t4, omc3, c2sqr;
    cs_double      *yt1, *yt2, c1,c2,c3;
    int32_t     asgf = IS_ASIG_ARG(p->kcf);
    int32_t     asgw = IS_ASIG_ARG(p->kbw);
    IGN(csound);

    ar   = p->ar;
    c1   = p->c1;
    c2   = p->c2;
    c3   = p->c3;
    yt1  = p->yt1;
    yt2  = p->yt2;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      /* Read all inputs before writing an output that may reuse a control. */
      cs_float sig = p->asig[n];
      cs_float cf = asgf ? p->kcf[n] : *p->kcf;
      cs_float bw = asgw ? p->kbw[n] : *p->kbw;
      if (cf != (cs_float)p->prvcf) {
        p->prvcf = (cs_double)cf;
        p->cosf = cos(cf * (cs_double)(CS_TPIDSR));
        flag = 1;
      }
      if (bw != (cs_float)p->prvbw) {
        p->prvbw = (cs_double)bw;
        c3 = exp(bw * (cs_double)(CS_MTPIDSR));
        flag = 1;
      }
      if (flag) {
        c3p1 = c3 + 1.0;
        c3t4 = c3 * 4.0;
        omc3 = 1.0 - c3;
        c2 = c3t4 * p->cosf / c3p1;            /* -B, so + below */
        c2sqr = c2 * c2;
        if (p->scale == 1)
          c1 = omc3 * sqrt(1.0 - (c2sqr / c3t4));
        else if (p->scale == 2)
          c1 = sqrt((c3p1*c3p1-c2sqr) * omc3/c3p1);
        else c1 = 1.0;
        flag =0;
      }
      for (j=0; j< p->loop; j++) {
        cs_double x = CS_RESON_STEP((cs_double)sig, yt1[j], yt2[j], c1, c2, c3);
        yt2[j] = yt1[j];
        yt1[j] = x;
        sig = (cs_float)x;
      }
      ar[n] = sig;
    }
    p->c1 = c1; p->c2 = c2; p->c3 = c3;
    return OK;
}

int32_t kareson(CSOUND *csound, RESON *p)
{
    uint32_t    flag = 0;
    cs_double      c3p1, c3t4, omc3, c2sqr; //, D = 2.0; /* 1/RMS = root2 (rand) */
                                                   /*      or 1/.5  (sine) */
    cs_double      yt1, yt2, c1, c2, c3;
    IGN(csound);

    if (*p->kcf != (cs_float)p->prvcf) {
      p->prvcf = (cs_double)*p->kcf;
      p->cosf = cos(p->prvcf * (cs_double)(CS_ONEDKR *TWOPI));
      flag = 1;
    }
    if (*p->kbw != (cs_float)p->prvbw) {
      p->prvbw = (cs_double)*p->kbw;
      p->c3 = exp(p->prvbw * (cs_double)(-CS_ONEDKR *TWOPI));
      flag = 1;
    }
    if (flag) {
      c3p1 = p->c3 + 1.0;
      c3t4 = p->c3 * 4.0;
      omc3 = 1.0 - p->c3;
      p->c2 = c3t4 * p->cosf / c3p1;
      c2sqr = p->c2 * p->c2;
      if (p->scale == 1)                        /* i.e. 1 - A(reson) */
        p->c1 = 1.0 - omc3 * sqrt(1.0 - c2sqr / c3t4);
      else if (p->scale == 2)                 /* i.e. D - A(reson) */
        p->c1 = 2.0 - sqrt((c3p1*c3p1-c2sqr)*omc3/c3p1);
      else p->c1 = 0.0;                        /* cannot tell        */
    }

    c1 = p->c1; c2 = p->c2; c3 = p->c3; yt1 = p->yt1; yt2 = p->yt2;
    if (p->scale == 1 || p->scale == 0) {
        cs_double sig = (cs_double) *p->asig;
        cs_double ans = c1 * sig + c2 * yt1 - c3 * yt2;
        yt2 = yt1;
        yt1 = ans - sig;  /* yt1 contains yt1-xt1 */
        *p->ar = (cs_float)ans;
    }
    else if (p->scale == 2) {
        cs_double sig = (cs_double) *p->asig;
        cs_double ans = c1 * sig + c2 * yt1 - c3 * yt2;
        yt2 = yt1;
        yt1 = ans - 2.0 * sig;      /* yt1 contains yt1-D*xt1 */
        *p->ar = (cs_float)ans;
    }
    p->yt1 = yt1; p->yt2 = yt2;
    return OK;
}

int32_t areson(CSOUND *csound, RESON *p)
{
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    flag = 0, n, nsmps = CS_KSMPS;
    cs_float       *ar, *asig;
    cs_double      c3p1, c3t4, omc3, c2sqr;//, D = 2.0; /* 1/RMS = root2 (rand) */
                                                   /*      or 1/.5  (sine) */
    cs_double      yt1, yt2, c1, c2, c3;
    IGN(csound);

    if (*p->kcf != (cs_float)p->prvcf) {
      p->prvcf = (cs_double)*p->kcf;
      p->cosf = cos(p->prvcf * (cs_double)(CS_TPIDSR));
      flag = 1;
    }
    if (*p->kbw != (cs_float)p->prvbw) {
      p->prvbw = (cs_double)*p->kbw;
      p->c3 = exp(p->prvbw * (cs_double)(CS_MTPIDSR));
      flag = 1;
    }
    if (flag) {
      c3p1 = p->c3 + 1.0;
      c3t4 = p->c3 * 4.0;
      omc3 = 1.0 - p->c3;
      p->c2 = c3t4 * p->cosf / c3p1;
      c2sqr = p->c2 * p->c2;
      if (p->scale == 1)                        /* i.e. 1 - A(reson) */
        p->c1 = 1.0 - omc3 * sqrt(1.0 - c2sqr / c3t4);
      else if (p->scale == 2)                 /* i.e. D - A(reson) */
        p->c1 = 2.0 - sqrt((c3p1*c3p1-c2sqr)*omc3/c3p1);
      else p->c1 = 0.0;                        /* cannot tell        */
    }
    asig = p->asig;
    ar = p->ar;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    c1 = p->c1; c2 = p->c2; c3 = p->c3; yt1 = p->yt1; yt2 = p->yt2;
    if (p->scale == 1 || p->scale == 0) {
      for (n=offset; n<nsmps; n++) {
        cs_double sig = (cs_double)asig[n];
        cs_double ans = c1 * sig + c2 * yt1 - c3 * yt2;
        yt2 = yt1;
        yt1 = ans - sig;  /* yt1 contains yt1-xt1 */
        ar[n] = (cs_float)ans;
      }
    }
    else if (p->scale == 2) {
      for (n=offset; n<nsmps; n++) {
        cs_double sig = (cs_double)asig[n];
        cs_double ans = c1 * sig + c2 * yt1 - c3 * yt2;
        yt2 = yt1;
        yt1 = ans - 2.0 * sig;      /* yt1 contains yt1-D*xt1 */
        ar[n] = (cs_float)ans;
      }
    }
    p->yt1 = yt1; p->yt2 = yt2;
    return OK;
}

/*
 *
 * LPREAD opcode : initialisation phase
 *
 *
 */

static int32_t lprdset_(CSOUND *csound, LPREAD *p, int32_t stringname)
{
    LPHEADER *lph;
    MEMFIL *mfp;
    uint32_t magic;
    size_t totvals;
    uint64_t auxvals;
    int32_t unaligned;
    char lpfilname[MAXNAME];

    lprd_deinit(csound, p);
    p->mfp = NULL;
    if (stringname)
      strname_bounded(csound, lpfilname, MAXNAME, ((STRINGDAT*)p->ifilcod)->data);
    else if (IsStringCode(*p->ifilcod))
      strname_bounded(csound, lpfilname, MAXNAME, csoundGetArgString(csound, *p->ifilcod));
    else
      strarg2name_bounded(csound, lpfilname, sizeof(lpfilname), p->ifilcod, "lp.", 0);

    mfp = csoundLoadMemoryfile(csound, lpfilname, CSFTYPE_LPC, NULL);
    if (UNLIKELY(mfp == NULL))
      return csound->InitError(csound, Str("LPREAD cannot load %s\n"), lpfilname);

    /* Headerless coefficient files remain supported. Read only the magic
       until we know that the complete numeric header is present. */
    if (UNLIKELY(mfp->length < 2 * (int32_t) sizeof(uint32_t)))
      goto invalid_file;
    memcpy(&magic, mfp->beginp + sizeof(uint32_t), sizeof(magic));
    p->storePoles = 0;
    if (magic == LP_MAGIC || magic == LP_MAGIC2) {
      if (UNLIKELY(mfp->length < (int32_t) offsetof(LPHEADER, text)))
        goto invalid_file;
      lph = (LPHEADER *) mfp->beginp;
      p->storePoles = magic == LP_MAGIC2;
      if (UNLIKELY(lph->headersize < offsetof(LPHEADER, text) ||
                   lph->headersize > (uint32_t) mfp->length ||
                   lph->npoles < 1 || lph->npoles > (INT32_MAX - 4) / 2 ||
                   lph->nvals > INT32_MAX))
        goto invalid_file;
      p->headlen = (int32_t) lph->headersize;
      p->npoles = (int32_t) lph->npoles;
      p->nvals = (int32_t) lph->nvals;
      p->framrate = lph->framrate;
      if (*p->inpoles || *p->ifrmrate)
        csound->Warning(csound, Str("lpheader overriding inputs\n"));
      if (lph->srate != CS_ESR)
        csound->Warning(csound, Str("lpfile srate != orch sr\n"));
    }
    else if (BYTREVL(magic) == LP_MAGIC || BYTREVL(magic) == LP_MAGIC2) {
      return csound->InitError(csound, Str("file %s bytes are in wrong order\n"),
                               lpfilname);
    }
    else {
      if (UNLIKELY(!(*p->inpoles >= 1 &&
                     (cs_double) *p->inpoles <= ((INT32_MAX + 0.0) - 4) / 2)))
        goto invalid_file;
      p->headlen = 0;
      p->npoles = (int32_t) *p->inpoles;
      p->nvals = p->npoles + 4;
      p->framrate = *p->ifrmrate;
    }
    if (UNLIKELY(!(p->framrate > 0) || !isfinite(p->framrate) ||
                 p->nvals < 4 + p->npoles * (p->storePoles ? 2 : 1) ||
                 (p->storePoles && (p->npoles & 1))))
      goto invalid_file;
    totvals = (mfp->length - p->headlen) / sizeof(cs_float);
    if (UNLIKELY((mfp->length - p->headlen) % sizeof(cs_float) != 0 ||
                 totvals < (size_t) p->nvals || totvals % p->nvals != 0))
      goto invalid_file;
    p->lastframe = (int32_t) (totvals / p->nvals - 1);

    /* lpanal's binary headers use four-byte padding, even in double builds.
       Copy only misaligned data, after the coefficient/interpolation scratch. */
    unaligned = p->headlen % sizeof(cs_float) != 0;
    auxvals = (uint64_t) p->npoles * 8 + (unaligned ? totvals : 0);
    if (UNLIKELY(auxvals > SIZE_MAX / sizeof(cs_float)))
      goto invalid_file;
    csound->AuxAlloc(csound, (size_t) auxvals * sizeof(cs_float), &p->aux);
    p->kcoefs = (cs_float *) p->aux.auxp;
    if (unaligned) {
      p->data = p->kcoefs + (size_t) p->npoles * 8;
      memcpy(p->data, mfp->beginp + p->headlen, totvals * sizeof(cs_float));
    }
    else
      p->data = (cs_float *) (mfp->beginp + p->headlen);
    p->mfp = mfp;
    p->lastmsg = 0;

    return lpc_publish_source(csound, p->h.insdshead, &p->source, p);

 invalid_file:
    return csound->InitError(csound, Str("LPREAD: invalid analysis data in %s\n"),
                             lpfilname);
}

int32_t lprdset(CSOUND *csound, LPREAD *p){
    return lprdset_(csound, p, 0);
}

int32_t lprdset_S(CSOUND *csound, LPREAD *p){
    return lprdset_(csound, p, 1);
}


#ifdef TRACE_POLES
static void
  DumpPolesF(int32_t poleCount, cs_float *part1, cs_float *part2,
             int32_t isMagn, char *where)
{
    int32_t i;

    csound->Message(csound, "%s\n", where);
    for (i=0; i<poleCount; i++) {
      if (isMagn)
        csound->Message(csound, Str("magnitude: %f   Phase: %f\n"),
                                part1[i], part2[i]);
      else
        csound->Message(csound, Str("Real: %f   Imag: %f\n"),
                                part1[i], part2[i]);
    }
}
#endif

static void SortPoles(int32_t poleCount, cs_float *poleMagn, cs_float *polePhas)
{
    int32_t i, j;
    cs_float   diff, fTemp;
    int32_t shouldSwap;

    /*  DumpPolesF(poleCount, poleMagn, polePhas, 1, "Before sort"); */

    for (i=1; i<poleCount; i++) {
      for (j=0; j<i; j++) {

        shouldSwap = 0;

        diff = FABS(polePhas[j])-FABS(polePhas[i]);
        if (diff>FL(1.0e-10))
          shouldSwap = 1;
        else if (diff>-FL(1.0e-10)) {
          diff = poleMagn[j]-poleMagn[i];

          if (diff>FL(1.0e-10))
            shouldSwap = 1;
          else if (diff>-FL(1.0e-10))
            {
              if (polePhas[j]>polePhas[i])
                shouldSwap = 1;
            }
        }
        if (shouldSwap) {
          fTemp = poleMagn[i];
          poleMagn[i] = poleMagn[j];
          poleMagn[j] = fTemp;

          fTemp = polePhas[i];
          polePhas[i] = polePhas[j];
          polePhas[j] = fTemp;
        }
      }
    }
/*  DumpPolesF(poleCount, poleMagn, polePhas, 1, "After sort"); */
}

static int32_t DoPoleInterpolation(int32_t poleCount,
                               cs_float *pm1, cs_float *pp1,
                               cs_float *pm2, cs_float *pp2,
                               cs_float factor, cs_float *outMagn, cs_float *outPhas)
{
    int32_t i;

    if (UNLIKELY(poleCount%2!=0)) {
      printf (Str("Cannot handle uneven pole count yet\n"));
      return (0);
    }

    for (i=0; i<poleCount; i++) {
      if (FABS(FL(FABS(pp1[i])-PI))<FL(1.0e-5)) {
        pm1[i] = -pm1[i];
        pp1[i] = FL(0.0);
      }

      if (FABS(FL(FABS(pp2[i])-PI))<FL(1.0e-5)) {
        pm2[i] = -pm2[i];
        pp2[i] = FL(0.0);
      }
    }

    /* Sort poles according to abs(phase) */

    SortPoles(poleCount, pm1, pp1);
    SortPoles(poleCount, pm2, pp2);

        /*      DumpPolesF(poleCount, pm1, pp1, 1, "Sorted poles 1"); */
        /*      DumpPolesF(poleCount, pm2, pp2, 1, "Sorted poles 2"); */

        /*      printf ("factor=%f\n", factor); */

    for (i=0; i<poleCount; i++) {
      outMagn[i] = pm1[i]+(pm2[i]-pm1[i])*factor;
      outPhas[i] = pp1[i]+(pp2[i]-pp1[i])*factor;
    }

/*     DumpPolesF(poleCount, outMagn, outPhas, 1, "Interpolated poles"); */

    return(1);
}

static inline void InvertPoles(int32_t count, cs_double *real, cs_double *imag)
{
    int32_t    i;
    cs_double     pr,pi,mag;

    for (i=0; i<count; i++) {
      pr = real[i];
      pi = imag[i];
      mag = pr*pr+pi*pi;
      real[i] = pr/mag;
      imag[i] = -pi/mag;
    }
}

/*
 *
 * Resynthetize filter coefficients from poles values
 *
 */

static inline void
    synthetize(int32_t    poleCount,
               const cs_double *poleReal, const cs_double *poleImag,
               cs_double *polyReal, cs_double *polyImag)
{
    int32_t    j, k;
    cs_double     pr, pi, cr, ci;

    polyReal[0] = 1;
    polyImag[0] = 0;

    for (j=0; j<poleCount; j++) {
      polyReal[j+1] = 1;
      polyImag[j+1] = 0;

      pr = poleReal[j];
      pi = poleImag[j];

      for (k=j; k>=0; k--) {
        cr = polyReal[k];
        ci = polyImag[k];

        polyReal[k] = -(cr*pr-ci*pi);
        polyImag[k] = -(ci*pr+cr*pi);

        if (LIKELY(k>0)) {
            polyReal[k] += polyReal[k-1];
            polyImag[k] += polyImag[k-1];
        }
      }
    }

    /* Makes it 1+a1.x+...+anXn */

    pr = polyReal[0];
    for (j=0; j<=poleCount; j++)
      polyReal[j] /= pr;
}

/*
 *
 * LPREAD k/a time access. This will setup current pole values
 *
 */

int32_t lpread(CSOUND *csound, LPREAD *p)
{
    cs_float   *bp, *np, *cp;
    int32_t  nn, frame;
    cs_double position;
    cs_float   fract;
    int32_t i, status;
    cs_float   *poleMagn1 = p->kcoefs + 2*p->npoles;
    cs_float   *polePhas1 = poleMagn1 + p->npoles;
    cs_float   *poleMagn2 = polePhas1 + p->npoles;
    cs_float   *polePhas2 = poleMagn2 + p->npoles;
    cs_float   *interMagn = polePhas2 + p->npoles;
    cs_float   *interPhas = interMagn + p->npoles;
    //printf("*** Line %d: q = %p  q->kcoefs=%p\n", __LINE__, p, p->kcoefs);


    if (UNLIKELY(p->mfp==NULL)) {
      return csound->PerfError(csound, &(p->h),
                               Str("lpread: not initialised\n"));
    }
    /* Locate frame position range */
    position = (cs_double) *p->ktimpt * p->framrate;
    if (UNLIKELY(!(position >= 0))) {
      /* for kfram reqd*/
      return csound->PerfError(csound, &(p->h),
                               Str("lpread timpnt < 0\n"));
    }
    if (position > p->lastframe) {
      position = p->lastframe;
      if (UNLIKELY(!p->lastmsg)) {
        p->lastmsg = 1;
        csound->Warning(csound, Str("lpread ktimpnt truncated to last frame\n"));
      }
    }
    /* Locate frames bounding current time */
    frame = (int32_t) position;
    bp = p->data + (size_t) frame * p->nvals;
    np = frame < p->lastframe ? bp + p->nvals : bp;
    fract = (cs_float) (position - frame);
    /* Interpolate freq/amplpitude and store in opcode */
    *p->krmr = *bp + (*np - *bp) * fract;   bp++;   np++; /* for 4 rslts */
    *p->krmo = *bp + (*np - *bp) * fract;   bp++;   np++;
    *p->kerr = *bp + (*np - *bp) * fract;   bp++;   np++;
    *p->kcps = *bp + (*np - *bp) * fract;   bp++;   np++;

   /* Interpolate filter or poles coef values and store in opcode */

    cp = p->kcoefs;      /* This is where the coefs get stored */
    if (p->storePoles) {
      for (i=0; i<p->npoles; i++) {
        poleMagn1[i] = *bp++;
        polePhas1[i] = *bp++;
        poleMagn2[i] = *np++;
        polePhas2[i] = *np++;
      }

      status =
        DoPoleInterpolation(p->npoles,poleMagn1,polePhas1,poleMagn2,
                            polePhas2,fract,interMagn,interPhas);
      if (UNLIKELY(!status)) {
        return csound->PerfError(csound, &(p->h),
                                 Str("Interpolation failed\n"));
      }
      for (i=0; i<p->npoles; i++) {
        *cp++ =  interMagn[i];
        *cp++ =  interPhas[i];
      }
    }
    else {
      for (nn = 0; nn< p->npoles; nn++) {
        cp[nn] = bp[nn] + (np[nn] - bp[nn]) * fract;
      }
    }
    return OK;
}


int32_t lpformantset(CSOUND *csound, LPFORM *p)
{
    LPREAD *q;

   /* connect to previously loaded lpc analysis */
   /* get adr lpread struct */
    p->lpread = q = lpc_current_analysis(csound, p->h.insdshead);
    if (UNLIKELY(q == NULL))
      return csound->InitError(csound, Str("LPC slot has no analysis\n"));
    csound->AuxAlloc(csound, p->lpread->npoles*sizeof(cs_float), &p->aux);
    return OK;
}

int32_t lpformant(CSOUND *csound, LPFORM *p)
{
    LPREAD  *q = p->lpread;
    cs_float   *coefp, sr = CS_ESR;
    cs_float   *cfs = (cs_float*)p->aux.auxp;
    cs_float   *bws = cfs+p->lpread->npoles/2;
    int32_t i, j, ndx = *p->kfor;
    cs_double  pm,pp;

    if (q->storePoles) {
      coefp = q->kcoefs;
      for (i=2,j=0; i<q->npoles*2; i+=4, j++) {
        pm = coefp[i];
        pp = coefp[i+1];
        cfs[j] = pp*sr/TWOPI;
        /* if (pm > 1.0) csound->Message(csound,
                                        Str("warning unstable pole %f\n"), pm); */
        bws[j] = -LOG(pm)*sr/PI;
      }
    }
    else {
      csound->PerfError(csound, &(p->h),
                        Str("this opcode only works with LPC "
                            "pole analysis type (-a)\n"));
      return NOTOK;
    }

    j = (ndx < 1 ? 1 :
         (ndx >= p->lpread->npoles/2 ? p->lpread->npoles/2 : ndx)) - 1;
    if (bws[j] > sr/2 || isnan(bws[j])) bws[j] = sr/2;
    if (bws[j] < 1.0) bws[j] = 1.0;
    if (cfs[j] > sr/2 || isnan(cfs[j])) cfs[j] = sr/2;
    cfs[j] = FABS(cfs[j]);
    *p->kcf = cfs[j];
    *p->kbw = bws[j];

    return OK;
}


/*
 *
 * LPRESON: initialisation time
 *
 *
 */
int32_t lprsnset(CSOUND *csound, LPRESON *p)
{
    LPREAD *q;

   /* connect to previously loaded lpc analysis */
   /* get adr lpread struct */

    p->lpread = q = lpc_current_analysis(csound, p->h.insdshead);
    if (UNLIKELY(q == NULL))
      return csound->InitError(csound, Str("LPC slot has no analysis\n"));
    if (UNLIKELY(q->npoles < 1 || (q->storePoles && q->npoles > MAXPOLES)))
      return csound->InitError(csound, Str("lpreson: unsupported pole count\n"));
    p->npoles = q->npoles;
    csound->AuxAlloc(csound, (size_t)q->npoles * 3 * sizeof(cs_float), &p->aux);
   /* Initialize pointer to circular buffer (for filtering) */
    p->circjp = p->circbuf = (cs_float*)p->aux.auxp;
    p->jp2lim = p->circbuf + (size_t)q->npoles * 2;
    p->coefs = p->jp2lim;
    return OK;
}

/*
 *
 * LPRESON: k & a time access. Will actually filter the signal
 *                  Uses a circular buffer to store previous signal values.
 */

int32_t lpreson(CSOUND *csound, LPRESON *p)
{
    LPREAD   *q = p->lpread;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float    *coefp, *pastp, *jp, *jp2, *rslt = p->ar, *asig = p->asig;
    cs_float    x;
    cs_double   poleReal[MAXPOLES], poleImag[MAXPOLES];
    cs_double   polyReal[MAXPOLES+1], polyImag[MAXPOLES+1];
    int32_t  i, nn;
    cs_double   pm,pp;
    cs_float    *coefs = q->kcoefs;

    if (UNLIKELY(q->npoles != p->npoles ||
                 (q->storePoles && q->npoles > MAXPOLES)))
      return csound->PerfError(csound, &(p->h),
                               Str("lpreson: analysis changed; reinitialize the filter\n"));

    jp = p->circjp;
    jp2 = jp + q->npoles;

    /* If we were using poles, we have to compute filter coefs now */
    if (q->storePoles) {
      coefp = q->kcoefs;
      for (i=0; i<q->npoles; i++) {
        pm = *coefp++;
        pp = *coefp++;
        /*       csound->Message(csound, "pole %d, fr=%.2f, BW=%.2f\n", i,
                        pp*(CS_ESR)/6.28, -CS_ESR*log(pm)/3.14);
        */
        if (fabs(pm)>0.999999)
          pm = 1/pm;
        poleReal[i] = pm*cos(pp);
        poleImag[i] = pm*sin(pp);
      }
      /*     DumpPoles(q->npoles,poleReal,poleImag,0,"About to filter"); */
      InvertPoles(q->npoles,poleReal,poleImag);
      synthetize(q->npoles,poleReal,poleImag,polyReal,polyImag);
      /* Other LPC consumers still need the original poles from lpread. */
      coefs = p->coefs;
      for (i=0; i<q->npoles; i++) {
        /* MR_WHY - somthing with the atan2 ? */
        coefs[i] = -(cs_float)polyReal[q->npoles-i];
      }
    }

    if (UNLIKELY(offset)) memset(rslt, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&rslt[nsmps], '\0', early*sizeof(cs_float));
    }
    /* For each sample */
    for (n=offset; n<nsmps; n++) {
      /* Compute Xn = Yn + CkXn-k */

#ifdef TRACE_FILTER
      csound->Message(csound, "Asig=%f\n", *asig);
#endif
      x = asig[n];
      coefp = coefs;
      pastp = jp;
      nn = q->npoles;
      do {
#ifdef TRACE_FILTER
        csound->Message(csound, "\t%f,%f\n", *coefp, *pastp);
#endif
        x += *coefp++ * *pastp++;
      } while (--nn);
#ifdef TRACE_FILTER
      csound->Message(csound, "result=%f\n", x);
#endif
      /* Store result signal in circular and output buffers */

      *jp++ = *jp2++ = x;
      rslt[n] = x;

      /* Check if end of buffer reached */
      if (jp2 >= p->jp2lim) {
        jp2 = jp;
        jp = p->circbuf;
      }
    }
    p->circjp = jp;
    return OK;
}

/*
 *
 * LPFRESON : Initialisation time
 *
 */
int32_t lpfrsnset(CSOUND *csound, LPFRESON *p)
{

   /* Connect to previously loaded analysis file */

    p->lpread = lpc_current_analysis(csound, p->h.insdshead);
    if (UNLIKELY(p->lpread == NULL))
      return csound->InitError(csound, Str("LPC slot has no analysis\n"));
    if (p->lpread->storePoles) {
      return csound->InitError(csound, Str("Pole file not supported "
                                           "for this opcode !\n"));
    }


    if(p->lpread->npoles < 2) {
      return csound->InitError(csound, Str("lpfreson: at least two poles are required\n"));
    }

    p->prvratio = FL(1.0);
    p->d = FL(0.0);
    p->prvout = FL(0.0);
    p->npoles = p->lpread->npoles;
    csound->AuxAlloc(csound, (size_t)p->npoles * 2 * sizeof(cs_float), &p->aux);
    p->past = (cs_float*)p->aux.auxp;
    p->coefs = p->past + p->npoles;

    return OK;
}

/*
 *
 * LPFRESON : k & a time : actually filters the data
 *
 */
int32_t lpfreson(CSOUND *csound, LPFRESON *p)
{
    LPREAD   *q = p->lpread;
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t nn, n, nsmps = CS_KSMPS;
    cs_float    *coefp, *pastp, *rslt = p->ar, *asig = p->asig;
    cs_float    x, temp1, temp2, ampscale, cq;
    cs_float    *coefs = q->kcoefs;

    if (UNLIKELY(q->npoles != p->npoles || q->storePoles))
      return csound->PerfError(csound, &(p->h),
                               Str("lpfreson: analysis changed; reinitialize the filter\n"));

    if (*p->kfrqratio != p->prvratio) {             /* for new freqratio */
      if (*p->kfrqratio <= FL(0.0)) {
        return csound->PerfError(csound, &(p->h),
                                 Str("illegal frqratio, %5.2f\n"),
                                         *p->kfrqratio);
      }                                             /*      calculate d  */
      p->d = (*p->kfrqratio - FL(1.0)) / (*p->kfrqratio + FL(1.0));
      p->prvratio = *p->kfrqratio;
    }
    if (p->d != FL(0.0)) {                          /* for non-zero d,   */
      /* Shift a private copy so consumers of the same LPC slot stay independent. */
      coefs = p->coefs;
      coefs[0] = q->kcoefs[0];
      for (nn = 1; nn < (uint32_t)q->npoles; nn++) {
        temp1 = p->d * coefs[nn-1];
        coefs[nn] = q->kcoefs[nn] + temp1;
      }
      ampscale = FL(1.0) / (FL(1.0) - p->d * coefs[q->npoles-1]);
      cq = (FL(1.0) - p->d * p->d) * ampscale;
    }
    else {
      cq = FL(1.0);
      ampscale = FL(1.0);
    }
    x = p->prvout;
    if (UNLIKELY(offset)) memset(rslt, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&rslt[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n=offset; n<nsmps; n++) {
      nn = q->npoles - 1;
      pastp = p->past;
      temp1 = pastp[nn];
      pastp[nn] = cq * x - p->d * pastp[nn];
      do {
        temp2 = pastp[nn-1];
        pastp[nn-1] = (pastp[nn] - pastp[nn-1]) * p->d + temp1;
        temp1 = temp2;
      } while (--nn);
      x = asig[n];
      pastp = p->past;
      coefp = coefs;
      nn = q->npoles;
      do  {
        x += *coefp++ * *pastp++;
      } while (--nn);
      rslt[n] = x * ampscale;
    }
    p->prvout = x;
    return OK;
}

/* These operations follow cs_double, including mixed-precision builds. */
#ifdef USE_FLOAT
#define RMS_FREXP frexpf
#define RMS_LDEXP ldexpf
#define RMS_SQRT SQRT
#define RMS_FMA fmaf
#define RMS_EPSILON FLT_EPSILON
#define RMS_LOWEST_EXPONENT (3 * (FLT_MIN_EXP - FLT_MANT_DIG) - FLT_MANT_DIG)
#else
/* A cs_double that is a double holds the square of any practical sample and
   its small updates, so the energy stays unscaled: every exponent is zero and
   splitting or scaling a value leaves it as it is. */
#define RMS_FREXP(value, exponent) (*(exponent) = 0, (value))
#define RMS_LDEXP(value, exponent) (value)
#define RMS_SQRT sqrt
#define RMS_EPSILON DBL_EPSILON
#endif

#if defined(USE_FLOAT) && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && \
    FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128
/* Replace the exponent bits for normal binary32 values. Leave boundary cases
   to libm, including shifts that require rounding to a subnormal. */
typedef union {
    cs_double value;
    uint32_t bits;
} RMS_FLOAT;

#define RMS_SPLIT_SAMPLE(sample, mantissa, exponent) do {              \
    RMS_FLOAT rms_split = { .value = (sample) };                       \
    const int rms_field = (int)((rms_split.bits >> 23) & 0xffU);        \
    if (LIKELY(rms_field > 0 && rms_field < 255)) {                    \
      rms_split.bits = (rms_split.bits & UINT32_C(0x807fffff)) |        \
                       UINT32_C(0x3f000000);                            \
      (mantissa) = rms_split.value;                                    \
      (exponent) = rms_field - 126;                                   \
    } else                                                            \
      (mantissa) = RMS_FREXP((sample), &(exponent));                    \
  } while (0)

#define RMS_ALIGN_INPUT(input, shift) do {                             \
    const int rms_align_shift = (shift);                              \
    RMS_FLOAT rms_align = { .value = (input) };                        \
    const int rms_field = (int)((rms_align.bits >> 23) & 0xffU);        \
    const int rms_scaled = rms_field + rms_align_shift;                \
    if (LIKELY(rms_field > 0 && rms_field < 255 &&                     \
               rms_scaled > 0 && rms_scaled < 255)) {                  \
      rms_align.bits = (rms_align.bits & UINT32_C(0x807fffff)) |         \
                       ((uint32_t)rms_scaled << 23);                   \
      (input) = rms_align.value;                                       \
    } else                                                            \
      (input) = RMS_LDEXP((input), rms_align_shift);                    \
  } while (0)
#else
#define RMS_SPLIT_SAMPLE(sample, mantissa, exponent) \
    ((mantissa) = RMS_FREXP((sample), &(exponent)))
#define RMS_ALIGN_INPUT(input, shift) ((input) = RMS_LDEXP((input), (shift)))
#endif

#define RMS_COEFFICIENTS(omega, coefficients) do {                     \
    RMS_COEFS *rms_c = &(coefficients);                               \
    cs_double rms_omega = (omega);                                   \
    if (rms_omega < FL(0.0)) rms_omega = -rms_omega;                   \
    if (rms_omega < RMS_EPSILON) {                                   \
      /* Avoid rounding sin(omega/2) to zero before doubling it. */   \
      rms_c->c1 = rms_omega;                                         \
      rms_c->c2 = FL(1.0) - rms_omega;                               \
    } else {                                                        \
      TONE_COEFFICIENTS(rms_omega, rms_c->c1, rms_c->c2);              \
    }                                                               \
    int rms_exponent = 0;                                           \
    rms_c->weight = RMS_FREXP(rms_c->c1, &rms_exponent);               \
    rms_c->weight_exponent = rms_exponent;                           \
  } while (0)

/* Use a register barrier to preserve each rounding step on RV32 with
   hardware float. Volatile forces the same steps on other float builds.
   Doubles need no such care. */
#ifndef USE_FLOAT
#define RMS_ROUND(name, expression) const cs_double name = (expression)
#elif defined(BARE_METAL) && defined(__GNUC__) && \
    !defined(__clang__) && defined(__riscv_float_abi_single) && __riscv_xlen == 32
#define RMS_REGISTER_ROUND 1
#define RMS_ROUND(name, expression)                                 \
    cs_double name = (expression);                                  \
    __asm__ __volatile__ ("" : "+f" (name))
#else
#define RMS_ROUND(name, expression) volatile cs_double name = (expression)
#endif

#ifndef USE_FLOAT
#define RMS_UPDATE(coefficients, energy, sample) do {                 \
    const cs_double rms_sample = (sample);                           \
    (energy).value = (coefficients).c1 * rms_sample * rms_sample +    \
                     (coefficients).c2 * (energy).value;             \
  } while (0)
#else
#define RMS_ADD_INPUT(c1, state, input) do {                         \
    RMS_ROUND(rms_decay, (c1) * ((state)->value -                     \
                                 (state)->correction));              \
    RMS_ROUND(rms_change, (input) - rms_decay);                       \
    RMS_ROUND(rms_step, rms_change - (state)->correction);            \
    RMS_ROUND(rms_next, (state)->value + rms_step);                   \
    RMS_ROUND(rms_applied, rms_next - (state)->value);                \
    (state)->correction = rms_applied - rms_step;                     \
    (state)->value = rms_next;                                       \
  } while (0)

#define RMS_NORMALIZE(state) do {                                   \
    if ((state)->value > FL(0.0) &&                                   \
        ((state)->value < FL(0.25) || (state)->value >= FL(1.0))) {    \
      int rms_shift = 0;                                             \
      (state)->value = RMS_FREXP((state)->value, &rms_shift);         \
      (state)->correction = RMS_LDEXP((state)->correction, -rms_shift); \
      (state)->exponent += rms_shift;                                \
    }                                                               \
    /* Bound silent decay below the least possible input contribution. */ \
    if ((state)->exponent < RMS_LOWEST_EXPONENT) {                    \
      (state)->value = (state)->correction = FL(0.0);                 \
      (state)->exponent = 0;                                         \
    }                                                               \
  } while (0)

/* Form c1*x*x from bounded mantissas, then align it with the stored energy.
   Only terms too small relative to that energy can underflow. */
#define RMS_UPDATE(coefficients, energy, sample) do {                 \
    const RMS_COEFS *rms_c = &(coefficients);                         \
    RMS_ENERGY *rms_e = &(energy);                                   \
    if (rms_c->c1 == FL(0.0)) break;                                 \
    cs_double rms_sample = (sample), rms_input = FL(0.0);             \
    if (rms_sample != FL(0.0)) {                                     \
      int rms_exponent = 0;                                         \
      cs_double rms_mantissa;                                       \
      RMS_SPLIT_SAMPLE(rms_sample, rms_mantissa, rms_exponent);        \
      rms_input = rms_c->weight * rms_mantissa * rms_mantissa;        \
      rms_exponent = 2 * rms_exponent + rms_c->weight_exponent;       \
      if (rms_e->value == FL(0.0)) {                                 \
        rms_e->exponent = rms_exponent;                              \
        rms_e->correction = FL(0.0);                                 \
      }                                                             \
      if (rms_exponent > rms_e->exponent) {                          \
        int rms_shift = rms_e->exponent - rms_exponent;              \
        rms_e->value = RMS_LDEXP(rms_e->value, rms_shift);            \
        rms_e->correction = RMS_LDEXP(rms_e->correction, rms_shift);  \
        rms_e->exponent = rms_exponent;                              \
      } else {                                                      \
        RMS_ALIGN_INPUT(rms_input, rms_exponent - rms_e->exponent);   \
      }                                                             \
    }                                                               \
    if (rms_c->c1 > FL(0.5)) {                                       \
      volatile cs_double rms_prior = rms_c->c2 * rms_e->value;        \
      volatile cs_double rms_residual =                             \
        RMS_FMA(rms_c->c2, rms_e->value, -rms_prior) -                \
        rms_c->c2 * rms_e->correction;                               \
      volatile cs_double rms_next = rms_prior + rms_input;           \
      volatile cs_double rms_applied = rms_next - rms_prior;         \
      rms_e->correction = (rms_applied - rms_input) - rms_residual;   \
      rms_e->value = rms_next;                                       \
    } else {                                                        \
      RMS_ADD_INPUT(rms_c->c1, rms_e, rms_input);                    \
    }                                                               \
    RMS_NORMALIZE(rms_e);                                           \
  } while (0)
#endif

static RMS_ENERGY rmsAccumulate(RMS_COEFS coefficients, RMS_ENERGY energy,
                                const cs_float *input, uint32_t n,
                                uint32_t end)
{
    if (coefficients.c1 == FL(0.0))
      return energy;
    for (; n < end; ++n) {
#if defined(RMS_REGISTER_ROUND) && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && \
    FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128
      const int scale_exp = coefficients.weight_exponent - energy.exponent;
      if (coefficients.c1 <= FL(0.5) && scale_exp >= -60 && scale_exp <= 60 &&
          energy.value >= FL(0.25) && energy.value < FL(1.0)) {
        cs_double scaled = coefficients.weight;
        RMS_ALIGN_INPUT(scaled, scale_exp);
        /* Compute the weighted square at the current energy scale. For
           frexp exponents in [-30, floor(-scale_exp/2)], both products
           stay normal and the input cannot raise the energy exponent. */
        const int max_exp = (-scale_exp - (scale_exp > 0)) / 2;
        for (; n < end; ++n) {
          const RMS_FLOAT sample = { .value = (cs_double)input[n] };
          const unsigned field = (sample.bits >> 23) & 0xffU;
          if (UNLIKELY(field - (126U - 30U) > (unsigned)(max_exp + 30) &&
                       (sample.bits << 1) != 0))
            break;
          RMS_ROUND(weighted, scaled * sample.value * sample.value);
          RMS_ADD_INPUT(coefficients.c1, &energy, weighted);
          if (UNLIKELY(energy.value < FL(0.25) || energy.value >= FL(1.0))) {
            RMS_NORMALIZE(&energy);
            ++n;
            break;
          }
        }
        if (n == end)
          break;
      }
#endif
      RMS_UPDATE(coefficients, energy, input[n]);
    }
    return energy;
}

/* Advance both detectors of a balance. */
static void rmsAccumulatePair(RMS_COEFS coefficients,
                              RMS_ENERGY *energy, const cs_float *input,
                              RMS_ENERGY *reference, const cs_float *compare,
                              uint32_t n, uint32_t end)
{
#ifdef USE_FLOAT
    *energy = rmsAccumulate(coefficients, *energy, input, n, end);
    *reference = rmsAccumulate(coefficients, *reference, compare, n, end);
#else
    /* One loop lets the processor overlap the two recurrences. */
    RMS_ENERGY q = *energy, r = *reference;
    for (; n < end; ++n) {
      RMS_UPDATE(coefficients, q, input[n]);
      RMS_UPDATE(coefficients, r, compare[n]);
    }
    *energy = q;
    *reference = r;
#endif
}

#define RMS_LEVEL(energy)                                           \
    RMS_LDEXP(RMS_SQRT(RMS_LDEXP((energy).value,                      \
                                 (energy).exponent % 2)),             \
              (energy).exponent / 2)

/* Keep the exponent separate until the gain is applied to a sample. */
static RMS_GAIN rmsGain(cs_double mantissa, int exponent)
{
    int shift = 0;
    if (mantissa == FL(0.0)) return (RMS_GAIN){FL(0.0), 0};
    mantissa = RMS_FREXP(mantissa, &shift);
    return (RMS_GAIN){mantissa, exponent + shift};
}

static RMS_GAIN rmsBalanceGain(RMS_ENERGY input, RMS_ENERGY reference)
{
    if (input.value != FL(0.0)) {
      reference.value /= input.value;
      reference.exponent -= input.exponent;
    }
    cs_double level = RMS_SQRT(RMS_LDEXP(reference.value, reference.exponent % 2));
    return rmsGain(level, reference.exponent / 2);
}

#ifdef USE_FLOAT
#define RMS_MIN_EXP FLT_MIN_EXP
#define RMS_MAX_EXP FLT_MAX_EXP
#else
#define RMS_MIN_EXP DBL_MIN_EXP
#define RMS_MAX_EXP DBL_MAX_EXP
#endif

#define RMS_APPLY_GAIN(result, sample, mantissa, exponent) do {             \
    const cs_double rms_signal = (sample);                                   \
    if ((exponent) >= RMS_MIN_EXP && (exponent) < RMS_MAX_EXP) {             \
      (result) = (cs_float)(rms_signal * RMS_LDEXP((mantissa), (exponent))); \
    } else {                                                                 \
      int rms_sample_exp = 0;                                                \
      const cs_double rms_sample = RMS_FREXP(rms_signal, &rms_sample_exp);    \
      (result) = (cs_float)RMS_LDEXP(rms_sample * (mantissa),                 \
                                     rms_sample_exp + (exponent));          \
    }                                                                        \
  } while (0)

static void rmsRamp(cs_float *output, const cs_float *input, uint32_t offset,
                    uint32_t end, RMS_GAIN previous, RMS_GAIN target)
{
    int exponent = target.exponent;
    if (target.mantissa == FL(0.0) ||
        (previous.mantissa != FL(0.0) && previous.exponent > exponent))
      exponent = previous.exponent;
    cs_double gain = RMS_LDEXP(previous.mantissa, previous.exponent - exponent);
    const cs_double final = RMS_LDEXP(target.mantissa, target.exponent - exponent);
    const cs_double increment = (final - gain) / (cs_double)(end - offset);
    if (exponent >= RMS_MIN_EXP && exponent < RMS_MAX_EXP) {
      const cs_double scale = RMS_LDEXP(FL(1.0), exponent);
      for (uint32_t n = offset; n < end; n++) {
        /* Round the scaled gain once before multiplying the sample. */
        RMS_ROUND(scaled, gain * scale);
        output[n] = (cs_float)(input[n] * scaled);
        gain += increment;
      }
      return;
    }
    for (uint32_t n = offset; n < end; n++) {
      RMS_APPLY_GAIN(output[n], input[n], gain, exponent);
      gain += increment;
    }
}

int32_t rmsset(CSOUND *csound, RMS *p)
{
    RMS_COEFFICIENTS((cs_double)*p->ihp * CS_TPIDSR, p->coefficients);
    if (!*p->istor)
      memset(&p->energy, 0, sizeof(p->energy));
    return OK;
}

int32_t gainset(CSOUND *csound, GAIN *p)
{
    RMS_COEFFICIENTS((cs_double)*p->ihp * CS_TPIDSR, p->coefficients);
    if (!*p->istor) {
      memset(&p->energy, 0, sizeof(p->energy));
      p->prva = (RMS_GAIN){FL(0.0), 0};
    }
    return OK;
}

int32_t balnset(CSOUND *csound, BALANCE *p)
{
    RMS_COEFFICIENTS((cs_double)*p->ihp * CS_TPIDSR, p->coefficients);
    if (!*p->istor) {
      memset(&p->energy, 0, sizeof(p->energy));
      memset(&p->reference, 0, sizeof(p->reference));
      p->prva = (RMS_GAIN){FL(0.0), 0};
    }
    return OK;
}

int32_t rms(CSOUND *csound, RMS *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early = p->h.insdshead->ksmps_no_end;
    uint32_t nsmps = CS_KSMPS;

    if (UNLIKELY(early)) nsmps -= early;
    RMS_ENERGY energy = rmsAccumulate(p->coefficients, p->energy, p->asig,
                                      offset, nsmps);
    p->energy = energy;
    *p->kr = (cs_float)RMS_LEVEL(energy);
    return OK;
}

int32_t gain(CSOUND *csound, GAIN *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t nsmps = CS_KSMPS;
    cs_float    *ar, *asig;
    RMS_GAIN a;
    asig = p->asig;
    ar = p->ar;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    if (UNLIKELY(offset >= nsmps))
      return OK;
    RMS_ENERGY q = rmsAccumulate(p->coefficients, p->energy, asig, offset, nsmps);
    p->energy = q;
    if (q.value > FL(0.0)) {
      /* Divide mantissas before restoring the level's exponent. */
      int target_exponent = 0;
      cs_double target = RMS_FREXP(*p->krms, &target_exponent);
      cs_double level = RMS_SQRT(RMS_LDEXP(q.value, q.exponent % 2));
      a = rmsGain(target / level, target_exponent - q.exponent / 2);
    }
    else
      a = rmsGain(*p->krms, 0);
    rmsRamp(ar, asig, offset, nsmps, p->prva, a);
    p->prva = a;
    return OK;
}

int32_t balance(CSOUND *csound, BALANCE *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t nsmps = CS_KSMPS;
    cs_float    *ar, *asig, *csig;
    asig = p->asig;
    csig = p->csig;
    ar = p->ar;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    if (UNLIKELY(offset >= nsmps))
      return OK;
    rmsAccumulatePair(p->coefficients, &p->energy, asig, &p->reference, csig,
                      offset, nsmps);
    const RMS_GAIN a = rmsBalanceGain(p->energy, p->reference);
    rmsRamp(ar, asig, offset, nsmps, p->prva, a);
    p->prva = a;
    return OK;
}


int32_t balance2(CSOUND *csound, BALANCE *p)
{
    IGN(csound);
    uint32_t offset = p->h.insdshead->ksmps_offset;
    uint32_t early  = p->h.insdshead->ksmps_no_end;
    uint32_t n, nsmps = CS_KSMPS;
    cs_float    *ar, *asig, *csig;
    RMS_ENERGY q = p->energy, r = p->reference;
    asig = p->asig;
    csig = p->csig;
    ar = p->ar;
    if (UNLIKELY(offset)) memset(ar, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ar[nsmps], '\0', early*sizeof(cs_float));
    }
    for (n = offset; n < nsmps; n++) {
      RMS_UPDATE(p->coefficients, q, asig[n]);
      RMS_UPDATE(p->coefficients, r, csig[n]);
      const RMS_GAIN a = rmsBalanceGain(q, r);
      RMS_APPLY_GAIN(ar[n], asig[n], a.mantissa, a.exponent);
    }
    p->energy = q;
    p->reference = r;
    return OK;
}

#undef RMS_ROUND

/*
 *   Set current lpc slot
 */
int32_t lpslotset(CSOUND *csound, LPSLOT *p)
{
    int32_t n;

    if (UNLIKELY(!(*p->islotnum >= 0 &&
                   (cs_double) *p->islotnum <= (INT32_MAX + 0.0) - MAX_LPC_SLOT)))
      return csound->InitError(csound, Str("LPC slot out of range\n"));
    n = (int32_t) *(p->islotnum);
    LPC_STATE *state = lpc_prepare_slot(csound, p->h.insdshead, n);
    if (UNLIKELY(state == NULL))
      return NOTOK;
    state->current_slot = n;
    return OK;
}

int32_t lpitpset(CSOUND *csound, LPINTERPOL *p)
{
    LPC_STATE *state = lpc_state(csound, p->h.insdshead);
    lpitp_deinit(csound, p);
    if (UNLIKELY(state == NULL || !(*p->islot1 >= 0 &&
                   (cs_double) *p->islot1 < state->slot_limit) ||
                 !(*p->islot2 >= 0 &&
                   (cs_double) *p->islot2 < state->slot_limit)))
      return csound->InitError(csound, Str("LPC slot is not allocated\n"));
  /* Get lpread pointers */
    p->lp1 = lpc_get_slot(state, (int32_t) *p->islot1);
    p->lp2 = lpc_get_slot(state, (int32_t) *p->islot2);
    if (UNLIKELY(p->lp1 == NULL || p->lp2 == NULL))
      return csound->InitError(csound, Str("LPC slot has no analysis\n"));

  /* Check if workable */

    if (UNLIKELY((!p->lp1->storePoles) || (!p->lp2->storePoles))) {
      return csound->InitError(csound, Str("lpinterpol works only "
                                           "with poles files..\n"));
    }
    if (UNLIKELY(p->lp1->npoles != p->lp2->npoles)) {
      return csound->InitError(csound, Str("The poles files "
                                           "have different pole count\n"));
    }

#if 0                   /* This is incorrect C */
    if (&p->kcoefs-p != &p->lp1->kcoefs-p->lp1)
      return csound->InitError(csound, Str("padding error\n"));
#endif

    p->npoles = p->lp1->npoles;
    csound->AuxAlloc(csound, (size_t)p->npoles * 8 * sizeof(cs_float), &p->aux);
    p->kcoefs = (cs_float*)p->aux.auxp;
    p->storePoles = 1;
    {
      LPREAD *q;
      csound->AuxAlloc(csound, sizeof(LPREAD), &p->slotaux);
      q = (LPREAD*)p->slotaux.auxp;
      /* Publish the LPC fields explicitly, not an unrelated opcode layout. */
      q->npoles = p->npoles;
      q->kcoefs = p->kcoefs;
      q->storePoles = 1;
      return lpc_publish_source(csound, p->h.insdshead, &p->source, q);
    }
}

int32_t lpinterpol(CSOUND *csound, LPINTERPOL *p)
{
    int32_t i,status;
    cs_float   *cp,*cp1,*cp2;
    cs_float   *poleMagn1 = p->kcoefs + 2*p->npoles;
    cs_float   *polePhas1 = poleMagn1 + p->npoles;
    cs_float   *poleMagn2 = polePhas1 + p->npoles;
    cs_float   *polePhas2 = poleMagn2 + p->npoles;
    cs_float   *interMagn = polePhas2 + p->npoles;
    cs_float   *interPhas = interMagn + p->npoles;

    /* RWD: guessing this... */
    if (UNLIKELY(p->lp1==NULL || p->lp2==NULL)) {
      return csound->PerfError(csound, &(p->h),
                               Str("lpinterpol: not initialised\n"));
    }
    cp1 =  p->lp1->kcoefs;
    cp2 =  p->lp2->kcoefs;

    for (i=0; i<p->npoles; i++) {
      poleMagn1[i] = *cp1++;
      polePhas1[i] = *cp1++;
      poleMagn2[i] = *cp2++;
      polePhas2[i] = *cp2++;
    }

    status = DoPoleInterpolation(p->npoles,poleMagn1,polePhas1,poleMagn2,
                                     polePhas2,*p->kmix,interMagn,interPhas);
    if (UNLIKELY(!status)) {
      return csound->PerfError(csound, &(p->h),
                               Str("Interpolation failed\n"));
    }

    cp = p->kcoefs;      /* This is where the coefs get stored */
    for (i=0; i<p->npoles; i++) {
      *cp++ = interMagn[i];
      *cp++ = interPhas[i];
    }
    return OK;
}


int32_t klimit(CSOUND *csound, LIMIT *p)
{
    IGN(csound);
    cs_float       sig=*p->sig, min=*p->min, max=*p->max;
    if (LIKELY((sig <= max) && (sig >= min))) {
      *p->ans = sig;
    }
    else {
     if ( min >= max) {
        *p->ans = FL(0.5) * (min + max);
      }
      else {
        if (sig > max)
          *p->ans = max;
        else
          *p->ans = min;
      }
    }
    return OK;
}

int32_t limit(CSOUND *csound, LIMIT *p)
{
    IGN(csound);
    cs_float       *ans, *asig;
    cs_float       min=*p->min, max=*p->max, aver;
    uint32_t    offset = p->h.insdshead->ksmps_offset;
    uint32_t    early  = p->h.insdshead->ksmps_no_end;
    uint32_t    n, nsmps = CS_KSMPS;
    ans = p->ans;
    asig  = p->sig;

    if (UNLIKELY(offset)) memset(ans, '\0', offset*sizeof(cs_float));
    if (UNLIKELY(early)) {
      nsmps -= early;
      memset(&ans[nsmps], '\0', early*sizeof(cs_float));
    }
    if (min >= max) {
      aver = (min + max) * FL(0.5);
      for (n=offset; n<nsmps; n++) {
        ans[n] = aver;
      }
    }
    else
      for (n=offset; n<nsmps; n++) {
        if ((asig[n] <= max) && (asig[n] >= min)) {
          ans[n] = asig[n];
        }
        else {
          if (asig[n] > max)
            ans[n] = max;
          else
            ans[n] = min;
        }
      }
    return OK;
}
