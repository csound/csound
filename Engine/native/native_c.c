/*
  native_c.c: C source for a native UDO's IR. The tests compile it to check
  the IR apart from the machine code.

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
#include <stdarg.h>

typedef struct {
  CSOUND *csound;
  char *data;
  size_t length, space;
} TEXT_BUFFER;

static void put(TEXT_BUFFER *out, const char *format, ...) {
  char line[256];
  va_list args;
  va_start(args, format);
  int32_t length = vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  if (out->length + (size_t)length + 1 > out->space) {
    out->space = 2 * out->space + sizeof(line);
    out->data = out->csound->ReAlloc(out->csound, out->data, out->space);
  }
  memcpy(out->data + out->length, line, (size_t)length + 1);
  out->length += (size_t)length;
}

char *native_c_emit(CSOUND *csound, const NIR *ir) {
  static const char *operators[] = {"", "+", "-", "*", "/", "", ">", ">=",
                                    "<", "<=", "==", "!=", "&&", "||"};
  const char *real = sizeof(cs_float) == sizeof(double) ? "double" : "float";
  TEXT_BUFFER out = {csound, NULL, 0, 0};
  put(&out, "#include <math.h>\n#include <stdint.h>\n"
            "int32_t native_udo(%s *l, %s **ar, uint64_t n, uint64_t end) {\n",
      real, real);
  for (int32_t i = 0; i < ir->guardCount; i++)
    put(&out, "  if (*(int32_t *)((char *)l + %d)) return 1;\n",
        (int)ir->guards[i]);
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const NIR_VALUE *v = &ir->values[i];
    const char *type = v->isBool ? "int32_t" : real;
    if (v->kind == NIR_CONSTANT)
      put(&out, "  const %s v%d = %a;\n", type, (int)i, (double)v->number);
    else if (v->kind == NIR_TEMPORARY)
      put(&out, "  %s v%d = 0;\n", type, (int)i);
    else if (v->loadArg >= 0)
      put(&out, "  %s v%d = *ar[%d];\n", type, (int)i, (int)v->loadArg);
    else
      put(&out, "  %s v%d = *(%s *)((char *)l + %d);\n", type, (int)i, type,
          (int)v->offset);
  }
  put(&out, "  do {\n");
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const NIR_INSTR *in = &ir->code[i];
    switch (in->op) {
    case NIR_MOVE:
      put(&out, "    v%d = v%d;\n", (int)in->dst, (int)in->a);
      break;
    case NIR_FINITE_OR:
      put(&out, "    v%d = isfinite(v%d) ? v%d : v%d;\n", (int)in->dst,
          (int)in->a, (int)in->a, (int)in->b);
      break;
    case NIR_NOT:
      put(&out, "    v%d = !v%d;\n", (int)in->dst, (int)in->a);
      break;
    case NIR_LOAD_INPUT:
      put(&out, "    v%d = ar[%d][n];\n", (int)in->dst, (int)in->arg);
      break;
    case NIR_STORE_OUTPUT:
      put(&out, "    ar[%d][n] = v%d;\n", (int)in->arg, (int)in->a);
      break;
    case NIR_LABEL:
      put(&out, "  L%d:;\n", (int)in->arg);
      break;
    case NIR_JUMP:
      put(&out, "    goto L%d;\n", (int)in->arg);
      break;
    case NIR_JUMP_IF:
    case NIR_JUMP_IF_NOT:
      put(&out, "    if (%sv%d) goto L%d;\n",
          in->op == NIR_JUMP_IF ? "" : "!", (int)in->a, (int)in->arg);
      break;
    default:
      put(&out, "    v%d = v%d %s v%d;\n", (int)in->dst, (int)in->a,
          operators[in->op], (int)in->b);
    }
  }
  put(&out, "  } while (++n < end);\n");
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const NIR_VALUE *v = &ir->values[i];
    if (v->kind == NIR_MEMORY && (v->written || v->loadArg >= 0))
      put(&out, "  *(%s *)((char *)l + %d) = v%d;\n",
          v->isBool ? "int32_t" : real, (int)v->offset, (int)i);
  }
  put(&out, "  return 0;\n}\n");
  return out.data;
}
