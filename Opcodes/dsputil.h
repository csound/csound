/*
    dsputil.h:

    Copyright (C) 1991 Dan Ellis, Barry Vercoe, John ffitch,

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

/****************************************************************/
/*  dsputil.h                                                   */
/* DSP utility functions for Csound - dispfft and pvoc          */
/* Header file - just declarations                              */
/* 20apr90 dpwe                                                 */
/****************************************************************/

#pragma once

#define     SPTS    (16)    /* SINC TABLE: How many points in each lobe   */
#define     SPDS    (6)     /*   (was 8)   How many sinc lobes to go out  */
#define     SBW     0.9     /* To compensate for short sinc, reduce bandw */

/* Predeclare static supporting functions */

void    Polar2Real_PVOC(CSOUND *, cs_float *, CSOUND_FFT_SETUP *);
void    RewrapPhase(cs_float *, int32, cs_float *);
void    FrqToPhase(cs_float *, int32, cs_float, cs_float, cs_float);
void    FetchIn(cs_float32 *, cs_float *, int32, cs_float);
void    ApplyHalfWin(cs_float *, cs_float *, int32);
void    addToCircBuf(const cs_float *, cs_float *, int32, int32, int32);
void    writeClrFromCircBuf(cs_float *, cs_float *, int32, int32, int32);
void    UDSample(PVOC_GLOBALS *, const cs_float *, cs_float, cs_float *, int32, int32, cs_float);
void    MakeSinc(PVOC_GLOBALS *);
void    PreWarpSpec(cs_float *, int32, cs_float, cs_float *);

