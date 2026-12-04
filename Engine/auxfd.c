/*
  auxfd.c:

  Copyright (C) 1991 Barry Vercoe, John ffitch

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

#include "csoundCore.h"                         /*      AUXFD.C         */

static CS_NOINLINE void auxchprint(CSOUND *, INSDS *, AUXCH *);
static CS_NOINLINE void fdchprint(CSOUND *, INSDS *, FDCH *);

/* allocate an auxds, or expand an old one */
/*    call only from init (xxxset) modules */

void csoundAuxAlloc(CSOUND *csound, size_t nbytes, AUXCH *auxchp)
{
  if (auxchp->auxp != NULL && nbytes == (size_t)auxchp->size) {
    memset(auxchp->auxp, 0, nbytes);
    return;
  }

  void *replacement = csound->Calloc(csound, nbytes);
  if (auxchp->auxp != NULL)
    csound->Free(csound, auxchp->auxp);
  else {
    AUXCH **chain = opcode_execution_auxiliary(csound);
    auxchp->nxtchp = *chain;
    *chain = auxchp;
  }
  auxchp->size = nbytes;
  auxchp->auxp = replacement;
  auxchp->endp = (char *)replacement + nbytes;
  if (UNLIKELY(csoundGetDebug(csound) & 0x01)) {
    INSDS *ip = opcode_execution_instrument(csound);
    if (ip != NULL)
      auxchprint(csound, ip, *opcode_execution_auxiliary(csound));
  }
}


void csoundAuxAllocAligned(CSOUND *csound, size_t nbytes, size_t align,
                           AUXCH *auxchp)
{
  void *replacement;

  /* A same-sized buffer can still need a stricter alignment. */
  if (auxchp->auxp != NULL && nbytes == (size_t)auxchp->size && align != 0 &&
      (align & (align - 1)) == 0 &&
      (uintptr_t)auxchp->auxp % align == 0) {
    memset(auxchp->auxp, 0, nbytes);
    return;
  }

  /* Validate and allocate before changing the buffer or its chain. A fatal
     allocation error must leave the old buffer and its metadata intact. */
  replacement = csoundCallocAligned(csound, nbytes, align);
  if (auxchp->auxp != NULL)
    csound->Free(csound, auxchp->auxp);
  else {                                  /* else link in new auxch blk */
    AUXCH **chain = opcode_execution_auxiliary(csound);
    auxchp->nxtchp = *chain;
    *chain = auxchp;
  }
  /* Install the replacement only after allocation succeeds. */
  auxchp->size = nbytes;
  auxchp->auxp = replacement;
  auxchp->endp = replacement == NULL ? NULL : (char*)replacement + nbytes;
  if (UNLIKELY(csoundGetDebug(csound) & 0x01)) {
    INSDS *ip = opcode_execution_instrument(csound);
    if (ip != NULL)
      auxchprint(csound, ip, *opcode_execution_auxiliary(csound));
  }
}


static uintptr_t alloc_thread(void *p) {
  AUXASYNC *pp = (AUXASYNC *) p;
  CSOUND *csound = pp->csound;
  AUXCH newm;
  char *ptr;
  if (pp->auxchp->auxp == NULL) {
    /* Allocate new memory */
    newm.size = pp->nbytes;
    newm.auxp = csound->Calloc(csound, pp->nbytes);
    newm.endp = (char*) newm.auxp + pp->nbytes;
    ptr = (char *) newm.auxp;
    newm  = *(pp->notify(csound, pp->userData, &newm));
    /* check that the returned pointer is not
       NULL and that is not the memory we have
       just allocated in case the old memory was
       never swapped back.
    */
    if (newm.auxp != NULL && newm.auxp != ptr)
      csound->Free(csound, newm.auxp);
  } else {
    csoundAuxAlloc(csound,pp->nbytes,pp->auxchp);
    pp->notify(csound, pp->userData, pp->auxchp);
  }
  return 0;
}



/* Allocate an auxds asynchronously and
   pass the newly allocated memory via a
   callback, where it can be swapped if necessary.
*/
int32_t csoundAuxAllocAsync(CSOUND *csound, size_t nbytes, AUXCH *auxchp,
		       AUXASYNC *as, aux_cb cb, void *userData) {
  as->csound = csound;
  as->nbytes = nbytes;
  as->auxchp = auxchp;
  as->notify = cb;
  as->userData = userData;
  if (UNLIKELY(csoundCreateThread(alloc_thread, as) == NULL))
    return CSOUND_ERROR;
  else
    return CSOUND_SUCCESS;
}


/* put fdchp into chain of fd's for this instr */
/*      call only from init (xxxset) modules   */

void csoundFDRecord(CSOUND *csound, FDCH *fdchp)
{
  INSDS *ip = opcode_execution_instrument(csound);
  FDCH **chain = opcode_execution_files(csound);
  fdchp->nxtchp = *chain;
  *chain = fdchp;
  if (UNLIKELY(csoundGetDebug(csound) & 0x01))
    fdchprint(csound, ip, *chain);
}

/* close a file and remove from fd chain */
/*  call only from inits, after csoundFDRecord */
void csoundFDClose(CSOUND *csound, FDCH *fdchp)
{
  FDCH    *prvchp = NULL, *nxtchp;
  INSDS *ip = opcode_execution_instrument(csound);

  FDCH **chain = opcode_execution_files(csound);
  nxtchp = *chain;              /* from current insds,  */
  while (LIKELY(nxtchp != NULL)) {            /* chain through fdlocs */
    if (UNLIKELY(nxtchp == fdchp)) {          /*   till find this one */
      void  *fd = fdchp->fd;
      if (LIKELY(fd)) {
	fdchp->fd = NULL;                     /* then delete the fd   */
	/* Do not wait for an active asynchronous file-worker borrow. */
	csoundFileClose(csound, fd, CSFILE_CLOSE_DEFER);
      }
      if (prvchp)
	prvchp->nxtchp = fdchp->nxtchp;       /* unlnk from fdchain   */
      else
	*chain = fdchp->nxtchp;
      if (UNLIKELY(csoundGetDebug(csound) & 0x01))
	fdchprint(csound, ip, *chain);
      return;
    }
    prvchp = nxtchp;
    nxtchp = nxtchp->nxtchp;
  }
  fdchprint(csound, ip, *chain);
  csound->Die(csound, Str("csoundFDClose: no record of fd %p\n"), fdchp->fd);
}

/* release all xds in instr auxp chain */
/*   called by insert at free_inactive_instances     */

void auxchfree_chain(CSOUND *csound, AUXCH **chain)
{
  while (*chain != NULL) {
    AUXCH *aux = *chain;
    *chain = aux->nxtchp;
    void *data = aux->auxp;
    memset(aux, 0, sizeof(*aux));
    csound->Free(csound, data);
  }
}

void auxchfree(CSOUND *csound, INSDS *ip)
{
  if (UNLIKELY(csoundGetDebug(csound) & 0x01))
    auxchprint(csound, ip, ip->auxchp);
  auxchfree_chain(csound, &ip->auxchp);
  if (UNLIKELY(csoundGetDebug(csound) & 0x01))
    auxchprint(csound, ip, ip->auxchp);
}

/* Do not wait for an active asynchronous file-worker borrow. */
void fdchclose_chain(CSOUND *csound, FDCH **chain)
{
  while (*chain != NULL) {
    FDCH *entry = *chain;
    void *fd = entry->fd;
    *chain = entry->nxtchp;
    if (fd != NULL) {
      entry->fd = NULL;
      csoundFileClose(csound, fd, CSFILE_CLOSE_DEFER);
    }
  }
}

void fdchclose(CSOUND *csound, INSDS *ip)
{
  if (UNLIKELY(csoundGetDebug(csound) & 0x01))
    fdchprint(csound, ip, ip->fdchp);
  fdchclose_chain(csound, &ip->fdchp);
  if (UNLIKELY(csoundGetDebug(csound) & 0x01))
    fdchprint(csound, ip, ip->fdchp);
}

/* print the xp chain for this insds blk */

static CS_NOINLINE void auxchprint(CSOUND *csound, INSDS *ip, AUXCH *chain)
{
  AUXCH *curchp;
  char *name = ip->instr != NULL ? ip->instr->insname : NULL;

  if (name)
    csoundMessage(csound, Str("auxlist for instr %s [%d] (%p):\n"),
		  name, ip->insno, ip);
  else
    csoundMessage(csound, Str("auxlist for instr %d (%p):\n"),
		  ip->insno, ip);
  /* chain through auxlocs */
  for (curchp = chain; curchp != NULL; curchp = curchp->nxtchp)
    csoundMessage(csound,
		  Str("\tauxch at %p: size %zu, auxp %p, endp %p\n"),
		  curchp, curchp->size, curchp->auxp, curchp->endp);
}

/* print the fd chain for this insds blk */

static CS_NOINLINE void fdchprint(CSOUND *csound, INSDS *ip, FDCH *chain)
{
  FDCH *curchp;
  char *name = ip->instr != NULL ? ip->instr->insname : NULL;

  if (name)
    csoundMessage(csound, Str("fdlist for instr %s [%d] (%p):"),
		  name, ip->insno, ip);
  else
    csoundMessage(csound, Str("fdlist for instr %d (%p):"), ip->insno, ip);
  /* chain through fdlocs */
  for (curchp = chain; curchp != NULL; curchp = curchp->nxtchp)
    csoundMessage(csound, Str("  fd %p in %p"), curchp->fd, curchp);
  csoundMessage(csound, "\n");
}
