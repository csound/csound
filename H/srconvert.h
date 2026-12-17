/*
    srconvert.h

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

#ifndef SRCONVERT_H
#define SRCONVERT_H

#include "csoundCore.h"
#include "csound_type_system.h"
#include "csound_standard_types.h"

typedef struct {
  cs_float32 *bufferin, *bufferout; // buffers
  void   *data;  // converter state
  int32_t cnt;   // rw count
} CVTDAT;
  
typedef struct _SR_CONVERTER {
  cs_float32   ratio;  // src ratio
  int32_t insize, outsize; // input and output block sizes
  int32_t blocks;  // whole chunks staged when insize == outsize
  int32_t mode;   // conversion mode
  CVTDAT *dat; // converter data
  int32_t ncvt;   // no of converters
  CS_VARIABLE *var; // argument var
  CSOUND *csound;   
  INSDS *ip;  // calling insds
  cs_float *silence; // a zero input block, for an audio converter
} SR_CONVERTER;


/** the first mode that holds k values: SRC_HELD_K + n is converter n for
    audio, with k values and k arrays copied instead of converted */
#define SRC_HELD_K 5

/** converter initialisation
    one per argument
    mode - conversion mode (0 - 4), or the same + SRC_HELD_K
    ratio - conversion ratio (oversampling or 1/oversampling factor)
    in_ksmps, out_ksmps - audio block sizes on each side of the conversion
    var - the argument's variable, which gives its type
    value - the argument at init: an array gets a converter per member
    ip - calling insds (context)
*/
SR_CONVERTER *src_init(CSOUND *csound, int32_t mode,
                       cs_float32 ratio, CS_VARIABLE *var, const void *value,
                       INSDS *ip, int32_t in_ksmps, int32_t out_ksmps);

/** conversion de-initialisation
 */  
void src_deinit(CSOUND *csound, SR_CONVERTER *p);

/** sampling rate conversion
    in - signal to be converted, or NULL to convert silence, for a
         converter that has a silence block
    out - signal to be converted

    src is only performed on time-domain signals (a,k and arrays thereof)
    other variable types, and k and k arrays in a held mode, are simply copied
 */
int32_t src_convert(CSOUND *csoubnd, SR_CONVERTER *p, cs_float *in, cs_float *out);

#endif
