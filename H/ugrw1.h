/*
    ugrw1.h:
    Copyright (C) 1997 Robin Whittle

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

                                                        /*      UGRW1.H */
/* These files are based on Robin Whittle's
 *       ugrw1.c of 27 August 1996
 * and   ugrw1.h of 7 January 1995
 *
 * In February 1997, John Fitch reformatted the comments and
 * cleaned up some code in printksset() - which was working fine
 * but was inelegantly coded.
 *
 *
 * Copyright notice - Robin Whittle  25 February 1997
 *
 * Documentation files, and the original .c and .h files, with more
 * spaced out comments, are available from http://www.firstpr.com.au
 *
 * The code in both ugrw1 and ugrw2 is copyright Robin Whittle.
 * Permission is granted to use this in whole or in part for any
 * purpose, provided this copyright notice remains intact and
 * any alterations to the source code, including comments, are
 * clearly indicated as such.
 */

#pragma once

#include "csoundCore.h"

/*
 *      Unit generators by Robin Whittle                6 January 1996
 *      Header file containing data structures for UGRW1.C.
 */

 /* TABLEW data structure used by all the tablew subroutines. */

typedef struct {
        OPDS    h;
        cs_float   *xsig;          /* Input value to write to table. */
        cs_float   *xndx;          /* Index into the table where want to write */
        cs_float   *xfn;           /* Number of table we are writing to. */
        cs_float   *ixmode;        /* Index mode (optional parm).
                                 * 0 --> Use raw xfn and ixoff.
                                 * 1 --> Use these with a range of 0 to 1 for
                                 * the entire range of the table. */
        cs_float   *ixoff;         /* Offset (opt). Fixed value to add to ndx*/
        cs_float   *iwgmode;       /* Wrap and guard point mode (optional)
                                 *      0 --> Limit indx to between 0 table len
                                 *      1 --> Index wraps around modulo len
                                 *      2 --> Write with 0.5 step offset, and
                                 *            write both 0 and guard with the
                                 *             same data.  */

        /* Internal variable for previous state of xfn.  */
        int32    pfn;            /* Internal variable for what to multiply
                                 * the ndx and ixoff by. Set to 1 or table
                                 * length by tblwset() depending on ixmode.
                                 */
        int32    xbmul;          /* Internal variable for iwrap and igmode. */
        int32_t     iwgm;           /* Internal variable for offset. */
        cs_float   offset;         /* Pointer to data structure used to access
                                 * function table. tblwset() writes this, based
                                 * on the value of xfn.
                                 */
        FUNC    *ftp;
} TABLEW;

/* TABLENG data structure used by function tableng to return the
 * length of the table. */

typedef struct {
        OPDS    h;
        cs_float   *kout;          /* Output pointer */
        cs_float   *xfn;           /* Points to the number of the table. */
} TABLENG;

/* TABLEGPW data structure used by function tablegpw to write the
 * guard point of a specified table. (No output arguments) */

typedef struct {
        OPDS    h;
        cs_float   *xfn;           /* Points to number of table. */
} TABLEGPW;

/* TABLEMIX data structure used by function tablemix. */

typedef struct {
        OPDS    h;
        cs_float   *dft, *doff, *len, *s1ft, *s1off, *s1g, *s2ft, *s2off, *s2g;

        /* Storage to remember what the table numbers were from a previous k
           cycle, and to store pointers to their FUNC data structures. */
        int32_t     pdft;           /* Previous destination */
        int32_t     ps1ft, ps2ft;   /* source function table numbers. */
        FUNC    *funcd, *funcs1, *funcs2;
} TABLEMIX;

/* TABLECOPY data structure used by function tablecopy. */

typedef struct {
        OPDS    h;
        cs_float   *dft;           /* Destination function table number. */
        cs_float   *sft;           /* Source function table number */

        /* Storage to remember what the table numbers were from a previous k
           cycle, and to store pointers to their FUNC data structures. */
        int32_t     pdft;           /* Previous destination */
        int32_t     psft;           /* source function table numbers. */
        FUNC    *funcd, *funcs;
} TABLECOPY;

/* TABLERA data structure used by tablera subroutine. */

typedef struct {
        OPDS    h;
        cs_float   *adest;         /* A rate destination */
        cs_float   *kfn;           /* Number of table read */
        cs_float   *kstart;        /* Index mode within table */
        cs_float   *koff;          /* Offset to add to table index */

        /* Internal variable for previous state of xfn. */
        int32    pfn;            /* Pointer to function table data structure */
        FUNC    *ftp;
} TABLERA;

/* TABLEWA data structure used by tablewa subroutine. */

typedef struct {
        OPDS    h;
        cs_float   *kstart;        /* Index mode within table we start reading.
                                 * Note this is also an input argument.  First
                                 * we read it to determine where we should start
                                 * writing the a rate samples. When we have
                                 * finished we write to it the number of the
                                 * next location which should be written. */
        cs_float   *kfn;           /* Number of table we are reading from. */
        cs_float   *asig;          /* a rate input signal. */
        cs_float   *koff;          /* Offset to add to table index. */

        int32    pfn;            /* Pointer to function table. */
        FUNC    *ftp;
} TABLEWA;

/*****************************************************************************/
/*****************************************************************************/

/* RDTIME data structure for timek(), times(), instimset(), instimek()
   and instimes().  */

typedef struct {
        OPDS    h;
        cs_float   *rslt;
        uint64_t    instartk;
} RDTIME;

/*****************************************************************************/

        /* PRINTK data structure for printk() and printkset(). */
typedef struct {
        OPDS    h;
        cs_float   *ptime;         /* How much time to leave between each print*/
        cs_float   *val;           /* Value to print */
        cs_float   *space;         /* Spaces to insert before printing */
        cs_float   *named;
        cs_float   printat, ctime; /* Time when initialised; initialised */
        int32   pspace;         /* How many spaces to print */
        int32_t     initialised;    /* Non zero for initialised */
} PRINTK;

/* PRINTKS data structure for printks() and printksset()  */
typedef struct {
        OPDS    h;
        cs_float   *ifilcod;       /* File name */
        cs_float   *ptime;         /* How much time to leave between each print */
        cs_float   *kvals[VARGMAX-2];/* values to print */
        cs_float   printat, ctime; /* Time when initialised; Cycle time */
        int32_t     initialised;
        char    txtstring[8192]; /* Place to store the string printed */
        char* old;
        size_t  oldsize;         /* Bytes reserved for old, incl. terminator */
} PRINTKS;

/* an i-rate-only prints */
typedef struct {
        OPDS    h;
        cs_float   *ifilcod;       /* File name */
        cs_float   *kvals[VARGMAX-1];/* values to print */
} PRINTS;
/*****************************************************************************/

/* PEAK data structure for peakk() and peaka(). */
typedef struct {
        OPDS    h;
        cs_float   *kpeakout;      /* Pointer to k or a rate input variable. */
        cs_float   *xsigin;        /* Pointer to k rate input variable which,
                                 * if set to no zero, causes the ugen to
                                 * clear the accumulator.        */
} PEAK;

typedef struct {
        OPDS    h;
        cs_float   *val, *space, *named;
        cs_float   oldvalue;
        int32_t pspace;
} PRINTK2;

typedef struct {
        OPDS    h;
        cs_float   *iformat;
        cs_float   *val;
        cs_float   oldvalue;
} PRINTK3;

typedef struct {
        OPDS    h;
        cs_float   *ndx;
        cs_float   *dummy, dummy1;
} IOZ;

int32_t instimek(CSOUND*,RDTIME *p);
int32_t instimes(CSOUND*,RDTIME *p);
int32_t instimset(CSOUND*,RDTIME *p);

int32_t eventcycles(CSOUND*,RDTIME *p);
int32_t eventtime(CSOUND*,RDTIME *p);

int32_t elapsedcycles(CSOUND*,RDTIME *p);
int32_t elapsedtime(CSOUND*,RDTIME *p);


//int itablecopy(CSOUND*,TABLECOPY *p);
//int itablegpw(CSOUND*,TABLEGPW *p);
//int itablemix(CSOUND*,TABLEMIX *p);
//int itableng(CSOUND*,TABLENG *p);
//int itablew(CSOUND*,TABLEW *p);
//int ktablew(CSOUND*,TABLEW   *p);
//int ktablewkt(CSOUND*,TABLEW *p);
int32_t peaka(CSOUND*,PEAK *p);
int32_t peakk(CSOUND*,PEAK *p);
int32_t printk(CSOUND*,PRINTK *p);
int32_t printk2(CSOUND*,PRINTK2 *p);
int32_t printk4(CSOUND*,PRINTK2 *p);
int32_t printk2set(CSOUND*,PRINTK2 *p);
int32_t printks(CSOUND*,PRINTKS *p);
int32_t printks_S(CSOUND*,PRINTKS *p);
int32_t printkset(CSOUND*,PRINTK *p);
int32_t printksset(CSOUND*,PRINTKS *p);
int32_t printksset_S(CSOUND*,PRINTKS *p);
int32_t printksset_deinit(CSOUND*,PRINTKS *p);
int32_t printsset(CSOUND*,PRINTS *p);
int32_t printsset_S(CSOUND*,PRINTS *p);
int32_t printset_S(CSOUND*,PRINTS *p);
int32_t printk3(CSOUND*,PRINTK3 *p);
int32_t printk3set(CSOUND*,PRINTK3 *p);

//int tablecopy(CSOUND*,TABLECOPY *p);
//int tablecopyset(CSOUND*,TABLECOPY *p);
//int tablegpw(CSOUND*,TABLEGPW *p);
//int tablemix(CSOUND*,TABLEMIX *p);
//int tablemixset(CSOUND*,TABLEMIX *p);
//int tableng(CSOUND*,TABLENG *p);
//int tablera(CSOUND*,TABLERA *p);
//int tableraset(CSOUND*,TABLERA *p);
//int tablew(CSOUND*,TABLEW *p);
//int tablewa(CSOUND*,TABLEWA *p);
//int tablewaset(CSOUND*,TABLEWA *p);
//int tablewkt(CSOUND*,TABLEW *p);
//int tblsetw(CSOUND*,TABLEW *p);
//int tblsetwkt(CSOUND*,TABLEW *p);
int32_t timek(CSOUND*,RDTIME *p);
int32_t timesr(CSOUND*,RDTIME *p);
int32_t inz(CSOUND*,IOZ *p);
int32_t outz(CSOUND*,IOZ *p);

