// Calls into and out of the JIT's code: the registers that must outlast them, and how
// Windows undoes them. See docs/jit-compiler.md.
#ifdef USE_JIT // not in the Intel half of a universal macOS build
#define __BUILDING_LIBCSOUND
#define NOMINMAX // for windows.h
#include "csoundCore.h"
#include "gtest/gtest.h"
extern "C" {
#include "jit.h"
#if defined(__aarch64__) || defined(_M_ARM64)
#define ON_ARM64
#include "../../Engine/jit/jit_arm64_encode.h"
#else
#include "../../Engine/jit/jit_x64_encode.h"
#endif
}
#include "jit_test_memory.h"
#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
#ifdef ON_ARM64
// x29 too, though the code only has to keep it for its caller
const std::vector<int> kept = {19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29};
const std::vector<int> keptFp = {8, 9, 10, 11, 12, 13, 14, 15};
enum { HALVES = 1, X = 31 }; // calls keep the low half of a vector register
#else
#ifdef _WIN32
const std::vector<int> kept = {X64_RBX, X64_RBP, X64_RSI, X64_RDI, 12, 13, 14, 15};
const std::vector<int> keptFp = {6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
const int calleeSpace = 32;
#else
const std::vector<int> kept = {X64_RBX, X64_RBP, 12, 13, 14, 15};
const std::vector<int> keptFp;
const int calleeSpace = 0;
#endif
enum { HALVES = 2, X = 16 };
#endif

struct Registers {
    uint64_t general[X], fp[16][HALVES];
};
// What the caller has in the registers that it expects to keep. Addresses of code are
// the hardest to tell from return addresses.
Registers callersValues() {
    Registers all{};
    for (int r : kept) all.general[r] = reinterpret_cast<uintptr_t>(&csoundCreate) + 16 + r;
    for (int r : keptFp)
        for (int half = 0; half < HALVES; ++half)
            all.fp[r][half] = 0x0123456789abcdefull * (2 * r + half + 1);
    return all;
}
const Registers callers = callersValues();

#ifdef ON_ARM64
void put(std::vector<uint8_t> &out, uint32_t instruction) {
    const auto *bytes = reinterpret_cast<const uint8_t *>(&instruction);
    out.insert(out.end(), bytes, bytes + sizeof(instruction));
}

void putNumber(std::vector<uint8_t> &out, int reg, uint64_t number) {
    put(out, A64_MOVZ(reg, number & 0xffff, 0));
    for (int shift = 16; shift < 64; shift += 16)
        put(out, A64_MOVK(reg, number >> shift & 0xffff, shift));
}

const int slot = 8; // where callWithValues has its last argument on the stack

// int32_t call(JIT_FRAME *, JIT_FN, Registers *after): call code with callersValues,
// and tell what is in those registers afterwards.
std::vector<uint8_t> callWithValues() {
    std::vector<uint8_t> code;
    const int stack = 31, link = 30, fp = 112, size = 176;
    const auto values = [&](int from, int general, int vectors, int step, bool store) {
        for (size_t i = 0; i < kept.size(); ++i) {
            const int at = general + 8 * (step ? static_cast<int>(i) : kept[i]);
            put(code, store ? A64_STR_X(kept[i], from, at) : A64_LDR_X(kept[i], from, at));
        }
        for (size_t i = 0; i < keptFp.size(); ++i) {
            const int at = vectors + 8 * (step ? static_cast<int>(i) : keptFp[i]);
            put(code, store ? A64_STR_D(keptFp[i], from, at) : A64_LDR_D(keptFp[i], from, at));
        }
    };
    const int inRegisters = static_cast<int>(offsetof(Registers, fp));
    put(code, A64_SUB_IMM(stack, stack, size));
    put(code, A64_STR_X(link, stack, 0));
    put(code, A64_STR_X(2, stack, slot));
    values(stack, 16, fp, 1, true);
    putNumber(code, 9, reinterpret_cast<uintptr_t>(&callers));
    values(9, 0, inRegisters, 0, false);
    put(code, A64_BLR(1));
    put(code, A64_LDR_X(9, stack, slot));
    values(9, 0, inRegisters, 0, true);
    values(stack, 16, fp, 1, false);
    put(code, A64_LDR_X(link, stack, 0));
    put(code, A64_ADD_IMM(stack, stack, size));
    put(code, A64_RET);
    return code;
}

// int32_t trash(CSOUND *, void *): an opcode that leaves nothing in any register that a
// function can change.
std::vector<uint8_t> trashEverything() {
    std::vector<uint8_t> code;
    putNumber(code, 0, 0xdeadbeefdeadbeefull);
    for (int r = 1; r < 18; ++r) put(code, A64_MOV_X(r, 0));
    for (int r = 0; r < 32; ++r)
        put(code, (r >= 8 && r < 16 ? 0x4e181c00u   // mov v.d[1], x0
                                    : 0x4e080c00u) // dup v.2d, x0
                      | static_cast<uint32_t>(r));
    put(code, A64_MOVZ(0, 0, 0));
    put(code, A64_RET);
    return code;
}
#else
#ifdef _WIN32
const int second = X64_RDX, third = 8;
#else
const int second = X64_RSI, third = X64_RDX;
#endif

void put(std::vector<uint8_t> &out, const X64_INSTR &in) {
    out.insert(out.end(), in.bytes, in.bytes + in.size);
}

// where callWithValues has its last argument on the stack
const int slot = calleeSpace + 16 * static_cast<int>(keptFp.size());

// int32_t call(JIT_FRAME *, JIT_FN, Registers *after): call code with callersValues,
// and tell what is in those registers afterwards.
std::vector<uint8_t> callWithValues() {
    std::vector<uint8_t> code;
    const int fp = calleeSpace;
    // with the return address and an even number of others, a multiple of 16
    const int size = slot + 8;
    for (int r : kept) put(code, x64_push(r));
    put(code, x64_alu_number(X64_SUB_R, 1, X64_RSP, nullptr, size));
    for (size_t i = 0; i < keptFp.size(); ++i)
        put(code, x64_store_pd(x64_at(X64_RSP, fp + 16 * static_cast<int>(i)), keptFp[i]));
    put(code, x64_store(1, x64_at(X64_RSP, slot), third));
    put(code, x64_mov(1, X64_RAX, second));
    put(code, x64_mov_number(10, reinterpret_cast<uintptr_t>(&callers)));
    const auto values = [&](int from, bool store) {
        for (int r : keptFp) {
            const X64_MEM at = x64_at(from, static_cast<int>(offsetof(Registers, fp)) + 16 * r);
            put(code, store ? x64_store_pd(at, r) : x64_load_pd(r, at));
        }
        for (int r : kept)
            put(code, store ? x64_store(1, x64_at(from, 8 * r), r) : x64_load(1, r, x64_at(from, 8 * r)));
    };
    values(10, false);
    put(code, x64_call(X64_RAX));
    put(code, x64_load(1, 10, x64_at(X64_RSP, slot)));
    values(10, true);
    for (size_t i = 0; i < keptFp.size(); ++i)
        put(code, x64_load_pd(keptFp[i], x64_at(X64_RSP, fp + 16 * static_cast<int>(i))));
    put(code, x64_alu_number(X64_ADD_R, 1, X64_RSP, nullptr, size));
    for (size_t i = kept.size(); i-- > 0;) put(code, x64_pop(kept[i]));
    put(code, x64_ret());
    return code;
}

// int32_t trash(CSOUND *, void *): an opcode that leaves nothing in any register that a
// function can change, nor in the stack that its caller has to leave it.
std::vector<uint8_t> trashEverything() {
    std::vector<uint8_t> code;
    put(code, x64_mov_number(X64_RAX, 0xdeadbeefdeadbeefull));
    for (int i = 0; i < calleeSpace; i += 8)
        put(code, x64_store(1, x64_at(X64_RSP, 8 + i), X64_RAX));
    for (int r = 0; r < 16; ++r) {
        if (r != X64_RSP && std::find(kept.begin(), kept.end(), r) == kept.end())
            put(code, x64_mov(1, r, X64_RAX));
        if (std::find(keptFp.begin(), keptFp.end(), r) == keptFp.end())
            put(code, x64_equal_pd(r, r)); // sets all bits, or none for NaN
    }
    put(code, x64_alu(X64_XOR_R, 0, X64_RAX, X64_RAX));
    put(code, x64_ret());
    return code;
}
#endif

using Caller = int32_t (*)(JIT_FRAME *, JIT_FN, Registers *);
Caller caller;
size_t callerSize;
// The code of the UDO, and then of the instrument. Then that of the UDO for several notes,
// and of the instrument between the calls that they run together.
enum { VOICES = 2 * JIT_SHAPES, STEPS = VOICES + JIT_VOICE_SIZES, CALLED = STEPS + 3 };
JIT_FN called[CALLED];
int calls, walks, fewestSavedFp, mostSavedFp, callsOf[CALLED];
const Registers *lastAfter; // of the call that is running
template <int shape> int32_t checked(JIT_FRAME *frame) {
    Registers after{};
    const Registers *outer = lastAfter;
    lastAfter = &after;
    const int32_t status = caller(frame, called[shape], &after);
    lastAfter = outer;
    ++callsOf[shape];
    if (calls++ == 0 || memcmp(&after, &callers, sizeof(after)) != 0)
        EXPECT_EQ(0, memcmp(&after, &callers, sizeof(after))) << "registers after call " << calls;
    return status;
}

template <int voices> void checkedVoices(JIT_FRAME *frames) { checked<voices>(frames); }

#ifdef _WIN32
#ifdef ON_ARM64
DWORD64 placeOf(const CONTEXT &context) { return context.Pc; }
DWORD64 stackOf(const CONTEXT &context) { return context.Sp; }
uint64_t general(const CONTEXT &context, int r) { return context.X[r]; }
const void *vectorIn(const CONTEXT &context, int r) { return &context.V[r]; }

int savedIn(const uint8_t *record) {
    uint32_t header;
    memcpy(&header, record, sizeof(header));
    EXPECT_EQ(1u, header >> 22 & 31) << "epilogues";
    int saved = 0;
    for (const uint8_t *code = record + 8; *code != 0xe4; ++code) {
        EXPECT_LT(code, record + 8 + 4 * (header >> 27));
        saved += (*code & 0xfe) == 0xd8 ? 2 : 0;
        code += (*code & 0xfe) == 0xd8 || (*code & 0xfc) == 0xc8; // these have two bytes
    }
    return saved;
}
#else
DWORD64 placeOf(const CONTEXT &context) { return context.Rip; }
DWORD64 stackOf(const CONTEXT &context) { return context.Rsp; }
uint64_t general(const CONTEXT &context, int r) { return (&context.Rax)[r]; } // numbered as in the code
const void *vectorIn(const CONTEXT &context, int r) { return &context.Xmm0 + r; }

int savedIn(const uint8_t *info) {
    int saved = 0;
    for (int i = 0; i < info[2]; ++i) {
        const int op = info[5 + 2 * i] & 15;
        saved += op == 8;
        i += op == 8 || op == 1; // these have another unit
    }
    return saved;
}
#endif
#endif

// From inside a function that compiled code called: undo the calls one by one, as an
// error does, up to the caller of that code.
void walk() {
#ifdef _WIN32
    CONTEXT context;
    RtlCaptureContext(&context);
    const DWORD64 end = reinterpret_cast<DWORD64>(caller);
    bool compiled = false;
    for (int depth = 0; depth < 100; ++depth) {
        const DWORD64 place = placeOf(context);
        if (place >= end && place < end + callerSize) {
            ++walks;
            EXPECT_TRUE(compiled);
            EXPECT_EQ(lastAfter, *reinterpret_cast<const Registers **>(stackOf(context) + slot)) << "stack pointer";
            for (int r : kept) EXPECT_EQ(callers.general[r], general(context, r)) << "register " << r;
            for (int r : keptFp) EXPECT_EQ(0, memcmp(callers.fp[r], vectorIn(context, r), sizeof(callers.fp[r]))) << "vector " << r;
            return;
        }
        DWORD64 base, frame;
        void *data;
        RUNTIME_FUNCTION *entry = RtlLookupFunctionEntry(place, &base, nullptr);
        ASSERT_NE(nullptr, entry) << "nothing known of the code at depth " << depth;
        for (JIT_FN fn : called)
            if (fn && base + entry->BeginAddress == reinterpret_cast<DWORD64>(fn)) {
                compiled = true;
                const int savedFp = savedIn(reinterpret_cast<const uint8_t *>(base + entry->UnwindData));
                fewestSavedFp = std::min(fewestSavedFp, savedFp);
                mostSavedFp = std::max(mostSavedFp, savedFp);
            }
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, place, entry, &context, &data, &frame,
                         nullptr);
    }
    ADD_FAILURE() << "the caller was not found";
#else
    ++walks;
#endif
}

std::vector<cs_double> perform(const std::string &orchestra, bool jit, bool inlined, const Memory &trash,
                            int notes = 1) {
    std::unique_ptr<CSOUND, decltype(&csoundDestroy)> cs(
        csoundCreate(nullptr, nullptr), csoundDestroy);
    // warnings of division by zero also come from inside a call
    csoundSetMessageCallback(cs.get(), [](CSOUND *, int, const char *format, va_list) {
        if (caller && strstr(format, "ivision by zero") != nullptr) walk();
    });
    csoundSetOption(cs.get(), "-n -d -m4");
    if (jit) csoundSetOption(cs.get(), inlined ? "--enable-jit-udo-inline" : "--enable-jit");
    struct Op { OPDS h; cs_float *result, *in; };
    csoundAppendOpcode(cs.get(), "trash", sizeof(OPDS), 0, "", "", nullptr,
                       reinterpret_cast<SUBR>(trash.code), nullptr);
    csoundAppendOpcode(cs.get(), "walk", sizeof(Op), 0, "k", "k", nullptr,
                       [](CSOUND *, void *op) -> int32_t {
                           *static_cast<Op *>(op)->result = *static_cast<Op *>(op)->in * 0.5;
                           if (caller) walk();
                           return OK;
                       }, nullptr);
    EXPECT_EQ(0, csoundCompileOrc(cs.get(), orchestra.c_str(), 0)) << orchestra;
    for (auto &fn : called) fn = nullptr;
    if (jit) {
        JIT_TEMPLATE *code = nullptr;
        for (OPCODINFO *info = cs->opcodeInfo; info; info = info->prv)
            if (!strcmp(info->name, "Test")) code = jit_of(info->ip);
        EXPECT_NE(nullptr, code);
        if (code == nullptr) return {};
        const JIT_FN checks[] = {checked<0>, checked<1>, checked<2>, checked<3>, checked<4>, checked<5>,
                                 nullptr, nullptr, nullptr, checked<9>, checked<10>, checked<11>};
        const JIT_VOICES_FN voices[] = {checkedVoices<6>, checkedVoices<7>, checkedVoices<8>};
        static_assert(std::size(checks) == std::size(called));
        // the UDO can be in the code of the instrument too
        for (int i = 0; i < (inlined ? 2 : 1) * JIT_SHAPES; ++i) {
            JIT_TEMPLATE *from = i < JIT_SHAPES ? code : jit_of(cs->engineState.instrtxtp[1]);
            if (from == nullptr) continue;
            JIT_CODE *shape = &from->shapes[i % JIT_SHAPES];
            if (inlined) shape = shape->inlined;
            called[i] = shape ? shape->fn : nullptr;
            if (called[i]) shape->fn = checks[i];
        }
        for (int i = 0; notes > 1 && i < JIT_VOICE_SIZES; ++i) {
            JIT_VOICES_FN &fn = code->shapes[JIT_SAMPLE_LOOP].voices[i];
            called[VOICES + i] = reinterpret_cast<JIT_FN>(fn); // the thunk ignores the result
            if (fn) fn = voices[i];
        }
        JIT_TEMPLATE *instr = jit_of(cs->engineState.instrtxtp[1]);
        for (int i = 0; notes > 1 && i < 3 && i < instr->stepCount; ++i) {
            JIT_FN &fn = instr->steps[i].code.fn;
            called[STEPS + i] = fn;
            if (fn) fn = checks[STEPS + i];
        }
    }
    for (int i = 0; i < notes; ++i)
        csoundEventString(cs.get(), ("i1 0 1 " + std::to_string(i)).c_str(), 0);
    EXPECT_EQ(0, csoundStart(cs.get()));
    std::vector<cs_double> output;
    for (int block = 0; block < 10 && csoundPerformKsmps(cs.get()) == 0; ++block)
        output.insert(output.end(), csoundGetSpout(cs.get()), csoundGetSpout(cs.get()) + 16);
#ifdef _WIN32
    const std::vector<JIT_FN> gone(std::begin(called), std::end(called));
    cs.reset();
    DWORD64 base;
    for (JIT_FN fn : gone)
        if (fn) EXPECT_EQ(nullptr, RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(fn), &base, nullptr));
#endif
    return output;
}

TEST(JitCalls, CallsKeepRegistersAndCanBeUndone) {
    const std::vector<uint8_t> code = callWithValues();
    Memory thunk(code), trash(trashEverything());
    ASSERT_NE(nullptr, thunk.code);
    ASSERT_NE(nullptr, trash.code);
    caller = reinterpret_cast<Caller>(thunk.code);
    callerSize = code.size();
    fewestSavedFp = 99;
    mostSavedFp = 0;
    for (const char *local : {"", " setksmps 1\n"})
        for (const char *call : {"", " kw walk kx\n trash\n kt = kt + kw\n",
                                 " kw Inner kx\n kt = kt + kw\n"}) // these calls, inlined
            for (int count : {0, 1, 2, 5, 9, 14, 30}) {
                SCOPED_TRACE(std::string(local) + call + std::to_string(count));
                std::string udo = "sr = 48000\nksmps = 16\n0dbfs = 1\nopcode Inner,k,k\n kx xin\n"
                                  " kw walk kx\n trash\n xout kw\nendop\nopcode Test,a,ak\n" +
                                  std::string(local) + " ain,kx xin\n kin = k(ain)\n kt = " +
                                  (count % 2 ? "0.1" : "frac(kx * 3)") + "\n"; // needs one more register
                std::string sum = " ksum = kt";
                for (int i = 0; i < count; ++i) {
                    const std::string k = "ks" + std::to_string(i), n = std::to_string(i + 1);
                    udo += " " + k + " init 0." + n + "\n " + k + " = " + k + " * 0.5 + kin * 0." + n +
                           (i % 3 ? "" : " + sin(kx * " + n + ")") + "\n";
                    sum += " + " + k;
                }
                udo += call + std::string(" kd = kx / (kx - kx)\n if kd > 0 then\n  kt = kt + 0.25\n endif\n") +
                       sum + "\n xout ain * 0.1 + a(ksum * 0.01)\nendop\ninstr 1\n a1 oscili 0.5, 330\n"
                       " k1 line 0.1, 0.1, 0.9\n a2 Test a1, k1\n out a2\nendin\n";
                calls = walks = 0;
                const Caller used = caller;
                caller = nullptr; // no walk from the interpreter
                const auto expected = perform(udo, false, false, trash);
                caller = used;
                const auto actual = perform(udo, true, strstr(call, "Inner") != nullptr, trash);
                ASSERT_EQ(160u, expected.size());
                ASSERT_EQ(expected.size(), actual.size());
                EXPECT_EQ(0, memcmp(expected.data(), actual.data(), expected.size() * sizeof(cs_double)));
                EXPECT_GT(calls, 0);
                EXPECT_GT(walks, 0);
            }
#ifdef _WIN32
    EXPECT_EQ(0, fewestSavedFp);
    EXPECT_EQ(static_cast<int>(keptFp.size()), mostSavedFp);
#endif
}

// The same for notes that run together. Only the code for them can be what runs here.
TEST(JitCalls, NotesTogetherKeepRegistersAndCanBeUndone) {
    const std::vector<uint8_t> code = callWithValues();
    Memory thunk(code), trash(trashEverything());
    ASSERT_NE(nullptr, thunk.code);
    callerSize = code.size();
    mostSavedFp = 0;
    for (int notes : {2, 4, 8})
        for (int count : {1, 2, 5, 14, 60, 200}) { // which take up to some pages of stack
            SCOPED_TRACE(std::to_string(notes) + " notes, " + std::to_string(count));
            std::string udo = "sr = 48000\nksmps = 16\n0dbfs = 1\nopcode Test,a,ak\n setksmps 1\n"
                              " ain,kx xin\n kin = k(ain)\n kt = " +
                              std::string(count % 2 ? "0.1" : "frac(kx * 3)") + "\n";
            std::string sum = " ksum = kt\n";
            for (int i = 0; i < count; ++i) {
                const std::string k = "ks" + std::to_string(i), n = std::to_string(i + 1);
                udo += " " + k + " init 0." + n + "\n " + k + " = " + k + " * 0.5 + kin * 0." + n +
                       (i % 3 ? "" : " + sin(kx * " + n + ")") + "\n";
                sum += " ksum = ksum + " + k + "\n";
            }
            udo += " kd = kx / (kx - kx)\n if kd > 0 then\n  kt = kt + 0.25\n endif\n" + sum +
                   " xout ain * 0.1 + a(ksum * 0.01)\nendop\ninstr 1\n a1 oscili 0.5, 330 + p4\n"
                   " k1 line 0.1, 0.1, 0.9\n k2 = k1 / (k1 - k1)\n a2 Test a1, k1\n"
                   " k2 = k1 / (k1 - k1)\n out a2\nendin\n";
            caller = nullptr;
            const auto expected = perform(udo, false, false, trash, notes);
            caller = reinterpret_cast<Caller>(thunk.code);
            calls = walks = 0;
            std::fill(std::begin(callsOf), std::end(callsOf), 0);
            const auto actual = perform(udo, true, false, trash, notes);
            ASSERT_EQ(160u, expected.size());
            ASSERT_EQ(expected.size(), actual.size());
            EXPECT_EQ(0, memcmp(expected.data(), actual.data(), expected.size() * sizeof(cs_double)));
#ifdef ON_ARM64
            const int size = std::min(notes, count > 100 ? 2 : count > 50 ? 4 : 8); // others need too much stack
#else
            const int size = std::min(notes, 4);
#endif
            for (int i = 0; i < JIT_VOICE_SIZES; ++i)
                EXPECT_EQ(2 << i == size ? 10 * notes / size : 0, callsOf[VOICES + i]);
            EXPECT_EQ(10 * notes, callsOf[STEPS]);
            EXPECT_EQ(10 * notes, callsOf[STEPS + 1]);
            // each part of the instrument warns once, and so does every sample of the UDO
            EXPECT_GE(walks, 10 * notes * 2 + 10 * 16 * notes / size);
        }
#ifdef _WIN32
    EXPECT_EQ(static_cast<int>(keptFp.size()), mostSavedFp);
#endif
}
} // namespace
#endif
