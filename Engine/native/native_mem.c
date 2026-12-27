/*
  native_mem.c: executable memory for native UDOs on arm64 macOS.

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

#include "native_ir.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

/* Fails under the hardened runtime without the allow-jit entitlement. */
void *native_code_alloc(const uint32_t *code, size_t length, size_t *mapped) {
  size_t page = (size_t)getpagesize();
  size_t size = (length + page - 1) / page * page;
  void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (memory == MAP_FAILED)
    return NULL;
  pthread_jit_write_protect_np(0);
  memcpy(memory, code, length);
  pthread_jit_write_protect_np(1);
  sys_icache_invalidate(memory, length);
  *mapped = size;
  return memory;
}

void native_code_free(void *code, size_t mapped) {
  if (code != NULL)
    munmap(code, mapped);
}
