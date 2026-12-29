// The x86-64 parts of the JIT: instructions, executable memory and calls. See
// docs/jit-compiler.md.
#define __BUILDING_LIBCSOUND
#define NOMINMAX // for windows.h
#include "csoundCore.h"
#include "gtest/gtest.h"
extern "C" {
#include "jit.h"
#include "../../Engine/jit/jit_backend.h"
#include "../../Engine/jit/jit_x64_encode.h"
}
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace {
const char *const r64[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
const char *const r32[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
const char *const r8[] = {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
    "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};

std::string xmm(int number) { return "xmm" + std::to_string(number); }

std::string text(const char *size, const X64_MEM &mem) {
    std::string at = std::string(size) + " ptr [";
    at += mem.base == X64_NONE ? "rip" : r64[mem.base];
    if (mem.index != X64_NONE)
        at += std::string("+") + r64[mem.index] + "*" + std::to_string(1 << mem.shift);
    if (mem.offset >= 0) at += "+";
    return at + std::to_string(mem.offset) + "]";
}

struct Case {
    std::string source;
    X64_INSTR code;
};

std::vector<Case> cases() {
    std::vector<Case> all;
    auto add = [&](const std::string &source, X64_INSTR code) {
        all.push_back({source, code});
    };
    const int offsets[] = {0, 1, 127, 128, -128, -129, 0x12345678, -0x12345678};
    const int numbers[] = {0, 1, -1, 127, 128, -128, -129, 0x7fffffff,
                           -0x7fffffff - 1};
    const struct { X64_MATHS op; std::string name; } maths[] = {
        {X64_SQRT, "sqrt"}, {X64_ADD, "add"}, {X64_MUL, "mul"},
        {X64_SUB, "sub"}, {X64_DIV, "div"}};
    const struct { X64_BITS op; std::string name; } logic[] = {
        {X64_UNPCKL, "unpcklpd "}, {X64_MOVA, "movapd "}, {X64_AND, "andpd "},
        {X64_ANDN, "andnpd "}, {X64_OR, "orpd "}, {X64_XOR, "xorpd "}};
    const struct { X64_ALU op; std::string name; } alu[] = {
        {X64_ADD_R, "add "}, {X64_OR_R, "or "}, {X64_AND_R, "and "},
        {X64_SUB_R, "sub "}, {X64_XOR_R, "xor "}, {X64_CMP_R, "cmp "}};
    const struct { int number; const char *name; } conditions[] = {
        {X64_B, "b"}, {X64_AE, "ae"}, {X64_E, "e"}, {X64_NE, "ne"},
        {X64_BE, "be"}, {X64_A, "a"}, {X64_P, "p"}, {X64_NP, "np"},
        {X64_L, "l"}, {X64_GE, "ge"}, {X64_LE, "le"}, {X64_G, "g"}};

    for (int d = 0; d < 16; ++d) add("psllq " + xmm(d) + ", 52", x64_shift_left_52(d));

    // two registers, in every combination
    for (int d = 0; d < 16; ++d)
        for (int s = 0; s < 16; ++s) {
            const std::string x = xmm(d) + ", " + xmm(s);
            for (const auto &m : maths) {
                add(m.name + "sd " + x, x64_sd(m.op, d, s));
                add(m.name + "pd " + x, x64_pd(m.op, d, s));
            }
            for (const auto &l : logic) add(l.name + x, x64_bits(l.op, d, s));
            add("ucomisd " + x, x64_ucomisd(d, s));
            for (const X64_COMPARE how : {X64_EQUAL, X64_LESS, X64_LESS_EQUAL, X64_UNEQUAL})
                add("cmppd " + x + ", " + std::to_string(how), x64_compare_pd(d, s, how));
            add(std::string("movmskpd ") + r32[d] + ", " + xmm(s), x64_signs(d, s));
            for (const X64_ROUND how : {X64_DOWN, X64_UP, X64_TO_ZERO, X64_CURRENT}) {
                add("roundsd " + x + ", " + std::to_string(how), x64_round_sd(d, s, how));
                add("roundpd " + x + ", " + std::to_string(how), x64_round_pd(d, s, how));
            }
            add("cvttsd2si " + std::string(r32[d]) + ", " + xmm(s), x64_cvttsd2si(d, s));
            add("cvtsi2sd " + xmm(d) + ", " + r32[s], x64_cvtsi2sd(d, s));
            add(std::string("movzx ") + r32[d] + ", " + r8[s], x64_movzx_byte(d, s));
            add(std::string("imul ") + r64[d] + ", " + r64[s], x64_imul(d, s));
            for (int wide = 0; wide < 2; ++wide) {
                const char *const *r = wide ? r64 : r32;
                const std::string both = std::string(r[d]) + ", " + r[s];
                for (const auto &a : alu) add(a.name + both, x64_alu(a.op, wide, d, s));
                add("test " + both, x64_test(wide, d, s));
                add("mov " + both, x64_mov(wide, d, s));
            }
        }

    // memory: each base, index, scale and size of offset
    std::vector<X64_MEM> memory;
    for (int offset : offsets) {
        memory.push_back(x64_at(X64_NONE, offset));
        for (int base = 0; base < 16; ++base) {
            memory.push_back(x64_at(base, offset));
            for (int index = 0; index < 16; ++index)
                if (index != X64_RSP)
                    for (int shift = 0; shift < 4; ++shift)
                        memory.push_back(x64_indexed(base, index, shift, offset));
        }
    }
    int r = 0;
    for (const X64_MEM &mem : memory) {
        add("movsd " + xmm(r) + ", " + text("qword", mem), x64_load_sd(r, mem));
        add(std::string("mov ") + text("qword", mem) + ", " + r64[r], x64_store(1, mem, r));
        r = (r + 1) % 16;
        if (mem.index != X64_NONE && (mem.shift != 3 || mem.index % 5)) continue;
        for (int i = r; i < 16; i += 5) {
            const std::string q = text("qword", mem), w = text("dword", mem),
                              o = text("xmmword", mem), x = xmm(i) + ", ";
            for (const auto &m : maths)
                add(m.name + "sd " + x + q, x64_sd_mem(m.op, i, mem));
            for (const auto &l : logic) add(l.name + x + o, x64_bits_mem(l.op, i, mem));
            add("movsd " + q + ", " + xmm(i), x64_store_sd(mem, i));
            add("movhpd " + x + q, x64_load_high(i, mem));
            add("movhpd " + q + ", " + xmm(i), x64_store_high(mem, i));
            add("movupd " + x + o, x64_load_pd(i, mem));
            add("movupd " + o + ", " + xmm(i), x64_store_pd(mem, i));
            add(std::string("mov ") + r64[i] + ", " + q, x64_load(1, i, mem));
            add(std::string("mov ") + r32[i] + ", " + w, x64_load(0, i, mem));
            add("mov " + w + ", " + r32[i], x64_store(0, mem, i));
            add(std::string("movzx ") + r32[i] + ", " + text("byte", mem),
                x64_load_byte(i, mem));
            add(std::string("lea ") + r64[i] + ", " + q, x64_lea(i, mem));
            for (const auto &a : alu) {
                add(a.name + r64[i] + ", " + q, x64_alu_mem(a.op, 1, i, mem));
                add(a.name + r32[i] + ", " + w, x64_alu_mem(a.op, 0, i, mem));
            }
            add("call " + q, x64_call_mem(mem));
        }
        if (mem.base == X64_NONE) continue;
        for (int number : numbers)
            for (int wide = 0; wide < 2; ++wide) {
                const std::string at = text(wide ? "qword" : "dword", mem) + ", " +
                                       std::to_string(number);
                for (const auto &a : alu)
                    add(a.name + at, x64_alu_number(a.op, wide, 0, &mem, number));
                add("mov " + at, x64_store_number(wide, mem, number));
            }
    }

    // one register
    for (int d = 0; d < 16; ++d) {
        for (int number : numbers)
            for (const auto &a : alu) {
                const std::string n = ", " + std::to_string(number);
                add(a.name + r64[d] + n, x64_alu_number(a.op, 1, d, nullptr, number));
                add(a.name + r32[d] + n, x64_alu_number(a.op, 0, d, nullptr, number));
            }
        for (uint64_t number : {0x0ull, 0x1ull, 0xffffffffull})
            add(std::string("mov ") + r32[d] + ", " + std::to_string(number),
                x64_mov_number(d, number));
        for (uint64_t number : {0x100000000ull, 0x123456789abcdef0ull, ~0x0ull})
            add(std::string("movabs ") + r64[d] + ", " + std::to_string(number),
                x64_mov_number(d, number));
        for (int count : {2, 3, 63})
            add(std::string("shr ") + r64[d] + ", " + std::to_string(count),
                x64_shr(d, count));
        for (const auto &c : conditions)
            add(std::string("set") + c.name + " " + r8[d], x64_setcc(c.number, d));
        add(std::string("neg ") + r64[d], x64_neg(d));
        add(std::string("push ") + r64[d], x64_push(d));
        add(std::string("pop ") + r64[d], x64_pop(d));
        add(std::string("call ") + r64[d], x64_call(d));
    }
    // the assembler counts from the start of the instruction
    for (int distance : {0x12345, -0x12345}) {
        const std::string to = std::string(distance < 0 ? "" : "+") + std::to_string(distance);
        add("jmp ." + to, x64_jmp(distance - 5));
        for (const auto &c : conditions)
            add(std::string("j") + c.name + " ." + to, x64_jcc(c.number, distance - 6));
    }
    add("ret", x64_ret());
    return all;
}

#ifndef _WIN32 // these bytes are the same on Windows
// Assemble text into a library and return a symbol from it, or NULL.
const void *assemble(const std::string &source, const char *symbol) {
    char base[] = "/tmp/csound-jit-XXXXXX";
    if (mkdtemp(base) == nullptr) return nullptr;
    const std::string dir = base, s = dir + "/code.s", so = dir + "/code.so";
    std::ofstream(s) << source;
    const std::string command = "cc -shared -nostdlib -o " + so + " " + s;
    void *handle = system(command.c_str()) == 0
                       ? dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL) : nullptr;
    unlink(s.c_str());
    unlink(so.c_str());
    rmdir(base);
    return handle ? dlsym(handle, symbol) : nullptr;
}

std::string hex(const uint8_t *bytes, size_t size) {
    std::string all;
    char one[4];
    for (size_t i = 0; i < size; ++i) {
        snprintf(one, sizeof(one), "%02x ", bytes[i]);
        all += one;
    }
    return all;
}

TEST(JitX64, InstructionsMatchTheSystemAssembler) {
    if (system("cc --version >/dev/null 2>&1") != 0) GTEST_SKIP() << "no compiler";
    enum { ROOM = 16 }; // for each, filled up with int3
    const auto all = cases();
    std::string source = ".intel_syntax noprefix\n.text\n.globl code\n"
                         ".balign 16\ncode:\n";
    for (const auto &c : all) source += c.source + "\n.balign 16, 0xcc\n";
    source += ".section .note.GNU-stack,\"\",@progbits\n";
    const auto *code = static_cast<const uint8_t *>(assemble(source, "code"));
    ASSERT_NE(nullptr, code);
    int wrong = 0;
    for (size_t i = 0; i < all.size() && wrong < 20; ++i) {
        uint8_t expected[ROOM];
        memset(expected, 0xcc, sizeof(expected));
        ASSERT_LE(all[i].code.size, sizeof(all[i].code.bytes));
        memcpy(expected, all[i].code.bytes, all[i].code.size);
        if (memcmp(expected, code + i * ROOM, ROOM) != 0) {
            ++wrong;
            ADD_FAILURE() << all[i].source << "\n  here:      "
                          << hex(expected, ROOM) << "\n  assembler: "
                          << hex(code + i * ROOM, ROOM);
        }
    }
    RecordProperty("instructions", static_cast<int>(all.size()));
}
#endif

// The registers for the arguments of a function
#ifdef _WIN32
const int first = X64_RCX, second = X64_RDX, third = 8;
#else
const int first = X64_RDI, second = X64_RSI, third = X64_RDX;
#endif

struct Memory {
    size_t size = 0; // first, since setting code sets it
    void *code;
    explicit Memory(const std::vector<uint8_t> &bytes)
        : code(allocate(bytes, &size)) {}
    static void *allocate(const std::vector<uint8_t> &bytes, size_t *size) {
        JIT_BYTES all{};
        all.bytes = const_cast<uint8_t *>(bytes.data());
        all.size = bytes.size();
        return jit_code_alloc(&all, size);
    }
    ~Memory() { jit_code_free(code, size); }
};

void put(std::vector<uint8_t> &out, const X64_INSTR &in) {
    out.insert(out.end(), in.bytes, in.bytes + in.size);
}

TEST(JitX64, CodeRunsAndCannotBeWritten) {
    // double sum(const double *from, int64_t count): the square roots of all, or
    // 0 for none
    std::vector<uint8_t> code;
    put(code, x64_bits(X64_XOR, 0, 0));
    put(code, x64_alu(X64_XOR_R, 0, X64_RAX, X64_RAX));
    put(code, x64_test(1, second, second));
    put(code, x64_jcc(X64_LE, 0));
    const size_t skip = code.size(), loop = skip;
    put(code, x64_sd_mem(X64_SQRT, 5, x64_indexed(first, X64_RAX, 3, 0)));
    put(code, x64_sd(X64_ADD, 0, 5));
    put(code, x64_alu_number(X64_ADD_R, 1, X64_RAX, nullptr, 1));
    put(code, x64_alu(X64_CMP_R, 1, X64_RAX, second));
    put(code, x64_jcc(X64_L, 0));
    const int32_t back = static_cast<int32_t>(loop) - static_cast<int32_t>(code.size());
    memcpy(&code[code.size() - 4], &back, 4);
    const int32_t ahead = static_cast<int32_t>(code.size() - skip);
    memcpy(&code[skip - 4], &ahead, 4);
    put(code, x64_ret());
    const size_t length = code.size();

    for (size_t extra : {size_t(0), size_t(4096), size_t(100000)}) {
        code.resize(length + extra, 0xcc);
        Memory memory(code);
        ASSERT_NE(nullptr, memory.code);
        EXPECT_GE(memory.size, code.size());
        EXPECT_EQ(0, memcmp(memory.code, code.data(), code.size()));
        const auto sum = reinterpret_cast<cs_double (*)(const cs_double *, int64_t)>(memory.code);
        const cs_double values[] = {1, 4, 9, 2.25, 0};
        EXPECT_EQ(7.5, sum(values, 5));
        EXPECT_EQ(1, sum(values, 1));
        EXPECT_EQ(0, sum(values, 0));

#ifdef _WIN32
        MEMORY_BASIC_INFORMATION info;
        ASSERT_NE(0u, VirtualQuery(memory.code, &info, sizeof(info)));
        EXPECT_EQ(DWORD(PAGE_EXECUTE_READ), info.Protect);
#else
        std::ifstream maps("/proc/self/maps");
        std::string line;
        bool found = false;
        while (std::getline(maps, line)) {
            unsigned long from, to;
            char access[5] = "";
            if (sscanf(line.c_str(), "%lx-%lx %4s", &from, &to, access) != 3 ||
                reinterpret_cast<unsigned long>(memory.code) < from ||
                reinterpret_cast<unsigned long>(memory.code) >= to)
                continue;
            found = true;
            EXPECT_STREQ("r-xp", access);
        }
        EXPECT_TRUE(found);
#endif
    }
}

// What the comments in jit_x64_encode.h say of ucomisd and cvttsd2si.
TEST(JitX64, ComparisonsAndConversions) {
    const cs_double nan = std::numeric_limits<cs_double>::quiet_NaN();
    const cs_double values[] = {-1, 0, 1, nan};
    const struct { int cond; bool (*holds)(cs_double, cs_double); } conditions[] = {
        {X64_A, [](cs_double a, cs_double b) { return a > b; }},
        {X64_AE, [](cs_double a, cs_double b) { return a >= b; }},
        {X64_P, [](cs_double a, cs_double b) { return std::isnan(a) || std::isnan(b); }},
        {X64_E, [](cs_double a, cs_double b) { return !(a < b || a > b); }},
        {X64_B, [](cs_double a, cs_double b) { return !(a >= b); }},
        {X64_BE, [](cs_double a, cs_double b) { return !(a > b); }}};
    for (const auto &c : conditions)
        for (int opposite = 0; opposite < 2; ++opposite) {
            std::vector<uint8_t> code;
            put(code, x64_ucomisd(0, 1));
            put(code, x64_setcc(c.cond ^ opposite, 8));
            put(code, x64_movzx_byte(X64_RAX, 8));
            put(code, x64_ret());
            Memory memory(code);
            ASSERT_NE(nullptr, memory.code);
            const auto test = reinterpret_cast<int (*)(cs_double, cs_double)>(memory.code);
            for (cs_double a : values)
                for (cs_double b : values)
                    EXPECT_EQ(c.holds(a, b) != (opposite == 1), test(a, b) == 1)
                        << c.cond << " " << opposite << " " << a << " " << b;
        }
    std::vector<uint8_t> code;
    put(code, x64_cvttsd2si(X64_RAX, 0));
    put(code, x64_ret());
    Memory memory(code);
    ASSERT_NE(nullptr, memory.code);
    const auto convert = reinterpret_cast<int (*)(cs_double)>(memory.code);
    EXPECT_EQ(2, convert(2.9));
    EXPECT_EQ(-2, convert(-2.9));
    for (cs_double value : {nan, 1e10, -1e10, 2147483648.0})
        EXPECT_EQ(std::numeric_limits<int>::min(), convert(value)) << value;
}

// ---- Calls

#ifdef _WIN32
const std::vector<int> kept = {X64_RBX, X64_RBP, X64_RSI, X64_RDI, 12, 13, 14, 15};
const std::vector<int> keptFp = {6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
const int calleeSpace = 32;
#else
const std::vector<int> kept = {X64_RBX, X64_RBP, 12, 13, 14, 15};
const std::vector<int> keptFp;
const int calleeSpace = 0;
#endif

struct Registers {
    uint64_t general[16], fp[16][2];
};
// What the caller has in the registers that it expects to keep. Addresses of code are
// the hardest to tell from return addresses.
Registers callersValues() {
    Registers all{};
    for (int r : kept) all.general[r] = reinterpret_cast<uintptr_t>(&csoundCreate) + 16 + r;
    for (int r : keptFp)
        for (int half = 0; half < 2; ++half)
            all.fp[r][half] = 0x0123456789abcdefull * (2 * r + half + 1);
    return all;
}
const Registers callers = callersValues();

// int32_t call(JIT_FRAME *, JIT_FN, Registers *after): call code with callersValues,
// and tell what is in those registers afterwards.
std::vector<uint8_t> callWithValues() {
    std::vector<uint8_t> code;
    const int fp = calleeSpace, slot = fp + 16 * static_cast<int>(keptFp.size());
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

using Caller = int32_t (*)(JIT_FRAME *, JIT_FN, Registers *);
Caller caller;
size_t callerSize;
// The code of the UDO, and then of the instrument. Then that of the UDO for several notes,
// and of the instrument between the calls that they run together.
enum { VOICES = 2 * JIT_SHAPES, STEPS = VOICES + JIT_VOICE_SIZES, CALLED = STEPS + 3 };
JIT_FN called[CALLED];
int calls, walks, savedFp, mostSavedFp, callsOf[CALLED];
template <int shape> int32_t checked(JIT_FRAME *frame) {
    Registers after{};
    const int32_t status = caller(frame, called[shape], &after);
    ++callsOf[shape];
    if (calls++ == 0 || memcmp(&after, &callers, sizeof(after)) != 0)
        EXPECT_EQ(0, memcmp(&after, &callers, sizeof(after))) << "registers after call " << calls;
    return status;
}

template <int voices> void checkedVoices(JIT_FRAME *frames) { checked<voices>(frames); }

// From inside a function that compiled code called: undo the calls one by one, as an
// error does, up to the caller of that code.
void walk() {
#ifdef _WIN32
    CONTEXT context;
    RtlCaptureContext(&context);
    const DWORD64 end = reinterpret_cast<DWORD64>(caller);
    bool compiled = false;
    for (int depth = 0; depth < 100; ++depth) {
        if (context.Rip >= end && context.Rip < end + callerSize) {
            ++walks;
            EXPECT_TRUE(compiled);
            const DWORD64 *general = &context.Rax; // numbered as in the code
            for (int r : kept) EXPECT_EQ(callers.general[r], general[r]) << "register " << r;
            for (int r : keptFp) EXPECT_EQ(0, memcmp(callers.fp[r], &context.Xmm0 + r, 16)) << "xmm" << r;
            return;
        }
        DWORD64 base, frame;
        void *data;
        RUNTIME_FUNCTION *entry = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
        ASSERT_NE(nullptr, entry) << "nothing known of the code at depth " << depth;
        for (JIT_FN fn : called)
            if (fn && base + entry->BeginAddress == reinterpret_cast<DWORD64>(fn)) {
                compiled = true;
                const auto *info = reinterpret_cast<const uint8_t *>(base + entry->UnwindData);
                savedFp = 0;
                for (int i = 0; i < info[2]; ++i) {
                    const int op = info[5 + 2 * i] & 15;
                    savedFp += op == 8;
                    i += op == 8 || op == 1; // these have another unit
                }
                mostSavedFp = std::max(mostSavedFp, savedFp);
            }
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, entry, &context, &data, &frame,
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
            if (!strcmp(info->name, "Test")) code = info->ip->jit;
        EXPECT_NE(nullptr, code);
        if (code == nullptr) return {};
        const JIT_FN checks[] = {checked<0>, checked<1>, checked<2>, checked<3>, checked<4>, checked<5>,
                                 nullptr, nullptr, nullptr, checked<9>, checked<10>, checked<11>};
        const JIT_VOICES_FN voices[] = {checkedVoices<6>, checkedVoices<7>, checkedVoices<8>};
        static_assert(std::size(checks) == std::size(called));
        // the UDO can be in the code of the instrument too
        for (int i = 0; i < (inlined ? 2 : 1) * JIT_SHAPES; ++i) {
            JIT_TEMPLATE *from = i < JIT_SHAPES ? code : cs->engineState.instrtxtp[1]->jit;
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
        JIT_TEMPLATE *instr = cs->engineState.instrtxtp[1]->jit;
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

TEST(JitX64, CallsKeepRegistersAndCanBeUndone) {
    const std::vector<uint8_t> code = callWithValues();
    Memory thunk(code), trash(trashEverything());
    ASSERT_NE(nullptr, thunk.code);
    ASSERT_NE(nullptr, trash.code);
    caller = reinterpret_cast<Caller>(thunk.code);
    callerSize = code.size();
    int fewest = 99, most = 0;
    for (const char *local : {"", " setksmps 1\n"})
        for (const char *call : {"", " kw walk kx\n trash\n kt = kt + kw\n",
                                 " kw Inner kx\n kt = kt + kw\n"}) // these calls, inlined
            for (int count : {1, 2, 5, 9, 14, 30}) {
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
                fewest = std::min(fewest, savedFp);
                most = std::max(most, savedFp);
            }
#ifdef _WIN32
    EXPECT_EQ(0, fewest);
    EXPECT_EQ(10, most); // xmm6 to xmm15
#endif
}

// The same for notes that run together. Only the code for them can be what runs here.
TEST(JitX64, NotesTogetherKeepRegistersAndCanBeUndone) {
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
            const int size = std::min(notes, 4);
            for (int i = 0; i < JIT_VOICE_SIZES; ++i)
                EXPECT_EQ(2 << i == size ? 10 * notes / size : 0, callsOf[VOICES + i]);
            EXPECT_EQ(10 * notes, callsOf[STEPS]);
            EXPECT_EQ(10 * notes, callsOf[STEPS + 1]);
            // each part of the instrument warns once, and so does every sample of the UDO
            EXPECT_GE(walks, 10 * notes * 2 + 10 * 16 * notes / size);
        }
#ifdef _WIN32
    EXPECT_EQ(10, mostSavedFp); // xmm6 to xmm15
#endif
}
} // namespace
