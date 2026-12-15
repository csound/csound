/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef CSOUND_RT_AUDIO_WAIT_H
#define CSOUND_RT_AUDIO_WAIT_H

/* Wrap one native output wait only. Keep conversion, ring access, error
   reporting and recovery outside. The operation must fall through and
   must not call back into Csound. Older cores have a null reserved slot. */
#define CSOUND_OUTPUT_WAIT(cs, operation) do {                          \
    int32_t released_ = (cs)->SetOutputWait && (cs)->SetOutputWait(cs, 1); \
    operation;                                                          \
    if (released_) (cs)->SetOutputWait(cs, 0);                          \
  } while (0)

#endif
