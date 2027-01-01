/*
  jit_c.c: C source for the JIT's IR. The tests compile it to check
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

#ifdef USE_JIT /* not in the Intel half of a universal macOS build */

#include "jit_ir.h"
#include <stdarg.h>
#include <stddef.h>

typedef struct {
  CSOUND *csound;
  char *data;
  size_t length, space;
} TEXT_BUFFER;

static void put(TEXT_BUFFER *out, const char *format, ...) {
  va_list args;
  va_start(args, format);
  int32_t length = vsnprintf(NULL, 0, format, args);
  va_end(args);
  if (length < 0)
    return;
  const size_t space = (size_t)length + 1;
  if (out->length + space > out->space) {
    out->space = 2 * out->space + space;
    out->data = out->csound->ReAlloc(out->csound, out->data, out->space);
  }
  va_start(args, format);
  vsnprintf(out->data + out->length, space, format, args);
  va_end(args);
  out->length += (size_t)length;
}

typedef struct { char text[64]; } OPERAND;

/* Where the frame has a base */
static int32_t base_slot(int32_t number) {
  return (int32_t)(offsetof(JIT_FRAME, bases) +
                   sizeof(char *) * (size_t)number);
}

/* The address of a variable. */
static OPERAND address(const JIR *ir, int32_t index) {
  const JIR_VALUE *v = &ir->values[index];
  OPERAND result;
  if (v->base > 0)
    snprintf(result.text, sizeof(result.text), "PTR(f, %d) + %d",
             (int)base_slot(v->base), (int)v->offset);
  else
    snprintf(result.text, sizeof(result.text),
             v->slot >= 0 ? "PTR(l, %d)" : "l + %d",
             (int)(v->slot >= 0 ? v->slot : v->offset));
  return result;
}

static OPERAND place(const JIR *ir, int32_t index) {
  OPERAND result;
  snprintf(result.text, sizeof(result.text), "%s(%.40s, 0)",
           ir->values[index].isBool ? "INT" : "REAL",
           address(ir, index).text);
  return result;
}

static OPERAND operand(const JIR *ir, int32_t index) {
  const JIR_VALUE *v = &ir->values[index];
  OPERAND result;
  if (v->inMemory)
    return place(ir, index);
  else
    snprintf(result.text, sizeof(result.text), "v%d", (int)index);
  return result;
}

#define FRAME_FIELD(field) ((int)offsetof(JIT_FRAME, field))
#define INSTANCE_FIELD(field) ((int)offsetof(INSDS, field))

/* The memory that the offsets of an opcode count from. */
static OPERAND body_base(int32_t base) {
  OPERAND result;
  if (base > 0)
    snprintf(result.text, sizeof(result.text), "PTR(f, %d)",
             (int)base_slot(base));
  else
    snprintf(result.text, sizeof(result.text), "l");
  return result;
}

/* One of the functions for inlined bodies, whose type has this name in C */
static OPERAND body_function(const char *type, uintptr_t function) {
  OPERAND result;
  snprintf(result.text, sizeof(result.text), "((%s)%lluu)", type,
           (unsigned long long)function);
  return result;
}

static void put_inner_call(TEXT_BUFFER *out, const JIR *ir,
                           const JIR_INSTR *in) {
  const JIT_BASE *body = &ir->bases[in->base];
  put(out, "    { char *op = %s + %d, *own = PTR(op, %d);\n",
      body_base(in->base).text, (int)in->arg, (int)offsetof(OPDS, insdshead));
  put(out, "      PTR(own, %d) = op;\n", INSTANCE_FIELD(pds));
  put(out, "      if ((error = ((CALL)PTR(op, %d))(csound, op))) goto failed;\n",
      (int)offsetof(OPDS, perf));
  put(out, "      if (!PTR(%s, %d) || PTR(own, %d) != op || !own[%d])\n"
           "        goto resume; }\n", body_base(body->from).text,
      (int)body->offset + (int)offsetof(UOPCODE, ip), INSTANCE_FIELD(pds),
      INSTANCE_FIELD(actflg));
}

static void put_call(TEXT_BUFFER *out, const JIR *ir, const JIR_INSTR *in) {
  if (in->base > 0) {
    put_inner_call(out, ir, in);
    return;
  }
  put(out, "    { char *op = l + %d;\n", (int)in->arg);
  put(out, "      PTR(ip, %d) = op;\n", INSTANCE_FIELD(pds));
  put(out, "      if ((error = ((CALL)PTR(op, %d))(csound, op))) goto failed;\n",
      (int)offsetof(OPDS, perf));
  if (ir->instr->opcode_info != NULL)
    put(out, "      if (!PTR(udo, %d)) goto resume;\n",
        (int)offsetof(UOPCODE, ip));
  put(out, "      if (PTR(ip, %d) != op || !ip[%d]) goto resume; }\n",
      INSTANCE_FIELD(pds), INSTANCE_FIELD(actflg));
}

#define ARRAY_FIELD(field) ((int)offsetof(ARRAYDAT, field))

/* The address of an element for the inline code, or NULL to call the opcode. */
static void put_element_function(TEXT_BUFFER *out) {
  /* C does not say what a number that does not fit becomes. Here it is out of
     range, and what is not a number is what the processor makes of it. */
  put(out, "static int32_t whole(real x) {\n"
           "#ifdef __aarch64__\n  if (x != x) return 0;\n#endif\n"
           "  return x > -1 && x < 2147483648.0 ? (int32_t)x : -1;\n}\n");
  put(out, "static char *element(char *array, char *type, int64_t size,\n"
           "                     int32_t write, int32_t count, int32_t i,\n"
           "                     int32_t j) {\n");
  put(out, "  int32_t *sizes = (int32_t *)PTR(array, %d);\n",
      ARRAY_FIELD(sizes));
  put(out, "  if (!sizes || INT(array, %d) != count || PTR(array, %d) != type ||\n"
           "      INT(array, %d) != size || (write && PTR(array, %d)))\n"
           "    return 0;\n", ARRAY_FIELD(dimensions), ARRAY_FIELD(arrayType),
      ARRAY_FIELD(arrayMemberSize), ARRAY_FIELD(storage));
  put(out, "  if (i < 0 || i >= sizes[0]) return 0;\n"
           "  if (count == 2 && (j < 0 || j >= sizes[1])) return 0;\n"
           "  int64_t at = count == 2 ? (int64_t)i * sizes[1] + j : i;\n");
  put(out, "  if ((at + 1) * size > *(int64_t *)(array + %d) || !PTR(array, %d))"
           "\n    return 0;\n  return PTR(array, %d) + at * size;\n}\n",
      ARRAY_FIELD(allocated), ARRAY_FIELD(data), ARRAY_FIELD(data));
}

static OPERAND element_index(const JIR *ir, int32_t value, int32_t fixed) {
  OPERAND result;
  if (value >= 0)
    snprintf(result.text, sizeof(result.text), "whole(%.50s)",
             operand(ir, value).text);
  else
    snprintf(result.text, sizeof(result.text), "%d", (int)fixed);
  return result;
}

/* Call the opcode at op, which finds its operands in memory. */
static void put_opcode(TEXT_BUFFER *out, const JIR *ir, const JIR_INSTR *in) {
  const int32_t operands[3] = {in->a, in->b, in->c};
  for (int32_t j = 0; j < 3; j++) {
    const JIR_VALUE *value = operands[j] < 0 ? NULL : &ir->values[operands[j]];
    if (value != NULL && value->kind != JIR_CONSTANT && !value->inMemory &&
        value->defs > 0)
      put(out, "        %s = v%d;\n", place(ir, operands[j]).text,
          (int)operands[j]);
  }
  if (in->base > 0) {
    put(out, "        if ((error = %s(f, %d, %d))) goto failed;\n",
        body_function("FALL_BACK", (uintptr_t)jit_fall_back).text, (int)in->base,
        (int)in->arg);
  } else {
    put(out, "        PTR(ip, %d) = op;\n", INSTANCE_FIELD(pds));
    put(out, "        if ((error = ((CALL)PTR(op, %d))(csound, op)))"
             " goto failed;\n", (int)offsetof(OPDS, perf));
  }
  if (in->dst >= 0 && !ir->values[in->dst].inMemory)
    put(out, "        v%d = %s;\n", (int)in->dst, place(ir, in->dst).text);
}

static void put_array(TEXT_BUFFER *out, const JIR *ir, const JIR_INSTR *in) {
  const int32_t blocks =
      in->op == JIR_ARRAY_GET_BLOCK || in->op == JIR_ARRAY_SET_BLOCK;
  put(out, "    { char *op = %s + %d, *array = PTR(op, %d);\n",
      body_base(in->base).text, (int)in->arg,
      (int)jit_ir_array_slot(in->op));
  if (in->op == JIR_ARRAY_LENGTH) {
    put(out, "      if (INT(array, %d) >= %d) %s = INT(PTR(array, %d), %d);\n",
        ARRAY_FIELD(dimensions), (int)in->fixed[0], operand(ir, in->dst).text,
        ARRAY_FIELD(sizes), 4 * (int)(in->fixed[0] - 1));
  } else {
    put(out, "      char *at = element(array, (char *)%lluu, %s, %d, %d,\n",
        (unsigned long long)(uintptr_t)in->type, blocks ? "size" : "sizeof(real)",
        !jit_ir_array_reads(in->op), (int)in->dimensions);
    put(out, "                         %s, %s);\n",
        element_index(ir, in->b, in->fixed[0]).text,
        element_index(ir, in->c, in->fixed[1]).text);
    if (in->op == JIR_ARRAY_GET)
      put(out, "      if (at) %s = REAL(at, 0);\n", operand(ir, in->dst).text);
    else if (in->op == JIR_ARRAY_SET)
      put(out, "      if (at) REAL(at, 0) = %s;\n", operand(ir, in->a).text);
    else if (in->op == JIR_ARRAY_GET_BLOCK)
      put(out, "      if (at) memcpy(PTR(op, %d), at, size);\n",
          (int)offsetof(ARRAY_GET, out));
    else
      put(out, "      if (at) memcpy(at, PTR(op, %d), size);\n",
          (int)offsetof(ARRAY_SET, value));
  }
  put(out, "      else {\n");
  put_opcode(out, ir, in);
  put(out, "      } }\n");
}

static void put_sample(TEXT_BUFFER *out, const JIR *ir, const JIR_INSTR *in) {
  const OPERAND index = operand(ir, in->b);
  const OPERAND audio = address(ir, in->fixed[0]);
  put(out, "    { char *op = %s + %d;\n", body_base(in->base).text,
      (int)in->arg);
  put(out, "      if (%s >= 0 && %s < (real)(last / sizeof(real)) &&\n",
      index.text, index.text);
  put(out, "          (uint64_t)%s >= first / sizeof(real))\n", index.text);
  if (in->op == JIR_SAMPLE_GET)
    put(out, "        %s = REAL(%s, (uint64_t)%s * sizeof(real));\n",
        operand(ir, in->dst).text, audio.text, index.text);
  else
    put(out, "        REAL(%s, (uint64_t)%s * sizeof(real)) = %s;\n",
        audio.text, index.text, operand(ir, in->a).text);
  put(out, "      else {\n");
  put_opcode(out, ir, in);
  put(out, "      } }\n");
}

char *jit_c_emit(CSOUND *csound, const JIR *ir) {
  static const char *operators[] = {"", "+", "-", "*", "/", "", "", "",
                                    "", "", "", "", "", "", ">",
                                    ">=", "<", "<=", "==", "!=", "&&", "||"};
  static const char *unary[] = {"fabs", "sqrt", "floor", "ceil", "nearbyint",
                                "trunc"};
  TEXT_BUFFER out = {csound, NULL, 0, 0};
  put(&out, "#include <math.h>\n#include <stdint.h>\n#include <string.h>\n"
            "typedef %s real;\n",
      sizeof(cs_float) == sizeof(cs_double) ? "double" : "float");
  put(&out, "typedef int32_t (*CALL)(char *, char *);\n"
            "typedef void (*ENTER)(char *, int64_t);\n"
            "typedef int32_t (*LEAVE)(char *, int64_t);\n"
            "typedef int32_t (*FALL_BACK)(char *, int64_t, int64_t);\n");
  put(&out, "#define REAL(p, o) (*(real *)((p) + (o)))\n"
            "#define INT(p, o) (*(int32_t *)((p) + (o)))\n"
            "#define COUNT(p, o) (*(uint64_t *)((p) + (o)))\n"
            "#define PTR(p, o) (*(char **)((p) + (o)))\n");
  if (ir->arrays)
    put_element_function(&out);
  put(&out, "int32_t jit_code(char *f) {\n"
            "  int32_t status = 0, error = 0;\n"
            "  char *l = PTR(f, %d), *csound = PTR(f, %d);\n",
      FRAME_FIELD(lclbas), FRAME_FIELD(csound));
  put(&out, "  uint64_t i, first = COUNT(f, %d), last = COUNT(f, %d);\n",
      FRAME_FIELD(firstByte), FRAME_FIELD(endByte));
  put(&out, "  uint64_t size = COUNT(f, %d), edges = COUNT(f, %d);\n",
      FRAME_FIELD(blockBytes), FRAME_FIELD(edges));
  put(&out, "  char *ip = PTR(f, %d), *udo = PTR(f, %d);\n", FRAME_FIELD(ip),
      FRAME_FIELD(udo));
  put(&out, "  real **ar = (real **)PTR(f, %d);\n", FRAME_FIELD(ar));
  put(&out, "  uint64_t n = COUNT(f, %d), end = COUNT(f, %d);\n",
      FRAME_FIELD(sample), FRAME_FIELD(end));
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *v = &ir->values[i];
    const char *type = v->isBool ? "int32_t" : "real";
    if (v->first < 0 || v->inMemory)
      continue;
    if (v->kind == JIR_CONSTANT)
      put(&out, "  const real v%d = %a;\n", (int)i, (cs_double)v->number);
    else if (v->kind == JIR_TEMPORARY)
      put(&out, "  %s v%d = 0;\n", type, (int)i);
    else
      put(&out, "  %s v%d = %s;\n", type, (int)i, place(ir, i).text);
  }
  for (int32_t i = 0; i < ir->codeCount; i++)
    if (jit_ir_hoisted(ir, &ir->code[i]))
      put(&out, "  %s = *ar[%d];\n", operand(ir, ir->code[i].dst).text,
          (int)ir->code[i].arg);
  put(&out, "  do {\n");
  int32_t loop = ir->shape == JIT_SAMPLE_LOOP;
  if (loop && ir->calls)
    put(&out, "    COUNT(ip, %d)++;\n", INSTANCE_FIELD(kcounter));
  for (int32_t i = 0; i < ir->codeCount; i++) {
    const JIR_INSTR *in = &ir->code[i];
    OPERAND dst = {""}, a = {""}, b = {""};
    if (in->dst >= 0) dst = operand(ir, in->dst);
    if (in->a >= 0) a = operand(ir, in->a);
    if (in->b >= 0) b = operand(ir, in->b);
    if (jit_ir_hoisted(ir, in))
      continue;
    switch (in->op) {
    case JIR_MOVE:
      put(&out, "    %s = %s;\n", dst.text, a.text);
      break;
    case JIR_FINITE_OR:
      put(&out, "    %s = isfinite(%s) ? %s : %s;\n", dst.text, a.text,
          a.text, b.text);
      break;
    case JIR_NOT:
      put(&out, "    %s = !%s;\n", dst.text, a.text);
      break;
    case JIR_ABS:
    case JIR_SQRT:
    case JIR_FLOOR:
    case JIR_CEIL:
    case JIR_ROUND:
    case JIR_TRUNC:
      put(&out, "    %s = %s(%s);\n", dst.text, unary[in->op - JIR_ABS],
          a.text);
      break;
    case JIR_FRACTION:
      put(&out, "    { double whole; %s = modf(%s, &whole); }\n", dst.text,
          a.text);
      break;
    case JIR_POWER_OF_TWO:
      put(&out, "    { uint64_t bits; double from = %s;\n"
                "      memcpy(&bits, &from, 8); bits <<= 52;\n"
                "      memcpy(&from, &bits, 8); %s = from; }\n",
          a.text, dst.text);
      break;
    case JIR_FUNCTION:
      if (in->c >= 0)
        put(&out, "    %s = ((real (*)(real, real))%lluu)(%s, %s);\n",
            dst.text, (unsigned long long)jit_function_address(in->arg),
            a.text, operand(ir, in->c).text);
      else
        put(&out, "    %s = ((real (*)(real))%lluu)(%s);\n", dst.text,
            (unsigned long long)jit_function_address(in->arg), a.text);
      break;
    case JIR_CHECK_POWER:
      put(&out, "    if (%s == 0 && %s == 0) { char *op = %s + %d;\n",
          a.text, b.text, body_base(in->base).text, (int)in->arg);
      put_opcode(&out, ir, in);
      put(&out, "    }\n");
      break;
    case JIR_CHECK_DIVISOR:
      put(&out, "    if (%s == 0)\n"
                "      ((void (*)(char *, int64_t))%lluu)(csound, 1);\n", a.text,
          (unsigned long long)(uintptr_t)jit_warn_zero_divisor);
      break;
    case JIR_LOAD_INPUT:
      put(&out, "    %s = ar[%d][%s];\n", dst.text, (int)in->arg,
          in->rate == JIR_SAMPLE ? "n" : "0");
      break;
    case JIR_STORE_OUTPUT:
      put(&out, "    ar[%d][n] = %s;\n", (int)in->arg, a.text);
      break;
    case JIR_CALL:
      put_call(&out, ir, in);
      break;
    case JIR_ENTER:
      put(&out, "    %s(f, %d);\n",
          body_function("ENTER", (uintptr_t)jit_enter).text, (int)in->arg);
      break;
    case JIR_LEAVE:
      put(&out, "    if (%s(f, %d)) goto resume;\n",
          body_function("LEAVE", (uintptr_t)jit_leave).text, (int)in->arg);
      break;
    case JIR_ARRAY_GET:
    case JIR_ARRAY_SET:
    case JIR_ARRAY_GET_BLOCK:
    case JIR_ARRAY_SET_BLOCK:
    case JIR_ARRAY_LENGTH:
      put_array(&out, ir, in);
      break;
    case JIR_SAMPLE_GET:
    case JIR_SAMPLE_SET:
      put_sample(&out, ir, in);
      break;
    case JIR_SPLAT:
      put(&out, "    %s = %s;\n", dst.text, a.text);
      break;
    case JIR_LOOP_BEGIN:
      put(&out, "    for (i = first; i < last; i += sizeof(real)) {\n");
      break;
    case JIR_LOOP_END:
      put(&out, "    }\n");
      break;
    case JIR_LOAD_AUDIO:
      put(&out, "    %s = REAL(%s, i);\n", dst.text,
          address(ir, in->arg).text);
      break;
    case JIR_STORE_AUDIO:
      put(&out, "    REAL(%s, i) = %s;\n", address(ir, in->arg).text, a.text);
      break;
    case JIR_CLEAR_EDGES:
      put(&out, "    for (i = 0; edges && i < size; i += sizeof(real))\n"
                "      if (i < first || i >= last) REAL(%s, i) = 0;\n",
          address(ir, in->arg).text);
      break;
    case JIR_COPY_EDGES:
      put(&out, "    for (i = 0; edges && i < size; i += sizeof(real))\n"
                "      if (i < first || i >= last)\n"
                "        REAL(%s, i) = REAL(%s, i);\n",
          address(ir, in->arg).text, address(ir, in->fixed[0]).text);
      break;
    case JIR_FIRST_SAMPLE:
      put(&out, "    %s = first < last ? REAL(%s, first) : 0;\n", dst.text,
          address(ir, in->arg).text);
      break;
    case JIR_MAY_JUMP:
      break;
    case JIR_LABEL:
      put(&out, "  L%d:;\n", (int)in->arg);
      break;
    case JIR_JUMP:
      put(&out, "    goto L%d;\n", (int)in->arg);
      break;
    case JIR_JUMP_IF:
    case JIR_JUMP_IF_NOT:
      put(&out, "    if (%s%s) goto L%d;\n",
          in->op == JIR_JUMP_IF ? "" : "!", a.text, (int)in->arg);
      break;
    default:
      put(&out, "    %s = %s %s %s;\n", dst.text, a.text, operators[in->op],
          b.text);
    }
  }
  if (loop && ir->calls) {
    put(&out, "    PTR(ip, %d) += sizeof(real);\n", INSTANCE_FIELD(spout));
    put(&out, "    PTR(ip, %d) += COUNT(f, %d);\n", INSTANCE_FIELD(spin),
        FRAME_FIELD(spinStep));
  }
  put(&out, loop ? "  } while (++n < end);\n" : "  } while (0);\n");
  put(&out, "  goto out;\n"
            "failed: status = %d; goto out;\nresume: status = %d;\nout:;\n",
      JIT_ERROR, JIT_RESUME);
  for (int32_t i = 0; i < ir->valueCount; i++) {
    const JIR_VALUE *v = &ir->values[i];
    if (v->kind == JIR_MEMORY && v->defs > 0 && !v->inMemory)
      put(&out, "  %s = v%d;\n", place(ir, i).text, (int)i);
  }
  put(&out, "  COUNT(f, %d) = n;\n  INT(f, %d) = error;\n",
      FRAME_FIELD(sample), FRAME_FIELD(error));
  put(&out, "  return status;\n}\n");
  return out.data;
}

#endif
