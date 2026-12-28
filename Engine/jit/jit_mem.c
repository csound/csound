/*
  jit_mem.c: executable memory for the JIT.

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

#include "jit_backend.h"
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

/* The system can refuse: macOS does under the hardened runtime without the
   allow-jit entitlement, and so do some Linux security policies. */
void *jit_code_alloc(const uint8_t *code, size_t length, size_t *mapped) {
  size_t page = (size_t)getpagesize();
  size_t size = (length + page - 1) / page * page;
#if defined(__APPLE__) && defined(__aarch64__)
  void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (memory == MAP_FAILED)
    return NULL;
  pthread_jit_write_protect_np(0);
  memcpy(memory, code, length);
  pthread_jit_write_protect_np(1);
  sys_icache_invalidate(memory, length);
#else
  /* never writable and executable at once */
  void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANON, -1, 0);
  if (memory == MAP_FAILED)
    return NULL;
  memcpy(memory, code, length);
  if (mprotect(memory, size, PROT_READ | PROT_EXEC) != 0) {
    munmap(memory, size);
    return NULL;
  }
  __builtin___clear_cache((char *)memory, (char *)memory + length);
#endif
  *mapped = size;
  return memory;
}

void jit_code_free(void *code, size_t mapped) {
  if (code != NULL)
    munmap(code, mapped);
}
