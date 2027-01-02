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

#ifdef USE_JIT /* not in the Intel half of a universal macOS build */

#include "jit_backend.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#if defined(__APPLE__) && defined(__aarch64__)
#include <Security/Security.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

#ifdef _WIN32
/* An error can jump out of an opcode and through the code that called it.
   longjmp undoes each function on the way, so Windows has to know how, from a
   table. That comes after the code, with its offset in the last four bytes. The
   system can refuse memory for code, as with Arbitrary Code Guard. */
static RUNTIME_FUNCTION *function_table(uint8_t *memory, size_t size) {
  uint32_t offset;
  memcpy(&offset, memory + size - sizeof(offset), sizeof(offset));
  return offset == 0 ? NULL : (RUNTIME_FUNCTION *)(memory + offset);
}

void *jit_code_alloc(CSOUND *csound, const JIT_BYTES *code, size_t *mapped) {
  (void)csound;
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  const size_t page = info.dwPageSize;
  const size_t offset = (code->size + 15) & ~(size_t)15;
  const size_t table =
      (size_t)code->functionCount * sizeof(RUNTIME_FUNCTION);
  const uint32_t place = code->functionCount > 0 ? (uint32_t)offset : 0;
  const size_t size =
      (offset + table + sizeof(place) + page - 1) / page * page;
  DWORD before;
  uint8_t *memory =
      VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (memory == NULL)
    return NULL;
  memcpy(memory, code->bytes, code->size);
  RUNTIME_FUNCTION *entries = (RUNTIME_FUNCTION *)(memory + offset);
  for (int32_t i = 0; i < code->functionCount; i++) {
    entries[i].BeginAddress = code->functions[i].begin;
#ifndef _M_ARM64 /* where the record tells the length */
    entries[i].EndAddress = code->functions[i].end;
#endif
    entries[i].UnwindData = code->functions[i].unwind;
  }
  memcpy(memory + size - sizeof(place), &place, sizeof(place));
  /* never writable and executable at once */
  if (!VirtualProtect(memory, size, PAGE_EXECUTE_READ, &before) ||
      !FlushInstructionCache(GetCurrentProcess(), memory, size) ||
      (table > 0 && !RtlAddFunctionTable(function_table(memory, size),
                                         (DWORD)code->functionCount,
                                         (DWORD64)memory))) {
    VirtualFree(memory, 0, MEM_RELEASE);
    return NULL;
  }
  *mapped = size;
  return memory;
}

void jit_code_free(void *code, size_t mapped) {
  if (code == NULL)
    return;
  RUNTIME_FUNCTION *table = function_table(code, mapped);
  if (table != NULL)
    RtlDeleteFunctionTable(table);
  VirtualFree(code, 0, MEM_RELEASE);
}
#else
#if defined(__APPLE__) && defined(__aarch64__)
/* Under the hardened runtime, the app needs one of these. Without them, macOS
   ends the process in pthread_jit_write_protect_np or when the code runs. mmap
   can't tell us: it works once a library without the hardened runtime is
   loaded.

   An app with jit-write-allowlist may only write code from functions that it
   lists itself, which this isn't. There pthread_jit_write_protect_np ends the
   process too, whatever else the app has, and without the hardened runtime. */
static int32_t allowed;

static int32_t has_entitlement(SecTaskRef task, CFStringRef name) {
  CFTypeRef value = SecTaskCopyValueForEntitlement(task, name, NULL);
  int32_t has = value != NULL && CFEqual(value, kCFBooleanTrue);
  if (value != NULL)
    CFRelease(value);
  return has;
}

/* 1 unless the app is known to be without the hardened runtime */
static int32_t is_hardened(void) {
  SecCodeRef self = NULL;
  CFDictionaryRef info = NULL;
  uint32_t flags = kSecCodeSignatureRuntime;
  if (SecCodeCopySelf(kSecCSDefaultFlags, &self) == errSecSuccess &&
      SecCodeCopySigningInformation(self, kSecCSDefaultFlags, &info) ==
          errSecSuccess) {
    CFNumberRef value = CFDictionaryGetValue(info, kSecCodeInfoFlags);
    if (value == NULL ||
        !CFNumberGetValue(value, kCFNumberSInt32Type, &flags))
      flags = kSecCodeSignatureRuntime;
  }
  if (info != NULL)
    CFRelease(info);
  if (self != NULL)
    CFRelease(self);
  return (flags & kSecCodeSignatureRuntime) != 0;
}

static void find_allowed(void) {
  SecTaskRef task = SecTaskCreateFromSelf(NULL);
  if (task != NULL) {
    if (has_entitlement(task, CFSTR("com.apple.security.cs."
                                    "jit-write-allowlist"))) {
      CFRelease(task);
      return;
    }
    allowed =
        has_entitlement(task, CFSTR("com.apple.security.cs.allow-jit")) ||
        has_entitlement(task, CFSTR("com.apple.security.cs."
                                    "allow-unsigned-executable-memory")) ||
        has_entitlement(task, CFSTR("com.apple.security.cs."
                                    "disable-executable-page-protection"));
    CFRelease(task);
  }
  if (!allowed)
    allowed = !is_hardened();
}
#endif

/* The system can refuse, as some Linux security policies do. */
void *jit_code_alloc(CSOUND *csound, const JIT_BYTES *code, size_t *mapped) {
  (void)csound;
  size_t page = (size_t)getpagesize();
  size_t size = (code->size + page - 1) / page * page;
#if defined(__APPLE__) && defined(__aarch64__)
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, find_allowed);
  if (!allowed)
    return NULL;
  void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (memory == MAP_FAILED)
    return NULL;
  pthread_jit_write_protect_np(0);
  memcpy(memory, code->bytes, code->size);
  pthread_jit_write_protect_np(1);
  sys_icache_invalidate(memory, code->size);
#else
  /* never writable and executable at once */
  void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANON, -1, 0);
  if (memory == MAP_FAILED)
    return NULL;
  memcpy(memory, code->bytes, code->size);
  if (mprotect(memory, size, PROT_READ | PROT_EXEC) != 0) {
    munmap(memory, size);
    return NULL;
  }
  __builtin___clear_cache((char *)memory, (char *)memory + code->size);
#endif
  *mapped = size;
  return memory;
}

void jit_code_free(void *code, size_t mapped) {
  if (code != NULL)
    munmap(code, mapped);
}
#endif

#endif
