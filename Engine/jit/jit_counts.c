/*
  jit_counts.c: how often notes ran together, and why not, for --verbose=0x200.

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

#ifdef USE_JIT /* not in the Intel half of a universal macOS build */

#include "jit_ir.h"
#include "rendered_note.h"

/* There is one of these for each template that is compiled while the option
   for messages is on. Everything here does nothing without it. Notes are only
   counted where they can run together, which is not with -j, so there is one
   thread. */

JIT_COUNTS *jit_counts_find(CSOUND *csound, const INSTRTXT *instr) {
  const JIT_STATE *state = csoundQueryGlobalVariable(csound, "__jit");
  JIT_COUNTS *counts = state != NULL ? LOAD_LINK(state->counts) : NULL;
  while (counts != NULL && counts->instr != instr)
    counts = LOAD_LINK(counts->next);
  return counts;
}

JIT_COUNTS *jit_counts_add(CSOUND *csound, const INSTRTXT *instr,
                           const char *name) {
  JIT_STATE *state = csoundQueryGlobalVariable(csound, "__jit");
  JIT_COUNTS *counts = jit_counts_find(csound, instr);
  if (counts == NULL) {
    counts = csound->Calloc(csound, sizeof(JIT_COUNTS));
    counts->instr = instr;
    JIT_COUNTS **end = &state->counts; /* print them in the order given */
    while (*end != NULL)
      end = &(*end)->next;
    PUBLISH(*end, counts); /* under --realtime, notes may be looking */
  }
  snprintf(counts->name, sizeof(counts->name), "%s", name);
  return counts;
}

void jit_list_add(char *list, size_t size, const char *text) {
  size_t used = strlen(list), length = strlen(text);
  for (const char *at = list; (at = strstr(at, text)) != NULL; at++)
    if ((at == list || at[-1] == ' ') &&
        (at[length] == '\0' || at[length] == ','))
      return;
  if (used >= 3 && !strcmp(list + used - 3, "..."))
    return;
  if (used + length + sizeof(", , ...") > size)
    text = "..."; /* there is always room for this */
  snprintf(list + used, size - used, "%s%s", used ? ", " : "", text);
}

void jit_count_alone(CSOUND *csound, INSDS *ip) {
  const INSDS *next = LOAD_LINK(ip->nxtact), *before = LOAD_LINK(ip->prvact);
  JIT_COUNTS *counts = jit_counts_find(csound, ip->instr);
  if (counts == NULL || !note_render_begin(csound, ip, 0))
    return;
  counts->alone[jit_voices_why_alone(csound, ip)]++;
  note_render_end(csound, 0);
  counts->beside += (next != NULL && next->instr == ip->instr) ||
                    (before != NULL && before->instr == ip->instr);
}

void jit_counts_print(CSOUND *csound) {
  static const char *reasons[JIT_ALONE_REASONS] = {
      "it cannot run with others", "there was no other note",
      "it has another block size", "a UDO was defined again"};
  JIT_STATE *state = csoundQueryGlobalVariable(csound, "__jit");
  JIT_COUNTS *counts = state != NULL ? state->counts : NULL;
  if (counts != NULL && csound->oparms->numThreads > 1)
    csound->Message(csound, "JIT runs notes one at a time with -j\n");
  for (; counts != NULL; counts = counts->next) {
    uint64_t alone = 0;
    for (int32_t i = 0; i < JIT_ALONE_REASONS; i++)
      alone += counts->alone[i];
    if (alone + counts->together == 0)
      continue;
    csound->Message(csound, "JIT count %s: %llu note blocks, %llu together\n",
                    counts->name,
                    (unsigned long long)(alone + counts->together),
                    (unsigned long long)counts->together);
    if (counts->together > 0)
      csound->Message(csound, "JIT count %s: UDO calls run by 8: %llu, "
                      "by 4: %llu, by 2: %llu, alone: %llu\n", counts->name,
                      (unsigned long long)counts->calls[3],
                      (unsigned long long)counts->calls[2],
                      (unsigned long long)counts->calls[1],
                      (unsigned long long)counts->calls[0]);
    for (int32_t i = 0; i < JIT_ALONE_REASONS; i++)
      if (counts->alone[i] > 0)
        csound->Message(csound, "JIT count %s: %llu alone, %s\n",
                        counts->name, (unsigned long long)counts->alone[i],
                        reasons[i]);
    if (counts->beside > 0)
      csound->Message(csound, "JIT count %s: %llu of those were next to "
                      "another note\n", counts->name,
                      (unsigned long long)counts->beside);
    if (counts->why[0] != '\0')
      csound->Message(csound, "JIT count %s: %s\n", counts->name,
                      counts->why);
    counts->together = counts->beside = 0;
    memset(counts->alone, 0, sizeof(counts->alone));
    memset(counts->calls, 0, sizeof(counts->calls));
  }
}

#endif
