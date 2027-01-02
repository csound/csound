// Compiled code against the interpreter, bit for bit. See
// docs/jit-compiler.md.
#ifdef USE_JIT // not in the Intel half of a universal macOS build
#define __BUILDING_LIBCSOUND
#define NOMINMAX // for windows.h
#include "csoundCore.h"
#include "csdebug.h"
#include "gtest/gtest.h"
extern "C" {
#include "jit.h"
#include "interlocks.h"
#include "rendered_note.h"
#include "aops.h"
#include "../../Engine/jit/jit_arm64_encode.h"
}
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#if defined(__aarch64__) || defined(_M_ARM64)
#define ON_ARM64
#endif
#ifdef __wasm__
// no header
#elif !defined(ON_ARM64)
#include <xmmintrin.h>
#elif defined(_MSC_VER)
#include <intrin.h>
#endif
#if !defined(_WIN32) && !defined(__wasm__)
#include <dlfcn.h>
#include <unistd.h>
#endif
#ifndef __wasm__
#include <chrono>
#include <thread>
#endif

namespace {
// How many notes the code runs together at most.
#ifdef __wasm__
const int mostTogether = 1;
#elif defined(ON_ARM64)
const int mostTogether = 8;
#else
const int mostTogether = 4;
#endif

using Engine = std::unique_ptr<CSOUND, decltype(&csoundDestroy)>;

// Not a mode of the engine: JIT_ON, and with --enable-jit-udo-inline.
const int JIT_INLINING = 100;

Engine engine(int mode, const std::string &options = "") {
    Engine cs(csoundCreate(nullptr, nullptr), csoundDestroy);
    csoundCreateMessageBuffer(cs.get(), 0);
    EXPECT_EQ(0, csoundSetOption(cs.get(), ("-n -d -m0 " + options).c_str()));
    if (mode != JIT_OFF) {
        const bool inlining = mode == JIT_INLINING;
        EXPECT_EQ(0, csoundSetOption(cs.get(), inlining ? "--enable-jit-udo-inline"
                                                        : "--enable-jit"));
        auto *state = static_cast<JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
        state->mode = inlining ? JIT_ON : mode;
        state->alwaysTogether = 1; // as these run little in small blocks
    }
    return cs;
}

std::string messages(CSOUND *cs) {
    std::string text;
    while (csoundGetMessageCnt(cs)) {
        text += csoundGetFirstMessage(cs);
        csoundPopFirstMessage(cs);
    }
    return text;
}

// The template of a UDO, or of an instrument by its number or name.
INSTRTXT *findTemplate(CSOUND *cs, const std::string &name) {
    if (isdigit(name[0])) {
        const int number = std::stoi(name);
        return cs->engineState.instrtxtp && number <= cs->engineState.maxinsno ? cs->engineState.instrtxtp[number]
                                                  : nullptr;
    }
    for (OPCODINFO *info = cs->opcodeInfo; info; info = info->prv)
        if (name == info->name) return info->ip;
    for (int i = 0; cs->engineState.instrtxtp && i <= cs->engineState.maxinsno; ++i) {
        INSTRTXT *instr = cs->engineState.instrtxtp[i];
        if (instr && instr->insname && name == instr->insname) return instr;
    }
    return nullptr;
}

JIT_TEMPLATE *jitCode(CSOUND *cs, const std::string &name) {
    const INSTRTXT *instr = findTemplate(cs, name);
    return instr ? jit_of(instr) : nullptr;
}

// Counts what compiled code did: runs that finished, and ones handed over.
std::atomic<int> jitBlocks{0}, resumed{0}, failed{0}, shapeRuns[JIT_SHAPES];
JIT_FN countedCode[JIT_SHAPES];
template <int shape> int32_t counted(JIT_FRAME *frame) {
    int32_t status = countedCode[shape](frame);
    ++shapeRuns[shape];
    if (status == JIT_DONE) ++jitBlocks;
    else if (status == JIT_RESUME) ++resumed;
    else ++failed;
    return status;
}
void countBlocks(JIT_TEMPLATE *jit) {
    ASSERT_NE(nullptr, jit);
    const JIT_FN counters[] = {counted<0>, counted<1>, counted<2>};
    for (int i = 0; i < JIT_SHAPES; ++i) {
        countedCode[i] = jit->shapes[i].fn;
        if (countedCode[i]) jit->shapes[i].fn = counters[i];
        shapeRuns[i] = 0;
    }
    jitBlocks = resumed = failed = 0;
}

uint64_t bits(cs_double value) {
    if (value != value) return 0x7FF8000000000000u; // NaNs compare equal
    uint64_t result;
    memcpy(&result, &value, sizeof(result));
    return result;
}

using Setup = std::function<void(CSOUND *)>;
using Step = std::function<void(CSOUND *, int block)>;

struct Program {
    std::string udo, body, score = "i1 0 0.1\n", options;
    int ksmps = 64, blocks = 40, channels = 1;
    Step step = nullptr;
    bool bare = false; // udo is the whole orchestra after the header
    Setup before = nullptr; // runs before the orchestra is compiled
    bool clocks = false; // compare the clocks of all instances too
};

// What the clocks of all playing instances add up to.
uint64_t clocks(const CSOUND *cs) {
    uint64_t sum = 0;
    const auto add = [&](const INSTRTXT *instr) {
        for (const INSDS *ip = instr ? instr->instance : nullptr; ip; ip = ip->nxtinstance)
            if (ip->actflg) sum += ip->kcounter;
    };
    for (int i = 0; i <= cs->engineState.maxinsno; ++i) add(cs->engineState.instrtxtp[i]);
    for (const OPCODINFO *info = cs->opcodeInfo; info; info = info->prv) add(info->ip);
    return sum;
}

// The samples, and at the end how many warnings there were of a zero divisor, or of
// a sample outside a sample-accurate note.
std::vector<uint64_t> render(const Program &program, int mode,
                             const Setup &setup = nullptr) {
    Engine cs = engine(mode, "-m4 " + program.options); // with warnings
    if (program.before) program.before(cs.get());
    std::ostringstream orc;
    orc << "sr = 48000\nksmps = " << program.ksmps << "\nnchnls = "
        << program.channels << "\n0dbfs = 1\n"
        << program.udo << "\n";
    if (!program.bare) orc << "instr 1\n" << program.body << "\nendin\n";
    EXPECT_EQ(0, csoundCompileOrc(cs.get(), orc.str().c_str(), 0))
        << orc.str() << messages(cs.get());
    if (setup) setup(cs.get());
    csoundEventString(cs.get(), program.score.c_str(), 0);
    EXPECT_EQ(0, csoundStart(cs.get()));
    std::vector<uint64_t> output;
    const cs_float *spout = csoundGetSpout(cs.get());
    for (int block = 0; block < program.blocks; ++block) {
        if (program.step) program.step(cs.get(), block);
        if (csoundPerformKsmps(cs.get())) break;
        for (int i = 0; i < program.ksmps * program.channels; ++i)
            output.push_back(bits(spout[i]));
        if (program.clocks) output.push_back(clocks(cs.get()) << 1);
    }
    const std::string log = messages(cs.get());
    output.push_back(0);
    for (const char *warning : {"Division by zero", "outside sample-accurate bounds"})
        for (size_t at = 0; (at = log.find(warning, at)) != std::string::npos; ++at)
            ++output.back();
    return output;
}

void expectSame(const std::vector<uint64_t> &expected,
                const std::vector<uint64_t> &actual) {
    ASSERT_EQ(expected.size(), actual.size());
    EXPECT_EQ(expected.back(), actual.back()) << "warnings";
    for (size_t i = 0; i < expected.size(); ++i)
        if (expected[i] != actual[i]) {
            cs_double e, a;
            memcpy(&e, &expected[i], 8);
            memcpy(&a, &actual[i], 8);
            FAIL() << "sample " << i << ": " << std::hexfloat << e << " vs " << a;
        }
}

bool notSilent(const std::vector<uint64_t> &output) {
    for (size_t i = 0; i + 1 < output.size(); ++i)
        if (output[i] << 1) return true;
    return false;
}

// For a program that can have the clocks after each block, which don't count.
bool notSilent(const Program &program, const std::vector<uint64_t> &output) {
    const size_t samples = program.ksmps * program.channels;
    for (size_t i = 0; i + 1 < output.size(); ++i)
        if ((!program.clocks || i % (samples + 1) != samples) && output[i] << 1) return true;
    return false;
}

TEST(Jit, ClocksAreNoSound) {
    Program program;
    program.ksmps = 2;
    program.clocks = true;
    EXPECT_FALSE(notSilent(program, {0, bits(-0.0), 6, 0, 0, 8, 0}));
    EXPECT_TRUE(notSilent(program, {0, 0, 6, 0, bits(0.5), 8, 0}));
}

#if !defined(_WIN32) && !defined(__wasm__)
struct TempFiles {
    std::string base;
    TempFiles() {
        char path[] = "/tmp/csound-jit-XXXXXX";
        const char *made = mkdtemp(path);
        EXPECT_NE(nullptr, made);
        base = made;
    }
    ~TempFiles() {
        unlink((base + "/code.c").c_str());
        unlink((base + "/code.s").c_str());
        unlink((base + "/code.dylib").c_str());
        rmdir(base.c_str());
    }
};

// Compile text with the system compiler and return a symbol from it. The
// library stays loaded, since engines may still use its code.
void *systemCompile(const std::string &text, const char *extension,
                    const char *symbol) {
    TempFiles files;
    const std::string source = files.base + "/code." + extension;
    const std::string library = files.base + "/code.dylib";
    std::ofstream(source) << text;
#ifdef __APPLE__
    const std::string kind = "-dynamiclib";
#else
    const std::string kind = "-shared -fPIC";
#endif
    const std::string command = "cc -O1 -ffp-contract=off " + kind + " -o " +
                                library + " " + source;
    if (system(command.c_str()) != 0) return nullptr;
    void *handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    return handle ? dlsym(handle, symbol) : nullptr;
}

bool haveSystemCompiler() {
    static const bool found = system("cc --version >/dev/null 2>&1") == 0;
    return found;
}
#else
// The generated C is checked on the other platforms.
void *systemCompile(const std::string &, const char *, const char *) { return nullptr; }
bool haveSystemCompiler() { return false; }
#endif

void useGeneratedC(CSOUND *cs, const char *name) {
    JIT_TEMPLATE *jit = jitCode(cs, name);
    ASSERT_NE(nullptr, jit);
    for (int shape = 0; shape < JIT_SHAPES; ++shape) {
        if (!jit->shapes[shape].fn) continue;
        char *source = jit_c_source(cs, findTemplate(cs, name), shape);
        ASSERT_NE(nullptr, source);
        jit->shapes[shape].fn = reinterpret_cast<JIT_FN>(
            systemCompile(source, "c", "jit_code"));
        ASSERT_NE(nullptr, jit->shapes[shape].fn) << source;
        cs->Free(cs, source);
    }
}

// Interpreter against machine code, which must really have run.
void checkJit(const Program &program, const char *name = "Test") {
    const auto expected = render(program, JIT_OFF);
    EXPECT_TRUE(notSilent(expected)) << "the test proves nothing";
    const auto actual = render(program, JIT_ON, [&](CSOUND *cs) {
        countBlocks(jitCode(cs, name));
    });
    EXPECT_GT(jitBlocks, 0);
    expectSame(expected, actual);
}

// The same, and against C for the same IR.
void checkBoth(const Program &program, const char *name = "Test") {
    checkJit(program, name);
    if (testing::Test::HasFailure() || !haveSystemCompiler()) return;
    SCOPED_TRACE("generated C");
    const int blocks = jitBlocks, handed = resumed + failed;
    expectSame(render(program, JIT_OFF),
               render(program, JIT_ON, [&](CSOUND *cs) {
                   useGeneratedC(cs, name);
                   countBlocks(jitCode(cs, name));
               }));
    EXPECT_EQ(blocks, jitBlocks);
    EXPECT_EQ(handed, resumed + failed);
}

// What the compiler says about one shape of a UDO.
std::string reason(const std::string &udo, const char *shape,
                   const char *name = "Test") {
    Engine cs = engine(JIT_ON, "--verbose=0x200");
    EXPECT_EQ(0, csoundCompileOrc(cs.get(),
        ("sr=48000\nksmps=64\nnchnls=1\n0dbfs=1\ngkGlobal init 1\n" + udo).c_str(), 0))
        << messages(cs.get());
    const std::string log = messages(cs.get());
    const std::string start = std::string("JIT ") + name + " not compiled for " + shape + ": ";
    const size_t at = log.find(start);
    if (at == std::string::npos) return "(none)";
    return log.substr(at + start.size(), log.find('\n', at) - at - start.size());
}

const char *svf = R"(
opcode Test,a,akk
 setksmps 1
 ain,kf,kq xin
 klow init 0
 kband init 0
 kin = k(ain)
 klow = klow + kf*kband
 khigh = kin - klow - kq*kband
 kband = kband + kf*khigh
 if kband > 0.3 then
  kband = 0.3
 endif
 aout = a(klow)
 xout aout
endop
)";
const char *svfBody = "a1 oscili 0.5, 330 + p4\nk1 line 0.1, 0.1, 0.4\n"
                      "a1 Test a1, k1, 0.4\nout a1";

// A random UDO made only of operations that have inline code, or with calls to
// other opcodes, loops, globals and p-fields among them.
enum Style { CLASSIC, NEW_STYLE, INSTRUMENT };
std::string randomUdo(unsigned seed, bool calls, Style style = CLASSIC,
                      int setksmps = 1) {
    std::mt19937 random(seed);
    auto pick = [&](int n) { return static_cast<int>(random() % n); };
    const std::vector<std::string> k = {"k1", "k2", "k3", "k4", "kin", "kp"};
    auto number = [&] {
        static const char *numbers[] = {"0.5", "-0.25", "1", "0.125", "0.9", "-1.5"};
        return std::string(numbers[pick(6)]);
    };
    std::function<std::string(int)> expression = [&](int depth) -> std::string {
        if (depth == 0) return pick(4) ? k[pick(6)] : number();
        const std::string left = expression(depth - 1), right = expression(pick(depth));
        switch (pick(9)) {
        case 0: return "(" + left + " + " + right + ")";
        case 1: return "(" + left + " - " + right + ")";
        case 2: return "(" + left + " * " + right + ")";
        case 3: return "(" + left + " / 3.7)";
        case 4: return "(" + left + " / " + right + ")";
        case 5: {
            static const char *functions[] = {
                "tan", "sin", "cos", "tanh", "exp", "log", "sqrt", "abs", "sinh",
                "cosh", "sininv", "cosinv", "taninv", "log2", "log10"};
            return std::string(functions[pick(15)]) + "(" + left + ")";
        }
        case 6: { // times 3, for more than one whole number
            static const char *functions[] = {"floor", "ceil", "round", "int", "frac"};
            return std::string(functions[pick(5)]) + "(" + left + " * 3)";
        }
        case 7: // a constant keeps it from failing
            switch (pick(6)) {
            case 4: return "(2 ^ (" + left + "))";
            case 5: return "(2 ^ floor(" + left + " * 3))";
            case 0: return "(" + left + " % " + right + ")";
            case 1: return "taninv2(" + left + ", " + right + ")";
            case 2: return "((" + left + ") ^ " + (pick(2) ? "2" : "1.7") + ")";
            default: return "(1.5 ^ (" + left + "))";
            }
        default: return "(" + left + " * 0.5)";
        }
    };
    auto condition = [&] {
        static const char *tests[] = {">", ">=", "<", "<=", "==", "!="};
        std::string text = "(" + k[pick(6)] + " " + tests[pick(6)] + " " +
                           expression(1) + ")";
        if (pick(3) == 0)
            text += std::string(pick(2) ? " && " : " || ") + "(" + k[pick(6)] +
                    " < " + number() + ")";
        return text;
    };
    std::ostringstream udo;
    udo << "gkShared init 0.2\ngiSine ftgen 0, 0, 64, 10, 1\n";
    const std::string rate =
        setksmps ? " setksmps " + std::to_string(setksmps) + "\n" : "";
    if (style == INSTRUMENT)
        udo << "instr 1\n" << rate << " ain oscili 0.7, 523\n kp line -1, 0.1, 1\n";
    else if (style == CLASSIC)
        udo << "opcode Test,ak,ak\n" << rate
            << (calls && seed % 6 == 3 ? " ain,gkShared xin\n kp portk gkShared, 0.001\n"
                                       : " ain,kp xin\n");
    else
        udo << "opcode Test(ain:a, kp:k):(a,k)\n" << rate;
    udo << " k1 init 0.1\n k2 init -0.2\n k3 init 0\n k4 init 0.3\n a2 init 0\n"
           " a3 init 0.1\n kin = k(ain)\n";
    auto assign = [&](const char *indent) {
        static const char *updates[] = {" += ", " -= ", " *= ", " /= "};
        udo << indent << k[pick(pick(5) ? 4 : 6)] << (pick(3) ? " = " : updates[pick(4)])
            << expression(1 + pick(3)) << "\n";
    };
    auto call = [&](int i) {
        const std::string to = k[pick(4)], from = k[pick(6)], id = std::to_string(i);
        switch (pick(16)) {
        case 14: udo << " " << to << " = (abs(" << from << ") + 0.1) ^ " << k[pick(6)] << "\n"; break;
        case 0: udo << " " << to << " tonek " << from << ", 900\n"; break;
        case 1: udo << " " << to << " = " << from << " / (abs(" << k[pick(6)] << ") + 1)\n"; break;
        case 2: udo << " " << to << " portk " << from << ", 0.001\n"; break;
        case 3: udo << " a2 tone ain * " << from << ", 900\n"; break;
        case 4: udo << " " << to << " = " << from << " * gkShared\n"; break;
        case 5:
            if (pick(2)) udo << " gkShared *= 0.4\n gkShared += " << expression(1) << " * 0.1\n";
            else udo << " gkShared = " << expression(1) << " * 0.1\n";
            break;
        case 6: udo << " " << to << " = " << from << " * p1 + timeinstk() * 0.0001\n"; break;
        case 7: // the index must be a finite number
            udo << " kx" << id << " = (abs(" << from << ") < 100 ? " << from << " : 0.3)\n "
                << to << " tablei abs(kx" << id << "), giSine, 1, 0, 1\n";
            break;
        case 8:
            udo << " kn" << id << " = 0\n while kn" << id << " < " << 1 + pick(3)
                << " do\n  " << to << " = " << expression(2) << "\n  kn" << id
                << " += 1\n od\n";
            break;
        case 9:
            udo << " if timeinstk() % 97 > " << pick(97) << " then\n  " << to
                << " = sin(" << from << ") * " << expression(1) << "\n endif\n";
            break;
        case 10:
            udo << " kArr" << id << "[] init 3\n kArr" << id << "[1] = " << from
                << "\n " << to << " = kArr" << id << "[1] * 0.9 + " << expression(1) << "\n";
            break;
        case 11:
            udo << " kGrid" << id << "[][] init 2, 3\n kGrid" << id << "[abs(" << from
                << ") > 0.3 ? 1 : 0][" << pick(3) << "] = " << expression(1) << "\n " << to
                << " = kGrid" << id << "[1][" << pick(3) << "] + kGrid" << id << "[0][abs("
                << to << ") < 0.5 ? 2 : 0]\n";
            break;
        case 12: // sometimes grows
            udo << " kGrow" << id << "[] init 2\n kGrow" << id << "[abs(" << from
                << ") < 0.6 ? 0 : 5] = " << expression(1) << "\n " << to << " = kGrow" << id
                << "[1] + lenarray(kGrow" << id << ") * 0.1 + kGrow" << id << "[0]\n";
            break;
        case 13:
            udo << " aBank" << id << "[] init 2\n aBank" << id << "[" << from
                << " > 0 ? 1 : 0] = ain * " << k[pick(6)] << "\n a2 = aBank" << id
                << "[0] + a2 * 0.5\n a3 = aBank" << id << "[" << to << " > 0 ? 1 : 0]\n";
            break;
        default:
            udo << " timout 0.0005, 0.003, skip" << id << "\n " << to << " = "
                << expression(2) << "\nskip" << id << ":\n";
        }
    };
    const std::vector<std::string> audio = {"a2", "a3", "ain"};
    auto audioStatement = [&] {
        const std::string to = audio[pick(3)], x = audio[pick(3)], y = audio[pick(3)];
        switch (pick(19)) {
        case 17: case 18: { // the index must be within the block
            const std::string i = k[pick(6)], id = std::to_string(udo.tellp());
            udo << " ki" << id << " = (abs(" << i << ") < 1 ? abs(" << i << ") : 0.3)*ksmps\n "
                << to << "[ki" << id << "] = " << k[pick(6)] << " + " << x << "[ki" << id
                << "]*0.5\n " << k[pick(4)] << " = " << y << "[ki" << id << "]\n";
            break;
        }
        case 14: case 15: case 16: {
            static const char *updates[] = {" += ", " -= ", " *= ", " /= "};
            udo << " " << to << updates[pick(4)]
                << (pick(2) ? x : pick(2) ? k[pick(6)] : number()) << "\n";
            break;
        }
        case 11: {
            static const char *functions[] = {"floor", "ceil", "round", "int", "frac"};
            udo << " " << to << " = " << functions[pick(5)] << "(" << x << " * 3) * 0.3 + "
                << functions[pick(5)] << "(" << y << ")\n";
            break;
        }
        case 12: udo << " " << to << " = " << x << " % " << (pick(2) ? y : k[pick(6)]) << "\n"; break;
        case 13: udo << " " << to << " = taninv2(" << x << ", " << y << ") + " << x << " ^ 2\n"; break;
        case 7: udo << " " << to << " = " << x << " / " << (pick(2) ? y : k[pick(6)]) << "\n"; break;
        case 8: udo << " " << to << " = " << k[pick(6)] << " / tan(" << y << ")\n"; break;
        case 9: udo << " " << to << " = sqrt(abs(" << x << ")) - abs(" << y << ") * " << number() << "\n"; break;
        case 10: udo << " " << to << " = tanh(" << x << ") + exp(" << y << ") * 0.1\n"; break;
        case 0: udo << " " << to << " = " << x << " * " << k[pick(6)] << " + " << y << " * 0.5\n"; break;
        case 1: udo << " " << to << " = (" << x << " - " << y << ") / 4\n"; break;
        case 2: udo << " " << to << " = " << x << " / 3 + " << k[pick(6)] << " * 0.25\n"; break;
        case 3: udo << " " << to << " = a(" << k[pick(6)] << ") * 0.5 - " << x << " * " << y << "\n"; break;
        case 4: udo << " " << k[pick(4)] << " = k(" << x << " * 0.5) + " << k[pick(6)] << " * 0.5\n"; break;
        case 5: udo << " " << to << " = " << number() << " - " << x << " * (" << expression(1) << ")\n"; break;
        default:
            udo << " if " << condition() << " then\n  " << to << " = " << x << " * "
                << number() << " + " << y << "\n endif\n";
        }
    };
    for (int i = 0, n = 3 + pick(6); i < n; ++i) {
        if (setksmps != 1 && pick(2)) { audioStatement(); continue; }
        if (calls && pick(3)) { call(i); continue; }
        switch (pick(5)) {
        case 0:
            udo << " if " << condition() << " then\n";
            assign("  ");
            if (pick(2)) { udo << " else\n"; assign("  "); }
            udo << " endif\n";
            break;
        case 1:
            udo << " " << k[pick(4)] << " = (" << condition() << " ? "
                << expression(1) << " : " << expression(1) << ")\n";
            break;
        case 2:
            udo << " a2 = a2 * 0.5 + ain * " << k[pick(6)] << " - a2 * ain\n";
            break;
        default: assign(" ");
        }
    }
    // Keep the state bounded, so that the values stay informative.
    for (int i = 0; i < 4; ++i)
        udo << " if " << k[i] << " > 1 then\n  " << k[i] << " = 0.7\n elseif "
            << k[i] << " < -1 then\n  " << k[i] << " = -0.6\n elseif !(" << k[i]
            << " >= -1) then\n  " << k[i] << " = 0.2\n endif\n"; // not a number
    udo << " if !(k(a2) < 100 && k(a2) > -100) then\n  a2 = ain\n endif\n";
    if (calls || setksmps != 1)
        udo << " a2 limit a2, -1, 1\n a3 limit a3, -1, 1\n";
    udo << " aout = a(k1 + k2*0.5) + a2 + k3 + a3\n xout aout, k4\nendop\n";
    if (style == INSTRUMENT) {
        std::string text = udo.str();
        text.replace(text.rfind(" xout aout, k4\nendop\n"), std::string::npos,
                     " outs aout, a(k4)\nendin\n");
        return text;
    }
    return udo.str();
}
const char *randomBody = "a1 oscili 0.7, 523\nk1 line -1, 0.1, 1\n"
                         "a1, k2 Test a1, k1\nouts a1, a(k2)";

#ifdef ON_ARM64
TEST(Jit, InstructionsMatchTheSystemAssembler) {
    if (!haveSystemCompiler()) GTEST_SKIP() << "no system compiler";
    const std::pair<const char *, uint32_t> cases[] = {
        {"fadd d1, d18, d30", A64_FADD(1, 18, 30)},
        {"fsub d1, d18, d30", A64_FSUB(1, 18, 30)},
        {"fmul d1, d18, d30", A64_FMUL(1, 18, 30)},
        {"fdiv d1, d18, d30", A64_FDIV(1, 18, 30)},
        {"fabs d17, d6", A64_FABS(17, 6)},
        {"fsqrt d17, d6", A64_FSQRT(17, 6)},
        {"fabs v17.2d, v6.2d", A64_FABS_2D(17, 6)},
        {"fsqrt v17.2d, v6.2d", A64_FSQRT_2D(17, 6)},
        {"frintm d17, d6", A64_FRINTM(17, 6)},
        {"frintp d17, d6", A64_FRINTP(17, 6)},
        {"frinti d17, d6", A64_FRINTI(17, 6)},
        {"frintz d17, d6", A64_FRINTZ(17, 6)},
        {"frintm v17.2d, v6.2d", A64_FRINTM_2D(17, 6)},
        {"frintp v17.2d, v6.2d", A64_FRINTP_2D(17, 6)},
        {"frinti v17.2d, v6.2d", A64_FRINTI_2D(17, 6)},
        {"frintz v17.2d, v6.2d", A64_FRINTZ_2D(17, 6)},
        {"fneg v17.2d, v6.2d", A64_FNEG_2D(17, 6)},
        {"movi v30.2d, #0", A64_ZERO_2D(30)},
        {"shl d17, d6, #52", A64_SHL_52(17, 6)},
        {"shl v17.2d, v6.2d, #52", A64_SHL_52_2D(17, 6)},
        {"fmov d17, d6", A64_FMOV(17, 6)},
        {"fcmp d17, d6", A64_FCMP(17, 6)},
        {"fcmp d17, #0.0", A64_FCMP_ZERO(17)},
        {"fcsel d1, d18, d30, vc", A64_FCSEL(1, 18, 30, A64_VC)},
        {"ldr d17, [x0, #32760]", A64_LDR_D(17, 0, 32760)},
        {"str d17, [x0, #8]", A64_STR_D(17, 0, 8)},
        {"ldr w16, [x0, #16380]", A64_LDR_W(16, 0, 16380)},
        {"str w5, [x0, #4]", A64_STR_W(5, 0, 4)},
        {"ldr x16, [x1, #24]", A64_LDR_X(16, 1, 24)},
        {"ldr d17, [x0, x16]", A64_LDR_D_X(17, 0, 16)},
        {"str d17, [x0, x16]", A64_STR_D_X(17, 0, 16)},
        {"ldr w5, [x0, x16]", A64_LDR_W_X(5, 0, 16)},
        {"str w5, [x0, x16]", A64_STR_W_X(5, 0, 16)},
        {"ldr x5, [x1, x16]", A64_LDR_X_X(5, 1, 16)},
        {"ldr d17, [x5, x2, lsl #3]", A64_LDR_D_LSL3(17, 5, 2)},
        {"str d17, [x5, x2, lsl #3]", A64_STR_D_LSL3(17, 5, 2)},
        {"stp d10, d11, [sp, #16]", A64_STP_D(10, 11, 31, 16)},
        {"ldp d14, d15, [sp, #48]", A64_LDP_D(14, 15, 31, 48)},
        {"movz x16, #0xabcd", A64_MOVZ(16, 0xabcd, 0)},
        {"movk x16, #0xabcd, lsl #48", A64_MOVK(16, 0xabcd, 48)},
        {"add x2, x2, #1", A64_ADD_IMM(2, 2, 1)},
        {"sub sp, sp, #64", A64_SUB_IMM(31, 31, 64)},
        {"cmp x2, x3", A64_CMP_X(2, 3)},
        {"cmp w5, #0", A64_CMP_W0(5)},
        {"ccmp w5, #0, #4, ne", A64_CCMP_W0(5, 4, A64_NE)},
        {"ccmp w5, #0, #0, eq", A64_CCMP_W0(5, 0, A64_EQ)},
        {"cset w5, mi", A64_CSET_W(5, A64_MI)},
        {"b .+20", A64_B(5)},
        {"b.lo .-20", A64_B_COND(A64_LO, -5)},
        {"b.gt .+8", A64_B_COND(A64_GT, 2)},
        {"b.ge .+8", A64_B_COND(A64_GE, 2)},
        {"b.ls .+8", A64_B_COND(A64_LS, 2)},
        {"cbz w16, .+12", A64_CBZ_W(16, 3)},
        {"cbnz w5, .+12", A64_CBNZ_W(5, 3)},
        {"fadd v1.2d, v18.2d, v30.2d", A64_FADD_2D(1, 18, 30)},
        {"fsub v1.2d, v18.2d, v30.2d", A64_FSUB_2D(1, 18, 30)},
        {"fmul v1.2d, v18.2d, v30.2d", A64_FMUL_2D(1, 18, 30)},
        {"fdiv v1.2d, v18.2d, v30.2d", A64_FDIV_2D(1, 18, 30)},
        {"fcmgt v1.2d, v18.2d, v30.2d", A64_FCMGT_2D(1, 18, 30)},
        {"fcmge v1.2d, v18.2d, v30.2d", A64_FCMGE_2D(1, 18, 30)},
        {"fcmeq v1.2d, v18.2d, v30.2d", A64_FCMEQ_2D(1, 18, 30)},
        {"fcmeq v1.2d, v18.2d, #0.0", A64_FCMEQ_ZERO_2D(1, 18)},
        {"and v1.16b, v18.16b, v30.16b", A64_AND_V(1, 18, 30)},
        {"bic v1.16b, v18.16b, v30.16b", A64_BIC_V(1, 18, 30)},
        {"orr v1.16b, v18.16b, v30.16b", A64_ORR_V(1, 18, 30)},
        {"mvn v1.16b, v18.16b", A64_NOT_V(1, 18)},
        {"bsl v1.16b, v18.16b, v30.16b", A64_BSL_V(1, 18, 30)},
        {"bit v1.16b, v18.16b, v30.16b", A64_BIT_V(1, 18, 30)},
        {"addp d1, v18.2d", A64_ADDP_D(1, 18)},
        {"mov v1.d[1], v18.d[0]", A64_INS_D1(1, 18)},
        {"mov d1, v18.d[1]", A64_DUP_D1(1, 18)},
        {"mov v17.d[0], x16", A64_INS_D_X(17, 0, 16)},
        {"mov v17.d[1], x16", A64_INS_D_X(17, 1, 16)},
        {"mov x16, v17.d[0]", A64_UMOV_X_D(16, 17, 0)},
        {"mov x16, v17.d[1]", A64_UMOV_X_D(16, 17, 1)},
        {"ldr q17, [sp, #4080]", A64_LDR_Q(17, 31, 4080)},
        {"str q17, [sp, #16]", A64_STR_Q(17, 31, 16)},
        {"ldr q17, .+16", A64_LDR_Q_LITERAL(17, 4)},
        {"csetm x16, ne", A64_CSETM_X(16, A64_NE)},
        {"cmp x17, x16, lsr #3", A64_CMP_X_LSR(17, 16, 3)},
        {"cmp w17, w16", A64_CMP_W(17, 16)},
        {"cmp w16, #99", A64_CMP_W_IMM(16, 99)},
        {"ccmp w15, #0, #8, lt", A64_CCMP_W0(15, 8, A64_LT)},
        {"b.lt .+16", A64_B_COND(A64_LT, 4)},
        {"subs x17, x17, #16", A64_SUBS_IMM(17, 17, 16)},
        {"sub x16, x5, x17", A64_SUB_X(16, 5, 17)},
        {"mul x17, x15, x16", A64_MUL_X(17, 15, 16)},
        {"fcvtzs w17, d30", A64_FCVTZS_W_D(17, 30)},
        {"scvtf d29, w16", A64_SCVTF_D_W(29, 16)},
        {"and w16, w17, #1", A64_AND_W1(16, 17)},
        {"fmov x16, d31", A64_FMOV_X_D(16, 31)},
        {"dup v17.2d, v6.d[0]", A64_DUP_2D(17, 6)},
        {"ldr q17, [x5, x16]", A64_LDR_Q_X(17, 5, 16)},
        {"str q17, [x5, x16]", A64_STR_Q_X(17, 5, 16)},
        {"str xzr, [x5, x16]", A64_STR_XZR_X(5, 16)},
        {"fmov d17, xzr", A64_FZERO(17)},
        {"b.hs .+16", A64_B_COND(A64_HS, 4)},
        {"b.le .-20", A64_B_COND(A64_LE, -5)},
        {"cbz x16, .+12", A64_CBZ_X(16, 3)},
        {"str x26, [x25, #24]", A64_STR_X(26, 25, 24)},
        {"ldrb w16, [x25, #4095]", A64_LDRB_W(16, 25, 4095)},
        {"ldr d17, .+16", A64_LDR_D_LITERAL(17, 4)},
        {"stp q3, q4, [sp, #32]", A64_STP_Q(3, 4, 31, 32)},
        {"ldp q30, q31, [sp, #992]", A64_LDP_Q(30, 31, 31, 992)},
        {"stp x29, x30, [sp]", A64_STP_X(29, 30, 31, 0)},
        {"ldp x27, x28, [sp, #80]", A64_LDP_X(27, 28, 31, 80)},
        {"stp d14, d15, [sp, #144]", A64_STP_D(14, 15, 31, 144)},
        {"mov x29, sp", A64_ADD_IMM(29, 31, 0)},
        {"add x26, x20, x16", A64_ADD_X(26, 20, 16)},
        {"mov x1, x26", A64_MOV_X(1, 26)},
        {"cbnz x16, .+12", A64_CBNZ_X(16, 3)},
        {"neg x1, x16", A64_NEG_X(1, 16)},
        {"blr x16", A64_BLR(16)},
        {"ret", A64_RET},
    };
    std::string text = ".globl _words, words\n.p2align 2\n_words:\nwords:\n";
    for (const auto &item : cases) text += std::string(item.first) + "\n";
    const auto *words =
        static_cast<const uint32_t *>(systemCompile(text, "s", "words"));
    ASSERT_NE(nullptr, words);
    for (size_t i = 0; i < std::size(cases); ++i)
        EXPECT_EQ(words[i], cases[i].second) << cases[i].first;
}
#endif

// A UDO with this many instructions' worth of calls to sin in its loop.
std::string longUdo(int count) {
    std::string udo = "opcode Test,a,a\n setksmps 1\n ax xin\n kx = k(ax)\n";
    for (int i = 0; i < count; ++i) udo += " kx = sin(kx)\n";
    return udo + " xout a(kx)\nendop\n";
}

#ifdef ON_ARM64
// The loop has the only B.LO, which must lead back into the same function.
// Read the code without running it, since a wrong branch can lead anywhere.
void checkLoopBranch(const JIT_TEMPLATE *jit, const void *function) {
    const auto *begin = static_cast<const uint32_t *>(function);
    const auto *end = static_cast<const uint32_t *>(jit->code) + jit->codeSize / 4;
    int found = 0;
    for (const auto *at = begin; at < end && *at != A64_RET; ++at) {
        if ((*at & ~A64_IMM19(-1)) != A64_B_COND(A64_LO, 0)) continue;
        const int32_t field = *at >> 5 & 0x7ffff;
        const int32_t distance = field - (field & 0x40000 ? 0x80000 : 0);
        ++found;
        ASSERT_LT(distance, 0) << "at " << at - begin;
        ASSERT_GE(at - begin + distance, 0) << "at " << at - begin;
    }
    ASSERT_EQ(1, found);
}
#else
// These branches reach any distance.
void checkLoopBranch(const JIT_TEMPLATE *, const void *) {}
#endif

// Around a call to a C function, only what is still needed is saved.
TEST(Jit, VariablesReplacedAfterACFunction) {
    // These are used so often that they get the registers that calls preserve.
    // No +=, which is an opcode call: then nothing is saved here.
    std::string start = "opcode Test,a,a\n setksmps 1\n ax xin\n kx = k(ax)\n"
                        " kold init 0.25\n ksum init 0\n kn init 0\n kn = kn + 1\n";
    std::string more;
    for (int i = 0; i < 10; ++i) {
        const std::string k = "kf" + std::to_string(i);
        start += " " + k + " init 0\n " + k + " = " + k + "*0.5 - " + k + "*" + k +
                 "*0.01 + kx*0.1\n " + k + " = " + k + "*0.9 + " + k + "*" + k +
                 "*0.02\n";
        more += " ksum = ksum + " + k + "\n";
    }
    const char *bodies[] = {
        // replaced on every path, on one path only, and in a branch not taken
        "ky = kold + ksum\n ks = sin(kx)\n kold = ks\n",
        "ks = sin(kx)\n if kn % 3 == 0 then\n kold = ks\n endif\n ky = kold\n",
        "ks = sin(kx)\n if kn % 3 == 0 then\n kold = ks\n else\n kold = ks*2\n"
        " endif\n ky = kold\n",
        "if kn % 3 == 0 then\n ks = sin(kx)\n else\n kold = cos(kx)\n ks = kx\n"
        " endif\n ky = kold + ks\n",
        // read in the next sample, before and after it is replaced
        "ky = kold\n if kn % 5 == 0 then\n kold = exp(kx)\n endif\n ks = tanh(ky)\n",
        "ks = 0\n ki = 0\n while ki < 3 do\n ks = sin(ks + kold)\n kold = ki\n"
        " ki = ki + 1\n od\n ky = ks + kold\n",
        "ks = 0\n ki = 0\n kt = kx\n while ki < 3 do\n ks = ks + kt\n kv = kt * 0.5\n"
        " kw = sin(ks)\n kt = kw + kv\n ks = ks + kold * 0.1\n kold = kw\n ki = ki + 1\n"
        " od\n ky = ks\n",
        "kt = kx\n ki = 0\n ky = 0\n loop:\n ky = ky + kt\n ks = sin(kt + ki)\n"
        " ks = ks + log(3 + ki) + cosh(ki) + (ki + 2) ^ 1.5\n ki = ki + 1\n"
        " if ki < 3 kgoto loop\n kt = ks\n ky = ky + kt\n",
        "ks = sin(kx) + cos(kold)\n kold = exp(ks) * tanh(kold)\n ky = kold / 9\n",
        // the last value is seen after a failure
        "ks = sin(kx)\n kold = ks\n ky = (kn == 1000 ? 0 : 1) ^ (kn == 1000 ? 0 : ks)\n",
    };
    for (const char *body : bodies) {
        SCOPED_TRACE(body);
        for (const char *score : {"i1 0 0.1 0\n",
                 "i1 0 0.1 0\ni1 0 0.1 10\ni1 0 0.07 20\ni1 0 0.1 30\ni1 0 0.1 40\n"
                 "i1 0 0.1 50\ni1 0 0.1 60\ni1 0 0.1 70\ni1 0 0.1 80\n"}) {
            Program program{start + " " + body +
                                " ksum = ksum * 0.5 + ky * 0.1 + ks\n" + more +
                                " xout a(ky * 0.1 + ksum * 0.01)\nendop\n",
                            "a1 oscili 0.5, 330 + p4\nout Test(a1)", score};
            const auto expected = render(program, JIT_OFF);
            EXPECT_TRUE(notSilent(expected));
            expectSame(expected, render(program, JIT_ON));
        }
    }
}

// Jumps to anywhere, which WebAssembly takes unless one leads into a loop.
TEST(Jit, GotosThatCross) {
    std::mt19937 random(7);
    auto pick = [&](int n) { return static_cast<int>(random() % n); };
    int compiled = 0, intoLoops = 0;
    for (int round = 0; round < 80; ++round) {
        const int count = 2 + pick(7), jumps = 1 + pick(round % 2 ? 3 : 9);
        std::ostringstream udo;
        udo << "opcode Test,a,a\n setksmps 1\n ax xin\n kx = k(ax)\n ky init 0.1\n kn = 0\n";
        std::vector<int> from;
        for (int i = 0; i < jumps; ++i) from.push_back(pick(count));
        for (int i = 0; i < count; ++i) {
            udo << "L" << i << ":\n ky = ky * 0.7" << i << " + kx * 0." << i + 1 << " - 0.01\n kn = kn + 1\n";
            for (int at : from)
                if (at == i) udo << " if (kn * " << 1 + pick(5) << " + " << pick(5) << ") % " << 2 + pick(4)
                                 << " == 0 && kn < 30 kgoto L" << pick(count) << "\n";
        }
        udo << " xout a(ky * 0.1)\nendop\n";
        SCOPED_TRACE(udo.str());
        Program program{udo.str(), "a1 oscili 0.5, 330 + p4\nout Test(a1)"};
        program.blocks = 5;
        const auto expected = render(program, JIT_OFF);
        EXPECT_TRUE(notSilent(expected));
        jitBlocks = 0;
        const auto actual = render(program, JIT_ON, [&](CSOUND *cs) {
            if (jitCode(cs, "Test")) countBlocks(jitCode(cs, "Test"));
        });
        expectSame(expected, actual);
        const std::string why = reason(udo.str(), "sample loop");
        EXPECT_EQ(why == "(none)", jitBlocks > 0);
        if (why == "(none)") ++compiled;
        else if (why == "a goto leads into a loop") ++intoLoops;
        else ADD_FAILURE() << why;
        if (testing::Test::HasFailure()) return;
    }
#ifdef __wasm__
    EXPECT_GT(intoLoops, 5);
    EXPECT_GT(compiled, 40);
#else
    EXPECT_EQ(80, compiled);
#endif
}

TEST(Jit, CodeTooLongForItsBranches) {
    struct { int count; bool loop; int sizes; } cases[] = {
#ifdef __wasm__
        {50, true, 0}, {2000, true, 0}, {14000, true, 0}};
#elif defined(ON_ARM64)
        {50, true, 3}, {2000, true, 2}, {16000, false, 0}};
#else
        {50, true, 2}, {2000, true, 2}, {14000, true, 2}};
#endif
    for (const auto &c : cases) {
        SCOPED_TRACE(c.count);
        Program program{longUdo(c.count), "a1 oscili 0.5, 330 + p4\nout Test(a1)",
                        "i1 0 0.1 0\ni1 0 0.1 10\ni1 0 0.1 20\ni1 0 0.1 30\ni1 0 0.1 40\n"
                        "i1 0 0.1 50\ni1 0 0.1 60\ni1 0 0.1 70\ni1 0 0.1 80\n"};
        program.blocks = 2;
        const auto expected = render(program, JIT_OFF);
        EXPECT_TRUE(notSilent(expected));
        const auto actual = render(program, JIT_ON, [&](CSOUND *cs) {
            const JIT_TEMPLATE *jit = jitCode(cs, "Test");
            ASSERT_NE(nullptr, jit);
            const JIT_CODE &loop = jit->shapes[JIT_SAMPLE_LOOP];
            EXPECT_EQ(c.loop, loop.fn != nullptr);
            if (loop.fn) checkLoopBranch(jit, reinterpret_cast<const void *>(loop.fn));
            for (int i = 0; i < JIT_VOICE_SIZES; ++i) {
                EXPECT_EQ(i < c.sizes, loop.voices[i] != nullptr) << i;
                if (loop.voices[i])
                    checkLoopBranch(jit, reinterpret_cast<const void *>(loop.voices[i]));
            }
            if (testing::Test::HasFailure()) // do not run it
                const_cast<JIT_TEMPLATE *>(jit)->shapes[JIT_SAMPLE_LOOP] = JIT_CODE{};
        });
        expectSame(expected, actual);
    }
#ifdef ON_ARM64
    EXPECT_EQ("the code is too long", reason(longUdo(16000), "sample loop"));
    Engine cs = engine(JIT_ON, "--verbose=0x200");
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), longUdo(2000).c_str(), 0));
    const std::string log = messages(cs.get());
    EXPECT_NE(std::string::npos, log.find("JIT Test for up to 4 voices")) << log.substr(0, 500);
    EXPECT_EQ(std::string::npos, log.find("JIT Test runs one voice at a time"));
#endif
}

TEST(Jit, GlobalsAsXinVariables) {
    const std::string start = "gkIn init 0\ngiIn init 0\ngaIn init 0\n"
                              "opcode Inner,k,0\n setksmps 1\n xout gkIn * 2\nendop\n";
    const std::string k = "gkIn xin\n", play = "k1 line 0.1, 0.1, 0.9\nk2 Test k1\n";
    struct { const char *what; std::string types, body, instrument; } cases[] = {
        {"only an opcode reads it", "k,k", k + " ky portk gkIn, 0.01\n xout ky\n", "out a(k2)"},
        {"an opcode and inline code", "k,k",
         k + " ky portk gkIn, 0.01\n ky = ky + gkIn\n xout ky\n", "out a(k2)"},
        {"only inline code", "k,k", k + " ky = gkIn * 0.5\n xout ky\n", "out a(k2)"},
        {"only a UDO inside", "k,k", k + " ky Inner\n xout ky\n", "out a(k2)"},
        {"only the caller", "k,k", k + " ky = 0.5\n xout ky\n", "out a(k2 + gkIn)"},
        {"an output", "k,k", k + " xout gkIn\n", "out a(k2 + gkIn)"},
        {"next to locals", "k,kk", "ka, gkIn xin\n ky portk gkIn, 0.01\n xout ky + ka\n",
         "k3 Test k1, k1 * 2\nout a(k3)"},
        {"at init", "k,i", "giIn xin\n ky portk giIn, 0.01\n xout ky\n",
         "k3 Test 0.3\nout a(k3)"},
        {"audio", "k,a", "gaIn xin\n ky downsamp gaIn\n ay tone gaIn, 900\n xout ky + k(ay)\n",
         "a1 oscili 0.5, 330\nk3 Test a1\nout a(k3)"},
    };
    for (const auto &c : cases)
        for (const char *local : {"setksmps 1\n", "setksmps 4\n", ""})
            for (int ksmps : {1, 64}) {
                if (local[0] && local[9] == '4' && ksmps == 1) continue;
                if (!strcmp(c.what, "audio") && local[0]) continue; // not allowed
                SCOPED_TRACE(std::string(c.what) + " " + local + std::to_string(ksmps));
                const bool own = c.instrument[0] == 'k' || c.instrument[0] == 'a';
                Program program{start + "opcode Test," + c.types + "\n" + local + c.body + "endop\n",
                                (own ? std::string("k1 line 0.1, 0.1, 0.9\n") : play) + c.instrument};
                program.ksmps = ksmps;
                const auto expected = render(program, JIT_OFF);
                EXPECT_TRUE(notSilent(expected));
                expectSame(expected, render(program, JIT_ON));
                if (local[0] && local[9] == '1')
                    EXPECT_NE("(none)", reason(program.udo, "sample loop"));
            }
}

// An init-only overload that keeps a pointer, for a later opcode to write to.
cs_float *kept;
TEST(Jit, PluginOverloadOfInitKeepsAPointer) {
    struct Keep { OPDS h; cs_float *variable; STRINGDAT *name; };
    struct Poke { OPDS h; cs_float *result, *by; };
    Program program{"opcode Test,k,k\n kx xin\n ks init 0.5\n init ks, \"keep\"\n"
                    " ks = ks * 0.5 + kx\n kn poke_kept kx\n ks = ks + kn\n xout ks\nendop\n",
                    "k1 line 0.1, 0.1, 0.9\nk2 Test k1\nout a(k2)"};
    program.before = [](CSOUND *cs) {
        EXPECT_EQ(0, csoundAppendOpcode(cs, "init.keep", sizeof(Keep), 0, "", "kS",
            [](CSOUND *, void *op) -> int32_t {
                kept = static_cast<Keep *>(op)->variable;
                return OK;
            }, nullptr, nullptr));
        EXPECT_EQ(0, csoundAppendOpcode(cs, "poke_kept", sizeof(Poke), 0, "k", "k", nullptr,
            [](CSOUND *, void *op) -> int32_t {
                *kept += *static_cast<Poke *>(op)->by;
                *static_cast<Poke *>(op)->result = 0.125;
                return OK;
            }, nullptr));
    };
    checkJit(program);
}

TEST(Jit, IsOffUnlessAskedFor) {
    Engine cs = engine(JIT_OFF);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), svf, 0));
    EXPECT_EQ(nullptr, jitCode(cs.get(), "Test"));
}

TEST(Jit, FilterMatchesAtEveryBlockSize) {
    for (int ksmps : {2, 10, 64, 128}) {
        SCOPED_TRACE(ksmps);
        Program program{svf, svfBody, "i1 0 0.1 0\n"};
        program.ksmps = ksmps;
        program.blocks = 4800 / ksmps;
        checkJit(program);
    }
}

TEST(Jit, GeneratedCMatches) {
    checkBoth({svf, svfBody, "i1 0 0.1 0\n"});
    for (bool calls : {false, true}) {
        Program random{randomUdo(1, calls), randomBody};
        random.channels = 2;
        checkBoth(random);
    }
    if (!haveSystemCompiler()) GTEST_SKIP() << "no system compiler, so only the machine code was checked";
}

// Seeds are independent, so CTest can run these shards at the same time.
class JitRandom : public testing::TestWithParam<int> {};
struct Kind { bool calls; Style style; int setksmps; };
void checkRandom(int shard, const std::vector<Kind> &kinds, int shape) {
    int blocks = 0;
    for (int i = 0; i < 50; ++i) {
        const unsigned seed = shard * 1000 + i;
        const Kind &kind = kinds[i % kinds.size()];
        Program program{randomUdo(seed, kind.calls, kind.style, kind.setksmps), randomBody};
        program.channels = 2;
        program.blocks = 12;
        if (shape == JIT_ONE_SAMPLE) {
            program.ksmps = 1;
            program.blocks = 500;
        } else if (shape == JIT_ANY_BLOCK && !kind.setksmps) {
            const int sizes[] = {2, 7, 10, 64, 128, 33};
            program.ksmps = sizes[(i / 3) % 6];
            program.blocks = 768 / program.ksmps + 1;
        }
        if (i % 4 == 0) { // starts and ends inside blocks
            program.options = "--sample-accurate";
            program.score = "i1 0.00031 0.005\ni1 0.0021 0.0073\ni1 0.0105 0.00004\n";
        }
        if (i % 5 == 0) // outputs into the inputs, or a global for an input
            program.body = i % 2 ? "a1 oscili 0.7, 523\nk1 line -1, 0.1, 1\n"
                                   "a1, k1 Test a1, k1\nouts a1, a(k1)"
                                 : "a1 oscili 0.7, 523\ngkShared line -1, 0.1, 1\n"
                                   "a2, k2 Test a1, gkShared\nouts a2, a1*a(k2)";
        SCOPED_TRACE("seed " + std::to_string(seed) + " ksmps " +
                     std::to_string(program.ksmps) + "\n" + program.udo);
        const auto expected = render(program, JIT_OFF);
        const auto actual = render(program, JIT_ON, [](CSOUND *cs) {
            countBlocks(jitCode(cs, "Test"));
        });
        if (testing::Test::HasFatalFailure()) return;
        blocks += shapeRuns[shape];
        expectSame(expected, actual);
        if (testing::Test::HasFailure()) return;
    }
    EXPECT_GT(blocks, 50 * 6);
}
TEST_P(JitRandom, SampleLoop) {
    checkRandom(GetParam(), {{false, CLASSIC, 1}}, JIT_SAMPLE_LOOP);
}
TEST_P(JitRandom, SampleLoopWithCalls) {
    checkRandom(GetParam(), {{true, CLASSIC, 1}, {true, NEW_STYLE, 1}}, JIT_SAMPLE_LOOP);
}
TEST_P(JitRandom, OneSample) {
    checkRandom(GetParam(), {{false, CLASSIC, 0}, {true, NEW_STYLE, 0}, {true, CLASSIC, 0},
                             {false, NEW_STYLE, 0}}, JIT_ONE_SAMPLE);
}
TEST_P(JitRandom, AnyBlock) {
    checkRandom(GetParam(), {{false, CLASSIC, 0}, {false, NEW_STYLE, 0}, {false, CLASSIC, 16}},
                JIT_ANY_BLOCK);
}
TEST_P(JitRandom, AnyBlockWithCalls) {
    checkRandom(GetParam(), {{true, CLASSIC, 0}, {true, NEW_STYLE, 0}, {true, NEW_STYLE, 4}},
                JIT_ANY_BLOCK);
}
INSTANTIATE_TEST_SUITE_P(Seeds, JitRandom, testing::Range(1, 9));

TEST(Jit, NotesStartAndEndInsideBlocks) {
    Program program{svf, svfBody,
                    "i1 0.00031 0.01 0\ni1 0.0021 0.0073 50\ni1 0.0105 0.00004 0\n",
                    "--sample-accurate"};
    checkJit(program);
}

TEST(Jit, OverlappingNotesKeepTheirOwnState) {
    checkJit({svf, svfBody, "i1 0 0.03 0\ni1 0.004 0.03 110\ni1 0.01 0.01 220\n"});
}

TEST(Jit, ReinitAndTies) {
    checkJit({svf, "kcount init 0\nkcount += 1\nif kcount == 9 then\n reinit again\n"
                      "endif\nagain:\na1 oscili 0.5, 330\na1 Test a1, 0.2, 0.4\n"
                      "rireturn\nout a1"});
    checkJit({svf, "tigoto skip\nskip:\na1 oscili 0.5, 330\na1 Test a1, 0.2, 0.4\nout a1",
              "i1 0 -0.01\ni1 0.01 0.02\n"});
}

TEST(Jit, Turnoff) {
    checkJit({svf, "kcount init 0\nkcount += 1\na1 oscili 0.5, 330\n"
                      "a1 Test a1, 0.2, 0.4\nout a1\nif kcount == 7 then\n turnoff\nendif"});
}

TEST(Jit, NotANumberAndInfinity) {
    checkJit({svf, "kcount init 0\nkcount += 1\na1 oscili 0.5, 330\n"
                      "if kcount == 5 then\n a1 = a1 * log(-1)\nelseif kcount == 9 then\n"
                      " a1 = a1 * exp(1000)\nendif\na1 Test a1, 0.2, 0.4\nout a1"});
    // every comparison, with NaN on either side
    std::string udo = "opcode Test,a,kk\n setksmps 1\n kx,ky xin\n ksum = 0\n";
    int weight = 1;
    for (const char *test : {">", ">=", "<", "<=", "==", "!="}) {
        udo += std::string(" if kx ") + test + " ky then\n  ksum = ksum + " +
               std::to_string(weight) + "\n endif\n";
        udo += std::string(" ksum = (kx ") + test + " ky || ky " + test +
               " kx ? ksum + " + std::to_string(weight * 2) + " : ksum)\n";
        weight *= 4;
    }
    udo += " aout = a(ksum)\n xout aout\nendop\n";
    checkJit({udo, "kcount init 0\nkcount += 1\n"
                      "kx = (kcount % 3 == 0 ? log(-1) : kcount % 4)\n"
                      "ky = (kcount % 5 == 0 ? log(-1) : 2)\na1 Test kx, ky\nout a1"});
}

std::string oneSample(const std::string &body, const std::string &types = "a,ak",
                      const std::string &inputs = "ain,kx xin\n") {
    return "gkGlobal init 0.3\nopcode Test," + types + "\nsetksmps 1\n" + inputs +
           body + "\nendop\n";
}
const char *callBody = "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n"
                       "a1 Test a1, k1\nout a1";

// Every form of division, with divisors that are zero at times, and tangents.
const char *divideBody =
    " kc init 0\n kc = (kc >= 3 ? -2 : kc + 1)\n kz = kc * 0\n a1 = a(kc)\n a2 = ain / kc\n"
    " a3 = kx / a1\n a4 = ain / a1\n k1 = kx / kc\n k2 = kc / kz\n k3 = -kx / (kz * -1)\n"
    " k4 = tan(k1)\n a5 = tan(ain + 1.5)\n kc = kc / 1\n"
    " if k2 > 0 then\n  k4 = k4 + 0.5\n endif\n if k3 < 0 then\n  k4 = k4 - 0.25\n endif\n"
    " if k2 == k2 then\n  k4 = k4 * 2\n endif\n"
    " if kc > 1 then\n  k4 = k4 + tan(kx) / kc\n  k4 = kx / (kc - 2) + k4\n endif\n";

TEST(Jit, DivisionAndTangents) {
    Program program{std::string("opcode Test,aaaak,ak\n setksmps 1\n ain,kx xin\n") +
                    divideBody + " xout a2 + a5, a3, a4, a(k4), k1\nendop\n",
                    "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n"
                    "a1, a2, a3, a4, k5 Test a1, k1\nout a1, a2, a3, a4, a(k5)"};
    program.channels = 5;
    checkBoth(program);
    EXPECT_GT(render(program, JIT_ON).back(), 1000u);
    EXPECT_EQ("(none)", reason(program.udo, "sample loop"));
    // a constant, and warnings turned off
    program = {oneSample("kx = kx / 0\naout = ain + (kx > 1 ? 0.5 : 0.1)\nxout aout"), callBody};
    checkBoth(program);
    program.options = "-m0";
    checkBoth(program);
    EXPECT_EQ(0u, render(program, JIT_ON).back());
}

// Calls to tan and the warning must leave all registers as they were.
TEST(Jit, DivisionAndTangentsWithManyValues) {
    for (const char *call : {"", " kt tonek kx, 100\n"})
        for (int count : {5, 12, 26, 60}) {
            SCOPED_TRACE(call + std::to_string(count));
            std::ostringstream udo;
            udo << "opcode Test,a,ak\n setksmps 1\n ain,kx xin\n kin = k(ain)\n kt = 0.1\n"
                << call;
            for (int i = 0; i < count; ++i) {
                const std::string k = "ks" + std::to_string(i);
                udo << " " << k << " init 0." << i + 1 << "\n " << k << " = " << k << " * 0.5 + (kx * 0."
                    << i + 1 << " + tan(kin * " << i << ") + taninv2(kx, kin * " << i << ")) / (kin + kx * 0." << i << ")\n if "
                    << k << " > 9 || !(" << k << " > -9) then\n  " << k << " = 0." << i << "\n endif\n";
            }
            udo << " ksum = kt";
            for (int i = 0; i < count; ++i) udo << " + ks" << i;
            udo << "\n xout a(ksum * 0.1)\nendop\n";
            checkBoth({udo.str(), callBody});
        }
}

// An opcode that ends the performance jumps through the code that called it.
int64_t callsToLeap;
TEST(Jit, ErrorsJumpOutOfCompiledCode) {
#if defined(__wasm__) && !defined(CSOUND_WASI_REALTIME)
    GTEST_SKIP() << "longjmp stops this build";
#endif
    struct Leap { OPDS h; cs_float *result, *in; };
    const auto add = [](CSOUND *cs) {
        EXPECT_EQ(0, csoundAppendOpcode(cs, "leap", sizeof(Leap), 0, "k", "k", nullptr,
            [](CSOUND *csound, void *op) -> int32_t {
                Leap *p = static_cast<Leap *>(op);
                *p->result = *p->in + 0.25;
                if (callsToLeap-- == 0) csoundLongJmp(csound, 1);
                return OK;
            }, nullptr));
    };
    for (const char *local : {"", "setksmps 1\n", "setksmps 4\n"})
        for (int count : {1, 6, 20})
            for (int after : {0, 3, 20}) { // blocks
                SCOPED_TRACE(std::string(local) + std::to_string(count) + " " + std::to_string(after));
                std::ostringstream udo;
                udo << "opcode Inner,k,k\n kx xin\n ky leap kx\n xout ky * 0.5\nendop\n"
                    << "opcode Test,a,ak\n" << local << " ain,kx xin\n ksum = 0\n";
                for (int i = 0; i < count; ++i)
                    udo << " ks" << i << " init 0." << i + 1 << "\n ks" << i << " = ks" << i
                        << " * 0.5 + sin(kx * " << i + 1 << ")\n ksum = ksum + ks" << i << "\n";
                udo << " kl leap ksum\n kl = kl + Inner(kl)\n xout ain * 0.1 + a(kl * 0.01)\nendop\n";
                Program program{udo.str(), callBody, "i1 0 1\n"};
                const int runs = !local[0] ? 1 : program.ksmps / (local[9] - '0');
                program.before = [&](CSOUND *cs) { add(cs); callsToLeap = after * runs * 2 + 1; };
                const auto expected = render(program, JIT_OFF);
                EXPECT_LT(expected.size(), size_t(program.ksmps) * program.blocks);
                expectSame(expected, render(program, JIT_ON, [&](CSOUND *cs) {
                    countBlocks(jitCode(cs, "Test"));
                }));
                if (after > 0) EXPECT_GT(jitBlocks, 0);
                expectSame(expected, render(program, JIT_INLINING));
            }
}

// Each function in and out of its domain, for control and audio signals.
const std::vector<std::string> maths = {"sin", "cos", "tan", "sininv", "cosinv", "taninv",
                                        "sinh", "cosh", "tanh", "exp", "log", "log10",
                                        "log2", "sqrt", "abs", "floor", "ceil",
                                        "round", "int", "frac"};
// The same with two operands, x and y.
const std::vector<std::string> maths2 = {"(x % y)", "(x % 0.3)", "(1 % y)", "taninv2(x, y)",
                                         "taninv2(x, -1)", "(x ^ 2)", "(1.5 ^ y)"};
// Whether it is there for audio too.
bool takesAudio(const std::string &f) {
    return f != "(1.5 ^ y)" && f != "(0 ^ y)" && f != "taninv2(x, -1)";
}
std::string withOperands(std::string text, const std::string &x, const std::string &y) {
    for (size_t at = 0; at < text.size(); ++at) {
        if (at > 0 && isalpha(text[at - 1])) continue;
        const std::string &name = text[at] == 'x' ? x : y;
        if ((text[at] != 'x' && text[at] != 'y')) continue;
        text.replace(at, 1, name);
        at += name.size() - 1;
    }
    return text;
}
std::string mathsBody() {
    std::string text = " k1 = 0\n a1 = 0\n a2 = ain * 4\n kin = k(ain) * 3\n";
    for (const std::string &f : maths)
        text += " ky = " + f + "(kin)\n k1 = k1 * 0.7 + (ky < 20 ? ky : 0.5)\n"
                " if kin > kx then\n  k1 = k1 + " + f + "(kx) * 0.1\n endif\n"
                " a3 = " + f + "(a2)\n ky = k(a3)\n if ky < 20 then\n  a1 = a1 * 0.7 + a3\n endif\n";
    for (const std::string &f : maths2) {
        text += " ky = " + withOperands(f, "kin", "kx") + "\n k1 = k1 * 0.7 + (ky < 20 ? ky : 0.5)\n"
                " if kin > kx then\n  ky = " + withOperands(f, "kx", "kin") +
                "\n  k1 = k1 + (ky < 20 ? ky : 0.5) * 0.1\n endif\n";
        if (takesAudio(f))
            text += " a3 = " + withOperands(f, "a2", "ain") + "\n ky = k(a3)\n if ky < 20 then\n"
                    "  a1 = a1 * 0.7 + a3\n endif\n";
    }
    return text;
}
std::string mathsUdo() {
    return "opcode Test,aa,ak\n setksmps 1\n ain,kx xin\n" + mathsBody() +
           " xout a1, a(k1)\nendop\n";
}

TEST(Jit, MathsFunctions) {
    Program program{mathsUdo(), "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n"
                                "a1, a2 Test a1, k1\nouts a1, a2"};
    program.channels = 2;
    checkBoth(program);
    EXPECT_EQ("(none)", reason(program.udo, "sample loop"));
}

// Pairs of numbers where functions of them are special.
const std::vector<cs_double> &oddNumbers() {
    const cs_double inf = std::numeric_limits<cs_double>::infinity();
    static const std::vector<cs_double> numbers = {
        0.0, -0.0, 0.3, -0.3, 0.5, -0.5, 1, -1, 1.5, -1.5, 2, -2, 2.5, -2.5, 3.7, -3.7,
        std::nextafter(0.5, 0), -std::nextafter(0.5, 0), std::nextafter(1, 0), -std::nextafter(1, 0),
        2147483648.5, -2147483648.5, 4503599627370495.5, -4503599627370495.5, 4503599627370497.0,
        -9007199254740992.0, 1e19, -1e19, 1e300, -1e300, 1e-310, -1e-310, inf, -inf,
        std::numeric_limits<cs_double>::quiet_NaN()};
    return numbers;
}
Program oddProgram(const std::string &udo) {
    const int count = static_cast<int>(oddNumbers().size()), pairs = count * count;
    const std::string size = std::to_string(pairs);
    Program program{"giX ftgen 1, 0, -" + size + ", -2, 0\ngiY ftgen 2, 0, -" + size +
                    ", -2, 0\n" + udo,
                    "aat phasor sr / " + size + "\naat = aat * " + size + " + 0.5\n"
                    "a1 table aat, giX\na2 table aat, giY\na1, a2 Test a1, a2\nouts a1, a2"};
    program.channels = 2;
    program.blocks = pairs / program.ksmps + 1;
    program.step = [count](CSOUND *cs, int block) {
        cs_float *x, *y;
        if (block > 0) return;
        ASSERT_EQ(count * count, csoundGetTable(cs, &x, 1));
        ASSERT_EQ(count * count, csoundGetTable(cs, &y, 2));
        for (int i = 0; i < count * count; ++i) {
            x[i] = oddNumbers()[i % count];
            y[i] = oddNumbers()[i / count];
        }
    };
    return program;
}

// Whole numbers, infinities and the sign of zero, which the angle shows. Each
// expression has code without any opcode call.
TEST(Jit, RoundingRemaindersAnglesAndPowers) {
    std::vector<std::string> all = {"floor(x)", "ceil(x)", "round(x)", "int(x)", "frac(x)",
                                    "(x ^ y)", "(0 ^ y)", "(x ^ 0)", "(x ^ -1.5)"};
    all.insert(all.end(), maths2.begin(), maths2.end());
    for (const std::string &f : all)
        for (const char *rate : {" setksmps 1\n", ""}) {
            const bool fails = f == "(x ^ y)" || f == "(0 ^ y)" || f == "(x ^ 0)";
            const std::string result =
                takesAudio(f) ? withOperands(f, "ax", f[3] == '^' ? "ky" : "ay")
                              : "a(" + withOperands(f, "kx", "ky") + ")";
            const std::string zero = f == "(x ^ y)" ? "kx == 0 && ky == 0"
                                     : f == "(0 ^ y)" ? "ky == 0" : "kx == 0";
            const std::string udo = std::string("opcode Test,aa,aa\n") + rate +
                " ax,ay xin\n kx = k(ax)\n ky = k(ay)\n" +
                (fails ? " if " + zero + " then\n  kx = 1\n  ky = 1\n  ax = a(kx)\n endif\n" : "") +
                " a1 = " + result + "\n k1 = " + withOperands(f, "kx", "ky") +
                "\n k2 = taninv2(k1, -1)\n a3 = a(-1)\n a2 = taninv2(a1, a3)\n"
                " xout a1 + a2 * 1e-3, a(k1) + a(k2) * 1e-3\nendop\n";
            for (int ksmps : {1, 64}) {
                SCOPED_TRACE(udo + std::to_string(ksmps));
                if (fails && ksmps > 1 && !rate[0]) continue; // 0^0 within the block
                Program program = oddProgram(udo);
                program.blocks *= program.ksmps / ksmps;
                program.ksmps = ksmps;
                if (ksmps > 1 && rate[0]) checkBoth(program);
                else checkJit(program);
                if (testing::Test::HasFailure()) return;
            }
            if (!rate[0]) continue;
            Engine cs = engine(JIT_ON);
            ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n0dbfs = 1\n" + udo).c_str(), 0));
            const JIT_CODE &code = jitCode(cs.get(), "Test")->shapes[JIT_SAMPLE_LOOP];
            // init code works out what a minus gives, so that could be zero
            const bool mayFail = fails || f == "(x ^ -1.5)";
            EXPECT_EQ(0, code.calls) << f;
            EXPECT_EQ(mayFail ? 2 : 0, code.arrays) << f;
            EXPECT_EQ(!mayFail && mostTogether > 1, code.voices[0] != nullptr) << f;
        }
}

// Whether arithmetic takes denormals for 0 is a setting of each thread. The one that
// compiles can differ from the one that plays.
class Denormals {
public:
    explicit Denormals(bool ignored) : before(get()) {
        set(ignored ? before | mask : before & ~mask);
    }
    ~Denormals() { set(before); }

private:
#ifdef ON_ARM64
    static constexpr uint64_t mask = 1u << 24;
#ifdef _MSC_VER
    static constexpr int fpcr = 0x5a20; // S3_3_C4_C4_0
    static uint64_t get() { return static_cast<uint64_t>(_ReadStatusReg(fpcr)); }
    static void set(uint64_t value) { _WriteStatusReg(fpcr, static_cast<__int64>(value)); }
#else
    static uint64_t get() {
        uint64_t value;
        __asm__ volatile("mrs %0, fpcr" : "=r"(value));
        return value;
    }
    static void set(uint64_t value) { __asm__ volatile("msr fpcr, %0" : : "r"(value)); }
#endif
#elif defined(__wasm__) // where they never are
    static constexpr uint64_t mask = 0;
    static uint64_t get() { return 0; }
    static void set(uint64_t) {}
#else
    static constexpr uint64_t mask = 0x8040;
    static uint64_t get() { return _mm_getcsr(); }
    static void set(uint64_t value) { _mm_setcsr(static_cast<unsigned int>(value)); }
#endif
    uint64_t before;
};

TEST(Jit, FractionsWhereDenormalsAreIgnored) {
    const char *orc = "ksmps = 1\nopcode Test,k,k\n setksmps 1\n kx xin\n k1 = frac(kx)\n"
                      " xout k1\nendop\ninstr 1\n kx chnget \"in\"\n k1 Test kx\n"
                      " chnset k1, \"out\"\nendin\n";
    for (bool compiling : {false, true}) for (bool playing : {false, true}) {
        SCOPED_TRACE(std::to_string(compiling) + ", " + std::to_string(playing));
        std::vector<uint64_t> results[2];
        for (int mode : {JIT_OFF, JIT_ON}) {
            Engine cs = engine(mode);
            {
                Denormals setting(compiling);
                ASSERT_EQ(0, csoundCompileOrc(cs.get(), orc, 0));
                csoundEventString(cs.get(), "i1 0 1\n", 0);
                ASSERT_EQ(0, csoundStart(cs.get()));
            }
            if (mode == JIT_ON) countBlocks(jitCode(cs.get(), "Test"));
            Denormals setting(playing);
            for (cs_double x : oddNumbers()) {
                csoundSetControlChannel(cs.get(), "in", x);
                ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
                results[mode == JIT_ON].push_back(
                    bits(csoundGetControlChannel(cs.get(), "out", nullptr)));
            }
        }
        EXPECT_GT(jitBlocks, 0);
        EXPECT_EQ(results[0], results[1]);
    }
}

// A thread that ignores denormals takes these constants for 0, whatever the one that
// compiled did.
TEST(Jit, ConstantsThatAreDenormals) {
    struct Case { const char *expression; bool warns, fails; };
    for (const Case &c : {Case{"kx ^ 1e-310", false, true}, Case{"1e-310 ^ kx", false, true},
                          Case{"pow(kx + 2, 3, 1e-310)", false, false},
                          Case{"(kx + 2) / 1e-310", true, false}, Case{"(kx + 2) % 1e-310", false, false}})
        for (const char *setting : {"setksmps 1", ""}) for (bool compiling : {false, true}) {
            SCOPED_TRACE(std::string(c.expression) + ", " + setting + ", " + std::to_string(compiling));
            const std::string orc = std::string("ksmps = 1\nopcode Test,k,k\n ") + setting +
                "\n kx xin\n k1 = " + c.expression + "\n xout k1\nendop\ninstr 1\n kx init 0\n"
                " k1 Test kx\n chnset k1, \"out\"\n chnset k(timeinstk()), \"ran\"\nendin\n";
            std::string logs[2];
            std::vector<uint64_t> results[2];
            for (int mode : {JIT_OFF, JIT_ON}) {
                Engine cs = engine(mode, "-m4");
                {
                    Denormals before(compiling);
                    ASSERT_EQ(0, csoundCompileOrc(cs.get(), orc.c_str(), 0));
                    csoundEventString(cs.get(), "i1 0 1\n", 0);
                    ASSERT_EQ(0, csoundStart(cs.get()));
                }
                if (mode == JIT_ON) countBlocks(jitCode(cs.get(), "Test"));
                messages(cs.get());
                Denormals ignored(true);
                for (int i = 0; i < 3; ++i) {
                    csoundPerformKsmps(cs.get());
                    for (const char *name : {"out", "ran"})
                        results[mode == JIT_ON].push_back(
                            bits(csoundGetControlChannel(cs.get(), name, nullptr)));
                }
                if (mode == JIT_ON && !c.fails) EXPECT_GT(jitBlocks, 0);
                logs[mode == JIT_ON] = messages(cs.get());
            }
            EXPECT_EQ(results[0], results[1]);
            EXPECT_EQ(logs[0], logs[1]);
#if defined(ON_ARM64) || defined(__x86_64__) || defined(_M_X64)
            EXPECT_EQ(c.fails, logs[0].find("NaN in pow") != std::string::npos) << logs[0];
            EXPECT_EQ(c.warns, logs[0].find("ivision by zero") != std::string::npos) << logs[0];
#endif
        }
}

// In blocks, rounding shares the loop of the arithmetic around it.
TEST(Jit, RoundingInBlocksOfAudio) {
    const std::string udo = "opcode Test,aa,aa\n ax,ay xin\n a1 = floor(ax) + ceil(ay) * 0.5\n"
                            " a2 = round(ax - ay)\n a2 = int(a2 * 0.3) - frac(ax * 0.7)\n"
                            " ax = ceil(ax)\n a1 = frac(a1) + ax\n ay = frac(ay)\n"
                            " xout a1, a2 + ay\nendop\n";
    for (int ksmps : {2, 7, 64}) {
        SCOPED_TRACE(ksmps);
        Program program = oddProgram(udo);
        program.blocks *= program.ksmps / ksmps;
        program.ksmps = ksmps;
        checkBoth(program);
        EXPECT_GT(shapeRuns[JIT_ANY_BLOCK], 0);
    }
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n0dbfs = 1\n" + udo).c_str(), 0));
    EXPECT_EQ(0, jitCode(cs.get(), "Test")->shapes[JIT_ANY_BLOCK].calls);
}

TEST(Jit, CompoundAssignments) {
    // of numbers and audio, by a variable, itself, constants and zero
    const std::string udo =
        "opcode Test,aa,akk\n setksmps 1\n ain,kx,kz xin\n k1 init 0.2\n k2 init 1\n"
        " a1 init 0.1\n a2 init 0.3\n k1 += kx\n k1 *= 0.7\n k1 -= k2 * 0.1\n k2 += k2\n"
        " k2 /= 3\n k2 /= kx + 1\n kx -= 0.25\n a1 += ain\n a1 *= 0.5\n a1 -= kx\n"
        " a2 += a1\n a2 /= 4\n a2 /= a(kx + 2)\n a1 *= ain\n a1 -= a1\n a1 += a2\n"
        " k3 = kx\n k3 /= kz\n k3 = (k3 > 1000 || k3 < -1000 ? 0.5 : -0.5)\n"
        " k2 += 0.1\n xout a1 + a(k1), a2 + a(k2) + a(k3)\nendop\n";
    for (int local : {1, 0}) for (int ksmps : {1, 7, 64}) {
        SCOPED_TRACE(std::to_string(local) + ", " + std::to_string(ksmps));
        std::string text = udo;
        if (!local)
            text.erase(text.find(" setksmps 1\n"), 12);
        Program program{text, "a1 oscili 0.5, 330 + p4\nk1 line 0.1, 0.1, 0.9\n"
                              "a1, a2 Test a1, k1, 0\nouts a1, a2",
                        "i1 0 0.1 0\ni1 0 0.07 20\ni1 0.01 0.05 50\n"};
        program.channels = 2;
        program.ksmps = ksmps;
        program.blocks = 2560 / ksmps;
        checkBoth(program);
    }
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n0dbfs = 1\n" + udo).c_str(), 0));
    EXPECT_EQ(0, jitCode(cs.get(), "Test")->shapes[JIT_SAMPLE_LOOP].calls);
}

TEST(Jit, CompoundAssignmentsInBlocksOfAudio) {
    const std::string udo = "opcode Test,aa,aa\n ax,ay xin\n k1 init 0\n k1 += 0.01\n"
                            " a1 = ax\n a1 += ay\n a1 *= 0.7\n a1 -= k1\n a1 /= 4\n a2 = ay\n"
                            " a2 *= a1\n a2 += a2\n a2 -= 0.1\n a1 -= a2\n xout a1, a2\nendop\n";
    for (int ksmps : {2, 7, 64}) {
        SCOPED_TRACE(ksmps);
        Program program = oddProgram(udo);
        program.blocks *= program.ksmps / ksmps;
        program.ksmps = ksmps;
        checkBoth(program);
        EXPECT_GT(shapeRuns[JIT_ANY_BLOCK], 0);
    }
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n0dbfs = 1\n" + udo).c_str(), 0));
    EXPECT_EQ(0, jitCode(cs.get(), "Test")->shapes[JIT_ANY_BLOCK].calls);
}

// The opcodes hold a lock, for notes on several threads that add to one variable.
TEST(Jit, CompoundAssignmentsThatStayCalls) {
    const struct { const char *udo; int calls; } cases[] = {
        {"opcode Test,a,ak\n setksmps 1\n ain,kx xin\n gkBus += kx\n xout ain\nendop\n", 1},
        {"opcode Test,a,ak\n setksmps 1\n ain,kx xin\n kx += gkBus\n xout ain * kx\nendop\n", 0},
        {"opcode Test(ain:a,kx:k):a\n kx += 1\n xout ain * kx\nendop\n", 1},
        {"opcode Test(ain:a,kx:k):a\n ky = kx\n ky += 1\n xout ain * ky\nendop\n", 0},
        // the C compiler makes this a multiplication by the reciprocal
        {"opcode Test,a,ak\n setksmps 1\n ain,kx xin\n a1 = ain\n a1 /= kx\n xout a1\nendop\n", 1},
        {"opcode Test,a,ak\n setksmps 1\n ain,kx xin\n a1 = ain\n a1 /= 8\n xout a1\nendop\n", 0},
        {"opcode Test(ain:a,kx:k):a\n gaBus += ain\n xout ain * kx\nendop\n", 1}};
    for (const auto &c : cases) {
        SCOPED_TRACE(c.udo);
        Engine cs = engine(JIT_ON);
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), (std::string("ksmps = 64\n0dbfs = 1\n"
                  "gkBus init 0.1\ngaBus init 0\n") + c.udo).c_str(), 0));
        const JIT_CODE *shapes = jitCode(cs.get(), "Test")->shapes;
        EXPECT_EQ(c.calls, shapes[shapes[JIT_SAMPLE_LOOP].fn ? JIT_SAMPLE_LOOP
                                                             : JIT_ANY_BLOCK].calls);
        checkJit({std::string("gkBus init 0.1\ngaBus init 0\n") + c.udo,
                  "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\na1 Test a1, k1\nout a1 + gkBus*0.001"});
    }
}

// A third argument divides the result.
TEST(Jit, PowersWithANorm) {
    for (const char *norm : {"", ", 0", ", 1", ", 3", ", inorm"}) {
        SCOPED_TRACE(norm);
        Program program{std::string("opcode Test,aa,ak\n setksmps 1\n ain,kx xin\n"
                                    " inorm = 3\n k1 pow abs(kx), 1.5") + norm +
                        "\n a1 pow abs(ain) + 0.1, kx" + norm + "\n xout a1, a(k1)\nendop\n",
                        "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n"
                        "a1, a2 Test a1, k1\nouts a1, a2"};
        program.channels = 2;
        checkBoth(program);
    }
}

TEST(Jit, WrittenInputsComeBackEverySample) {
    checkJit({"opcode Test,ak,ak\n setksmps 1\n ain,kx xin\n kx = kx * 0.5\n"
              " kx = kx + 0.25\n ain = ain * kx\n xout ain, kx\nendop\n",
              "a1 oscili 0.5, 330\nk1 line 0, 0.1, 1\nk2 = k1\n"
              "a1, k2 Test a1, k2\nout a1 + k2"});
}

TEST(Jit, AudioArithmeticAndLogic) {
    checkJit({"opcode Test,a,aak\n setksmps 1\n a1,a2,kx xin\n a3 init 0\n"
              " a3 = a1*a2 + a3*0.5 - a2\n a3 = kx - a3\n a3 = kx + a3 * kx\n"
              " a3 = a3 / 3\n a3 = a3 - kx\n a4 = a3\n a4 = 0.1 * a4\n"
              " if !(kx > 0.5) && (kx > 0.2 || kx < 0.1) then\n  a4 = a4 + a1\n endif\n"
              " xout a4\nendop\n",
              "a1 oscili 0.5, 330\na2 oscili 0.7, 440\nk1 line 0, 0.05, 1\n"
              "a1 Test a1, a2, k1\nout a1"});
}

TEST(Jit, NewStyleDefinition) {
    checkJit({"opcode Test(ain:a, kgain:k):(a)\n setksmps 1\n"
              " ksum:k init 0\n ksum = ksum*0.9 + k(ain)*kgain\n aout:a = a(ksum)\n"
              " xout aout\nendop\n",
              "a1 oscili 0.5, 330\na2 = Test(a1, 0.3)\nout a2"});
}

TEST(Jit, NestedInAnInterpretedUdo) {
    checkJit({std::string(svf) + "opcode Outer,a,a\n ain xin\n a1 Test ain, 0.2, 0.4\n"
                                    " a1 Test a1, 0.1, 0.5\n xout a1\nendop\n",
              "a1 oscili 0.5, 330\na1 Outer a1\nout a1"});
}

TEST(Jit, SwappedOutputsMatch) {
    // Passing outputs back in crossed order makes them overlap the inputs.
    Program program{"opcode Test,aa,aa\n setksmps 1\n a1,a2 xin\n a3 = a1*0.5 + a2\n"
                    " a4 = a1 - a2*0.25\n xout a3, a4\nendop\n",
                    "a1 oscili 0.5, 330\na2 oscili 0.3, 550\n"
                    "a2, a1 Test a1, a2\nouts a1, a2"};
    program.channels = 2;
    checkJit(program);
}

TEST(Jit, ManyThreads) {
    // One channel each: threads add notes to a shared channel in any order,
    // which changes the last bits of the sum without any compiled code.
    std::string score, body = svfBody;
    for (int i = 0; i < 24; ++i)
        score += "i1 0 0.05 " + std::to_string(i * 20) + " " + std::to_string(i + 1) + "\n";
    body.replace(body.find("out a1"), 6, "outch p5, a1");
    Program program{svf, body, score, "-j4"};
    program.channels = 24;
    checkJit(program);
}

TEST(Jit, RedefinitionLeavesPlayingNotesAlone) {
    const char *second = "opcode Test,a,akk\n setksmps 1\n ain,kf,kq xin\n kone init 0\n"
                         " ktwo init 0\n kthree init 0\n kthree = kone*0.5 + kq\n"
                         " kone = kone*0.7 + k(ain)*kf\n ktwo = kone - kthree\n"
                         " aout = a(ktwo)\n xout aout\nendop\n";
    const std::string orc = std::string(second) + "instr 1\n" + svfBody + "\nendin\n";
    Program program{svf, svfBody, "i1 0 0.05 0\n"};
    program.step = [&](CSOUND *cs, int block) {
        if (block == 5) {
            EXPECT_EQ(0, csoundCompileOrc(cs, orc.c_str(), 0));
            csoundEventString(cs, "i1 0 0.02 100", 0);
        }
        if (block == 25) { // the old template can be freed by now
            EXPECT_EQ(0, csoundCompileOrc(cs, orc.c_str(), 0));
            csoundEventString(cs, "i1 0 0.01 200", 0);
        }
    };
    checkJit(program);
}

TEST(Jit, ResetFreesCodeAndTurnsTheOptionOff) {
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), svf, 0));
    ASSERT_NE(nullptr, jitCode(cs.get(), "Test"));
    csoundReset(cs.get());
    EXPECT_EQ(nullptr, jitCode(cs.get(), "Test"));
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), svf, 0));
    EXPECT_EQ(nullptr, jitCode(cs.get(), "Test"));
}

TEST(Jit, InterpretsWhenItMust) {
    const Program program{svf, svfBody, "i1 0 0.1 0\n"};
    const auto expected = render(program, JIT_OFF);
    // no executable memory
    expectSame(expected, render(program, JIT_NO_MEMORY, [](CSOUND *cs) {
        EXPECT_EQ(nullptr, jitCode(cs, "Test"));
    }));
    // under the debugger
    expectSame(expected, render(program, JIT_ON, [](CSOUND *cs) {
        countBlocks(jitCode(cs, "Test"));
        csoundDebuggerInit(cs);
    }));
    EXPECT_EQ(0, jitBlocks);
}

TEST(Jit, ReportsWhatItCannotCompile) {
    EXPECT_NE(std::string::npos,
              reason("opcode Test,a,ak[]\nsetksmps 1\nain,kx[] xin\nxout ain*kx[0]\nendop\n",
                     "sample loop").find("xin uses kx"));
    EXPECT_NE(std::string::npos,
              reason("declare Later(kin:k):(k)\nopcode Test,a,a\nain xin\n"
                     "kx = Later(1)\nxout ain*kx\nendop\n", "any block")
                  .find("Later is not defined yet"));
    EXPECT_NE(std::string::npos,
              reason("opcode Test,i,i\nix xin\nxout ix*2\nendop\n", "any block")
                  .find("no performance code"));
}

// ---- code that calls other opcodes

TEST(Jit, OutputsGivenAsExpressions) {
    Program program{"opcode Test,kk,k\nsetksmps 1\nkx xin\nxout kx*2, kx+1\nendop\n",
                    "k1 line 0.1, 0.1, 0.9\nk1, k2 Test k1\nouts a(k1), a(k2)"};
    program.channels = 2;
    checkBoth(program);
    program.udo = "opcode Test,ak,k\nsetksmps 1\nkx xin\nky portk kx, 0.01\n"
                  "xout a(ky*2) + kx, ky*0.5 + kx\nendop\n";
    program.body = "k1 line 0.1, 0.1, 0.9\na1, k2 Test k1\nouts a1, a(k2)";
    checkBoth(program);
}

TEST(Jit, CallsOpcodesWithStateGlobalsAndPfields) {
    checkBoth({oneSample("ky portk kx, 0.01\naf tone ain, 400 + ky*1000\n"
                         "kd = 1/kx\ngkGlobal = gkGlobal*0.5 + kd*0.01\n"
                         "Sname = \"unused\"\nkl strlenk Sname\n"
                         "kv[] fillarray 0.1, 0.2, 0.3\nkv[1] = ky\n"
                         "aout = af*gkGlobal + ain*p1 + kv[1] + tanh(kx)*kl\nxout aout"),
               callBody});
}

// ---- arrays

// How often array opcodes ran themselves, and not as inline code.
std::atomic<int> arrayOpcodes{0};
SUBR arrayGet, arraySet, arrayLength, sampleGet, sampleSet, oldGet, oldSet;
template <SUBR *real> int32_t countedOpcode(CSOUND *cs, void *p) {
    ++arrayOpcodes;
    return (*real)(cs, p);
}
void countArrayOpcodes(CSOUND *cs, const char *name) {
    arrayOpcodes = 0;
    for (OPTXT *op = findTemplate(cs, name)->nxtop; op; op = op->nxtop) {
        const std::string opcode = op->t.oentry->opname;
        const auto swap = [&](SUBR &real, SUBR counting) {
            if (op->t.oentry->perf == nullptr || op->t.oentry->perf == counting) return;
            real = op->t.oentry->perf;
            op->t.oentry->perf = counting;
        };
        // the opcodes for one sample of an audio variable have the same names
        const bool sample = op->t.inArgs && op->t.inArgs->type == ARG_LOCAL &&
            static_cast<CS_VARIABLE *>(op->t.inArgs->argPtr)->varType == &CS_VAR_TYPE_A;
        if (opcode.rfind("vaget", 0) == 0) swap(oldGet, countedOpcode<&oldGet>);
        if (opcode.rfind("vaset", 0) == 0) swap(oldSet, countedOpcode<&oldSet>);
        if (sample && opcode.rfind("##array_get", 0) == 0) swap(sampleGet, countedOpcode<&sampleGet>);
        if (sample && opcode.rfind("##array_set", 0) == 0) swap(sampleSet, countedOpcode<&sampleSet>);
        if (sample) continue;
        if (opcode.rfind("##array_get.", 0) == 0) swap(arrayGet, countedOpcode<&arrayGet>);
        if (opcode.rfind("##array_set.", 0) == 0) swap(arraySet, countedOpcode<&arraySet>);
        if (opcode.rfind("lenarray", 0) == 0) swap(arrayLength, countedOpcode<&arrayLength>);
    }
}

// Against the interpreter and C, with every array op inline unless some
// opcodes are to run themselves, but not more than most.
constexpr int ANY = 1 << 30;
void checkArrays(const Program &program, int most = 0, const char *name = "Test",
                 bool alsoC = true) {
    const auto expected = render(program, JIT_OFF);
    EXPECT_TRUE(notSilent(expected)) << "the test proves nothing";
    for (bool viaC : {false, true}) {
        if (viaC && (!alsoC || !haveSystemCompiler())) return;
        SCOPED_TRACE(viaC ? "generated C" : "machine code");
        expectSame(expected, render(program, JIT_ON, [&](CSOUND *cs) {
            if (viaC) useGeneratedC(cs, name);
            countBlocks(jitCode(cs, name));
            countArrayOpcodes(cs, name);
        }));
        EXPECT_GT(jitBlocks, 0);
        EXPECT_LE(arrayOpcodes, most);
        if (most > 0 && most != ANY) EXPECT_GT(arrayOpcodes, 0);
        if (testing::Test::HasFailure()) return;
    }
}

// The body as a UDO and as an instrument, with blocks of several sizes.
void checkArraysEverywhere(const std::string &body, const std::string &globals = "",
                           int most = 0) {
    for (int ksmps : {1, 7, 64})
        for (int local : {0, 1})
            for (bool instrument : {false, true}) {
                Program program;
                const std::string rate = local ? "setksmps 1\n" : "";
                if (instrument) {
                    program.udo = globals + "\ninstr 1\n" + rate +
                                  "ain oscili 0.5, 330\nkx line 0.1, 0.1, 0.9\n" + body +
                                  "\nout aout\nendin\n";
                    program.bare = true;
                } else {
                    program.udo = globals + "\nopcode Test,a,ak\n" + rate + "ain,kx xin\n" +
                                  body + "\nxout aout\nendop\n";
                    program.body = "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n"
                                   "a1 Test a1, k1\nout a1";
                }
                program.ksmps = ksmps;
                program.blocks = 1500 / ksmps;
                program.options = "--sample-accurate";
                program.score = "i1 0.0003 0.013\ni1 0.0071 0.00733\n";
                SCOPED_TRACE(program.udo + "\nksmps " + std::to_string(ksmps));
                checkArrays(program, most, instrument ? "1" : "Test", ksmps == 64);
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitArrays, ElementsOfNumbers) {
    checkArraysEverywhere("kv[] fillarray 0.1, 0.2, 0.3, 0.4\nkn init 0\n"
                          "kn = (kn >= 3 ? 0 : kn + 1)\nkv[kn] = kx + kv[0]*0.1\n"
                          "kv[2] = kv[3] * 0.5\nkv[kn] = kv[kn] - kv[1]\n"
                          "aout = ain * kv[2] + a(kv[kn])");
}

TEST(JitArrays, TwoDimensions) {
    checkArraysEverywhere("kv[][] init 3, 4\nkn init 0\nkm init 0\n"
                          "kn = (kn >= 2 ? 0 : kn + 1)\nkm = (km >= 3 ? 0 : km + 1)\n"
                          "kv[kn][km] = kx\nkv[1][km] = kv[kn][2] + 0.1\n"
                          "kv[kn][3] = kv[2][1] * 0.5\n"
                          "aout = ain * kv[kn][km] + a(kv[2][3])");
}

TEST(JitArrays, InitArraysAndLengths) {
    checkArraysEverywhere("iv[] fillarray 0.1, 0.2, 0.3\nkv[][] init 5, 2\nks = 0\nki = 0\n"
                          "kl lenarray iv\nkm lenarray kv, 2\nkn lenarray kv\n"
                          "while ki < kl do\n ks += iv[ki] * kx\n ki += 1\nod\n"
                          "aout = ain * ks + a(km * 0.1 + kn * 0.01)");
}

TEST(JitArrays, WithoutSizes) {
    // The opcode then takes the array as it is.
    Program program{"", "kv[] fillarray 0.1, 0.2, 0.3, 0.4\nkn init 0\nkn = (kn >= 3 ? 0 : kn + 1)\n"
                        "k1 = kv[kn]\nout a(k1)", "i1 0 1\n"};
    auto sizes = std::make_shared<int32_t *>(nullptr);
    program.step = [sizes](CSOUND *cs, int block) {
        if (block != 5 && block != 10) return;
        INSDS *ip = findTemplate(cs, "1")->instance;
        for (const CS_VARIABLE *var = ip->instr->varPool->head; var; var = var->next)
            if (!strcmp(var->varName, "kv[]") || !strcmp(var->varName, "kv"))
                std::swap(reinterpret_cast<ARRAYDAT *>(ip->lclbas + var->memBlockIndex)->sizes, *sizes);
        EXPECT_EQ(block == 5, *sizes != nullptr);
    };
    checkArrays(program, ANY, "1");
}

TEST(JitArrays, AudioElements) {
    // the opcodes that spread a number over the block stay as they are
    checkArraysEverywhere("av[] init 3\nkn init 0\nkn = (kn >= 2 ? 0 : kn + 1)\n"
                          "av[kn] = ain * kx\na2 = av[1] + av[kn]\nav[0] = a2\n"
                          "aout = av[0] * 0.5 + av[2]");
}

TEST(JitArrays, AudioInTwoDimensionsAndNumbersForAudio) {
    checkArraysEverywhere("av[][] init 2, 2\nkn init 0\nkn = 1 - kn\n"
                          "av[kn][1] = ain * kx\nav[1][kn] = av[kn][1] + ain\n"
                          "aout = av[0][0] * 0.5 + av[1][1]");
    checkArraysEverywhere("av[] init 2\nav[1] = kx\nav[0] = ain\naout = av[0] * 0.5 + av[1]",
                          "", ANY);
}

TEST(JitArrays, GlobalArrays) {
    checkArraysEverywhere("gkv[1] = gkv[0] * 0.5 + kx\ngkv[0] = gkv[1] - 0.05\n"
                          "aout = ain * gkv[0]", "gkv[] init 2");
    for (int ksmps : {1, 7, 64}) { // audio ones need the global block size
        Program program{"gav[] init 2\nopcode Test,a,ak\nain,kx xin\ngav[1] = ain * kx\n"
                        "aout = gav[1] + gav[0]\ngav[0] = aout * 0.5\nxout aout\nendop\n",
                        "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\na1 Test a1, k1\nout a1"};
        program.ksmps = ksmps;
        checkArrays(program);
    }
}

TEST(JitArrays, SharedByReference) {
    for (const char *rate : {"", "setksmps 1\n"}) {
        Program program;
        program.udo = std::string("opcode Test(kv:k[], ain:a, kx:k):(a)\n") + rate +
                      "kv[1] = kv[0] * 0.5 + kx\nkv[0] = kv[1] - 0.05\n"
                      "aout = ain * kv[0]\nxout aout\nendop\n";
        program.body = "kw[] fillarray 0.3, 0.4\na1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n"
                       "a1 Test kw, a1, k1\na2 Test kw, a1, kw[1]\nout a1 + a2 * kw[1]";
        if (*rate) { // arrays are copied there, which only the interpreter does
            expectSame(render(program, JIT_OFF), render(program, JIT_ON));
        } else {
            checkArrays(program);
            checkArrays(program, 0, "1");
        }
    }
}

// The opcode takes over for one write, or for each if it always has to.
TEST(JitArrays, GrowingOnes) {
    checkArraysEverywhere("kv[] init 2\nkn init 0\nks init 0\nkn = (kn > 40 ? 40 : kn + 1)\nks = ks * 0.5 + kx\n"
                          "kv[kn] = ks\nks += kv[kn * 0.5]\nkl lenarray kv\n"
                          "aout = ain * kv[kn * 0.5] + a(kl * 0.01 + ks * 0.1)", "", 200);
}

TEST(JitArrays, OddIndexes) {
    // towards zero, so -0.9 is 0
    checkArraysEverywhere("kv[] fillarray 0.1, 0.2, 0.3\nkn = -0.9 + kx\n"
                          "kv[kn + 1.4] = kx\n"
                          "aout = ain * kv[kn] + a(kv[2.99]) + a(kv[-0.5])");
    // What is not a number is 0 on arm64 and out of range on x86-64, where the
    // opcode fails. So are numbers that do not fit.
    for (const char *index : {"log(kz - 1)", "kz + 1e10", "kz - 1e10"}) {
        SCOPED_TRACE(index);
#ifdef ON_ARM64
        const bool fails = index[0] != 'l';
#else
        const bool fails = true;
#endif
        checkArraysEverywhere("kv[] fillarray 0.1, 0.2, 0.3\nkz = 0\nko = 1\n"
                              "if kx > 0.11 then\nko = " + std::string(index) +
                              "\nendif\naout = ain * kv[ko]", "", fails ? ANY : 0);
    }
}

TEST(JitArrays, SlicesAndTrimmedOnes) {
    checkArraysEverywhere("kv[] fillarray 0.1, 0.2, 0.3, 0.4, 0.5\nkz[] init 4\n"
                          "kw[] slicearray kz, 1, 3\nkz[2] = kx * 0.3\n"
                          "ktimes init 0\nktimes += 1\nkv[ktimes % 3] = kx\n"
                          "if ktimes == 5 then\n trim kv, 3\nendif\n"
                          "kw[1] = kv[2] + kw[2]\naout = ain * kv[1] + a(kw[1] * 0.1 + kz[2]) + "
                          "a(lenarray(kv) * 0.01)", "", ANY);
}

TEST(JitArrays, BetweenAudioOperations) {
    // which share a loop, so these come out of order
    checkArraysEverywhere("kv[] fillarray 0.1, 0.2\nks init 0.4\na2 = ain * ks\nks = kv[1]\n"
                          "a3 = a2 + ain * ks\nkv[1] = ks * 0.9 + 0.01\nks = kv[0]\n"
                          "aout = a3 * ks + a2");
}

TEST(JitArrays, Views) {
    // the opcode reads and writes a view, and what it shares
    checkArraysEverywhere("kv[] fillarray 0.1, 0.2, 0.3, 0.4\nkw[] sliceview kv, 1, 2\n"
                          "ks init 0\nkn init 0\nkn = 1 - kn\nks = ks * 0.5 + kx\n"
                          "kw[kn] = ks * 0.3\nkt = kw[1 - kn] + kv[2]\nkv[1] = kt * 0.4\n"
                          "ks = ks * 0.5 + kw[0]\naout = ain * kt + a(ks)", "", ANY);
}

TEST(JitArrays, ReplacedAndResizedByOpcodes) {
    checkArraysEverywhere("kv[] init 3\nkw[] init 3\nktimes init 0\nktimes += 1\n"
                          "kv[ktimes % 3] = kx\nkw = kv * 2\nkw[0] = kw[1] + 0.1\nkv = kw\n"
                          "ks sumarray kv\naout = ain * kv[0] + a(ks * 0.01)", "", 0);
}

TEST(JitArrays, MoreValuesThanThereAreRegisters) {
    std::string start = "kv[] init 2\nkn init 0\nkn = (kn > 30 ? 30 : kn + 1)\n", end = "ks = 0\n";
    for (int i = 0; i < 40; ++i) {
        const std::string n = std::to_string(i), v = "ka" + n;
        start += v + " init 0." + n + "\n" + v + " = " + v + " * 0.9 + kx * 0." + n + "\n";
        end += "ks += " + v + " * kv[kn]\n";
    }
    checkArraysEverywhere(start + "kv[kn] = ka3 - ka30 * kv[1]\n" + end +
                          "aout = ain * ks", "", 200);
}

TEST(JitArrays, NextToCallsAndJumps) {
    checkArraysEverywhere("kv[] init 2\nkn init 0\nkn = (kn > 9 ? 0 : kn + 1)\n"
                          "ky portk kx, 0.01\nkv[kn] = ky\n timout 0.001, 0.002, skip\n"
                          "kv[0] = kv[kn] * 0.5 + ky\nskip:\nkz tonek kv[0], 900\n"
                          "a2 tone ain * kv[0], 900\naout = a2 + a(kz)", "", ANY);
}

// What the opcode reports, what sounded before, and that the note ends.
void checkArrayError(const std::string &statement, const std::string &message,
                     bool always = false,
                     const std::string &init = "kv[] init 3\nkw[][] init 2, 2\n") {
    for (const char *options : {"", "-j3"})
        for (int local : {0, 1, 8})
            for (bool instrument : {false, true}) {
                Program program;
                const std::string rate =
                    local ? "setksmps " + std::to_string(local) + "\n" : "";
                const std::string body = init + // no opcode calls, so that code without them is tested too
                    "kt init 0\nkt += ksmps / 240\nav[] init 2\n" +
                    // the first cannot be used with a local block size
                    (local ? "gk1 = kx * 0.5\ngk1 = gk1 + 0.1\na2 = ain * gk1\n"
                           : "ga1 = ain * 0.5\nga1 = ga1 + 0.1\na2 = ga1\n") +
                    (always ? statement : "if kt > 2.3 then\n" + statement + "\nendif") +
                    "\naout = ain * kx + a2\n";
                program.udo = "ga1 init 0\ngk1 init 0\n";
                if (instrument)
                    program.udo += "instr 1\n" + rate + "ain oscili 0.5, 330\n"
                                   "kx line 0.1, 0.1, 0.9\n" + body + "out aout\nendin\n";
                else
                    program.udo += "opcode Test,a,ak\n" + rate + "ain,kx xin\n" + body +
                                   "xout aout\nendop\ninstr 1\na1 oscili 0.5, 330\n"
                                   "k1 line 0.1, 0.1, 0.9\nga2 Test a1, k1\nout ga2\nendin\n";
                program.udo += "instr 2\nout ga1 * 0.3 + a(gk1)\nendin\n";
                program.score = "i2 0 0.1\ni1 0 0.1\ni1 0.0201 0.03\n";
                program.options = options;
                program.bare = true;
                SCOPED_TRACE(program.udo + options);
                std::string logs[2];
                std::vector<uint64_t> output[2];
                for (int mode : {JIT_OFF, JIT_ON}) {
                    Engine cs = engine(mode, "-m4 " + program.options);
                    ASSERT_EQ(0, csoundCompileOrc(cs.get(),
                        ("sr=48000\nksmps=64\nnchnls=1\n0dbfs=1\n" + program.udo).c_str(), 0));
                    messages(cs.get());
                    if (mode) countBlocks(jitCode(cs.get(), instrument ? "1" : "Test"));
                    csoundEventString(cs.get(), program.score.c_str(), 0);
                    ASSERT_EQ(0, csoundStart(cs.get()));
                    for (int block = 0; block < 60 && !csoundPerformKsmps(cs.get()); ++block)
                        for (int i = 0; i < 64; ++i)
                            output[mode].push_back(bits(csoundGetSpout(cs.get())[i]));
                    logs[mode] = messages(cs.get());
                    for (size_t at; (at = logs[mode].find("error in thread")) != std::string::npos;)
                        logs[mode].erase(at, logs[mode].find('\n', at) - at);
                }
                output[0].push_back(0);
                output[1].push_back(0);
                expectSame(output[0], output[1]);
                EXPECT_EQ(logs[0], logs[1]);
                EXPECT_NE(std::string::npos, logs[0].find(message)) << logs[0];
                EXPECT_GT(jitBlocks, 0);
                EXPECT_EQ(2, failed);
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitArrays, ErrorsAreThoseOfTheOpcode) {
    checkArrayError("k1 = kv[kt + 1]", "Array index 3 out of range (0,2) for dimension 1");
    // no branch before it, so audio operations are still to come when it fails
    checkArrayError("k1 = kv[kt]", "Array index 3 out of range (0,2) for dimension 1", true);
    checkArrayError("k1 = kv[-kt]", "Array index -2 out of range (0,2) for dimension 1");
    checkArrayError("kw[1][5] = kx", "Array index 5 out of range (0,1) for dimension 2");
    checkArrayError("kv[-kt] = kx", "Array index -2 out of range (negative)");
    checkArrayError("kw[1][kt] = kx", "Array index 2 out of range (0,1) for dimension 2");
    // within the array, but not within the row
    checkArrayError("kw[0][3] = kx", "Array index 3 out of range (0,1) for dimension 2");
    checkArrayError("kw[0][kt] = kx", "Array index 2 out of range (0,1) for dimension 2");
    checkArrayError("k1 = kw[0][kt]", "Array index 2 out of range (0,1) for dimension 2");
    checkArrayError("k1 = kw[kt][0]", "Array index 2 out of range (0,1) for dimension 1");
    checkArrayError("a3 = av[kt]", "Array index 2 out of range (0,1) for dimension 1");
    checkArrayError("kv[1][0] = kx", "Array dimension 2 does not match for dimensions 1");
    checkArrayError("k1 = kv[1e30 * kx]", "out of range (0,2) for dimension 1");
}

// Single samples of audio variables, as a UDO and as an instrument. In a note that
// starts or ends within the block, the opcode warns about the samples outside it.
void checkSamples(const std::string &body, bool calls = false,
                  const char *input = "ain:a, kx:k") {
    for (int ksmps : {2, 7, 64})
        for (bool accurate : {false, true})
            for (bool instrument : {false, true}) {
                Program program;
                if (instrument) {
                    program.udo = "gaBus init 0\ninstr 1\nain oscili 0.5, 330\n"
                                  "kx line 0.1, 0.1, 0.9\naout init 0\n" + body +
                                  "\nout aout\nendin\n";
                    program.bare = true;
                } else {
                    program.udo = std::string("gaBus init 0\nopcode Test(") + input +
                                  "):(a)\naout init 0\n" + body + "\nxout aout\nendop\n";
                    program.body = "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\nout Test(a1, k1)";
                }
                program.ksmps = ksmps;
                program.blocks = 1500 / ksmps;
                program.options = accurate ? "--sample-accurate" : "";
                program.score = "i1 0.0003 0.013\ni1 0.0071 0.00733\n";
                SCOPED_TRACE(program.udo + "\nksmps " + std::to_string(ksmps));
                checkArrays(program, accurate || calls ? ANY : 0, instrument ? "1" : "Test",
                            ksmps != 2);
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitSamples, InALoop) {
    checkSamples("ks init 0\nkn = 0\nwhile kn < ksmps do\n ks = ks*0.7 + ain[kn]*kx\n"
                 " aout[kn] = ks - ain[ksmps - 1 - kn]*0.1\n kn += 1\nod");
    checkSamples("ks init 0\nkn = 0\nwhile kn < ksmps do\n kv vaget kn, ain\n"
                 " ks = ks*0.7 + kv*kx\n vaset ks, kn, aout\n kn += 1\nod");
    // over the input, and with a call in the loop
    checkSamples("kn = ksmps\nuntil kn == 0 do\n kn -= 1\n ain[kn] = ain[kn]*kx\nod\naout = ain");
    checkSamples("kn = 0\nwhile kn < ksmps do\n kv limit ain[kn], -kx, kx\n aout[kn] = kv\n"
                 " kn += 1\nod", true);
}

TEST(JitSamples, OddIndexes) {
    // cut off, also just below the end, and -0 is 0
    checkSamples("kz = 0\naout[0] = ain[1.9]\naout[1] = ain[0.99] * kx\n"
                 "aout[kz * -1] = aout[0] + ain[ksmps - 1e-9]\nkn = kx\nkn = ain[kn] + 0.5\n"
                 "aout[ksmps - 0.5] = kn\naout[kn] = 0.3");
}

TEST(JitSamples, BetweenAudioOperations) {
    // these share a loop, which has to end where a sample is used
    checkSamples("a2 = ain * kx\na3 = a2 + ain\nk1 = a3[1]\na3[0] = k1 * 0.5\na2 = a3 * k1 + a2\n"
                 "a2[1] = a2[0] - k1\naout = a2 * 0.7 + a3");
    checkSamples("aout = ain * 0.5 + ain[1]\na4 = ain * kx\nk1 = a4[0]\naout = aout + k1");
}

TEST(JitSamples, GlobalsAndTheCallersOwn) {
    checkSamples("gaBus[0] = ain[1] * kx + gaBus[1] * 0.5\ngaBus[1] = kx\naout = gaBus + ain");
    // both names are one variable
    for (const char *call : {"a2 = Test(a1, a1, k1)", "a2 = Test(a1, gaBus, k1)"}) {
        Program program{"gaBus init 0.1\nopcode Test(ain:a, aother:a, kx:k):(a)\naout init 0\n"
                        "ain[0] = kx\naout[0] = aother[0]\naout[1] = aother[1] + ain[0]\n"
                        "aother[1] = 0.3\naout = aout + ain\nxout aout\nendop\n",
                        std::string("a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\n") + call +
                        "\nout a1 + a2"};
        checkArrays(program);
    }
}

TEST(JitSamples, MoreValuesThanThereAreRegisters) {
    std::string start = "kn = 0\n", loop, end = "ks = 0\n";
    for (int i = 0; i < 40; ++i) {
        const std::string n = std::to_string(i), v = "ka" + n;
        start += v + " init 0." + n + "\n";
        loop += " " + v + " = " + v + "*0.9 + ain[kn]*0.0" + n + "\n";
        end += "ks += " + v + "\n";
    }
    checkSamples(start + "while kn < ksmps do\n" + loop + " aout[kn] = ka3 - ka30\n kn += 1\nod\n" +
                 end + "aout = aout + ks*0.01");
}

TEST(JitSamples, ErrorsAreThoseOfTheOpcode) {
    for (const char *index : {"-kt", "-0.5", "kt + 100", "ksmps", "1e30", "-1e30", "log(kt - 100)",
                              "2 ^ 32", "2 ^ 32 * 2"}) {
        SCOPED_TRACE(index);
        const std::string get = std::string("ki = ") + index + "\nk1 = ain[ki]\ngk1 = k1";
        const std::string set = std::string("ki = ") + index + "\nain[ki] = 0.5";
        checkArrayError(get, "Out of range in vasigget.k (");
        checkArrayError(set, "Out of range in vasigset.k (");
    }
    checkArrayError("k1 vaget ksmps, ain", "Out of range in vaget.k (");
    checkArrayError("vaset 0.5, -kt, ain", "Out of range in vaset.k (");
}

TEST(Jit, PowersOfZeroFailAsTheOpcodeDoes) {
    const std::string zero = "kq = kt * 0\n";
    for (const char *power : {"k1 = kq ^ kq", "k1 = 0 ^ kq", "k1 = kq ^ 0",
                              "kq = kq * -1\nk1 = kq ^ (kq * 2)", "a3 = a(kq) ^ kq"})
        checkArrayError(zero + power, "NaN in pow");
}

TEST(JitArrays, OthersCallTheirOpcode) {
    checkArraysEverywhere("kv[][][] init 2, 2, 2\nSv[] init 2\nkv[1][0][1] = kx\n"
                          "Sv[1] = \"abc\"\nkl strlenk Sv[1]\naout = ain * kv[1][0][1] + a(kl)",
                          "", ANY);
}

TEST(Jit, KeepsMoreValuesThanThereAreRegisters) {
    std::string many;
    for (int i = 0; i < 60; ++i) {
        const std::string v = "kv" + std::to_string(i), n = std::to_string(i);
        many += v + " init 0\n" + v + " = " + v + "*0.5 + kx*0." + n + "7\n";
        if (i) many += v + " = " + v + " - kv" + std::to_string(i - 1) + "*0.3\n";
    }
    checkBoth({oneSample(many + "xout ain*kv59 + kv3"), callBody});
    checkBoth({oneSample("ky portk kx, 0.01\n" + many + "kz = tanh(kv20)\n"
                         "xout ain*kv59 + kv3*kz + ky"), callBody});
    std::string inputs, types, args, sum = "ain*0", body = "a1 oscili 0.5, 330\n";
    for (int i = 0; i < 20; ++i) {
        const std::string v = "ax" + std::to_string(i);
        inputs += "," + v; types += "a"; args += ", a1*" + std::to_string(i);
        sum += " + a(" + std::to_string(i) + " > kn ? k(" + v + ") : kn)";
    }
    checkBoth({oneSample("kn = 2\nxout " + sum, "a,a" + types, "ain" + inputs + " xin\n"),
               body + "a1 Test a1" + args + "\nout a1*0.01"});
}

TEST(Jit, ReachesVariablesFarFromTheStart) {
    // each audio local takes a whole block, which outruns the short offsets
    std::string busy = "kon = (kx > 0.5 ? 1 : 0)\n";
    for (int i = 0; i < 20; ++i)
        busy += "as" + std::to_string(i) + " = ain*" + std::to_string(i) + "\n";
    busy += "bz = (kx > 0.4)\nkz portk kx, 0.01\n";
    for (int i = 20; i < 24; ++i)
        busy += "kz" + std::to_string(i) + " = tanh(kz*" + std::to_string(i) + ")\n";
    Program program{oneSample(busy + "aout = as19 + kz23 + kz20 + kon\n"
                                    "if kz < 0.6 || kon == 0 then\n aout = aout*0.5\nendif\n"
                                    "xout aout"), callBody};
    program.udo.erase(program.udo.find("bz = (kx > 0.4)\n"), 16);
    program.ksmps = 1024;
    program.blocks = 4;
    checkBoth(program);
}

TEST(Jit, CombinesBooleansFarFromTheStart) {
    // the opcode call keeps both booleans in memory
    std::string busy;
    for (int i = 0; i < 20; ++i)
        busy += "as" + std::to_string(i) + " = ain*" + std::to_string(i) + "\n";
    busy += "bno:B = kx > 100\nbyes:B = kx < 100\nbnever:B = kx > 200\n"
           "kz portk kx, 0.01\nksum = kz\n";
    int add = 1;
    for (const char *test : {"bno && byes", "byes && bno", "bno && bnever", "bno || byes",
                             "byes || bno", "bno || bnever"}) {
        busy += "if (" + std::string(test) + ") then\n ksum = ksum + " +
               std::to_string(add) + "\nendif\n";
        add *= 2;
    }
    Program program{oneSample(busy + "xout as19 + ksum"), callBody};
    program.ksmps = 1024;
    program.blocks = 4;
    checkBoth(program);
}

TEST(Jit, Loops) {
    checkBoth({oneSample("ksum = 0\nki = 0\nwhile ki < 5 do\n ksum = ksum*0.5 + kx*ki\n"
                         " if ksum > 1 then\n  ksum = ksum - ki*0.1\n endif\n ki += 1\nod\n"
                         "xout ain*ksum"), callBody});
    checkBoth({oneSample("ksum = 0\nki = 0\nagain:\nksum = ksum + sin(kx*ki)\nki = ki + 1\n"
                         "if ki < 4 kgoto again\nxout ain*(ksum + kx*2)"), callBody});
    // the temporary is made before the loop and read in it
    checkBoth({oneSample("ki = 0\nkv = 0\nuntil ki >= kx*4 do\n kv = kv*(kx+1) + (kx+1)*0.1\n"
                         " ki += 1\nod\nxout ain*kv"), callBody});
}

TEST(Jit, OpcodesThatJump) {
    checkBoth({oneSample("ks init 0\nkb = kx*0.5\ntimout 0.005, 0.01, over\n"
                         "ks = ks*0.99 + kx*0.1\nover:\nxout ain*ks + a(kb + kx*0.25)"),
               callBody});
    EXPECT_GT(resumed, 0);
    // jumps back every sample, so the interpreter runs most of each block
    const Program loop{oneSample("ksum = 0\nki = 0\nagain:\nksum = ksum + kx*ki\n"
                                 "loop_lt ki, 1, 3 + (kx > 0.5 ? 1 : 0), again\n"
                                 "xout ain*ksum"), callBody};
    const auto expected = render(loop, JIT_OFF);
    EXPECT_TRUE(notSilent(expected));
    expectSame(expected, render(loop, JIT_ON, [](CSOUND *cs) {
        countBlocks(jitCode(cs, "Test"));
    }));
    EXPECT_GT(resumed, 0);
}

TEST(Jit, ReinitInTheBody) {
    checkBoth({oneSample("kc init 0\nkc += 1\nkt = kc*0.001 + kx\nif kc % 100 == 50 then\n"
                         " reinit again\nendif\nagain:\nival = i(kt)\nk2 init ival\n"
                         "ke linseg ival, 0.002, 1\nrireturn\nk2 = k2*0.99 + kx*ival\n"
                         "xout ain*ke + a(k2)*0.1 + kt"), callBody});
}

TEST(Jit, TurnsItsOwnNoteOff) {
    for (const char *stop : {"turnoff", "turnoff2 p1, 0, 0", "turnoff2 p1, 0, 1"}) {
        SCOPED_TRACE(stop);
        checkBoth({oneSample("kc init 0\nkc += 1\nif kc == 500 then\n " + std::string(stop) +
                             "\nendif\nky = tanh(kx)\nxout ain*ky + a(ky)"),
                   callBody, "i1 0 0.1\ni1 0.02 0.03\n"});
        EXPECT_GT(resumed, 0);
    }
}

TEST(Jit, OpcodesThatFail) {
    // the index leaves the array in the middle of a block
    const Program program{oneSample("kc init 0\nkc += 1\nkv[] fillarray 0.1, 0.2\n"
                                    "ky = kv[kc == 500 ? 7 : 1]\nxout ain*ky + a(kx)"),
                          callBody, "i1 0 0.1\ni1 0.02 0.03\n"};
    checkBoth(program);
    EXPECT_GT(failed, 0);
}

TEST(Jit, OpcodesSeeTheirTimeAndTheChannels) {
    Program program{oneSample("kt timeinstk\naa in\nout aa*0.5\naa = aa + ain\n"
                              "gkGlobal = gkGlobal + kt*0.00001\nxout aa*kx + gkGlobal"),
                    callBody, "i1 0.0007 0.01\ni1 0.005 0.0123\n", "--sample-accurate"};
    program.step = [](CSOUND *cs, int block) {
        for (int i = 0; i < 64; ++i)
            csoundGetSpin(cs)[i] = 0.001 * i + 0.0001 * block;
    };
    checkBoth(program);
    program.udo = oneSample("a1,a2 ins\nouts a2*0.5, a1*0.25\nkt timeinstk\n"
                            "xout a1*kx + a2 + kt*0.0001");
    program.channels = 2;
    program.body = "a1 oscili 0.5, 330\nk1 line 0.1, 0.1, 0.9\na1 Test a1, k1\nouts a1, a1";
    program.step = [](CSOUND *cs, int block) {
        for (int i = 0; i < 128; ++i)
            csoundGetSpin(cs)[i] = 0.001 * i + 0.0001 * block;
    };
    checkBoth(program);
}

TEST(Jit, CallersVariableChangedDuringTheCall) {
    checkBoth({oneSample("gkGlobal = gkGlobal*0.999 + 0.0001\nky = kx + 1\nxout ain*kx + ky"),
               "a1 oscili 0.5, 330\na1 Test a1, gkGlobal\nout a1"});
}

TEST(Jit, VariablesExportedToChannels) {
    checkBoth({"gkLevel chnexport \"level\", 3\n" +
                   oneSample("gkLevel = gkLevel*0.9 + kx*0.01\nkv chnget \"level\"\n"
                             "chnset kv*0.5, \"level\"\nxout ain*gkLevel + kv"),
               callBody});
}

TEST(Jit, NestedAndRecursiveCalls) {
    const std::string inner = "opcode Inner,k,kk\nkx,kn xin\nks init 0\nks = ks*0.9 + kx*kn\n"
                              "xout ks\nendop\n";
    checkBoth({inner + oneSample("ka Inner kx, 0.1\nkb Inner ka, 0.2\nxout ain*ka + kb"),
               callBody});
    checkBoth({inner + oneSample("ka Inner kx, 0.1\nxout ain*ka") +
                   "opcode Outer,a,ak\nsetksmps 8\nain,kx xin\na1 Test ain, kx\n"
                   "a1 Test a1, kx*2\nxout a1\nendop\n",
               "a1 oscili 0.5, 330\na1 Outer a1, 0.4\nout a1"});
    checkBoth({"opcode Test,a,aki\nsetksmps 1\nain,kx,in xin\nkx = tanh(kx)*0.9\nar = ain*kx\n"
               "if in > 0 then\n ar Test ar, kx, in-1\nendif\nxout ar + a(kx)\nendop\n",
               "a1 oscili 0.5, 330\na1 Test a1, 0.7, 3\nout a1"});
}

TEST(Jit, ManyThreadsWithCalls) {
    std::string score;
    for (int i = 0; i < 24; ++i)
        score += "i1 0 0.05 " + std::to_string(i * 20) + " " + std::to_string(i + 1) + "\n";
    Program program{oneSample("ky portk kx, 0.01\naf tone ain, 500\nxout af*ky"),
                    "a1 oscili 0.5, 330 + p4\nk1 line 0.1, 0.1, 0.9\na1 Test a1, k1\n"
                    "outch p5, a1", score, "-j4"};
    program.channels = 24;
    checkJit(program);
}

// ---- blocks of more than one sample

// The same body on every call path and at several block sizes.
void checkBlocks(const std::string &body, const std::string &call = callBody) {
    const std::string classic = "gkGlobal init 0.3\ngaBus init 0\nopcode Test,a,ak\n";
    const std::string modern = "gkGlobal init 0.3\ngaBus init 0\nopcode Test(ain:a,kx:k):(a)\n";
    for (const std::string &udo : {classic + "ain,kx xin\n" + body + "\nendop\n",
                                   modern + body + "\nendop\n"})
        for (int ksmps : {1, 2, 7, 64}) {
            SCOPED_TRACE(udo + "ksmps " + std::to_string(ksmps));
            Program program{udo, call, "i1 0.0003 0.02\ni1 0.0071 0.00733\n",
                            "--sample-accurate"};
            program.ksmps = ksmps;
            program.blocks = 1500 / ksmps;
            if (ksmps == 7) checkBoth(program);
            else checkJit(program);
            EXPECT_GT(shapeRuns[ksmps == 1 ? JIT_ONE_SAMPLE : JIT_ANY_BLOCK], 0);
            if (testing::Test::HasFailure()) return;
        }
}

TEST(Jit, BlocksOfAudioArithmetic) {
    checkBlocks("a2 = ain*kx + ain*ain - 0.25\na3 = a2/8 - kx\na3 = 2 - a3*a2\n"
                "a4 = a3\nxout a4 + a2");
    checkBlocks("as init 0\nas = as*0.5 + ain*kx\nxout as");
}

TEST(Jit, BlocksKeepTheOrderThatControlCodeSees) {
    checkBlocks("ka init 0.5\na2 = ain*ka\nka = ka*0.9 + kx*0.1\na3 = ain*ka\n"
                "kb = k(a2)\nka = ka + kb*0.01\nxout a2 - a3*ka");
    checkBlocks("a2 = ain*0.5\nif kx > 0.3 then\n a2 = a2 + ain*kx\nelse\n a2 = kx - a2\n"
                "endif\nki = 0\nwhile ki < 3 do\n a2 = a2*0.9 + ain*ki\n ki += 1\nod\nxout a2");
}

TEST(Jit, BlocksWithCallsBetween) {
    checkBlocks("af tone ain*kx, 500\na2 = af*0.5 + ain\nky portk kx, 0.01\n"
                "a3 butterlp a2*ky, 2000\nxout a3 + a2*gkGlobal + a(ky)");
}

TEST(Jit, BlocksReachGlobalsAndPfields) {
    checkBlocks("gaBus = gaBus*0.5 + ain*kx\ngkGlobal = gkGlobal*0.9 + kx*0.1\n"
                "xout gaBus*gkGlobal + p1*0.01 + ain/sr");
}

// Opcodes zero the samples of a local before and after the note, but keep
// those of a global.
TEST(Jit, BlocksTreatTheSamplesOutsideTheNoteAsOpcodesDo) {
    for (const char *to : {"a2", "gaBus"}) {
        const std::string name = to;
        checkBlocks("a2 init 1\n" + name + " = ain*kx + 0.5\nk1 vaget 0, " + name +
                    "\nk2 vaget ksmps-1, " + name + "\nxout " + name + " + a(k1)*0.3 + a(k2)*0.2");
    }
}

// Compound assignments leave those samples as they are.
TEST(Jit, CompoundAssignmentsLeaveTheSamplesOutsideTheNote) {
    for (const char *update : {"a2 += ain", "a2 -= kx", "a2 *= ain", "a2 *= kx", "a2 /= 4"})
        checkBlocks(std::string("a2 init 1\n") + update +
                    "\nk1 vaget 0, a2\nk2 vaget ksmps-1, a2\n"
                    "a3 = ain*0.5 + a(k1)*0.3 + a(k2)*0.2\nxout a3");
}

TEST(Jit, BlocksWithMoreThanFitsInRegisters) {
    std::string body;
    for (int i = 0; i < 40; ++i) {
        const std::string n = std::to_string(i);
        body += "as" + n + " = ain*" + n + "." + n + " + kx*" + n + "\n";
        if (i > 2) body += "as" + n + " = as" + n + "*as" + std::to_string(i / 2) + "*0.01 - as" +
                           std::to_string(i - 1) + "\n";
    }
    checkBlocks(body + "xout as39*0.0001 + as7*kx");
}

TEST(Jit, BlocksByReferenceShareTheCallersVariables) {
    const std::string udo = "gkGlobal init 0.3\nopcode Test(ax:a,ay:a,kx:k):(a,a)\n"
                            "kx = kx*0.5 + 0.1\nax = ax*kx\naz = ax - ay\ngkGlobal = kx\n"
                            "xout ax, az\nendop\n";
    const char *setup = "a1 oscili 0.5, 330\na2 oscili 0.4, 550\nk1 line 0.1, 0.1, 0.9\n";
    for (const char *call : {"a3, a4 = Test(a1, a2, k1)\nouts a3 + a1, a4 + a(k1)",
                             "a1, a2 = Test(a1, a2, k1)\nouts a1, a2 + a(k1)",
                             "a2, a1 = Test(a1, a2, k1)\nouts a1, a2",
                             "a1, a3 = Test(a1, a1, k1)\nouts a1, a3",
                             "a3, a4 = Test(a1, a1, gkGlobal)\nouts a3 + a1, a4 + a(gkGlobal)",
                             "a3, a4 = Test(a1, a2, 0.5)\nouts a3, a4"}) {
        SCOPED_TRACE(call);
        for (int ksmps : {1, 16}) {
            Program program{udo, std::string(setup) + call};
            program.channels = 2;
            program.ksmps = ksmps;
            program.blocks = 640 / ksmps;
            const auto expected = render(program, JIT_OFF);
            EXPECT_TRUE(notSilent(expected));
            expectSame(expected, render(program, JIT_ON, [](CSOUND *cs) {
                countBlocks(jitCode(cs, "Test"));
            }));
            // one variable under two names, one of them written: interpreted
            const std::string text = call;
            if (text.find("gkGlobal") != std::string::npos) EXPECT_EQ(0, jitBlocks);
            else if (text.find("(a1, a1") == std::string::npos) EXPECT_GT(jitBlocks, 0);
        }
    }
}

TEST(Jit, BlocksTakeAnyTypesOfArguments) {
    const char *body = "a1 oscili 0.5, 330\nkv[] fillarray 0.1, 0.5\naa[] init 2\naa[0] = a1\n"
                       "aa[1] = a1*0.5\nab[], kw[] Test aa, kv, \"text\"\nout ab[0] - ab[1]*kw[1]";
    for (const char *rate : {"", "setksmps 1\n", "setksmps 8\n"}) {
        SCOPED_TRACE(rate);
        checkJit({std::string("opcode Test,a[]k[],a[]k[]S\n") + rate +
                  "ain[],kin[],Sx xin\naout[] init 2\nkl strlenk Sx\nkm = kin[0]*kl + 0.5\n"
                  "aout[0] = ain[0]*km\naout[1] = ain[1] - km\nkin[1] = km\n"
                  "xout aout, kin\nendop\n", body});
    }
}

TEST(Jit, BlocksWithOtherSampleRates) {
    for (const char *rate : {"oversample 2", "oversample 4", "undersample 2"}) {
        SCOPED_TRACE(rate);
        for (bool modern : {false, true})
            checkJit({(modern ? "opcode Test(ain:a,kx:k):(a)\n" + std::string(rate) + "\n"
                                 : "opcode Test,a,ak\n" + std::string(rate) + "\nain,kx xin\n") +
                      "ky portk kx, 0.01\na2 = ain*ky + ain*ain\nxout a2*0.5\nendop\n",
                      callBody, "i1 0.0003 0.02\ni1 0.0071 0.00733\n", "--sample-accurate"});
    }
}

TEST(Jit, BlocksThatJumpFailOrStop) {
    for (const char *what : {"timout 0.003, 0.004, over\na2 = a2*0.5\nover:",
                             "if kc == 9 then\n turnoff\nendif",
                             "if kc == 9 then\n turnoff2 p1, 0, 0\nendif",
                             "kv[] fillarray 1, 2\nkz = kv[kc == 9 ? 5 : 1]",
                             "if kc == 9 then\n reinit again\nendif\nagain:\n"
                             "ke linseg 0, 0.002, 1\nrireturn\na2 = a2*ke"}) {
        SCOPED_TRACE(what);
        checkBlocks("kc init 0\nkc += 1\na2 = ain*kx + 0.1\n" + std::string(what) +
                    "\na3 = a2*0.5 + kx\nxout a3");
    }
}

TEST(Jit, BlocksOneUdoInsideAnother) {
    const std::string inner = "opcode Pole(ain:a,kc:k):(a)\nsetksmps 1\nky init 0\n"
                              "ky = ky*kc + k(ain)*(1-kc)\nxout a(ky)\nendop\n"
                              "opcode Gain(ain:a,kg:k):(a)\nxout ain*kg\nendop\n";
    const std::string one = "opcode Test(ain:a,kx:k):(a)\nsetksmps 1\n"
                            "a2 = Pole(ain, kx)\na3 = Gain(a2, kx)\nxout a2 - a3\nendop\n";
    const std::string any = "opcode Test(ain:a,kx:k):(a)\n"
                            "a2 = Pole(ain, kx)\na3 = Gain(a2, kx)\nxout a2 - a3\nendop\n";
    for (const char *name : {"Pole", "Gain", "Test"}) {
        SCOPED_TRACE(name);
        checkJit({inner + one, callBody}, name);
        checkJit({inner + any, callBody}, name);
    }
}

TEST(Jit, BlocksThroughOpcodeObjects) {
    checkJit({"opcode Test(ain:a,kx:k):(a)\na2 = ain*kx + 0.1\nxout a2*kx\nendop\n",
              "a1 oscili 0.5, 330\na2 oscili 0.4, 550\nk1 line 0.1, 0.1, 0.9\n"
              "obj:Opcode create Test\nkc init 0\nkc += 1\nif kc % 2 == 0 then\n"
              " a3 run obj, a1, k1\nelse\n a3 run obj, a2, k1\nendif\nout a3"});
}

// ---- whole instruments

struct Orchestra {
    std::string text; // instruments and what comes before them
    std::string score = "i1 0.0003 0.02\ni1 0.0071 0.00733\n", options;
    int ksmps = 64, channels = 2, samples = 1500;
};
std::vector<uint64_t> play(const Orchestra &o, int mode, const Setup &setup = nullptr) {
    Program program{o.text, "", o.score, o.options};
    program.ksmps = o.ksmps;
    program.channels = o.channels;
    program.blocks = o.samples / o.ksmps + 1;
    program.bare = true;
    return render(program, mode, setup);
}

// name is the instrument whose code must run, in the given shape.
void checkOrchestra(const Orchestra &o, const char *name, int shape, bool viaC = false) {
    const auto expected = play(o, JIT_OFF);
    EXPECT_TRUE(notSilent(expected)) << "the test proves nothing";
    expectSame(expected, play(o, JIT_ON, [&](CSOUND *cs) {
        countBlocks(jitCode(cs, name));
    }));
    EXPECT_GT(shapeRuns[shape], 0);
    if (!viaC || testing::Test::HasFailure() || !haveSystemCompiler()) return;
    SCOPED_TRACE("generated C");
    const int runs = shapeRuns[shape];
    expectSame(expected, play(o, JIT_ON, [&](CSOUND *cs) {
        useGeneratedC(cs, name);
        countBlocks(jitCode(cs, name));
    }));
    EXPECT_EQ(runs, shapeRuns[shape]);
}

// The same body as an instrument with global and local block sizes, whole and
// split blocks, one thread and several.
void checkInstrument(const std::string &body, const std::string &globals = "") {
    struct Size { int ksmps, local, shape; };
    for (const Size &size : {Size{64, 0, JIT_ANY_BLOCK}, Size{7, 0, JIT_ANY_BLOCK},
                             Size{1, 0, JIT_ONE_SAMPLE}, Size{64, 1, JIT_SAMPLE_LOOP},
                             Size{64, 8, JIT_ANY_BLOCK}})
        for (const char *options : {"--sample-accurate", "--sample-accurate -j2"}) {
            Orchestra o;
            o.text = globals + "\ninstr 1\n" +
                     (size.local ? "setksmps " + std::to_string(size.local) + "\n" : "") +
                     "ain oscili 0.5, 330\nkx line 0.1, 0.1, 0.9\n" + body + "\nendin\n";
            o.ksmps = size.ksmps;
            o.options = options;
            SCOPED_TRACE(o.text + "ksmps " + std::to_string(size.ksmps) + " " + options);
            checkOrchestra(o, "1", size.shape, size.ksmps == 64 && strlen(options) < 20);
            if (testing::Test::HasFailure()) return;
        }
}

TEST(JitInstr, AudioAndControlCode) {
    checkInstrument("a2 = ain*kx + ain*ain - 0.25\nks init 0\nks = ks*0.9 + kx*0.1\n"
                    "if ks > 0.2 then\n a2 = a2*ks\nendif\nouts a2, a(ks)");
}

TEST(JitInstr, OpcodesPfieldsAndState) {
    checkInstrument("af tone ain*kx, 500\na2 = af*0.5 + ain*p1\nkc init 0\nkc += p3\n"
                    "outs a2, a(kc*timeinstk()*0.001)");
}

TEST(JitInstr, DivisionAndTangents) {
    checkInstrument(std::string(divideBody) + "outs a2 + a4 + a(k4), a5 + a3 * k1");
}

TEST(JitInstr, MathsFunctions) {
    checkInstrument(mathsBody() + "outs a1, a(k1)");
    checkInstrument("a2 = abs(ain) * kx\na3 = sqrt(a2) - sqrt(ain + 0.6)\nouts a2, abs(a3)");
}

TEST(JitInstr, JumpsErrorsAndStops) {
    for (const char *what : {"timout 0.003, 0.004, over\na2 = a2*0.5\nover:",
                             "if kc == 9 then\n turnoff\nendif",
                             "if kc == 9 then\n turnoff2 1, 0, 0\nendif",
                             "kv[] fillarray 1, 2\nkz = kv[kc == 9 ? 5 : 1]",
                             "if kc == 9 then\n reinit again\nendif\nagain:\n"
                             "ke linseg 0, 0.002, 1\nrireturn\na2 = a2*ke"})
        checkInstrument("kc init 0\nkc += 1\na2 = ain*kx + 0.1\n" + std::string(what) +
                        "\na3 = a2*0.5 + kx\nouts a3, a2");
}

// Without opcode calls the engine keeps the time of a sample loop itself.
TEST(JitInstr, NoOpcodeCalls) {
    for (int ksmps : {1, 64}) for (const char *local : {"", "setksmps 1\n", "setksmps 4\n"}) {
        if (ksmps == 1 && local[0]) continue;
        SCOPED_TRACE(std::string(local) + std::to_string(ksmps));
        Orchestra o{std::string("gkSum init 0\ninstr 1\n") + local +
                    "kc init 0\nkc = kc + 0.01\ngkSum = gkSum*0.5 + kc*p4\nendin\n"
                    "instr 2\nouts a(gkSum), a(gkSum*0.5)\nendin\n",
                    "i1 0.0003 0.02 0.5\ni1 0.0071 0.00733 0.3\ni2 0 0.03\n", "--sample-accurate"};
        o.ksmps = ksmps;
        checkOrchestra(o, "1", ksmps == 1 ? JIT_ONE_SAMPLE : !strcmp(local, "setksmps 1\n")
                                  ? JIT_SAMPLE_LOOP : JIT_ANY_BLOCK, true);
    }
}

TEST(JitInstr, TimeAndChannelsInLocalBlocks) {
    for (const char *local : {"setksmps 1", "setksmps 8"}) {
        Orchestra o{std::string("instr 1\n") + local +
                    "\nkt timeinstk\na1, a2 ins\nkk timek\n"
                    "outs a(kt*0.001) + a1, a(kk*0.0001) + a2\noutch 2, a(kt*0.01)\nendin\n",
                    "i1 0.0003 0.02\n", "--sample-accurate"};
        checkOrchestra(o, "1", !strcmp(local, "setksmps 1") ? JIT_SAMPLE_LOOP
                                                            : JIT_ANY_BLOCK, true);
    }
}

TEST(JitInstr, ReusedTiedAndHeldNotes) {
    Orchestra o{"instr 1\nks init 0\nks = ks + p4*0.001\na1 oscili ks, p5, -1, -1\n"
                "a2 = a1*0.5 + ks\nouts a1, a2\nendin\n",
                "i1 0 0.01 1 440\ni1 0.012 0.01 2 330\ni1 0.024 -0.01 1 220\n"
                "i1 0.03 0.01 3 550\ni1 0.042 0.005 1 220\n"};
    o.samples = 2600;
    for (const char *options : {"", "--sample-accurate", "-j3"}) {
        o.options = options;
        checkOrchestra(o, "1", JIT_ANY_BLOCK);
    }
}

TEST(JitInstr, Subinstruments) {
    for (const char *local : {"", "setksmps 1\n", "setksmps 8\n"})
        // not turnoff, which crashes the interpreter in a subinstrument
        for (const char *extra : {"", "kv[] fillarray 1, 2\nkz = kv[kc == 200 ? 5 : 1]\n",
                                  "timout 0.003, 0.004, over\na1 = a1*0.5\nover:\n"}) {
            SCOPED_TRACE(std::string(local) + extra);
            Orchestra o{std::string("instr 2\n") + local +
                        "kc init 0\nkc += 200/" + (local[0] && local[9] == '1' ? "200" : local[0] ? "25" : "40") + "\na1 oscili p4, 330\n" + extra +
                        "a2 = a1*kc*0.01 + 0.1\nouts a1, a2\nendin\n"
                        "instr 1\na1, a2 subinstr 2, 0.5\na3 = a1*0.5 + a2\nouts a3, a2\nendin\n",
                        "i1 0.0003 0.02\ni1 0.0071 0.00733\n", "--sample-accurate"};
            checkOrchestra(o, "2", local[0] && local[9] == '1' ? JIT_SAMPLE_LOOP : JIT_ANY_BLOCK);
            if (testing::Test::HasFailure()) return;
        }
}

TEST(JitInstr, InstancesRunByOpcodes) {
    for (const char *local : {"", "setksmps 1\n", "setksmps 8\n"}) {
        SCOPED_TRACE(local);
        Orchestra o{std::string("gkSeen init 0\ninstr Body\n") + local +
                    "kc init 0\nkc += 1\na1 oscili 0.5, 330\na2 = a1*kc*0.01 + 0.1\n"
                    "gkSeen = kc*p4\nout a2\nendin\n"
                    "instr 1\nob:Instr = create(Body)\nierr:i = init(ob, 0.5)\n"
                    "kerr:k = perf(ob, 0.7)\nouts a(gkSeen)*0.01, a(kerr + 0.1)\n"
                    "delete(ob)\nendin\n",
                    "i1 0 0.02\n"};
        checkOrchestra(o, "Body", local[0] && local[9] == '1' ? JIT_SAMPLE_LOOP
                                                           : JIT_ANY_BLOCK);
    }
}

TEST(JitInstr, WithCompiledUdosInside) {
    checkInstrument("a2 = Pole(ain, kx)\na3 = Gain(a2, kx)\nouts a2 - a3, a3",
                    "opcode Pole(ain:a,kc:k):(a)\nsetksmps 1\nky init 0\n"
                    "ky = ky*kc + k(ain)*(1-kc)\nxout a(ky)\nendop\n"
                    "opcode Gain(ain:a,kg:k):(a)\nxout ain*kg\nendop\n");
}

TEST(JitInstr, RedefinitionLeavesPlayingNotesAlone) {
    auto run = [&](int mode) {
        Engine cs = engine(mode);
        EXPECT_EQ(0, csoundCompileOrc(cs.get(),
            "sr=48000\nksmps=32\nnchnls=1\n0dbfs=1\ninstr 1\nks init 0\nks = ks + 0.01\n"
            "a1 oscili 0.5, 330\nout a1*ks\nendin\nschedule 1, 0, 0.05\n", 0));
        EXPECT_EQ(0, csoundStart(cs.get()));
        std::vector<uint64_t> out;
        for (int block = 0; block < 200; ++block) {
            if (block == 20 || block == 90)
                EXPECT_EQ(0, csoundCompileOrc(cs.get(),
                    block == 20 ? "instr 1\nkx init 0\nky init 1\nky = ky - 0.001\n"
                                  "a1 oscili 0.3, 440\nout a1*ky + kx\nendin\nschedule 1, 0, 0.03\n"
                                : "instr 1\na1 oscili 0.1, 220\nout a1*a1\nendin\nschedule 1, 0, 0.03\n", 0));
            csoundPerformKsmps(cs.get());
            for (int i = 0; i < 32; ++i) out.push_back(bits(csoundGetSpout(cs.get())[i]));
        }
        if (mode == JIT_ON) EXPECT_NE(nullptr, jitCode(cs.get(), "1"));
        return out;
    };
    const auto expected = run(JIT_OFF);
    EXPECT_TRUE(notSilent(expected));
    expectSame(expected, run(JIT_ON));
}

TEST(JitInstr, ResetFreesTheCode) {
    Engine cs = engine(JIT_ON);
    for (int i = 0; i < 3; ++i) {
        ASSERT_EQ(0, csoundCompileOrc(cs.get(),
            "sr=48000\nksmps=32\nnchnls=1\n0dbfs=1\ninstr 1\nk1 init 1\nk1 = k1*0.5\nout a(k1)\n"
            "endin\nschedule 1, 0, 1\n", 0));
        ASSERT_NE(nullptr, jitCode(cs.get(), "1"));
        ASSERT_EQ(0, csoundStart(cs.get()));
        csoundPerformKsmps(cs.get());
        csoundReset(cs.get());
        csoundSetOption(cs.get(), "-n -d -m0 --enable-jit");
    }
}

TEST(JitInstr, InterpretsUnderTheDebugger) {
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(),
        "sr=48000\nksmps=32\nnchnls=1\n0dbfs=1\ninstr 1\nk1 init 1\nk1 = k1*0.5\nout a(k1)\n"
        "endin\nschedule 1, 0, 1\n", 0));
    countBlocks(jitCode(cs.get(), "1"));
    csoundDebuggerInit(cs.get());
    ASSERT_EQ(0, csoundStart(cs.get()));
    for (int i = 0; i < 5; ++i) csoundPerformKsmps(cs.get());
    EXPECT_EQ(0, jitBlocks);
    csoundDebuggerClean(cs.get());
}

class JitInstrRandom : public testing::TestWithParam<int> {};
TEST_P(JitInstrRandom, SameSamples) {
    int runs[JIT_SHAPES] = {0};
    for (int i = 0; i < 100; ++i) {
        const unsigned seed = 50000 + GetParam() * 1000 + i;
        const int local[] = {0, 1, 0, 8}, sizes[] = {2, 10, 64, 33, 1};
        Orchestra o{randomUdo(seed, i % 2 || local[i % 4] == 1, INSTRUMENT, local[i % 4]),
                    "i1 0.00031 0.005\ni1 0.0021 0.0073\ni1 0.0105 0.00004\ni1 0.004 0.02\n"};
        o.ksmps = local[i % 4] ? 64 : sizes[i % 5];
        o.samples = 900;
        o.options = i % 3 ? "--sample-accurate" : i % 2 ? "-j2" : "";
        if (o.options == "-j2") // the order in which threads mix three notes varies
            o.score = "i1 0.00031 0.01\ni1 0.0021 0.0073\n";
        SCOPED_TRACE("seed " + std::to_string(seed) + " ksmps " + std::to_string(o.ksmps) +
                     " " + o.options + "\n" + o.text);
        const auto expected = play(o, JIT_OFF);
        expectSame(expected, play(o, JIT_ON, [](CSOUND *cs) {
            countBlocks(jitCode(cs, "1"));
        }));
        if (testing::Test::HasFailure()) return;
        for (int j = 0; j < JIT_SHAPES; ++j) runs[j] += shapeRuns[j];
    }
    for (int count : runs) EXPECT_GT(count, 100);
}
INSTANTIATE_TEST_SUITE_P(Seeds, JitInstrRandom, testing::Range(1, 9));

// Notes that run together.
std::atomic<int> together[JIT_VOICE_SIZES];
JIT_VOICES_FN countedVoices[JIT_VOICE_SIZES];
template <int which> void countTogether(JIT_FRAME *frames) {
    countedVoices[which](frames);
    ++together[which];
}
void countVoices(CSOUND *cs, const std::string &name) {
    const JIT_VOICES_FN counters[] = {countTogether<0>, countTogether<1>, countTogether<2>};
    JIT_TEMPLATE *jit = jitCode(cs, name);
    for (int i = 0; i < JIT_VOICE_SIZES; ++i) {
        together[i] = 0;
        if (!jit || !jit->shapes[JIT_SAMPLE_LOOP].voices[i]) continue;
        countedVoices[i] = jit->shapes[JIT_SAMPLE_LOOP].voices[i];
        jit->shapes[JIT_SAMPLE_LOOP].voices[i] = counters[i];
    }
}
int runsTogether() { return together[0] + together[1] + together[2]; }

void checkVoices(const Program &program, bool expected = true, const char *name = "Test") {
    const auto reference = render(program, JIT_OFF);
    EXPECT_TRUE(notSilent(reference)) << "the test proves nothing";
    expectSame(reference, render(program, JIT_ON,
                                 [&](CSOUND *cs) { countVoices(cs, name); }));
    if (expected && mostTogether > 1) EXPECT_GT(runsTogether(), 0);
    else EXPECT_EQ(0, runsTogether());
}

// Notes that differ in p4 and p5, and start in turn.
std::string notes(int count, cs_double apart = 0, cs_double length = 0.05) {
    std::ostringstream score;
    for (int i = 0; i < count; ++i)
        score << "i1 " << i * apart << " " << length << " " << i * 37 % 200 << " "
              << 0.05 + i % 7 * 0.15 << "\n";
    return score.str();
}
const char *voiceBody = "a1 oscili 0.5 + p5, 330 + p4\nk1 line 0.1, 0.1, 0.4\n"
                        "a1 Test a1, k1, p5\nout a1";

// ---- UDOs compiled into the code that calls them

std::atomic<int> inlinedRuns[JIT_SHAPES];
JIT_FN countedInlined[JIT_SHAPES];
template <int shape> int32_t countInlined(JIT_FRAME *frame) {
    ++inlinedRuns[shape];
    return countedInlined[shape](frame);
}
int allInlinedRuns() { return inlinedRuns[0] + inlinedRuns[1] + inlinedRuns[2]; }

// Counts the runs of the code with inlined UDOs, and those for several voices. With viaC,
// C for the same IR runs in its place.
void watchInlined(CSOUND *cs, const std::string &name, bool viaC = false) {
    const JIT_FN counters[] = {countInlined<0>, countInlined<1>, countInlined<2>};
    const JIT_VOICES_FN voices[] = {countTogether<0>, countTogether<1>, countTogether<2>};
    JIT_TEMPLATE *jit = jitCode(cs, name);
    // An instrument that has the UDO inlined itself would leave it nothing to do.
    if (JIT_TEMPLATE *caller = name == "1" ? nullptr : jitCode(cs, "1"))
        for (JIT_CODE &shape : caller->shapes) shape.inlined = nullptr;
    for (int i = 0; i < JIT_SHAPES; ++i) inlinedRuns[i] = 0;
    for (int i = 0; i < JIT_VOICE_SIZES; ++i) together[i] = 0;
    if (!jit) return;
    for (int i = 0; i < JIT_SHAPES; ++i) {
        JIT_CODE *code = jit->shapes[i].inlined;
        if (!code) continue;
        if (viaC) {
            char *source = jit_c_source_inlined(cs, findTemplate(cs, name), i);
            ASSERT_NE(nullptr, source);
            code->fn = reinterpret_cast<JIT_FN>(systemCompile(source, "c", "jit_code"));
            ASSERT_NE(nullptr, code->fn) << source;
            cs->Free(cs, source);
            for (auto &voice : code->voices) voice = nullptr;
        }
        countedInlined[i] = code->fn;
        code->fn = counters[i];
        for (int j = 0; j < JIT_VOICE_SIZES; ++j)
            if (code->voices[j]) {
                countedVoices[j] = code->voices[j];
                code->voices[j] = voices[j];
            }
    }
}

// Has notes go back and forth between code with inlined UDOs and code that calls them,
// which only works if either leaves everything as the other expects it.
struct Alternation {
    std::string name;
    std::map<const CSOUND *, std::vector<JIT_CODE *>> codes;
    void step(CSOUND *cs, int block) {
        JIT_TEMPLATE *jit = jitCode(cs, name);
        if (!jit) return;
        std::vector<JIT_CODE *> &saved = codes[cs];
        if (block == 0) {
            saved.clear();
            for (JIT_CODE &shape : jit->shapes) saved.push_back(shape.inlined);
        }
        const bool on = block % 5 < 3 || block == lastBlock;
        for (int i = 0; i < JIT_SHAPES; ++i) jit->shapes[i].inlined = on ? saved[i] : nullptr;
    }
    int lastBlock;
};

enum Expect { INLINED, REFUSED, NOTHING, EITHER };

// The interpreter against code with inlined UDOs. If that is REFUSED, there is such code,
// but what plays doesn't fit it.
void checkInlined(Program program, Expect expect = INLINED, const char *name = "Test",
                  bool viaC = true) {
    program.clocks = true;
    const auto expected = render(program, JIT_OFF);
    EXPECT_TRUE(notSilent(program, expected)) << "the test proves nothing";
    const auto check = [&](const char *how, const Program &run, bool viaC) {
        SCOPED_TRACE(how);
        int calls = 0;
        const auto actual = render(run, JIT_INLINING, [&](CSOUND *cs) {
            watchInlined(cs, name, viaC);
            JIT_TEMPLATE *jit = jitCode(cs, name);
            for (int i = 0; jit && i < JIT_SHAPES; ++i)
                for (int j = 1; jit->shapes[i].inlined && j < jit->shapes[i].inlined->baseCount; ++j)
                    calls += jit->shapes[i].inlined->bases[j].kind == JIT_BASE_CALL;
        });
        expectSame(expected, actual);
        if (expect == EITHER) return; // as long as it is right
        if (expect == NOTHING) EXPECT_EQ(0, calls);
        else EXPECT_GT(calls, 0);
        if (expect == INLINED) EXPECT_GT(allInlinedRuns() + runsTogether(), 0);
        else EXPECT_EQ(0, allInlinedRuns() + runsTogether());
    };
    expectSame(expected, render(program, JIT_INLINING)); // on every level
    check("inlined", program, false);
    if (testing::Test::HasFailure() || expect == NOTHING) return;
    Program changing = program;
    Alternation turns{name, {}, program.blocks - 1};
    changing.step = [&](CSOUND *cs, int block) {
        if (program.step) program.step(cs, block);
        turns.step(cs, block);
    };
    check("back and forth", changing, false);
    if (viaC && haveSystemCompiler()) check("generated C", program, true);
}

// The same body for each way to call code: in a UDO with blocks of one sample, one with the
// blocks of its caller, and one with other blocks, and in instruments.
void checkInlinedEverywhere(const std::string &udos, const std::string &body,
                            Expect expect = INLINED) {
    struct Way { const char *rate; int ksmps; const char *options; };
    int count = 0;
    for (const Way &way : {Way{" setksmps 1\n", 64, ""}, Way{"", 64, "--sample-accurate"},
                           Way{" setksmps 8\n", 64, ""}, Way{"", 1, ""},
                           Way{" setksmps 1\n", 1, ""}, Way{"", 7, "-j2 --sample-accurate"}})
        for (int style = 0; style < 3; ++style) {
            const std::string code = "\n k1 init 0.1\n k2 init 0.2\n a2 init 0\n" + body + "\n";
            Program program;
            program.score = "i1 0.00071 0.0123 0.4\ni1 0.0052 0.0101 0.7\n";
            program.ksmps = way.ksmps;
            program.blocks = 1000 / way.ksmps;
            program.options = way.options;
            program.channels = 2;
            program.udo = udos;
            const std::string source = "ain oscili 0.5, 330\nkin line -0.5, 0.01, 0.9\n";
            const std::string sink = "outs ain*0.1 + a2, a(k1 + k2*0.5)";
            if (style == 2) {
                program.bare = true;
                program.udo += std::string("instr 1\n") + way.rate + source + code + sink + "\nendin\n";
            } else {
                program.udo += style ? "opcode Test(ain:a, kin:k):(a,k,k)\n" : "opcode Test,akk,ak\n";
                program.udo += way.rate + std::string(style ? "" : " ain,kin xin\n") + code +
                               " xout a2, k1, k2\nendop\n";
                program.body = source + "a2, k1, k2 Test ain, kin\n" + sink;
            }
            SCOPED_TRACE(program.udo + " ksmps " + std::to_string(way.ksmps) + " " + way.options);
            // C for one style of each way, as it takes long
            checkInlined(program, expect, style == 2 ? "1" : "Test", count++ % 4 == 0);
            if (testing::Test::HasFailure()) return;
        }
}

const char *onePole = "opcode Pole,k,kk\n kx,kc xin\n ks init 0\n ks = ks + kc*(kx - ks)\n"
                      " xout ks\nendop\n";
const char *onePoleByReference = "opcode Pole(kx:k, kc:k):k\n ks:k init 0\n"
                                 " ks = ks + kc*(kx - ks)\n xout ks\nendop\n";

TEST(JitInline, OffUnlessAskedFor) {
    Engine plain = engine(JIT_ON), inlining = engine(JIT_INLINING);
    const std::string orc = std::string(onePole) + "opcode Test,k,k\n kx xin\n xout Pole(kx, 0.1)\n"
                            "endop\ninstr 1\nk1 Test 1\nendin\n";
    for (CSOUND *cs : {plain.get(), inlining.get()}) {
        ASSERT_EQ(0, csoundCompileOrc(cs, orc.c_str(), 0));
        const JIT_TEMPLATE *jit = jitCode(cs, "Test");
        ASSERT_NE(nullptr, jit);
        EXPECT_EQ(cs == inlining.get(), jit->shapes[JIT_ANY_BLOCK].inlined != nullptr);
        EXPECT_NE(nullptr, jit->shapes[JIT_ANY_BLOCK].fn); // to fall back on
    }
    csoundReset(inlining.get());
    csoundSetOption(inlining.get(), "-n -d -m0 --enable-jit");
    ASSERT_EQ(0, csoundCompileOrc(inlining.get(), orc.c_str(), 0));
    EXPECT_EQ(nullptr, jitCode(inlining.get(), "Test")->shapes[JIT_ANY_BLOCK].inlined);
}

TEST(JitInline, EachCallHasItsOwnState) {
    for (const char *pole : {onePole, onePoleByReference})
        checkInlinedEverywhere(pole, " k1 Pole kin, 0.1\n k2 Pole k1*kin, 0.2\n k3 Pole k2, 0.05\n"
                                     " a2 = ain*k3");
}

TEST(JitInline, AudioInputsAndOutputs) {
    for (bool byReference : {false, true}) {
        const std::string head = byReference ? "opcode Mix(ax:a, ay:a, kg:k):(a,a)\n"
                                             : "opcode Mix,aa,aak\n ax,ay,kg xin\n";
        checkInlinedEverywhere(head + " as init 0\n as = as*0.5 + ax*kg\n ad = ay - as\n"
                                      " xout as, ad\nendop\n",
                               " a3, a4 Mix ain, a2, kin\n a2, a5 Mix a4, a3, 0.3\n k1 = k(a5)");
    }
}

TEST(JitInline, OneVariableUnderSeveralNames) {
    for (bool byReference : {false, true}) {
        const std::string head = byReference ? "opcode Two(kx:k, ky:k, ax:a):(k,k,a)\n"
                                             : "opcode Two,kka,kka\n kx,ky,ax xin\n";
        const std::string udo = head + " kp = kx*0.5 + ky*0.25 + k(ax)*0.1\n kq = kx - kp*0.3\n"
                                       " aq = ax*0.5 + kq\n xout kp, kq, aq\nendop\n";
        checkInlinedEverywhere(udo, " k1, k2, a2 Two k1, k2, a2\n k2, k1, a2 Two k1, k1, ain\n"
                                    " k3, k4, a3 Two kin, kin, ain\n k1 = k1 + k3\n a2 = a2 + a3*0.1");
        // it writes its inputs
        checkInlinedEverywhere(head + " kx = kx*0.5\n ky = ky + kx\n ax = ax*0.5 + kx\n"
                                      " kp = kx + ky*0.2\n kq = kx*ky\n aq = ax\n"
                                      " xout kp, kq, aq\nendop\n",
                               " k3 = kin\n k4 = k3*0.3\n a3 = ain\n k5, k6, a4 Two k3, k4, a3\n"
                               " k1 = k3 + k4 + k5*0.1\n k2 = k6\n a2 = a3 + a4");
    }
}

TEST(JitInline, InputsHandedStraightBack) {
    for (const char *work : {"", " kx *= 0.99\n", " kz = kx + 1\n"}) // or nothing to run
        checkInlinedEverywhere(std::string("opcode Swap,kkaa,kkaa\n kx,ky,ax,ay xin\n") + work +
                                   " xout ky,kx,ay,ax\nendop\n",
                               " a3 init 0\n k1, k2, a2, a3 Swap k1, kin, ain, a2\n"
                               " k3, k4, a4, a5 Swap k1, k2, a2, a3\n k1 = k3*0.5 + k4\n a2 = a4 - a5",
                               *work ? INLINED : NOTHING);
    // into the variables that they came from
    checkInlinedEverywhere("opcode Swap,kk,kk\n kx,ky xin\n kz = kx + 1\n xout ky,kx\nendop\n",
                           " k1 = kin\n k2 = kin*0.5\n k1, k2 Swap k1, k2\n a2 = ain*k1 + k2");
}

TEST(JitInline, ConstantsPfieldsAndInitValues) {
    for (bool byReference : {false, true}) {
        const std::string head = byReference ? "opcode Gain(kx:k, kg:k, iadd:i, imul:i):k\n"
                                             : "opcode Gain,k,kkii\n kx,kg,iadd,imul xin\n";
        checkInlinedEverywhere(head + " xout kx*kg*imul + iadd*p4 + kx/ksmps\nendop\n",
                               " i1 = p4*0.3\n k1 Gain kin, 0.5, 0.25, i1\n k2 Gain p4, k1, i1, 2\n"
                               " a2 = ain*k2");
        // it changes them
        checkInlinedEverywhere(head + " iadd = iadd*3\n ilate = imul + 1\n kx = kx + iadd\n"
                                      " xout kx*kg + ilate\nendop\n",
                               " i1 = p4*0.3\n k3 = kin\n k1 Gain k3, 0.5, 0.25, i1\n a2 = ain*k1",
                               byReference ? NOTHING : INLINED); // by reference, not a constant
    }
}

TEST(JitInline, GlobalsInTheirBody) {
    for (const char *head : {"opcode Shared,k,k\n kx xin\n", "opcode Shared(kx:k):k\n"}) {
        const std::string udo = std::string("gkSum init 0.1\ngaBus init 0\n") + head +
            " gkSum = gkSum*0.9 + kx*0.1\n kres = gkSum*0.5 + kx\n xout kres\nendop\n";
        checkInlinedEverywhere(udo, " k1 Shared kin\n gkSum = gkSum + 0.01\n k2 Shared gkSum\n a2 = ain*gkSum");
    }
    checkInlinedEverywhere("gkOut init 0\nopcode Copy,k,k\n kx xin\n gkOut = kx + gkOut*0.5\n"
                           " xout gkOut\nendop\n",
                           " gkOut Copy kin\n k1 Copy gkOut\n k2 = gkOut");
}

TEST(JitInline, Nested) {
    for (const char *pole : {onePole, onePoleByReference}) {
        const std::string udos = std::string(pole) +
            "opcode Two,k,kk\n kx,kc xin\n k1 Pole kx, kc\n k2 Pole k1, kc*0.5\n xout k1 - k2\nendop\n"
            "opcode Three(kx:k, ax:a):(k,a)\n ky:k Two kx, 0.2\n kz:k Pole ky, 0.1\n ay:a = ax*kz\n"
            " kx2:k = kz + kx\n xout kx2, ay\nendop\n";
        checkInlinedEverywhere(udos, " k1, a2 Three kin, ain\n k2, a3 Three k1, a2\n a2 = a2 + a3");
        checkInlinedEverywhere(udos, " k3 = 0\n while k3 < 3 do\n  k1 Two kin + k3, 0.1\n  k3 += 1\n od\n"
                                     " a2 = ain*k1");
    }
}

TEST(JitInline, InBranchesAndLoops) {
    for (const char *pole : {onePole, onePoleByReference})
        checkInlinedEverywhere(pole, " if kin > 0 then\n  k1 Pole kin, 0.3\n  a2 = ain*k1\n elseif kin > -0.2 then\n"
                                     "  k1 Pole kin*2, 0.1\n  k2 Pole k1, 0.2\n endif\n"
                                     " kn = 0\n loop:\n k2 Pole k2 + kin, 0.01\n kn += 1\n if kn < 3 kgoto loop");
    // branches of its own
    checkInlinedEverywhere("opcode Fold,k,k\n kx xin\n kn = 0\nagain:\n if kx > 0.3 then\n  kx = kx - 0.3\n"
                           "  kn += 1\n  if kn < 5 kgoto again\n elseif kx < -0.3 then\n  kx = -0.3\n endif\n"
                           " xout kx + kn*0.1\nendop\n",
                           " k1 Fold kin\n if k1 > 0.1 then\n  k2 Fold k1*3\n endif\n a2 = ain*k2");
}

TEST(JitInline, NextToOpcodesThatAreCalled) {
    for (const char *pole : {onePole, onePoleByReference})
        checkInlinedEverywhere(pole, " k1 Pole kin, 0.3\n k3 portk k1, 0.001\n k2 Pole k3, 0.2\n"
                                     " a3 tone ain*k2, 900\n a2 = a3 + k(ain)\n k2 limit k2, -1, 1");
}

// Opcodes that tell what they see of the engine, and that end the body around them in
// each way there is.
struct Watch { OPDS h; cs_float *out, *in; };
struct Trip { OPDS h; cs_float *out, *in, *how; };
void addProbes(CSOUND *cs) {
    const SUBR watch = [](CSOUND *cs, void *op) -> int32_t {
        auto *p = static_cast<Watch *>(op);
        const INSDS *ip = p->h.insdshead;
        cs_float seen = static_cast<cs_float>(ip->kcounter % 1000) * 0.001;
        seen += ip->ksmps_offset * 0.01 + ip->ksmps_no_end * 0.02 + ip->relesing * 0.3;
        seen += (ip->spin - cs->spin) * 0.003 + (ip->spout - cs->spout_tmp) % cs->nspout * 0.007;
        seen += opcode_execution_instrument(cs) == ip ? 0 : 5;
        seen += opcode_execution_phase(cs) == OPCODE_PERF ? 0 : 7;
        seen += ip->pds == &p->h ? 0 : 9;
        *p->out = seen + *p->in;
        return OK;
    };
    const SUBR trip = [](CSOUND *cs, void *op) -> int32_t {
        auto *p = static_cast<Trip *>(op);
        *p->out += *p->in;
        if (*p->in <= 0.2) return OK;
        switch (static_cast<int>(*p->how)) {
        case 1: return NOTOK; // the rest of this body is left out
        case 2: return cs->PerfError(cs, &p->h, "%s", "tripped\n");
        case 3: // as turnoff does it
            while (p->h.insdshead->pds->nxtp) p->h.insdshead->pds = p->h.insdshead->pds->nxtp;
            break;
        default: break;
        }
        return OK;
    };
    EXPECT_EQ(0, csoundAppendOpcode(cs, "watch", sizeof(Watch), 0, "k", "k", nullptr, watch, nullptr));
    EXPECT_EQ(0, csoundAppendOpcode(cs, "trip", sizeof(Trip), 0, "k", "kk", nullptr, trip, nullptr));
}

TEST(JitInline, OpcodesInTheirBody) {
    const std::string soft = "opcode Soft,k,k\n kx xin\n kx portk kx, 0.001\n xout kx\nendop\n";
    checkInlinedEverywhere(soft, " k1 Soft kin\n a2 = ain*k1");
    checkInlinedEverywhere("opcode Soft(kx:k):k\n ky:k portk kx, 0.001\n xout ky\nendop\n",
                           " k1 Soft kin\n a2 = ain*k1");
    // nested, and next to others
    checkInlinedEverywhere(soft + onePole + "opcode Both,k,k\n kx xin\n kx Pole kx, 0.1\n"
                                            " kx Soft kx\n ky Pole kx, 0.3\n xout kx + ky\nendop\n",
                           " k1 Soft kin\n k3 Pole k1, 0.1\n k2 Both k3\n k1 Pole k2, 0.2\n a2 = ain*k1");
    for (const char *udo : {
             "opcode Tone,a,ak\n ax,kx xin\n ay tone ax, 900 + kx*300\n ay = ay*0.5 + ax\n xout ay*kx\nendop\n",
             "opcode Tone(ax:a, kx:k):a\n ay:a tone ax, 900 + kx*300\n ay = ay*0.5 + ax\n xout ay*kx\nendop\n",
             // it also writes its input
             "opcode Tone,a,ak\n ax,kx xin\n ax = ax*0.5\n ax tone ax, 900\n kx line 0, 0.01, 1\n xout ax*kx\nendop\n",
             "opcode Tone(ax:a, kx:k):a\n ax = ax*0.5\n kx += 0.01\n ax tone ax, 900\n xout ax*kx\nendop\n",
             "opcode Tone,a,ak\n ax,kx xin\n if kx > 0.3 then\n  ax tone ax, 900\n else\n  ax atone ax, 700\n endif\n"
             " ax += oscili(0.1, 500)\n xout ax\nendop\n"}) {
        checkInlinedEverywhere(udo, " a2 Tone ain, kin\n a2 Tone a2, 0.5\n k1 = k(a2)");
        if (testing::Test::HasFailure()) return;
    }
}

TEST(JitInline, WhatOpcodesInTheirBodySee) {
    for (const char *udos : {
             "opcode See,k,k\n kx xin\n k1 watch kx\n k2 watch k1*0.5\n xout k1 + k2\nendop\n"
             "opcode Deep,k,k\n kx xin\n k1 See kx\n k2 watch k1*0.25\n k3 See k2*0.25\n xout k1 + k3\nendop\n",
             "opcode See(kx:k):k\n k1:k watch kx\n k2:k watch k1*0.5\n xout k1 + k2\nendop\n"
             "opcode Deep(kx:k):k\n k1:k See kx\n k2:k watch k1*0.25\n k3:k See k2*0.25\n xout k1 + k3\nendop\n"})
        for (const char *rate : {"", " setksmps 1\n", " setksmps 8\n"})
            for (const char *body : {" k1 Deep kx\n k2 See k1*0.1\n k3 watch k2\n",
                                     " k1 = 0\n while k1 < 4 do\n  k1 += 1\n  k2 Deep kx\n od\n k3 See k2*0.1\n",
                                     " k3 = 0\n if frac(kx*10) > 0.5 then\n  k3 Deep kx\n endif\n k2 watch k3\n k3 += k2\n"}) {
                Program program{std::string(udos) + "opcode Test,a,k\n" + rate + " kx xin\n" + body +
                                    " xout a(k3)*0.1\nendop\n",
                                "xtratim 0.01\nk1 line -0.5, 0.05, 0.9\nout Test(k1)",
                                "i1 0.0003 0.03\ni1 0.0101 0.0311\n", "--sample-accurate"};
                program.before = addProbes;
                SCOPED_TRACE(program.udo);
                // one sample at a time, a body in a branch stays a call
                const bool rare = strstr(body, "if ") && strstr(rate, "ksmps 1");
                checkInlined(program, rare ? EITHER : INLINED);
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitInline, OpcodesThatEndTheirBody) {
    const char *copies = "opcode Pass,k,k\n kx xin\n kn init 0\n kn += 0.01\n ky watch kx\n ky trip kx, $HOW\n kn += 0.1\n"
                         " ky watch ky*0.5\n xout ky + frac(kn)\nendop\n"
                         "opcode Deep,k,k\n kx xin\n kt init 0\n kt = kt*0.5 + kx\n k1 Pass kt\n kt += k1*0.1\n k2 watch kt*0.5\n"
                         " xout k1 + k2 + kt*0.1\nendop\n";
    const char *references = "opcode Pass(kx:k):k\n kn:k init 0\n kn += 0.01\n ky:k watch kx\n ky trip kx, $HOW\n kn += 0.1\n"
                             " ky watch ky*0.5\n xout ky + frac(kn)\nendop\n"
                             "opcode Deep(kx:k):k\n kt:k init 0\n kt = kt*0.5 + kx\n k1:k Pass kt\n kt += k1*0.1\n"
                             " k2:k watch kt*0.5\n xout k1 + k2 + kt*0.1\nendop\n";
    for (const char *udos : {copies, references})
        for (const char *rate : {"", " setksmps 1\n", " setksmps 8\n"})
            for (int how = 1; how <= 3; ++how) {
                const std::string number = std::to_string(how);
                Program program{"#define HOW #" + number + "#\n" + udos + "opcode Test,a,k\n" + rate + " kx xin\n ks init 0\n ks = ks*0.9 + kx\n"
                                    " k1 Deep kx\n ks += 0.01\n k2 Pass k1*0.1 + kx\n k3 watch k2\n"
                                    " xout a((k1 + k3)*0.1 + ks)\nendop\n",
                                "k1 line -0.5, 0.05, 0.9\nk1 = (frac(k1*37) > 0.5 ? k1 : 0.1)\nk1 = (timeinstk() < 4 ? -1 : k1)\nout Test(k1)",
                                "i1 0.0003 0.03\ni1 0.0101 0.05\n", "--sample-accurate"};
                program.before = addProbes;
                SCOPED_TRACE(program.udo);
                checkInlined(program, INLINED, "Test", how < 3); // C takes long
                // the same right in an instrument
                program.udo = "#define HOW #" + number + "#\n" + udos;
                program.body = std::string(rate) + "k0 line -0.5, 0.05, 0.9\nk0 = (frac(k0*37) > 0.5 ? k0 : 0.1)\nk0 = (timeinstk() < 4 ? -1 : k0)\n"
                               "ks init 0\nks = ks*0.9 + k0\nk1 Deep k0\nks += 0.01\nk2 Pass k1*0.1 + k0\nk3 watch k2\n"
                               "out a((k1 + k3)*0.1 + ks)";
                checkInlined(program, INLINED, "1", how == 3);
                if (testing::Test::HasFailure()) return;
            }
}

// What is left to the interpreter when a body ends early: the rest of the bodies around it,
// their outputs and clocks, and what other notes see of that.
TEST(JitInline, WhatFollowsABodyThatEndedEarly) {
    struct { const char *udos, *call; Expect expect = INLINED; } cases[] = {
        // an input handed on, by either way of passing it
        {"opcode Pass(kx:k):k\n ky:k trip kx, $HOW\n kx += 0.1\n xout kx\nendop\n", "k1 Pass kz", EITHER},
        {"opcode Pass(kx:k):(k,k)\n kx += 0.1\n ky:k trip kx, $HOW\n kx += 0.1\n xout kx, ky\nendop\n", "k1, kz Pass kz*0.5", EITHER},
        {"opcode Pass,k,k\n kx xin\n ky trip kx, $HOW\n kx += 0.1\n xout kx\nendop\n", "k1 Pass kz"},
        // an output that is set again after it
        {"opcode Pass,k,k\n kx xin\n ky = kx*2\n kt trip kx, $HOW\n ky = kx*3\n xout ky\nendop\n", "k1 Pass kz"},
        {"opcode Pass(kx:k):k\n ky:k = kx*2\n kt:k trip kx, $HOW\n ky = kx*3\n xout ky\nendop\n", "k1 Pass kz"},
        // bodies without opcodes before and after it, that have clocks of their own
        {"opcode Leaf,k,k\n kx xin\n ks init 0\n ks = ks*0.5 + kx\n xout ks\nendop\n"
         "opcode Pass,k,k\n kx xin\n k1 Leaf kx\n kt trip kx, $HOW\n k2 Leaf kx\n xout k1 + k2 + kt\nendop\n",
         "k3 Leaf kz\nk1 Pass kz\nk2 Leaf k3\nk1 += k2"},
        // another one that ends the body around the first
        {"opcode In,k,k\n kx xin\n kt trip kx, $HOW\n xout kt*0.5\nendop\n"
         "opcode Pass,k,k\n kx xin\n kn init 0\n k1 In kx\n kn += 1\n kt trip kx, 3\n kn += 1\n xout kn*0.01 + k1\nendop\n",
         "k1 Pass kz"},
        // a global variable, which others hear
        {"opcode Pass,k,k\n kx xin\n kt trip kx, $HOW\n xout kt + 0.3\nendop\n", "gkSeen Pass kz\nk1 = 0.1"},
        {"opcode Pass,k,k\n kx xin\n ky = kx + 0.3\n kt trip kx, $HOW\n xout ky\nendop\n", "gkSeen Pass kz\nk1 = 0.1"}};
    for (const auto &c : cases)
        for (const char *rate : {"", "setksmps 1\n", "setksmps 8\n"})
            for (int how = 1; how <= 3; ++how) {
                Program program;
                program.udo = "gkSeen init 0\n#define HOW #" + std::to_string(how) + "#\n" + c.udos + "instr 1\n" + rate +
                              "kz line -0.5, 0.05, 0.9\nkz = (frac(kz*37) > 0.5 ? kz : 0.1)\nkz = (timeinstk() < 4 ? -1 : kz)\n"
                              "ks init 0\nks = ks*0.9 + kz\n" + c.call + "\nk5 watch k1*0.1\nout a((k1 + k5)*0.1 + ks*0.01)\n"
                              "endin\ninstr 2\nout a(gkSeen)\nendin\n";
                program.bare = true;
                program.score = "i1 0.0003 0.03\ni1 0.0101 0.05\ni2 0 0.1\n";
                program.options = "--sample-accurate";
                program.before = addProbes;
                SCOPED_TRACE(program.udo);
                checkInlined(program, c.expect, "1", false);
                if (testing::Test::HasFailure()) return;
            }
}

// A note can end for good inside a body, and take the instances of all its UDOs along.
TEST(JitInline, OpcodesInTheirBodyThatEndTheNoteAtOnce) {
    for (const char *udos : {
             "opcode Stop,k,k\n kx xin\n if kx > 0.2 then\n  turnoff2 1, $MODE, 0\n endif\n gkSeen += 0.001\n"
             " ky portk kx, 0.01\n xout ky\nendop\n"
             "opcode Deep,k,k\n kx xin\n ky Stop kx\n gkSeen += 0.01\n kz portk ky, 0.02\n xout ky + kz\nendop\n",
             "opcode Stop(kx:k):k\n if kx > 0.2 then\n  turnoff2 1, $MODE, 0\n endif\n gkSeen += 0.001\n"
             " ky:k portk kx, 0.01\n xout ky\nendop\n"
             "opcode Deep(kx:k):k\n ky:k Stop kx\n gkSeen += 0.01\n kz:k portk ky, 0.02\n xout ky + kz\nendop\n",
             // it is the last thing in its body
             "opcode Stop,k,k\n kx xin\n ky = kx + 0.1\n if kx > 0.2 then\n  turnoff2 1, $MODE, 0\n endif\n xout ky\nendop\n"
             "opcode Deep,k,k\n kx xin\n ky Stop kx\n xout ky\nendop\n",
             "opcode Stop(kx:k):k\n ky:k = kx + 0.1\n if kx > 0.2 then\n  turnoff2 1, $MODE, 0\n endif\n xout ky\nendop\n"
             "opcode Deep(kx:k):k\n ky:k Stop kx\n xout ky\nendop\n"})
        for (const char *mode : {"0", "2"}) for (const char *options : {"", "-j2"})
            for (const char *rate : {"", "setksmps 1\n"}) {
                Program program;
                program.options = options; // with -j, only a note itself can end it at once
                program.udo = std::string("gkSeen init 0\n#define MODE #") + mode + "#\n" + udos + "instr 1\n" + rate +
                              "k0 line -0.5, 0.05, 0.9\nk1 Deep k0\ngkSeen += 0.1\nk2 Stop k1*0.5\ngkSeen += 0.02\n"
                              "out a(k1 + k2)*0.1\ngkSeen = gkSeen*0.5 + k2\nendin\n"
                              "instr 2\nout a(gkSeen)*0.1\nendin\n";
                program.bare = true;
                program.blocks = 80;
                program.score = "i1 0 0.1\ni1 0.01 0.1\ni2 0 0.2\ni1 0.06 0.1\n";
                SCOPED_TRACE(program.udo);
                checkInlined(program, INLINED, "1", false);
                if (testing::Test::HasFailure()) return;
            }
}

#ifndef __wasm__ // no threads
// The same where another thread starts the notes: the rest of the block must not run.
TEST(JitInline, NoteThatEndsInABodyInRealtime) {
    std::set<cs_float> seen;
    for (int mode : {int(JIT_OFF), int(JIT_ON), JIT_INLINING}) {
        Engine cs = engine(mode, "--realtime");
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), "ksmps = 64\n0dbfs = 1\ngkAfter init 0\ngkEnded init 0\n"
            "opcode Stop,k,k\n kx xin\n if kx > 70 then\n  turnoff2 1, 0, 0\n endif\n gkAfter += 1\n"
            " ky portk kx, 0.01\n xout ky\nendop\n"
            "opcode Deep,k,k\n kx xin\n ky Stop kx\n gkAfter += 100\n xout ky\nendop\n"
            "instr 1\n setksmps 1\n k0 init 0\n k0 += 1\n gkEnded = (k0 > 70 ? 1 : 0)\n k1 Deep k0\n"
            " gkAfter += 10000\n out a(k1)*0.01\nendin\n"
            "instr 2\n chnset gkAfter, \"after\"\n chnset gkEnded, \"ended\"\nendin\n", 0));
        if (mode == JIT_INLINING) {
            ASSERT_NE(nullptr, jitCode(cs.get(), "1"));
            EXPECT_NE(nullptr, jitCode(cs.get(), "1")->shapes[JIT_ONE_SAMPLE].inlined);
        }
        ASSERT_EQ(0, csoundStart(cs.get()));
        csoundEventString(cs.get(), "i2 0 -1\ni1 0 -1\n", 0);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (csoundGetControlChannel(cs.get(), "ended", nullptr) == 0 && std::chrono::steady_clock::now() < end) {
            csoundPerformKsmps(cs.get());
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        for (int i = 0; i < 4; ++i) csoundPerformKsmps(cs.get());
        EXPECT_EQ(1, csoundGetControlChannel(cs.get(), "ended", nullptr));
        seen.insert(csoundGetControlChannel(cs.get(), "after", nullptr));
    }
    EXPECT_EQ(1u, seen.size());
}
#endif

// A body that ends early still gives its caller what xout names, as it was before.
TEST(JitInline, OldOutputsOfABodyThatEndedEarly) {
    for (const char *result : {"a3, k4", "a3*0.5, k4*0.5"})
        for (int how : {1, 3})
            for (const char *caller : {" ain, kin Test ain, kin\n outs ain, a(kin)\n",
                                       " ax, kx Test ain, kin\n outs ax*0.5, a(kx)\n"}) {
                Program program;
                program.udo = std::string("opcode Test,ak,ak\n ain, kin xin\n a2 init 0.1\n k2 init 0.125\n kx trip kin, ") +
                              std::to_string(how) + "\n a3 = a2*0.3 + ain*0.1\n k4 = k2 + kin\n xout " + result +
                              "\nendop\ninstr 1\n ain oscili 0.5, 330\n kin line -0.9, 0.02, 0.9\n" + caller + "endin\n";
                program.bare = true;
                program.channels = 2;
                program.score = "i1 0.0003 0.02\ni1 0.03 0.02\n";
                program.options = "--sample-accurate";
                program.before = addProbes;
                SCOPED_TRACE(program.udo);
                checkInlined(program, INLINED, "1", false);
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitInline, OpcodesInTheirBodyThatStopTheNote) {
    for (const char *udos : {
             "opcode Stop,k,k\n kx xin\n kn init 0\n kn += 1\n if kx > 0.2 then\n  turnoff\n endif\n ky portk kx, 0.01\n"
             " xout ky + kn*0.001\nendop\nopcode Deep,k,k\n kx xin\n ky Stop kx\n kz portk ky, 0.02\n xout ky + kz\nendop\n",
             "opcode Stop(kx:k):k\n kn:k init 0\n kn += 1\n if kx > 0.2 then\n  turnoff\n endif\n ky:k portk kx, 0.01\n"
             " xout ky + kn*0.001\nendop\nopcode Deep(kx:k):k\n ky:k Stop kx\n kz:k portk ky, 0.02\n xout ky + kz\nendop\n"})
        for (const char *rate : {"", " setksmps 1\n"})
            for (const char *tail : {"", "xtratim 0.02\n"})
                for (const char *options : {"", "-j2"})
                    checkInlined({std::string(udos) + "opcode Test,a,k\n" + rate + " kx xin\n k1 Deep kx\n k2 Stop k1*0.5\n"
                                      " xout a(k1 + k2)\nendop\n",
                                  std::string(tail) + "k1 line -0.5, 0.05, 0.9\nkrel release\nout Test(k1) + krel*0.1",
                                  "i1 0 0.1\ni1 0.01 0.1\n", options});
}

TEST(JitInline, ArraysInTheirBody) {
    for (const char *udo : {
             "opcode Odd,k,k\n kx xin\n kArr[] init 2\n kArr[0] = kx\n xout kArr[0]\nendop\n",
             "opcode Odd(kx:k):k\n kArr:k[] init 3\n kAt:k init 0\n kArr[kAt] = kx\n kAt = (kAt + 1) % 3\n"
             " xout kArr[kAt]*0.5 + kArr[0]\nendop\n",
             "opcode Odd,k,k\n kx xin\n kArr[][] init 2, 3\n kn = 0\n while kn < 3 do\n  kArr[1][kn] = kx*kn + kArr[0][kn]*0.5\n"
             "  kArr[0][kn] = kArr[1][kn]\n  kn += 1\n od\n xout kArr[0][2] + lenarray(kArr)\nendop\n",
             "opcode Odd,k,k\n kx xin\n kArr[] init 2\n kArr[0] portk kx, 0.01\n kArr[1] = kArr[0]*0.5 + kArr[1]*0.5\n"
             " xout sumarray(kArr)\nendop\n",
             // the input is the index, and at times too large
             "opcode Odd,k,k\n kx xin\n kArr[] init 1\n kArr[kx] = kx\n xout kArr[kx] + lenarray(kArr)*0.1\nendop\n"
             "opcode Even,k,k\n kx xin\n kx Odd floor(abs(kx)*3.5)\n xout kx*0.3\nendop\n#define Odd #Even#\n",
             "opcode Odd,k,k\n kx xin\n aArr[] init 2\n ay = a(kx)\n aArr[0] = ay*0.5\n aArr[1] = aArr[0] + ay\n"
             " xout k(aArr[1])\nendop\n"}) {
        checkInlinedEverywhere(udo, " k1 Odd kin\n k2 Odd k1*0.3\n a2 = ain*k1");
        if (testing::Test::HasFailure()) return;
    }
    for (const char *udo : {
             "opcode Odd,a,ak\n ax,kx xin\n aArr[] init 2\n aArr[0] = ax*kx\n aArr[1] = aArr[0]*0.5 + ax\n xout aArr[1]\nendop\n",
             "opcode Odd(ax:a, kx:k):a\n aArr:a[] init 2\n aArr[0] = ax\n ax = ax*kx\n aArr[1] = ax\n xout aArr[0] + aArr[1]\nendop\n",
             "opcode Odd,a,ak\n ax,kx xin\n aArr[] init 2\n aArr[0] = ax\n aArr[1] = aArr[0]\n ay = aArr[1]\n xout ay*kx\nendop\n"}) {
        checkInlinedEverywhere(udo, " a2 Odd ain, kin\n a2 Odd a2, 0.5");
        if (testing::Test::HasFailure()) return;
    }
}

TEST(JitInline, SingleSamplesInTheirBody) {
    for (const char *udo : {
             "opcode Each,a,ak\n ax,kx xin\n ay init 0\n ks init 0\n kn = 0\n while kn < ksmps do\n"
             "  ks = ks + 0.3*(ax[kn] - ks)\n  ay[kn] = ks*kx\n  kn += 1\n od\n xout ay\nendop\n",
             "opcode Each(ax:a, kx:k):a\n ay:a init 0\n ks:k init 0\n kn:k = 0\n while kn < ksmps do\n"
             "  ks = ks + 0.3*(ax[kn] - ks)\n  ay[kn] = ks*kx\n  ax[kn] = ks\n  kn += 1\n od\n xout ay\nendop\n",
             "opcode Each,a,ak\n ax,kx xin\n ay init 0\n kn = 0\n while kn < ksmps do\n"
             "  vaset vaget(kn, ax)*kx, kn, ay\n  kn += 1\n od\n ay tone ay, 900\n xout ay\nendop\n"}) {
        checkInlinedEverywhere(udo, " a2 Each ain, kin\n a2 Each a2, 0.5", EITHER); // see SampleLoopsNextToCalls
        if (testing::Test::HasFailure()) return;
    }
    // the input is the number of the sample, at times outside the block
    for (const char *udo : {"opcode At,k,ak\n ax,kn xin\n ky = ax[kn]\n xout ky + 0.1\nendop\n",
                            "opcode At(ax:a, kn:k):k\n ky:k = ax[kn]\n xout ky + 0.1\nendop\n"}) {
        checkInlinedEverywhere(udo, " k1 At ain, (kin > 0.3 ? 9999 : 0)\n a2 = ain*k1");
        if (testing::Test::HasFailure()) return;
    }
}

// An opcode call takes the registers away, so a loop over samples that has none is not
// inlined next to one. That is for speed only.
TEST(JitInline, SampleLoopsNextToCalls) {
    const std::string each = "opcode Each,a,ak\n ax,kx xin\n ay init 0\n ks init 0\n kn = 0\n while kn < ksmps do\n"
                             "  ks = ks + 0.3*(ax[kn] - ks)\n  ay[kn] = ks*kx\n  kn += 1\n od\n xout ay\nendop\n"
                             "opcode Around,a,ak\n ax,kx xin\n ax Each ax, kx\n xout ax*0.5\nendop\n"
                             "opcode Pole,k,k\n kx xin\n kz init 0\n kz = kz*0.9 + kx*0.1\n xout kz\nendop\n";
    struct { const char *body; int calls; } cases[] = {
        {" a2 Each ain, kin\n a2 Each a2, 0.5\n", 2},
        {" a2 Around ain, kin\n k1 Pole kin\n", 3},
        {" a2 Each ain, kin\n a2 tone a2, 900\n k1 Pole kin\n", 1},
        {" k1 Pole kin\n a2 Around ain, k1\n a2 tone a2, 900\n a3 Each a2, kin\n a2 = a2 + a3\n", 1}};
    for (const auto &c : cases) {
        SCOPED_TRACE(c.body);
        Program program;
        program.udo = each + "opcode Test,a,ak\n ain,kin xin\n a2 init 0\n k1 init 0\n" + c.body + " xout a2 + k1\nendop\n";
        program.body = "ain oscili 0.5, 330\nkin line -0.5, 0.05, 0.9\nout Test(ain, kin)";
        checkInlined(program, INLINED, "Test", false);
        Engine cs = engine(JIT_INLINING);
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n0dbfs = 1\n" + program.udo + "instr 1\n" +
                                                 program.body + "\nendin\nschedule 1, 0, 1\n").c_str(), 0));
        ASSERT_EQ(0, csoundStart(cs.get()));
        ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
        const JIT_CODE *code = jitCode(cs.get(), "Test")->shapes[JIT_ANY_BLOCK].inlined;
        ASSERT_NE(nullptr, code);
        int calls = 0;
        for (int i = 1; i < code->baseCount; ++i) calls += code->bases[i].kind == JIT_BASE_CALL;
        EXPECT_EQ(c.calls, calls);
    }
}

// For speed too: with blocks of one sample, a body with opcodes that may not run is a call.
TEST(JitInline, RareBodiesWithOpcodes) {
    const std::string udos = "opcode Soft,k,k\n kx xin\n kx portk kx, 0.001\n xout kx\nendop\n"
                             "opcode Pole,k,k\n kx xin\n kz init 0\n kz = kz*0.9 + kx*0.1\n xout kz\nendop\n";
    Program program;
    program.udo = udos + "opcode Test,k,k\n kin xin\n k1 init 0\n k2 init 0\n k3 Soft kin\n if kin > 0.2 then\n  k1 Soft kin\n"
                         " else\n  k2 Pole kin\n endif\n k4 Soft k1\n xout k1 + k2 + k3 + k4\nendop\n";
    program.body = "kin line -0.5, 0.05, 0.9\nout a(Test(kin))";
    for (int ksmps : {1, 64}) {
        program.ksmps = ksmps;
        program.blocks = 2000 / ksmps;
        checkInlined(program, INLINED, "Test", false);
        Engine cs = engine(JIT_INLINING);
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = " + std::to_string(ksmps) + "\n0dbfs = 1\n" + program.udo + "instr 1\n" +
                                                 program.body + "\nendin\nschedule 1, 0, 1\n").c_str(), 0));
        ASSERT_EQ(0, csoundStart(cs.get()));
        ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
        const JIT_CODE *code = jitCode(cs.get(), "Test")->shapes[ksmps == 1 ? JIT_ONE_SAMPLE : JIT_ANY_BLOCK].inlined;
        ASSERT_NE(nullptr, code);
        int calls = 0;
        for (int i = 1; i < code->baseCount; ++i) calls += code->bases[i].kind == JIT_BASE_CALL;
        EXPECT_EQ(ksmps == 1 ? 3 : 4, calls);
    }
}

TEST(JitInline, ErrorsInTheirBody) {
    const char *failing[] = {" kArr[] init 2\n ky = kArr[kx > 0.2 ? 5 : 1] + 0.1\n", // no such element
                             " kArr[] init 2\n kArr[kx > 0.2 ? -3 : 1] = kx\n ky = kArr[1]\n",
                             " ky = (kx > 0.2 ? 0 : 1)^(kx > 0.2 ? 0 : 2)\n", // 0^0
                             " kArr[] init 2\n kn portk kx, 0.01\n ky = kArr[kn > 0.2 ? 5 : 1] + kn\n",
                             " ax = a(kx)\n ky = ax[kx > 0.2 ? -1 : 0]\n", // not a sample
                             " ax = a(kx)\n ky = ax[kx > 0.2 ? 9999 : 0]\n"}; // only a warning
    for (const char *body : failing)
        for (int style = 0; style < 2; ++style)
            for (const char *rate : {"", " setksmps 1\n"}) {
                const std::string fail = std::string(style ? "opcode Fail(kx:k):k\n" : "opcode Fail,k,k\n kx xin\n") +
                                         body + " xout ky*0.5\nendop\n";
                const std::string deep = style ? "opcode Deep(kx:k):k\n ky:k Fail kx\n xout ky + kx*0.1\nendop\n"
                                               : "opcode Deep,k,k\n kx xin\n ky Fail kx\n xout ky + kx*0.1\nendop\n";
                checkInlined({fail + deep + "opcode Test,a,k\n" + rate + " kx xin\n k0 init 0\n k0 = k0*0.5 + kx\n"
                                  " k1 Deep kx\n k2 Fail kx*0.5\n xout a(k0 + k1 + k2)\nendop\n",
                              "k1 line -0.5, 0.05, 0.9\nout Test(k1)", "i1 0 0.1\ni1 0.01 0.1\ni1 0.12 0.02\n", "", 64, 120});
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitInline, OpcodesThatJumpStayOutOfOtherCode) {
    const char *body = " k1 Odd kin\n a2 = ain*k1";
    checkInlinedEverywhere("opcode Odd,k,k\n kx xin\n timout 0, 0.004, on\n kx = kx*0.5\non:\n xout kx\nendop\n",
                           body, NOTHING);
    checkInlinedEverywhere("opcode Odd,k,k\n kx xin\n kn = 0\nmore:\n kx = kx*0.5 + 0.1\n loop_lt kn, 1, 3, more\n xout kx\nendop\n",
                           body, NOTHING);
    checkInlinedEverywhere("opcode Odd,k,k\n kx xin\n kt metro 500\n if kt == 1 then\n  reinit again\n endif\nagain:\n"
                           " ky line 0, 0.01, 1\n rireturn\n xout kx*ky\nendop\n", body, NOTHING);
}

TEST(JitInline, UnusualBodiesAndCalls) {
    const char *body = " k1 Odd kin\n a2 = ain*k1";
    checkInlinedEverywhere("opcode Odd,k,k\n kx xin\n ky init 0.4\n xout ky\nendop\n", body, NOTHING);
    checkInlinedEverywhere("opcode Odd,k,k\n kx xin\n ky = (kx > 0 ? kx : 0)^(kx + 1)\n xout ky\nendop\n", body);
    checkInlinedEverywhere("opcode Odd,k,k\n kx xin\n xout kx*kx + 1/(kx - 0.1)\nendop\n", body);
}

TEST(JitInline, UnusualInputsAndOutputs) {
    const char *body = " k1 Odd kin\n a2 = ain*k1";
    checkInlinedEverywhere("opcode Odd,k,ko\n kx,iopt xin\n xout kx*(iopt + 0.5)\nendop\n",
                           " k3 Odd kin\n k1 Odd k3, 0.3\n a2 = ain*k1"); // an optional input
    checkInlinedEverywhere("opcode Odd,k,K\n kx xin\n k0 init i(kx)\n k0 = k0*0.9 + kx\n xout k0\nendop\n", body);
    checkInlinedEverywhere("opcode Odd,K,k\n kx xin\n k0 init 0.4\n k0 = k0*0.9 + kx\n xout k0\nendop\n",
                           " k1 Odd kin\n k2 init i(k1)\n k2 = k2*0.99\n a2 = ain*k1");
    checkInlinedEverywhere("opcode Odd,ki,k\n kx xin\n ir = p4*2\n xout kx*ir, ir\nendop\n",
                           " k1, i1 Odd kin\n a2 = ain*i1");
    checkInlinedEverywhere("opcode Odd(kx:k):(k,i)\n ir:i = p4*2\n kr:k = kx*ir\n xout kr, ir\nendop\n",
                           " k1:k, i1:i Odd kin\n a2 = ain*i1");
}

TEST(JitInline, VariablesFarFromTheStart) {
    std::ostringstream many;
    many << "opcode Far,k,k\n kx xin\n kd init 1\n if kd > 2 then\n";
    for (int i = 0; i < 2600; ++i) many << "  kv" << i << " = kx + " << i << "\n";
    many << " endif\n klast init 0\n klast = klast*0.9 + kx*0.1\n kb = (klast > 0.1 && kx < 0.5 ? 1 : 0.5)\n"
            " xout klast*kb\nendop\n";
    for (const char *rate : {"", " setksmps 1\n"}) {
        Program program{many.str() + "opcode Test,a,k\n" + rate + " kx xin\n k1 Far kx\n k2 Far k1\n xout a(k1 + k2)\nendop\n",
                        "k1 line -0.5, 0.05, 0.9\nout Test(k1)"};
        program.blocks = 10;
        checkInlined(program);
    }
    std::string audio = "opcode Far,a,a\n ax xin\n kd init 0\n if kd > 2 then\n";
    for (int i = 0; i < 900; ++i) audio += "  kv" + std::to_string(i) + " = kd\n";
    audio += " endif\n as init 0.2\n ax += 0.1\n as = as*0.5 + ax\n xout as\nendop\n";
    checkInlined({audio + "opcode Test,a,a\n ax xin\n a1 Far ax\n a2 Far a1\n xout a2\nendop\n",
                  "a1 oscili 0.5, 330\nout Test(a1)", "i1 0.0005 0.02\n", "--sample-accurate"});
}

TEST(JitInline, VariablesBeyond16MiB) {
    // one audio variable takes 4 MiB, and the state of the opcodes comes after them all
    Program program{"opcode Far,a,a\n ain xin\n a1 = ain*0.5\n a2 = a1 + ain\n a3 = a2*a1\n a4 = a3 + a2\n"
                    " k1 downsamp a4\n k2 limit k1, 0.1, 0.5\n kArr[] init 2\n kArr[1] = k2\n"
                    " xout a4*kArr[1]\nendop\nopcode Test,a,a\n ain xin\n a1 Far ain\n xout a1\nendop\n",
                    "a1 oscili 0.5, 330\nout Test(a1)", "i1 0 20\n", "--ksmps=524288", 524288, 2};
    checkInlined(program);
}

TEST(JitInline, MoreValuesThanThereAreRegisters) {
    // each stage keeps values from its start to its end
    std::ostringstream stage;
    stage << "opcode Stage,k,k\n kx xin\n";
    for (int i = 0; i < 40; ++i) stage << " kt" << i << " = kx*" << i + 1 << " + 0.1\n";
    stage << " ks init 0\n ks = ks*0.5";
    for (int i = 0; i < 40; ++i) stage << " + kt" << i << "*0.0" << i + 10;
    stage << "\n xout ks*0.01\nendop\n";
    checkInlinedEverywhere(stage.str(), " k1 Stage kin\n k2 Stage k1\n k3 Stage k2 + sin(k1)\n a2 = ain*k3");
    std::ostringstream chain; // and many calls
    for (int i = 0; i < 60; ++i) chain << " k1 Pole k1 + kin, 0.0" << i + 10 << "\n";
    checkInlinedEverywhere(onePole, chain.str() + " a2 = ain*k1");
}

TEST(JitInline, RecursionIsACallInTheBody) {
    checkInlinedEverywhere("opcode Down,k,ki\n kx,in xin\n kd = kx*0.5\n if in > 0 then\n"
                           "  kd Down kd, in - 1\n endif\n xout kd + 0.01\nendop\n",
                           " k1 Down kin, 3\n a2 = ain*k1");
}

TEST(JitInline, LocalBlocksInTheBody) {
    // one with blocks of one sample only fits code that has the same
    for (const char *udo : {"opcode Slow,a,ak\n setksmps 1\n ax,kc xin\n ks init 0\n ks = ks + kc*(k(ax) - ks)\n"
                            " xout a(ks)\nendop\n",
                            "opcode Slow(ax:a, kc:k):a\n setksmps 1\n ks:k init 0\n ks = ks + kc*(k(ax) - ks)\n"
                            " ar:a = a(ks)\n xout ar\nendop\n"}) {
        for (int ksmps : {1, 64}) {
            Program program{std::string(udo) + "opcode Test,a,a\n setksmps 1\n ax xin\n a1 Slow ax, 0.1\n"
                                               " a2 Slow a1, 0.2\n xout a2\nendop\n",
                            "a1 oscili 0.5, 330\nout Test(a1)"};
            program.ksmps = ksmps;
            program.blocks = 1000 / ksmps;
            checkInlined(program);
        }
        Program program{std::string(udo) + "opcode Test,a,a\n ax xin\n a1 Slow ax, 0.1\n xout a1\nendop\n",
                        "a1 oscili 0.5, 330\nout Test(a1)"};
        checkInlined(program, REFUSED); // it is in the code for blocks of one sample
    }
    // other rates
    for (const char *rate : {" setksmps 2\n", " oversample 2\n", " undersample 2\n"}) {
        Program program{std::string("opcode Rate,a,a\n") + rate + " ax xin\n xout ax*0.5\nendop\n"
                        "opcode Test,a,a\n ax xin\n a1 Rate ax\n xout a1\nendop\n",
                        "a1 oscili 0.5, 330\nout Test(a1)"};
        checkInlined(program, NOTHING);
    }
}

TEST(JitInline, DefinedAgainWhileNotesPlay) {
    for (const char *pole : {onePole, onePoleByReference}) {
        std::string second = pole;
        second.replace(second.find("kx - ks"), 7, "kx + ks");
        for (const char *rate : {"", " setksmps 1\n"}) {
            Program program{std::string(pole) + "opcode Test,a,k\n" + rate +
                                " kx xin\n k1 Pole kx, 0.1\n xout a(k1)\nendop\n",
                            "k1 line -0.5, 0.05, 0.9\nout Test(k1)", "i1 0 0.1\n"};
            program.step = [&, pole](CSOUND *cs, int block) {
                if (block == 5 || block == 12) {
                    // the caller's code has the first definition, which new notes don't use
                    EXPECT_EQ(0, csoundCompileOrc(cs, block == 5 ? second.c_str() : pole, 0));
                    csoundEventString(cs, "i1 0 0.03\n", 0);
                }
            };
            checkInlined(program);
        }
    }
    // It is not what the code was made for when the first note starts.
    Program before{std::string(onePole) + "opcode Test,a,k\n kx xin\n k1 Pole kx, 0.1\n xout a(k1)\nendop\n",
                   "k1 line -0.5, 0.05, 0.9\nout Test(k1)"};
    before.step = [](CSOUND *cs, int block) {
        if (block == 0)
            EXPECT_EQ(0, csoundCompileOrc(cs, "opcode Pole,k,kk\n kx,kc xin\n xout kx*kc\nendop\n", 0));
    };
    checkInlined(before, REFUSED);
}

TEST(JitInline, NotesSetUpAgain) {
    for (const char *pole : {onePole, onePoleByReference}) {
        const std::string udo = std::string(pole) +
            "opcode Test,a,ki\n kx,iskip xin\n if iskip == 0 igoto all\n igoto over\nall:\n k1 init iskip\n"
            "over:\n k1 Pole kx + k1*0.1, 0.1\n k2 Pole k1, 0.3\n xout a(k1 + k2)\nendop\n";
        // reinit, ties and held notes
        checkInlined({udo, "k1 line -0.5, 0.05, 0.9\nkt metro 200\nif kt == 1 then\n reinit again\nendif\n"
                           "again:\na1 Test k1, 0\nrireturn\nout a1"});
        checkInlined({udo, "k1 line -0.5, 0.05, 0.9\na1 Test k1, 0\nout a1",
                      "i1 0 -0.02\ni1 0.02 -0.02\ni1 0.04 0.02\ni1 0.09 0.01\ni1 0.095 0.01\n"});
        checkInlined({udo, "tigoto skip\ni1 = p4\nskip:\nk1 line -0.5, 0.05, 0.9\na1 Test k1, i1\nout a1",
                      "i1 0 -0.02 0\ni1 0.02 -0.02 1\ni1 0.04 0.02 2\n"});
        // instances used again by other notes, and by other instruments
        Program reused{udo + "instr 1\nk1 line -0.5, 0.05, 0.9\na1 Test k1, 0\nout a1\nendin\n"
                             "instr 2\nk1 line 0.5, 0.05, 0.9\nk2 Pole k1, 0.3\na1 Test k2, 0\nout a1\nendin\n", "",
                       "i1 0 0.01\ni2 0.005 0.01\ni1 0.016 0.01\ni2 0.02 0.01\ni1 0.027 0.01\n"};
        reused.bare = true;
        checkInlined(reused);
    }
    // a call that init leaves out
    checkInlined({std::string(onePole) + "opcode Test,a,k\n kx xin\n k1 init 0.2\n igoto over\n k3 init 1\nover:\n"
                      " if kx > 2 then\n  k1 Pole kx, 0.1\n endif\n k2 Pole kx, 0.1\n xout a(k1 + k2)\nendop\n",
                  "k1 line -0.5, 0.05, 0.9\nout Test(k1)"});
}

TEST(JitInline, InstancesUsedAgainAfterARedefinition) {
    for (const char *pole : {onePole, onePoleByReference}) {
        std::string second = pole;
        second.replace(second.find("kx - ks"), 7, "kx + ks");
        Program program{std::string(pole) + "opcode Test,a,k\n kx xin\n k1 Pole kx, 0.1\n xout a(k1)\nendop\n",
                        "k1 line -0.5, 0.05, 0.9\nout Test(k1)", "i1 0 0.004\ni1 0.016 0.004\ni1 0.032 0.004\n"};
        program.step = [=](CSOUND *cs, int block) {
            if (block == 8 || block == 18)
                EXPECT_EQ(0, csoundCompileOrc(cs, block == 8 ? second.c_str() : pole, 0));
        };
        checkInlined(program);
    }
}

TEST(JitInline, WhatInitReadsOfTheLastBlock) {
    const std::string inner = "opcode Inner(kz:k):k\n iz:i = i(kz)\n kr:k = kz*0.5 + iz\n xout kr\nendop\n";
    for (const char *udo : {"opcode Odd,k,k\n kx xin\n kt = kx*2\n i0 = i(kt)\n xout kt*0.5 + i0\nendop\n",
                            "opcode Odd,k,k\n kx xin\n i0 = i(kx)\n xout kx*0.5 + i0\nendop\n",
                            "opcode Odd,k,k\n kx xin\n kt = kx*2\n kz Inner kt\n xout kz\nendop\n",
                            "opcode Odd,k,k\n kx xin\n kz Inner kx\n xout kz\nendop\n",
                            "opcode Odd(kx:k):k\n i0:i = i(kx)\n kt:k = kx*0.5 + i0\n xout kt\nendop\n"})
        for (const char *rate : {"", " setksmps 1\n"})
            checkInlined({inner + udo + "opcode Test,a,k\n" + rate + " kx xin\n k2 = kx*0.9\n k1 Odd k2\n k2 = k2*0.7\n xout a(k1)\nendop\n",
                          "k1 line -0.5, 0.05, 0.9\nkt metro 200\nif kt == 1 then\n reinit again\nendif\n"
                          "again:\na1 Test k1\nrireturn\nout a1"});
}

// The code of a UDO can turn out to need more than when it was inlined: here, to leave its
// outputs for the init pass of a later note, whose instrument is compiled afterwards.
TEST(JitInline, WhatLaterInstrumentsNeedOfAUdo) {
    Program program;
    program.udo = "opcode Old,k,k\n kx xin\n ky = kx + 1\n kz = ky*0.5\n xout kz\nendop\n"
                  "instr 1\nk1 line 0.1, 0.05, 0.9\nk2 Old k1\nout a(k2)\nendin\n";
    program.bare = true;
    program.blocks = 80;
    program.score = "i1 0 0.01\nf0 1\n"; // it goes on for the note to come
    program.step = [](CSOUND *cs, int block) {
        if (block == 3) {
            EXPECT_EQ(0, csoundCompileOrc(cs, "opcode Inner(kz:k):k\n iz:i = i(kz)\n kr1:k = kz*0.5 + iz\n xout kr1\nendop\n"
                                              "opcode Later(kx:k, ky:k):k\n kx Old ky\n kz:k Inner kx\n xout kz\nendop\n"
                                              "instr 2\ni1 = p4\nk1 line 0.1, 0.05, 0.9\nk3 Later i1, k1\nout a(k3 + i1)\nendin\n", 0));
        }
        if (block == 20) csoundEventString(cs, "i2 0 0.01 0.4", 0);
    };
    const auto expected = render(program, JIT_OFF);
    ASSERT_EQ(64u*80 + 1, expected.size());
    EXPECT_NE(0u, expected[21*64] << 1) << "the later note doesn't play";
    checkInlined(program, INLINED, "1", false);
}

TEST(JitInline, WhatAFailedNoteLeaves) {
    // The first note fails right after it has set variables. The second uses its instance
    // and reads them without having set them.
    int count = 0;
    for (const char *fails : {"kbad = kzero ^ kzero", "kbad = kv[kout]", "kv[kout] = 1", "kw[kzero][kout] = 1",
                              "abad = av[kout]", "av[kout] = ain"})
        for (const std::string &sets : {std::string("aleft = ain*3 + 0.25\n"),
                                        std::string("aleft = ain*3 + 0.25\n aleft += 0.5\n kleft = kzero + 0.3\n")}) {
            const std::string body = std::string(" kv[] init 2\n kw[][] init 2, 2\n av[] init 2\n kzero init 0\n"
                                                 " kout init -5\n if kfail > 0 then\n  ") +
                                     sets + "  " + fails + "\n  aleft = 0\n  kleft = 0\n endif\n";
            const std::string old = "opcode Old,a,ak\n ain,kfail xin\n", sum = " xout aleft + kleft\nendop\n";
            for (const std::string &udo :
                 {std::string(), old + body + sum, old + " setksmps 1\n" + body + sum,
                  old + body + " aleft = aleft + kleft\n xout aleft\nendop\n",
                  "opcode Old(ain:a, kfail:k):a\n" + body + " ar:a = aleft + kleft\n xout ar\nendop\n",
                  "opcode In,a,ak\n ain,kfail xin\n" + body + sum + old + " ax In ain, kfail\n xout ax*0.5\nendop\n"}) {
                const int ksmps = count++ % 5 ? 32 : 1;
                Program program{udo, "ain = 0.2\nkfail = p4\n" + (udo.empty() ? body + "ar = aleft + kleft\n"
                                                                            : "ar Old ain, kfail\n") + "out ar + 0.1",
                                "i1 0 0.002 1\ni1 0.01 0.004 0\n"};
                program.ksmps = ksmps;
                program.blocks = 1000 / ksmps;
                SCOPED_TRACE(program.udo + program.body);
                const auto expected = render(program, JIT_OFF);
                EXPECT_TRUE(notSilent(expected));
                for (int mode : {static_cast<int>(JIT_ON), JIT_INLINING}) expectSame(expected, render(program, mode));
                if (testing::Test::HasFailure()) return;
            }
        }
}

TEST(JitInline, WhatInitReadsOfTheLastNote) {
    // A variable that nothing has set yet has what the last note with the same instance
    // left there. By copy, init gives that to a caller's variable that is not k-rate,
    // which one that takes its arguments by reference can pass on.
    const std::string inner = "opcode Inner(kz:k):k\n iz:i = i(kz)\n kr1:k = kz*0.5 + iz\n xout kr1\nendop\n";
    for (const char *old : {"opcode Old,k,k\n kx xin\n kx += 0.1\n xout kx\nendop\n",
                            "opcode Old,k,k\n kx xin\n xout kx*0.5 + 0.3\nendop\n",
                            "opcode Old,k,k\n kx xin\n ky = kx + 1\n kz = ky*0.5\n xout kz\nendop\n",
                            "opcode Old,k,k\n kx xin\n ky = kx + 1\n xout kx\nendop\n",
                            "opcode Old,k,k\n kx xin\n kz Inner kx*2\n xout kz\nendop\n",
                            "opcode Old(kx:k):k\n setksmps 1\n ky:k = kx + 0.1\n xout ky\nendop\n"})
        for (const char *rate : {"", " setksmps 1\n"})
            for (const char *passed : {"p4", "i1", "k2", "gk1"})
                for (int ksmps : {1, 32}) {
                    Program program{"gk1 init 0.1\n" + inner + old + "opcode Test(kx:k, ky:k):k\n" + rate +
                                        " i1:i = p4*0.5\n kx Old ky\n kz:k = kx + i1\n xout kz\nendop\n",
                                    std::string("i1 = p4\nk1 line -0.5, 0.05, 0.9\nk2 = k1\nk3 Test ") + passed +
                                        ", k1\nk4 Test " + passed + ", k3\nout a(k3 + k4 + p4)",
                                    "i1 0 0.004 0.4\ni1 0.01 0.004 0.5\ni1 0.02 0.004 0.6\ni1 0.022 0.004 0.7\n"};
                    program.ksmps = ksmps;
                    program.blocks = 1500 / ksmps;
                    SCOPED_TRACE(program.udo + program.body);
                    checkInlined(program, EITHER, "Test", false);
                    if (testing::Test::HasFailure()) return;
                }
}

TEST(JitInline, WhatInitReadsIfDefinedTwice) {
    // The last note with the instance ran the second definition in code of its caller.
    const std::string old = "opcode Old,k,k\n kx xin\n ky = kx + 1\n kz = ky*0.5\n xout kz\nendop\n";
    Program program;
    program.bare = true;
    program.udo = old + "opcode Later(kx:k, ky:k):k\n kx Old ky\n iz:i = i(kx)\n kr:k = kx + iz\n xout kr\nendop\n"
                  "instr 3\ni1 = 0\nk1 Later i1, k(0.5)\nout a(k1)\nendin\n" + old +
                  "instr 2\nk1 Old k(p4)\nout a(k1)\nendin\n";
    program.score = "i2 0 0.004 0.4\ni2 0 0.004 0.7\ni3 0.01 0.004\ni3 0.01 0.004\ni2 0.02 0.004 0.9\ni3 0.03 0.004\n";
    checkInlined(program, INLINED, "2");
}

// Variables that the caller's code keeps in registers, in blocks that run in another order
// than they have in the body.
TEST(JitInline, BranchesBackBetweenWritingAndReading) {
    std::mt19937 random(11);
    auto pick = [&](int n) { return static_cast<int>(random() % n); };
    for (int round = 0; round < 60; ++round) {
        const int count = 3 + pick(5), passes = 1 + pick(3);
        std::vector<int> place(count); // where each block is, by when it runs
        for (int i = 0; i < count; ++i) place[i] = i;
        std::shuffle(place.begin(), place.end(), random);
        std::vector<std::string> blocks(count);
        for (int i = 0; i < count; ++i) {
            std::ostringstream text;
            const auto old = [&] { return i ? "k" + std::to_string(10 + pick(i)) : std::string("kx"); };
            text << "L" << i << ":\n kt" << i << " = " << old() << " * 0.5 + kx\n ks = ks*0.9 + kt" << i
                 << " * 0.1\n k" << 10 + i << " = kx * 0." << i + 1 << " + " << old() << "*0.3\n";
            if (i + 2 < count && pick(3) == 0) // what it skips can be there from the last pass, or not
                text << " if ks > 0.2 then\n  ks = ks - " << old() << "*0.1\n endif\n";
            if (i + 1 < count) text << " kgoto L" << i + 1 << "\n";
            else text << " kn += 1\n if kn < " << passes << " kgoto L0\n kgoto End\n";
            blocks[place[i]] = text.str();
        }
        std::string body = " ks init 0\n";
        for (int i = 0; i < count; ++i) body += " k" + std::to_string(10 + i) + " init 0\n";
        body += " kn = 0\n kgoto L0\n";
        for (const std::string &block : blocks) body += block;
        body += "End:\n";
        for (int i = 0; i < count; ++i) body += " ks += k" + std::to_string(10 + i) + "*0.05\n";
        Program program{"opcode Jumps,k,k\n kx xin\n" + body + " xout ks\nendop\n"
                        "opcode Test,k,k\n kx xin\n k1 Jumps kx\n k2 Jumps k1*0.5\n xout k1 + k2\nendop\n",
                        "k1 line -0.5, 0.05, 0.9\nk2 Test k1\nout a(k2)"};
        program.blocks = 12;
        SCOPED_TRACE(program.udo);
        checkInlined(program, EITHER, "Test", round % 8 == 0);
        if (testing::Test::HasFailure()) return;
    }
    // and one that no path writes before the code reads it, or that no path leads to
    for (const char *body : {" kgoto Init\nLoop:\n kt = kx*7 + 2\n ks = ks + kt\n kgoto Use\nInit:\n"
                             " kl = kx*2 + 1\n kgoto Loop\nUse:\n ko = kl + 0.5\n",
                             " kgoto Def\nUse:\n ko = kl + 1\n kgoto End\nDef:\n kl = kx*2\n kgoto Use\nEnd:\n",
                             " kgoto Def\n ko = kl + 1\nDef:\n kl = kx*2\n ko = kl*0.5\n"})
        checkInlined({std::string("opcode Jumps,k,k\n kx xin\n ks init 0\n kl init 0\n") + body + " xout ko + ks*0.001\nendop\n"
                      "opcode Test,k,k\n kx xin\n k1 Jumps kx\n xout k1\nendop\n",
                      "k1 line -0.5, 0.05, 0.9\nk2 Test k1\nout a(k2*0.1)"}, EITHER);
}

TEST(JitInline, SamplesOutsideTheNote) {
    // instrument 2 hears what a note leaves in the rest of its first and last block
    for (bool byReference : {false, true})
        for (const char *work : {"ax += 0.1", "ax = ax*0.5", "ax = ax + 1\n ax *= 0.3", "ay = ax\n ay += 0.2\n ax = ay",
                                 "ay = ax*0.5\n ay += ax\n ax += ay"})
            for (const char *use : {" a1 += 0.05\n gaBus Keep a1\n", " a2 Keep a1\n a1 Keep a2\n gaBus Keep a1\n",
                                    " a1 Keep a1\n gaBus = a1\n gaBus += 0.1\n", " a2 = a1\n gaBus Keep a2\n a1 Keep gaBus\n gaBus += a1\n"}) {
                Program program;
                program.bare = true;
                program.udo = std::string("gaBus init 0\n") +
                    (byReference ? "opcode Keep(ax:a):a\n ay:a init 0.4\n ar:a init 0.2\n " : "opcode Keep,a,a\n ax xin\n ay init 0.4\n ar init 0.2\n ") +
                    work + (byReference ? "\n ar = ar + ax\n ar = ar*0.5" : "\n ar += ax\n ar *= 0.5") + "\n xout ar\nendop\nopcode Test,0,0\n a1 init 0.3\n a2 init 0.7\n" + use +
                    "endop\ninstr 1\n Test\nendin\ninstr 2\nout gaBus\ngaBus = 0.25\nendin\n";
                program.score = "i2 0 0.1\ni1 0.00171 0.0123\ni1 0.0202 0.0004\ni1 0.0304 0.00001\n";
                program.options = "--sample-accurate";
                SCOPED_TRACE(program.udo);
                // += on what may be another's variable takes a lock, so it stays an opcode
                checkInlined(program, byReference && (strstr(work, "ax +=") || strstr(work, "ax *=")) ? EITHER : INLINED, "Test",
                             !strcmp(work, "ax = ax*0.5"));
                if (testing::Test::HasFailure()) return;
            }
}

TEST(JitInline, SamplesOutsideTheNoteOfALocalVariable) {
    for (const char *work : {"ay = ax*0.5", "ay = ax + 0.1", "ay = -ax", "ay = ax", "ay = ax*kx\n ay = ay + 1"})
        for (const char *use : {"gaBus Keep a1", "a2 Keep a1\n gaBus = a2", "a2 Keep a1\n gaBus Keep a2",
                                "a1 Keep a1\n a2 Keep a1\n gaBus = a1 + a2"}) {
            Program program;
            program.bare = true;
            program.udo = std::string("gaBus init 0\nopcode Keep,a,a\n ax xin\n ay init 0.4\n kx init 0.3\n ") + work +
                "\n xout ay\nendop\nopcode Test,0,0\n a1 init 0.3\n a2 init 0.7\n a1 = a1*0.9 + 0.1\n " + use +
                "\nendop\ninstr 1\n Test\nendin\ninstr 2\nout gaBus\ngaBus = 0.25\nendin\n";
            program.score = "i2 0 0.1\ni1 0.00171 0.0123\ni1 0.0202 0.0004\n";
            program.options = "--sample-accurate";
            SCOPED_TRACE(program.udo);
            checkInlined(program, INLINED, "Test", false);
            if (testing::Test::HasFailure()) return;
        }
}

TEST(JitInline, BlocksWithNoSampleOfTheNote) {
    for (int ksmps : {1, 3, 32})
    for (const char *head : {"opcode Count,k,k\n kx xin\n", "opcode Count(kx:k):k\n"}) {
        Program program;
        program.ksmps = ksmps;
        program.blocks = 2000 / ksmps;
        program.bare = true;
        program.udo = std::string("gkSum init 0\n") + head + " gkSum = gkSum + kx\n kres = gkSum*0.5\n xout kres\nendop\n"
                      "opcode Test,k,k\n kx xin\n k1 Count kx\n xout k1\nendop\n"
                      "instr 1\nk1 Test 0.01\nendin\ninstr 2\nout a(gkSum)\nendin\n";
        program.score = "i2 0 0.1\n";
        for (int i = 1; i < 40; ++i)
            program.score += "i1 " + std::to_string(i * 0.0013) + " " + std::to_string(i % 5 * 0.000009) + "\n";
        program.options = "--sample-accurate";
        checkInlined(program);
    }
}

TEST(JitInline, ArgumentsThatAreOneVariable) {
    // The compiler can't know that a caller passes the same variable twice.
    const std::string udo = std::string(onePole) +
        "opcode Test(kx:k, ky:k):k\n kx Pole ky, 0.3\n kz:k Pole kx + ky, 0.2\n ky Pole kz*0.5, 0.1\n"
        " kr1:k = kx + ky*0.5\n xout kr1\nendop\n";
    checkInlined({udo, "k1 line -0.5, 0.05, 0.9\nk2 = k1*0.5\nk3 Test k1, k2\nout a(k3 + k1*0.1 + k2)"});
    checkInlined({udo, "k1 line -0.5, 0.05, 0.9\nk3 Test k1, k1\nout a(k3 + k1*0.1)"}, REFUSED);
    // It can change from call to call.
    checkInlined({udo, "op:Opcode = create(Test)\nk1 line -0.5, 0.05, 0.9\nk2 = k1*0.5\nk3 init 0\n"
                       "kn init 0\nkn += 1\nif kn % 3 == 1 then\n k3 = run(op, k1, k1)\nelse\n"
                       " k3 = run(op, k2, k1)\nendif\nout a(k3 + k1*0.1 + k2)"});
    // or that two outputs are one, or read what another has written
    for (const char *call : {"gkA, k1 Two kin", "k1, gkA Two kin", "gkA, gkA Two kin", "k1, k1 Two kin"})
        for (const char *results : {"kx, gkA", "gkA, kx", "gkA, gkA"})
            checkInlinedEverywhere(std::string("gkA init 0.3\nopcode Two,kk,k\n kx xin\n kx = kx*0.5 + gkA*0.25\n xout ") +
                                       results + "\nendop\n",
                                   std::string(" ") + call + "\n k2 = gkA\n a2 = ain*k1", EITHER);
}

TEST(JitInline, StopsAndErrors) {
    for (const char *pole : {onePole, onePoleByReference}) {
        checkInlined({std::string(pole) + "opcode Test,a,k\n kx xin\n k1 Pole kx, 0.1\n if kx > 0.2 then\n"
                          "  turnoff\n endif\n k2 Pole k1, 0.2\n xout a(k1 + k2)\nendop\n",
                      "k1 line -0.5, 0.05, 0.9\nout Test(k1)", "i1 0 0.1\ni1 0.01 0.1\n"});
        checkInlined({std::string(pole) + "opcode Test,a,k\n setksmps 1\n kx xin\n k1 Pole kx, 0.1\n kArr[] init 2\n"
                          " kArr[kx > 0.2 ? 2 : 1] = k1\n k3 = kArr[kx > 0.3 ? 9 : 0]\n k2 Pole k1, 0.2\n"
                          " xout a(k1 + k2)\nendop\n",
                      "k1 line -0.5, 0.05, 0.9\nout Test(k1)", "i1 0 0.1\ni1 0.01 0.1\n"});
    }
}

TEST(JitInline, CallsThatABlockDoesNotReach) {
    // A note that lives on after turnoff runs nothing below it in that block. The
    // calls there count one block less.
    for (const char *pole : {onePole, onePoleByReference})
        checkInlined({std::string(pole) + "opcode Test,a,k\n kx xin\n k1 Pole kx, 0.1\n xout a(k1)\nendop\n",
                      "xtratim 0.05\nkn init 0\nkn += 1\nk1 line -0.5, 0.05, 0.9\na1 Test k1\n"
                      "if kn == 5 then\n turnoff\nendif\nk2 Pole k1, 0.3\na2 Test k2\nout a1 + a2"});
}

TEST(JitInline, InitThatLeavesCallsOut) {
    for (const char *pole : {onePole, onePoleByReference})
        checkInlined({std::string(pole) + "opcode Test(kx:k, ky:k):k\n if i(kx) > 0.2 igoto past\n k1:k Pole ky, 0.1\npast:\n"
                          " k2:k Pole k1 + kx, 0.2\n xout k2\nendop\n",
                      "k1 line -0.5, 0.05, 0.9\nk2 = k1*0.5\nkt metro 200\nif kt == 1 then\n reinit again\nendif\n"
                      "again:\nk3 Test k1, k2\nrireturn\nout a(k3)"});
}

TEST(JitInline, ThroughOpcodeObjects) {
    for (const char *pole : {onePole, onePoleByReference}) {
        Program program{std::string(pole) + "opcode Test(kx:k, kc:k):k\n k1:k Pole kx, kc\n k2:k Pole k1, kc\n"
                                            " xout k2\nendop\n",
                        "op:Opcode = create(Test)\nk1 line -0.5, 0.05, 0.9\nk2 = k1*0.5\nk3 init 0\n"
                        "if k1 > 0 then\n k3 = run(op, k1, k2)\nelse\n k3 = run(op, k2, k1)\nendif\nout a(k3)"};
        checkInlined(program);
    }
}

TEST(JitInline, SeveralNotesTogether) {
    for (const char *pole : {onePole, onePoleByReference}) {
        const std::string udo = std::string(pole) +
            "opcode Test,a,akk\n setksmps 1\n ax,kc,kq xin\n k1 Pole k(ax), kc\n if k1 > kq*0.3 then\n"
            "  k1 Pole k1*0.5, 0.2\n endif\n k2 Pole k1, kc\n xout a(k1 + k2)\nendop\n";
        for (int count : {1, 2, 3, 7, 15, 23}) {
            SCOPED_TRACE(count);
            Program program{udo, voiceBody, notes(count)};
            program.blocks = 12;
            checkInlined(program);
            if (count > 1) {
                render(program, JIT_INLINING, [](CSOUND *cs) { watchInlined(cs, "Test"); });
                EXPECT_EQ(mostTogether > 1, runsTogether() > 0);
            }
        }
        checkInlined({udo, voiceBody, notes(12, 0.0031, 0.0177), "--sample-accurate"});
        checkInlined({udo, voiceBody, notes(2), "-j3"}); // more would mix in any order
        // one of them is defined again
        std::string second = pole;
        second.replace(second.find("kx - ks"), 7, "kx + ks");
        Program program{udo, voiceBody, notes(5)};
        program.step = [&](CSOUND *cs, int block) {
            if (block == 5) {
                EXPECT_EQ(0, csoundCompileOrc(cs, second.c_str(), 0));
                csoundEventString(cs, notes(4, 0.001, 0.02).c_str(), 0);
            }
        };
        checkInlined(program);
        // or as something that can only be called
        second.replace(second.find("kx + ks"), 7, "kx - tablei:k(ks, giSine, 1)");
        program.udo = "giSine ftgen 1, 0, 64, 10, 1\n" + udo;
        program.step = [&](CSOUND *cs, int block) {
            if (block == 5 || block == 15) {
                EXPECT_EQ(0, csoundCompileOrc(cs, block == 5 ? second.c_str() : pole, 0));
                csoundEventString(cs, notes(4, 0.001, 0.02).c_str(), 0);
            }
        };
        checkInlined(program);
        // or as something that notes hear from each other, so their order matters
        second = "gkLast init 0\nopcode Pole,k,kk\n kx,kc xin\n ks init 0\n ks = ks + (kx - gkLast)*kc\n"
                 " gkLast = gkLast*0.5 + ks\n xout ks\nendop\n";
        program.body = "a1 oscili 0.4, 300 + p4*50\na2 Test a1, 0.1, 0.3\na3 Test a2, 0.2, 0.4\nout a2 + a3";
        checkInlined(program);
    }
}

TEST(JitInline, RunsTheOriginalUnderTheDebugger) {
    Program program{std::string(onePole) + "opcode Test,a,k\n kx xin\n k1 Pole kx, 0.1\n xout a(k1)\nendop\n",
                    "k1 line -0.5, 0.05, 0.9\nout Test(k1)"};
    program.step = [](CSOUND *cs, int block) {
        if (block == 10) csoundDebuggerInit(cs);
        if (block == 20) csoundDebuggerClean(cs);
    };
    checkInlined(program);
}

// UDOs that call each other with whatever is at hand: the same variable twice, in and
// out, globals, constants, inside branches and loops.
class RandomUdos {
    std::mt19937 random;
    struct Udo { std::string name, in, out; };
    std::vector<Udo> udos;
    bool globals, plain;
    int serial = 0;
    int pick(int n) { return static_cast<int>(random() % n); }
    std::string of(const std::vector<std::string> &from) { return from[pick((int)from.size())]; }
    std::string number() { return of({"0.5", "-0.25", "1", "0.125", "0.9", "-1.5"}); }

    struct Scope {
        std::vector<std::string> k, a, i, written;
        bool opcodes, blocks;
    };
    std::string reading(const Scope &s) {
        const int from = pick(12);
        if (from == 0) return "p4";
        if (from == 1) return of(s.i);
        if (from == 2) return number();
        if (from == 3 && globals) return "gk1";
        return of(s.k);
    }
    std::string sound(const Scope &s) { return globals && !pick(9) ? "ga1" : of(s.a); }
    std::string expression(const Scope &s) {
        const std::string x = reading(s), y = reading(s);
        switch (pick(14)) {
        case 0: return "(" + x + " + " + y + ")*0.5";
        case 1: return x + "*" + y;
        case 2: return "sin(" + x + ")*" + y;
        case 3: return "(" + x + " > " + y + " ? " + x + " : " + reading(s) + ")";
        case 4: return x + "/(abs(" + y + ") + 1)";
        case 5: return "floor(" + x + "*3)*0.25";
        case 6: return "k(" + of(s.a) + ")*0.5 + " + x + "*0.5";
        case 7: return "2^(" + x + ")*0.3";
        case 8: return "tanh(" + x + " - " + y + ")";
        case 9: return x;
        case 10: return "frac(" + x + ") + " + y + "*0.1";
        default: return x + "*0.6 - " + y + "*0.3";
        }
    }
    std::string wrapped(const std::string &to) { // so that nothing grows, or stays NaN
        return " " + to + " = (abs(" + to + ") < 2 ? " + to + " : 0.3)\n";
    }
    std::string call(const Scope &s, const std::string &indent) {
        const Udo &udo = udos[pick((int)udos.size())];
        std::ostringstream text;
        std::string bounds;
        std::vector<std::string> used;
        text << indent;
        for (size_t i = 0; i < udo.out.size(); ++i) {
            std::string to;
            do to = udo.out[i] == 'a' ? sound(s)
                    : globals && !pick(8) ? "gk1" : of(s.k);
            while (std::count(used.begin(), used.end(), to) && pick(20));
            used.push_back(to);
            text << (i ? ", " : "") << to;
            if (udo.out[i] == 'k') bounds += indent + wrapped(to);
        }
        text << " " << udo.name << " ";
        for (size_t i = 0; i < udo.in.size(); ++i)
            text << (i ? ", " : "")
                 << (udo.in[i] == 'a' ? sound(s)
                     : udo.in[i] == 'i' ? of({of(s.i), number(), "p4"})
                     : pick(3) ? of(s.k) : reading(s));
        return text.str() + "\n" + bounds;
    }
    std::string audio(const Scope &s) {
        const std::string to = sound(s), x = sound(s), y = of(s.a);
        switch (pick(6)) {
        case 0: return " " + to + " = (" + x + " + " + y + ")*0.4\n";
        case 5: if (to != "ga1") return " " + to + " += " + x + "*0.3\n " + to + " *= 0.4\n"; [[fallthrough]];
        case 1: return " " + to + " = " + x + "*" + y + "*0.4\n";
        case 2: return " " + to + " = " + x + "*" + of(s.k) + "*0.4 - 0.1\n";
        case 3: return " " + to + " = a(" + of(s.k) + ")*0.5\n";
        default: return " " + to + " = " + x + "\n";
        }
    }
    std::string statement(Scope &s, int depth) {
        const std::string to = globals && !pick(9) ? "gk1" : of(s.k);
        const std::string id = std::to_string(++serial);
        int kind = pick(depth > 0 ? 15 : 12);
        if (plain && kind >= 9 && kind < 12) kind -= 9; // some have only what voices can share
        switch (kind) {
        case 0: case 1: return audio(s);
        case 2: case 3: case 4: if (!udos.empty()) return call(s, " "); [[fallthrough]];
        case 5: case 6: return " " + to + " = " + expression(s) + "\n" + wrapped(to);
        case 7:
            if (s.opcodes) {
                const std::string from = of(s.k), changed = of(s.k);
                switch (pick(7)) {
                case 0: case 1: return " " + to + " portk " + from + ", 0.001\n" + wrapped(to);
                case 2: return " " + of(s.a) + " tone " + of(s.a) + ", 900\n";
                case 3: return " " + of(s.a) + " oscili " + from + ", 700\n";
                case 4: // seldom an error, which ends the note
                    return " " + changed + " trip " + from + ", " + of({"0", "1", "3", "1", "3", "0", "3", "(" + from + " > 1.5 ? 2 : 3)"}) +
                           "\n" + wrapped(changed);
                default: return " " + to + " watch " + from + "\n" + wrapped(to);
                }
            }
            return " " + to + " += " + reading(s) + "*0.1\n" + wrapped(to);
        case 8: return " " + of(s.a) + " *= " + number() + "*0.6\n";
        case 9: // elements of arrays, all there
            return pick(3) ? " kArr[" + element(s) + "] = " + expression(s) + "\n" + " " + to + " = kArr[" +
                                 element(s) + "]*0.7\n" + wrapped(to) + " kArr[1] = " + to + "\n"
                           : " aArr[" + of({"0", "1"}) + "] = " + sound(s) + "\n " + of(s.a) + " = aArr[" +
                                 of({"0", "1"}) + "]\n";
        case 10: { // and single samples, some of them outside the note
            const std::string at = of({"0", "ksmps - 1", "floor(abs(" + reading(s) + ")*0.4*ksmps)"});
            const std::string from = of(s.k);
            return pick(2) ? " " + to + " = " + of(s.a) + "[" + at + "]\n" + wrapped(to)
                           : " " + of(s.a) + "[" + at + "] = " + from + "\n";
        }
        case 11: if (!udos.empty()) return call(s, " "); return audio(s);
        case 12: {
            std::string text = " if " + reading(s) + of({" > ", " < ", " >= "}) + reading(s) + " then\n" +
                               statement(s, depth - 1);
            if (pick(2)) text += " else\n" + statement(s, depth - 1);
            return text + " endif\n";
        }
        case 13:
            return " kn" + id + " = 0\n while kn" + id + " < " + std::to_string(1 + pick(3)) + " do\n" +
                   statement(s, depth - 1) + " kn" + id + " += 1\n od\n";
        default:
            return " if " + reading(s) + " > " + number() + " kgoto skip" + id + "\n" +
                   statement(s, depth - 1) + "skip" + id + ":\n";
        }
    }
    std::string element(const Scope &s) { return of({"0", "1", "2", "floor(abs(" + of(s.k) + ")*1.4)"}); }
    std::string locals(Scope &s, bool declared) {
        std::string text = declared ? " kArr:k[] init 3\n aArr:a[] init 2\n" : " kArr[] init 3\n aArr[] init 2\n";
        for (const char *name : {"k1", "k2", "k3"}) {
            if (pick(5)) text += std::string(" ") + name + (declared ? ":k" : "") + " init " + number() + "\n";
            else text += std::string(" ") + name + (declared ? ":k" : "") + " = " + number() + "\n";
            s.k.push_back(name);
        }
        for (const char *name : {"a1", "a2"}) {
            text += std::string(" ") + name + (declared ? ":a" : "") + " init " + (pick(2) ? "0" : "0.1") + "\n";
            s.a.push_back(name);
        }
        text += std::string(" i1") + (declared ? ":i" : "") + " = " + (pick(3) ? "p4*0.5" : "i(" + of(s.k) + ")*0.5") + "\n";
        s.i.push_back("i1");
        return text;
    }
    std::string results(const Scope &s, const std::string &out) {
        std::string text = " xout ";
        for (size_t i = 0; i < out.size(); ++i)
            text += (i ? ", " : "") + (out[i] == 'a' ? of(s.a) : pick(6) ? of(s.k) : expression(s));
        return text + "\nendop\n";
    }
    std::string types(int count, const std::string &from) {
        std::string text;
        for (int i = 0; i < count; ++i) text += from[pick((int)from.size())];
        return text;
    }

public:
    RandomUdos(unsigned seed, bool globals) : random(seed), globals(globals), plain(seed % 3 == 0) {}
    std::string text(const std::string &rate, bool instrument) {
        std::string text = "gk1 init 0.2\nga1 init 0.1\n";
        for (int n = 0, count = 1 + pick(4); n < count; ++n) {
            Udo udo{"U" + std::to_string(n), types(1 + pick(4), "kkkaaai"), types(1 + pick(3), "kka")};
            Scope s{{}, {}, {}, {}, pick(plain ? 25 : 3) == 0, false};
            const bool declared = pick(2);
            std::string head = "opcode " + udo.name, names;
            for (size_t i = 0; i < udo.in.size(); ++i) {
                const std::string name = std::string(1, udo.in[i]) + "x" + std::to_string(i);
                (udo.in[i] == 'a' ? s.a : udo.in[i] == 'k' ? s.k : s.i).push_back(name);
                names += (i ? ", " : "") + name + (declared ? std::string(":") + udo.in[i] : "");
            }
            if (declared) {
                head += "(" + names + "):(";
                for (size_t i = 0; i < udo.out.size(); ++i) head += (i ? "," : "") + std::string(1, udo.out[i]);
                head += ")\n";
            } else {
                head += "," + udo.out + "," + udo.in + "\n";
            }
            if (rate == " setksmps 1\n" && !pick(3)) head += rate;
            if (!declared) head += " " + names + " xin\n";
            text += head + locals(s, declared);
            for (int i = 0, lines = 1 + pick(5); i < lines; ++i) text += statement(s, 2);
            text += results(s, udo.out);
            udos.push_back(udo);
        }
        Scope s{{"kin"}, {"ain"}, {}, {}, pick(3) == 0, false};
        std::string body = locals(s, false);
        for (int i = 0, lines = 2 + pick(5); i < lines; ++i) body += pick(2) ? call(s, " ") : statement(s, 2);
        body += " a3 = (a1 + a2)*0.3 + ain*0.1\n k4 = (k1 + k2 + k3)*0.2\n";
        const std::string sources = " ain oscili 0.5, 330\n kin line -0.9, 0.02, 0.9\n";
        // it hears what notes leave outside their own samples
        const std::string listener = "instr 2\n outs ga1, a(gk1)\n ga1 = 0.2\nendin\n";
        const bool again = pick(4) == 0;
        if (instrument)
            return text + "instr 1\n" + rate + sources + body + " outs a3, a(k4)\nendin\n" + listener;
        const bool declared = pick(2);
        return text + (declared ? "opcode Test(ain:a, kin:k):(a,k)\n" + rate
                                : "opcode Test,ak,ak\n" + rate + " ain,kin xin\n") +
               body + " xout a3, k4\nendop\ninstr 1\n" + sources +
               (again ? " kt metro 300\n if kt == 1 then\n  reinit again\n endif\nagain:\n" : "") +
               " ain, kin Test ain, kin\n" + (again ? " rireturn\n" : "") + " outs ain, a(kin)\nendin\n" + listener;
    }
};

class JitInlineRandom : public testing::TestWithParam<int> {};
TEST_P(JitInlineRandom, SameSamples) {
    int ran = 0, voices = 0, codes = 0;
    const int programs = 60;
    for (int i = 0; i < programs; ++i) {
        const unsigned seed = 90000 + GetParam() * 1000 + i;
        const char *rates[] = {" setksmps 1\n", "", " setksmps 1\n", " setksmps 8\n"};
        const int sizes[] = {64, 10, 33, 1};
        const bool threads = i % 7 == 6, instrument = i % 5 == 4;
        Program program;
        program.udo = RandomUdos(seed, !threads && i % 3 == 0).text(rates[i % 4], instrument);
        program.before = addProbes;
        program.bare = true;
        program.clocks = true;
        program.channels = 2;
        program.ksmps = i % 4 == 3 ? 64 : sizes[i / 4 % 4];
        program.blocks = 800 / program.ksmps;
        program.score = "i1 0.00031 0.01 0.4\ni1 0.0021 0.0073 -0.3\ni1 0.0105 0.00004 0.7\n"
                        "i1 0.004 0.02 0.2\ni1 0.004 0.02 0.9\n"
                        // these get instances that others have left
                        "i1 0.0111 0.0014 0.6\ni1 0.0113 0.003 -0.8\ni1 0.0131 0.02 0.35\n";
        if (threads) // the order in which threads mix three notes varies
            program.score = "i1 0.00031 0.01 0.4\ni1 0.0021 0.0073 0.3\n";
        else if (i % 3 == 0)
            program.score += "i2 0 0.1\n";
        program.options = threads ? "-j2" : i % 5 ? "--sample-accurate" : "";
        const char *name = instrument ? "1" : "Test";
        SCOPED_TRACE("seed " + std::to_string(seed) + " ksmps " + std::to_string(program.ksmps) + " " +
                     program.options + "\n" + program.udo);
        const auto expected = render(program, JIT_OFF);
        expectSame(expected, render(program, JIT_INLINING));
        expectSame(expected, render(program, JIT_INLINING, [&](CSOUND *cs) {
            watchInlined(cs, name);
            const JIT_TEMPLATE *jit = jitCode(cs, name);
            for (int shape = 0; jit && shape < JIT_SHAPES; ++shape)
                codes += jit->shapes[shape].inlined != nullptr;
        }));
        ran += allInlinedRuns() + runsTogether() > 0;
        voices += runsTogether() > 0;
        if (testing::Test::HasFailure()) return;
        Alternation turns{name, {}, program.blocks - 1};
        program.step = [&](CSOUND *cs, int block) { turns.step(cs, block); };
        expectSame(expected, render(program, JIT_INLINING));
        if (testing::Test::HasFailure()) return;
    }
    RecordProperty("ran", ran);
    printf("%d programs ran inlined code, %d for voices together, %d pieces of code\n", ran, voices, codes);
    EXPECT_GT(ran, programs / 3);
    RecordProperty("voices", voices); // SeveralNotesTogether makes sure of these
}
INSTANTIATE_TEST_SUITE_P(Seeds, JitInlineRandom, testing::Range(1, 9));

// 2 ^ k has code of its own for whole numbers from -512 to 512, and calls pow() for
// the rest. Notes that run together get different exponents.
TEST(Jit, PowersOfTwo) {
    std::vector<cs_double> exponents = oddNumbers();
    for (cs_double n : {3., 7., 12., 100., 510., 511., 512., 513., 1022., 1023., 1024., 1074., 1075.,
                     1e6, 4503599627370496., 6755399441055744., 5e-324, 1. / 12, 7. / 12})
        for (cs_double sign : {1., -1.}) {
            exponents.push_back(sign * n);
            exponents.push_back(sign * std::nextafter(n, 0));
            exponents.push_back(sign * std::nextafter(n, 1e308));
        }
    const int count = static_cast<int>(exponents.size());
    const std::string size = std::to_string(count);
    const struct { const char *rate, *code; } bodies[] = {
        {" setksmps 1\n", " k1 = 2 ^ kx\n"},
        {" setksmps 1\n", " kx = 2 ^ kx\n k1 = kx\n"}, // over the exponent
        {" setksmps 1\n", " k1 = 0.5\n if kx < 3 then\n  k1 = 2 ^ kx\n endif\n"},
        {" setksmps 1\n", " k1 pow 2, floor(kx)\n k1 = k1 + 2 ^ (kx / 12)\n"},
        {" setksmps 1\n", " ky = kx * 0.5 + 1\n k1 = 2 ^ kx + 2 ^ (kx + 1) * ky\n k1 = k1 - ky\n"},
        {"", " k1 = 2 ^ kx\n"}};
    for (const auto &body : bodies)
        for (int notes : {1, 2, 3, 8}) {
            const std::string udo = std::string("opcode Test,a,a\n") + body.rate +
                                    " ax xin\n kx = k(ax)\n" + body.code + " xout a(k1)\nendop\n";
            SCOPED_TRACE(udo + std::to_string(notes));
            Program program{"giX ftgen 1, 0, -" + size + ", -2, 0\n" + udo,
                            "aat init 0\nkat init p4\nkat = (kat + 1) % " + size +
                            "\nax table a(kat), giX\na1 Test ax\noutch p4 + 1, a1"};
            program.score.clear();
            for (int i = 0; i < notes; ++i) program.score += "i1 0 1 " + std::to_string(i) + "\n";
            program.channels = notes;
            program.ksmps = body.rate[0] ? 2 : 1;
            program.blocks = count + 1;
            program.step = [exponents, count](CSOUND *cs, int block) {
                cs_float *x;
                if (block > 0) return;
                ASSERT_EQ(count, csoundGetTable(cs, &x, 1));
                std::copy(exponents.begin(), exponents.end(), x);
            };
            if (notes == 1) checkBoth(program);
            else checkVoices(program, body.rate[0] != 0); // or it is not a loop
            if (testing::Test::HasFailure()) return;
        }
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), "ksmps = 64\n0dbfs = 1\nopcode Test,k,k\n setksmps 1\n"
                                            " kx xin\n xout 2 ^ kx\nendop\n", 0));
    const JIT_CODE &code = jitCode(cs.get(), "Test")->shapes[JIT_SAMPLE_LOOP];
    EXPECT_EQ(0, code.calls + code.arrays);
    EXPECT_EQ(mostTogether > 1, code.voices[0] != nullptr);
}

// A biquad as a UDO, against the interpreter and the opcode in C.
TEST(Jit, BiquadMatchesTheOpcode) {
    const std::string udo =
        "opcode Test,a,akkkkk\n setksmps 1\n ain,kb0,kb1,kb2,ka1,ka2 xin\n"
        " kx1 init 0\n kx2 init 0\n ky1 init 0\n ky2 init 0\n kin downsamp ain\n"
        " kout = kb0*kin + kb1*kx1 + kb2*kx2 - ka1*ky1 - ka2*ky2\n"
        " kx2 = kx1\n kx1 = kin\n ky2 = ky1\n ky1 = kout\n xout a(kout)\nendop\n";
    const std::string body = // a low-pass that sweeps
        "ain oscili 0.5, 330 * p4\nkw line 0.05, 0.1, 1.5\nkal = sin(kw) / (2*p4)\n"
        "ka0 = 1 + kal\nkb1 = (1 - cos(kw)) / ka0\nka1 = -2*cos(kw) / ka0\nka2 = (1 - kal) / ka0\n"
        "a1 Test ain, kb1/2, kb1, kb1/2, ka1, ka2\n"
        "a2 biquad ain, kb1/2, kb1, kb1/2, 1, ka1, ka2\nouts a1, a2";
    for (int notes : {1, 2, 5, 8}) for (int ksmps : {1, 7, 64}) {
        SCOPED_TRACE(std::to_string(notes) + ", " + std::to_string(ksmps));
        Program program{udo, body};
        program.score.clear();
        for (int i = 0; i < notes; ++i)
            program.score += "i1 0 0.1 " + std::to_string(1 + i * 0.3) + "\n";
        program.channels = 2;
        program.ksmps = ksmps;
        program.blocks = 2560 / ksmps;
        if (notes == 1) checkBoth(program);
        else checkVoices(program, ksmps > 1);
        const auto output = render(program, JIT_ON);
        cs_double worst = 0;
        for (size_t i = 0; i + 1 < output.size(); i += 2) {
            cs_double a, b;
            std::memcpy(&a, &output[i], sizeof(a));
            std::memcpy(&b, &output[i + 1], sizeof(b));
            worst = std::max(worst, std::abs(a - b));
        }
        EXPECT_LT(worst, 1e-12); // C can round a multiplication and addition once
    }
    EXPECT_EQ("(none)", reason(udo, "sample loop"));
}

// Reading and writing samples of its own variables doesn't keep an instrument from
// running a UDO for several notes together, but writing those of a global does.
TEST(JitSamples, NextToNotesThatRunTogether) {
    const std::string udo = "gaBus init 0\nopcode Test,a,ak\n setksmps 1\n ain,kx xin\n ks init 0\n"
                            " ks = ks*0.9 + k(ain)*kx\n xout a(ks)\nendop\n";
    for (bool global : {false, true}) {
        const std::string to = global ? "gaBus" : "a2";
        Program program{udo, "a1 oscili 0.5, 330 + p4\na2 init 0\nkn = 0\nwhile kn < ksmps do\n " + to +
                             "[kn] = a1[kn]*0.5\n kn += 1\nod\nout Test(" + to + ", 0.3) + a1*0.1",
                        "i1 0 0.1 0\ni1 0 0.1 20\ni1 0 0.1 50\n"};
        checkVoices(program, !global);
    }
}

TEST(JitVoices, AnyNumberOfNotes) {
    for (int count : {1, 2, 3, 4, 5, 6, 7, 8, 9, 15, 23, 64, 65, 70, 131}) {
        SCOPED_TRACE(count);
        Program program{svf, voiceBody, notes(count)};
        program.blocks = 12;
        checkVoices(program, count > 1);
        if (count == 15 && mostTogether > 1) {
            EXPECT_EQ(together[0] * (mostTogether == 8 ? 1 : 3), together[1]);
            EXPECT_EQ(together[1] * (mostTogether == 8 ? 1 : 0), together[2]);
        }
    }
}

TEST(JitVoices, AnyBlockSize) {
    for (int ksmps : {2, 3, 10, 64, 128}) {
        SCOPED_TRACE(ksmps);
        Program program{svf, voiceBody, notes(7)};
        program.ksmps = ksmps;
        program.blocks = 2000 / ksmps;
        checkVoices(program);
    }
    Program single{svf, voiceBody, notes(4)};
    single.ksmps = 1;
    single.blocks = 200;
    checkVoices(single, false);
}

TEST(JitVoices, NotesComeAndGo) {
    checkVoices({svf, voiceBody, notes(12, 0.0031, 0.0177)});
    checkVoices({svf, voiceBody, notes(12, 0.0031, 0.0177), "--sample-accurate"});
    const std::string other = std::string("instr 2\n") + voiceBody + "\nendin\n";
    checkVoices({svf + other, voiceBody, "i1 0 0.03 1 0.1\ni1 0.001 0.03 2 0.2\ni2 0.002 0.03 3 0.3\n"
                                 "i1 0.003 0.03 4 0.4\ni1 0.004 0.03 5 0.5\n"});
}

TEST(JitVoices, VoicesTakeDifferentBranches) {
    const std::string start = "opcode Test,ak,ak\n setksmps 1\n ain,kp xin\n k1 init 0\n"
                              " k2 init 0.3\n k3 init 0\n kin = k(ain)\n";
    const std::string end = " k1 = k1 * 0.5\n xout a(k1 + k2 * k3), k2\nendop\n";
    const std::string work = " k1 = k1 * 0.9 + kin\n k2 = k2 * 0.7 - k1 * 0.1\n"
                             " k3 = k2 * k1 + 0.1\n k1 = k1 - k3 * kin\n k2 = k2 + k3 * 0.2\n";
    const std::vector<std::string> bodies = {
        // long enough to be worth passing over
        " if kin > kp then\n" + work + " endif\n",
        " if kin > 5 then\n" + work + " endif\n",
        " if kin > kp then\n" + work + " if k1 > 0 then\n" + work +
            " elseif k2 > 0.1 then\n k3 = kp\n endif\n endif\n",
        " if kin > kp then\n k1 = kin\n else\n" + work + " endif\n",
        " if kin > kp kgoto over\n" + work + "over:\n",
        " if kin > kp kgoto one\n if kin < -kp kgoto two\n" + work +
            " kgoto three\none:\n k1 = 0.25\ntwo:\n k2 = k2 * 0.5 + 0.1\nthree:\n",
        " if kin > 0 kgoto all\n" + work + " if k1 > kp kgoto out\n k3 = 0.4\nall:\n" + work +
            "out:\n",
        " kgoto over\n" + work + "over:\n k1 = kin\n kgoto next\nnext:\n k2 = kp\n",
        // the condition changes under its own branch
        " if k3 > kp then\n k3 = kin - 1\n k3 = k3 * 0.5\n k1 = k3\n else\n k3 = kin + 0.5\n endif\n",
        " kb = (kin > kp && k1 < 0.5 || !(k2 > 0.2) ? k1 * 0.5 : kin)\n k1 = kb\n",
        " k1 = (kin == kp ? 1 : 2)\n k2 = (kin != k1 ? kin : kp)\n k3 = (kin >= kp ? 0.1 : 0.2)\n"
            " k3 = (kin <= -kp ? k3 : k3 * 2)\n",
    };
    for (const std::string &body : bodies) {
        SCOPED_TRACE(body);
        Program program{start + body + end,
                        "a1 oscili 0.7, 523 + p4\nk1 = p5\na1, k2 Test a1, k1\nouts a1, a(k2)",
                        notes(7, 0.0007)};
        program.channels = 2;
        checkVoices(program);
    }
}

TEST(JitVoices, DivisionAndTangents) {
    // in all voices, and only in those that take a branch
    Program program{std::string("opcode Test,aaaak,ak\n setksmps 1\n ain,kx xin\n") +
                    divideBody + " if kx > 0.3 then\n  k1 = tan(k1) + 1 / kz\n  k4 = k1 / k4\n"
                    "  k4 = (k4 > 3 ? tan(kc) : kx / kc)\n endif\n"
                    " xout a2 + a5, a3, a4, a(k4), k1\nendop\n",
                    "a1 oscili 0.5, 330 + p4\na1, a2, a3, a4, k5 Test a1, p5 + 0.02\n"
                    "out a1, a2, a3, a4, a(k5)"};
    program.channels = 5;
    for (int count : {2, 5, 8, 15}) {
        SCOPED_TRACE(count);
        // notes that start apart divide by zero at different samples
        for (cs_double apart : {0.0, 0.00073}) {
            program.score = notes(count, apart, 0.01);
            program.options = apart ? "--sample-accurate" : "";
            checkVoices(program);
        }
    }
    // the instrument around the call can use them too
    checkVoices({svf, "a1 oscili 0.5, 330 + p4\nk1 line 0, 0.05, 1\nk1 = tan(k1) / (k1 + p5)\n"
                      "a1 Test a1, k1 * 0.1, p5\na1 = a1 / (k1 + 1)\nout a1", notes(9)});
}

TEST(JitVoices, MathsFunctions) {
    Program program{mathsUdo(), "a1 oscili 0.5, 330 + p4\nk1 = tanh(p5 + sininv(0.1))\n"
                                "a1, a2 Test a1, k1\nouts a1, a2", notes(7)};
    program.channels = 2;
    checkVoices(program);
}

TEST(JitVoices, NotANumberInOneVoice) {
    checkVoices({svf, "kcount init 0\nkcount += 1\na1 oscili 0.5, 330 + p4\n"
                      "if kcount == 5 && p4 == 37 then\n a1 = a1 * log(-1)\n"
                      "elseif kcount == 9 && p4 == 74 then\n a1 = a1 * exp(1000)\nendif\n"
                      "a1 Test a1, 0.2, p5\nout a1", notes(5)});
}

TEST(JitVoices, FirstSampleOfTheRampInAudio) {
    // with this mode it starts at its first value, which only shows if that is
    // infinite
    checkVoices({"opcode Test,a,a\n setksmps 1\n ain xin\n k1 = k(ain) * 0.5\n"
                 " aout interp k1, 0, 1\n xout aout\nendop\n",
                 "a1 oscili 0.5, 330 + p4\na1 = a1 + (p4 == 37 ? exp(1000) : 0.1)\n"
                 "a1 Test a1\nouts a1, a1", notes(5)});
}

TEST(JitVoices, OpcodesAroundTheCall) {
    // the ramp of a(k) goes on from one block to the next
    Program program{svf, "kenv linsegr 0, 0.01, 1, 0.01, 0.3, 0.02, 0\nklfo lfo 0.1, 30\n"
                         "a1 vco2 0.4, 110 + p4\nif klfo > 0 then\n a1 = a1 * 0.5\nendif\n"
                         "a1 Test a1, 0.2 + klfo, p5\na2 tone a1, 900\n"
                         "a2 Test a2, abs(klfo), 0.4\naenv = a(kenv)\n"
                         "a3 delay a2, 0.002\nouts a2 * aenv, a3 / (2 + klfo)",
                    notes(9, 0.0013, 0.02)};
    program.channels = 2;
    checkVoices(program);
}

TEST(JitVoices, SharedVariablesAndTables) {
    // a send after the call, read by a later instrument
    const std::string reverb = std::string(svf) +
        "gaSend init 0\ngkRead init 0.3\ngiSine ftgen 0, 0, 1024, 10, 1\n"
        "gkSum init 0\nseed 5\ninstr 9\nout gaSend\ngaSend = 0\nendin\n";
    const std::string tone = "a1 poscil 0.5, 330 + p4, giSine\n";
    const std::string score = notes(5) + "i9 0 0.05\n";
    checkVoices({reverb, tone + "a1 Test a1, gkRead, p5\ngaSend += a1 * 0.5\nout a1", score});
    // what a later note reads before the call, an earlier one writes after it
    checkVoices({reverb, tone + "k1 = gkSum * 0.1\na1 Test a1 + a(k1), 0.2, p5\n"
                                "gkSum = gkSum * 0.5 + k(a1)\nout a1", score}, false);
    checkVoices({reverb, tone + "gkSum = gkSum * 0.5 + p5\na1 Test a1, 0.2 * gkSum, p5\nout a1",
                 score}, false);
    checkVoices({reverb, tone + "a1 Test a1 + gaSend, 0.2, p5\ngaSend = a1 * 0.5\nout a1",
                 score}, false);
    // opcodes that share a random sequence, a table or a channel
    checkVoices({reverb, tone + "k1 = rnd(0.1)\na1 Test a1, 0.2 + k1, p5\n"
                                "k1 = rnd(0.1)\nout a1 * (1 + k1)", score}, false);
    checkVoices({reverb, tone + "a1 Test a1, 0.2, p5\ntablew k(a1), p4, giSine\nout a1",
                 score}, false);
    checkVoices({reverb, tone + "k1 chnget \"x\"\na1 Test a1, 0.2 + k1, p5\n"
                                "chnset k(a1) * 0.1, \"x\"\nout a1", score}, false);
}

// xin and xout copy globals when a UDO is called, though they have no perf function. Another
// UDO is there that notes would share if they didn't.
TEST(JitVoices, GlobalsInXinAndXout) {
    const std::string start = std::string(svf) + "gkIn init 0\ngkOut init 0\ngkSum init 0\n"
                              "gaIn init 0\ngaOut init 0\n";
    const std::string tone = "a1 oscili 0.5, 330 + p4\nk1 = p5 + p4 * 0.01\n";
    const std::string shared = "a2 Test a1, 0.2, p5\n";
    const struct { std::string io, call, use; } cases[] = {
        // a note's value is still there after the call
        {"k,k\n gkIn xin\n kx = 2\n xout kx", "k2 Pass k1\n", "a2 = a2 * gkIn\n"},
        {"k,k\n gkIn xin\n kx = 2\n xout kx", "k2 Pass k1\n", "gkSum += gkIn\na2 += a(gkSum) * 0.001\n"},
        {"k,a\n gaIn xin\n kx = 2\n xout kx", "k2 Pass a1 * k1\n", "a2 = a2 * gaIn\n"},
        {"k,k\n gkIn xin\n gkIn = gkIn * 0.5\n xout gkIn", "k2 Pass k1\n", "a2 = a2 * gkIn\n"},
        // and the next note sees what it writes
        {"k,k\n kx xin\n ky = kx\n xout gkOut", "k2 Pass k1\n", "gkOut += k1 * 0.01\na2 = a2 * k2\n"},
        {"a,k\n kx xin\n ky = kx\n xout gaOut", "a3 Pass k1\n", "gaOut = a1 * k1\na2 += a3 * 0.3\n"}};
    for (const char *local : {"", " setksmps 1\n"})
        for (const auto &c : cases) {
            // Csound allows no global audio variables with a local ksmps
            if (*local && c.io.find("ga") != std::string::npos) continue;
            std::string udo = "opcode Pass," + c.io + "\nendop\n";
            udo.insert(udo.find('\n') + 1, local);
            SCOPED_TRACE(udo + c.use);
            checkVoices({start + udo, tone + c.call + shared + c.use + "out a2", notes(3)}, false);
            // the call after the one that notes could share
            checkVoices({start + udo, tone + "a2 = 0\nk3 = gkIn\na2 Test a1 * (1 + k3), 0.2, p5\n" +
                                          c.call + c.use + "out a2", notes(3)}, false);
        }
    // the UDO that notes could share does it itself
    const std::string reads = "gkOut init 0\nopcode Test,ak,a\n setksmps 1\n ain xin\n xout ain * 0.5, gkOut\nendop\n";
    checkVoices({reads, tone + "a2, k2 Test a1\ngkOut += k1 * 0.01\nout a2 * k2", notes(3)}, false);
    // new style
    checkVoices({start + "opcode Pass(kx:k):k\n ky = kx\n xout gkOut\nendop\n",
                 tone + "k2 Pass k1\n" + shared + "gkOut += k1 * 0.01\nout a2 * k2", notes(3)}, false);
}

TEST(JitVoices, OutputsBeforeTheCall) {
    checkVoices({svf, "a1 oscili 0.5, 330 + p4\nout a1\na1 Test a1, 0.2, p5\nout a1", notes(5)},
                false);
    checkVoices({svf, "a1 oscili 0.5, 330 + p4\na1 Test a1, 0.2, p5\nout a1\n"
                      "a1 Test a1, 0.1, p5\nout a1", notes(5)});
}

TEST(JitVoices, OtherUdosInTheInstrument) {
    const std::string global = "opcode Other,a,a\n ain xin\n gkCount += 1\n"
                               " xout ain * (gkCount % 5) * 0.2\nendop\n";
    const std::string local = "opcode Other,a,a\n ain xin\n k1 linseg 0, 0.02, 1\n"
                              " a1 tone ain, 2000\n xout a1 * k1\nendop\n";
    const std::string body = "a1 oscili 0.5, 330 + p4\na1 Other a1\na1 Test a1, 0.2, p5\nout a1";
    checkVoices({local + svf, body, notes(5)});
    checkVoices({"gkCount init 0\n" + global + svf, body, notes(5)}, false);
    // a new definition changes what playing instruments do from their next note on
    Program program{"gkCount init 0\n" + local + svf, body, notes(3)};
    program.step = [&](CSOUND *cs, int block) {
        if (block != 6) return;
        EXPECT_EQ(0, csoundCompileOrc(cs, global.c_str(), 0));
        csoundEventString(cs, notes(3).c_str(), 0);
    };
    checkVoices(program);
}

TEST(JitVoices, UdoDefinedAgainWhileNotesPlay) {
    std::string second = svf;
    second.replace(second.find("0.3 then"), 8, "0.1 then");
    second.replace(second.find("kq*kband"), 8, "kq*klow");
    Program program{svf, voiceBody, notes(3)};
    program.step = [&](CSOUND *cs, int block) {
        if (block == 5 || block == 12) {
            EXPECT_EQ(0, csoundCompileOrc(cs, second.c_str(), 0));
            csoundEventString(cs, notes(4, 0.001, 0.01).c_str(), 0);
        }
        if (block == 20) {
            EXPECT_EQ(0, csoundCompileOrc(cs, (second + "instr 1\n" + voiceBody +
                                               " * 0.5\nendin\n").c_str(), 0));
            csoundEventString(cs, notes(4, 0.001, 0.01).c_str(), 0);
        }
    };
    checkVoices(program);
}

TEST(JitVoices, UdoDefinedAgainByReference) {
    // The new one writes its input, which the next note has to read.
    Program program{"gk1 init 0\n" + std::string(svf) + "opcode Mut,k,k\n kx xin\n kx = kx + 0.01\n xout kx\nendop\n",
                    "k0 = gk1\na1 oscili 0.5, 330\na1 Test a1 * k0, 0.2, 0.4\nk1 Mut gk1\nout a1 + k0 + k1", notes(3)};
    program.step = [](CSOUND *cs, int block) {
        if (block != 6) return;
        EXPECT_EQ(0, csoundCompileOrc(cs, "opcode Mut(kx:k):k\n kx = kx + 0.01\n xout kx\nendop\n", 0));
        csoundEventString(cs, notes(3).c_str(), 0);
    };
    checkVoices(program);
}

TEST(JitVoices, UdoDefinedTwiceInOneOrchestra) {
    // notes take the second definition, which the steps were not made for
    Program program{std::string("opcode Test,a,akk\n ain,kf,kq xin\n xout ain\nendop\ninstr 1\n") +
                    voiceBody + "\nendin\n" + svf, "", notes(4)};
    program.bare = true;
    checkVoices(program, false);
}

TEST(JitVoices, SomeStopFailOrJump) {
    // a failing opcode ends its own note
    checkVoices({svf, "kcount init 0\nkcount += 1\n"
                      "k1 lfo 0.1, (kcount == 6 && p4 == 37 ? log(-1) : 5)\n"
                      "a1 oscili 0.5, 330 + p4\na1 Test a1, 0.2 + k1, p5\nout a1", notes(5)});
    // ... also between two calls, and after them
    checkVoices({svf, "kcount init 0\nkcount += 1\na1 oscili 0.5, 330 + p4\na1 Test a1, 0.2, p5\n"
                      "k1 lfo 0.1, (kcount == 6 && p4 == 37 ? log(-1) : 5)\n"
                      "a1 Test a1, 0.2 + k1, p5\n"
                      "k2 lfo 0.1, (kcount == 8 && p4 == 74 ? log(-1) : 5)\nout a1 * (1 + k2)",
                 notes(5)});
    // notes that other instruments turn off, with and without a release
    const std::string off = std::string(svf) + "instr 2\nturnoff2 1, 1, p4\nturnoff\nendin\n";
    checkVoices({off, "k1 linsegr 1, 0.1, 1, 0.01, 0\na1 oscili k1, 330 + p4\n"
                      "a1 Test a1, 0.2, p5\nout a1",
                 notes(5) + "i2 0.01 0.1 1\ni2 0.02 0.1 0\n"});
    checkVoices({svf, "kcount init 0\nkcount += 1\na1 oscili 0.5, 330 + p4\na1 Test a1, 0.2, p5\n"
                      "out a1\nif kcount == 7 && p4 == 37 then\n turnoff\nendif", notes(5)}, false);
}

TEST(JitVoices, HeldAndTiedNotes) {
    checkVoices({svf, "tigoto skip\nskip:\na1 oscili 0.5, 330 + p4\na1 Test a1, 0.2, p5\nout a1",
                 "i1.1 0 -0.01 10 0.1\ni1.2 0 -0.01 20 0.2\ni1.3 0 0.04 30 0.3\n"
                 "i1.1 0.01 0.02 40 0.4\ni-1.2 0.02 0\n"});
}

// Overloads from a plugin or host can do anything, whatever their names.
TEST(JitVoices, PluginOverloadsRunOneNoteAtATime) {
    struct Probe { OPDS h; cs_float *result, *in; };
    struct Sink { OPDS h; cs_float *in; };
    const SUBR probe = [](CSOUND *, void *op) -> int32_t {
        auto *p = static_cast<Probe *>(op);
        *p->result = p->h.insdshead->spout[0] + *p->in; // what earlier notes put out
        return OK;
    };
    for (int flags : {0, IR, IW, OBJW, VIEWW}) {
        SCOPED_TRACE(flags);
        Program program{svf, "k1 limit p5\na1 oscili 0.5 + k1, 330 + p4\n"
                             "a1 Test a1, 0.2, p5\nout a1", notes(5)};
        program.before = [&](CSOUND *cs) {
            EXPECT_EQ(0, csoundAppendOpcode(cs, "limit.probe", sizeof(Probe), flags, "k", "k",
                                            nullptr, probe, nullptr));
        };
        checkVoices(program, false);
    }
    // one named like an output opcode, after the call
    Program output{svf, "a1 oscili 0.5 + p5, 330 + p4\nk1 limit p5, 0, 1\na1 Test a1, 0.2, p5\n"
                        "outx k1, \"sink\"\nout a1", notes(5)};
    output.before = [&](CSOUND *cs) {
        EXPECT_EQ(0, csoundAppendOpcode(cs, "outx.sink", sizeof(Sink) + sizeof(void *), 0, "",
                                        "kS", nullptr, [](CSOUND *, void *) -> int32_t { return OK; },
                                        nullptr));
    };
    checkVoices(output, false);
    // the built-in opcodes of those names are still trusted
    Program same = output;
    same.body = "a1 oscili 0.5 + p5, 330 + p4\nk1 limit p5, 0, 1\na1 Test a1, k1, p5\nout a1";
    checkVoices(same);
}

// All that the instrument needs is Csound's own, in each form it can take.
TEST(JitVoices, BuiltInOpcodesAroundTheCall) {
    for (const char *body : {
             "a1 oscili 0.5, 330 + p4\na1 Test a1, 0.2, p5\nout a1",
             "a1 vco2 0.5, 330 + p4\nk1 limit p5, 0, 0.5\na1 Test a1, k1, p5\nouts a1, a1",
             "a1 oscili 0.5, 330 + p4\nk1 madsr 0.01, 0.01, 0.5, 0.01\na2 = a1 * k1 + a1\n"
             "a2 limit a2, -0.4, 0.4\na1 Test a2, 0.2, p5\nk2 rms a1\noutch 1, a1 * k2",
             "a1 oscili 0.5, 330 + p4\nk1 = floor(p5 * 9) % 3 + ceil(p5) + round(p4)\n"
             "k1 = 0.1 + frac(k1 * 0.3) ^ 2 + int(p5) + taninv2(p5, 9)\n"
             "a1 Test a1, k1, p5\nout a1",
             "a1 oscili 0.5, 330 + p4\na1 moogladder a1, 2000, 0.4\na1 butterlp a1, 3000\n"
             "a1 Test a1, 0.2, p5\na1, a2 pan2 a1, 0.3\nouts a1, a2"}) {
        SCOPED_TRACE(body);
        Program program{svf, body, notes(5)};
        program.channels = 2;
        checkVoices(program);
    }
    // the optimizer puts one opcode in that is never registered
    Program fused{svf, "a1 oscili 0.5, 330 + p4\nk1 line 0.1, 0.1, 0.4\na2 = (a1 * k1 + a1) * 0.5\n"
                       "a1 Test a2, 0.2, p5\nout a1", notes(5), "--optimize-audio-mul-add"};
    checkVoices(fused);
    Engine cs = engine(JIT_ON, fused.options);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), (fused.udo + "instr 1\n" + fused.body +
                                             "\nendin\n").c_str(), 0));
    int found = 0;
    for (OPTXT *op = findTemplate(cs.get(), "1")->nxtop; op; op = op->nxtop)
        found += op->t.oentry == &audio_mul_add_entry;
    EXPECT_EQ(1, found);
}

TEST(JitVoices, CallsInBranchesRunOnTheirOwn) {
    checkVoices({svf, "a1 oscili 0.5, 330 + p4\nif p4 > 50 then\n a1 Test a1, 0.2, p5\nendif\n"
                      "out a1", notes(5)}, false);
    checkVoices({svf, "a1 oscili 0.5, 330 + p4\nif p4 > 50 then\n a1 Test a1, 0.2, p5\nendif\n"
                      "a1 Test a1, 0.1, p5\nout a1", notes(5)});
}

TEST(JitVoices, UdosThatNeedOneVoiceAtATime) {
    const std::string start = "opcode Test,a,akk\n setksmps 1\n ain,kf,kq xin\n ks init 0\n"
                              " ks = ks * 0.5 + k(ain) * kf\n";
    const std::string end = " xout a(ks)\nendop\n";
    for (std::string body : {" kn = 0\n while kn < 3 do\n ks = ks * 0.9\n kn += 1\n od\n",
                             " ks tonek ks, 900\n", " gkOut = ks\n", " ks = ks * gkOut\n",
                             " kv[] init 2\n kv[1] = ks\n ks = kv[0] + kv[1] * 0.5\n"}) {
        SCOPED_TRACE(body);
        checkVoices({"gkOut init 0.7\n" + start + body + end, voiceBody, notes(5)}, false);
    }
}

TEST(JitVoices, MoreValuesThanThereAreRegisters) {
    for (int count : {3, 8, 14, 40}) {
        SCOPED_TRACE(count);
        std::ostringstream udo;
        udo << "opcode Test,a,akk\n setksmps 1\n ain,kf,kq xin\n kin = k(ain)\n ksum = 0\n";
        for (int i = 0; i < count; ++i) udo << " ks" << i << " init 0." << i + 1 << "\n";
        for (int i = 0; i < count; ++i)
            udo << " ks" << i << " = ks" << i << " * 0.9" << i << " + ks" << (i + 1) % count
                << " * kf - kin * 0.0" << i + 1 << "\n if ks" << i << " > kq then\n  ks" << i
                << " = -0.1" << i << "\n endif\n ksum = ksum + ks" << i << "\n";
        udo << " if kin > kf then\n  ksum = tan(ksum) / kin\n endif\n ksum = ksum / (kin + ks0)\n";
        udo << " xout a(ksum * 0.1)\nendop\n";
        Program program{udo.str(), voiceBody, notes(15)};
        program.blocks = 10;
        checkVoices(program);
    }
}

TEST(JitVoices, ManyAudioArguments) {
    std::string in, out, udo;
    for (int i = 1; i <= 9; ++i) {
        in += (i > 1 ? ",a" : "a") + std::to_string(i);
        out += (i > 1 ? ", ao" : "ao") + std::to_string(i);
        udo += " ao" + std::to_string(i) + " = a" + std::to_string(i) + " * 0." +
               std::to_string(i) + " + a" + std::to_string(i % 9 + 1) + "\n";
    }
    std::string body = "a1 oscili 0.5, 330 + p4\n";
    for (int i = 2; i <= 9; ++i) body += "a" + std::to_string(i) + " = a1 * 0." + std::to_string(i) + "\n";
    checkVoices({"opcode Test,aaaaaaaaa,aaaaaaaaa\n setksmps 1\n " + in + " xin\n" + udo +
                 " xout " + out + "\nendop\n",
                 body + in + " Test " + in + "\nout a1 + a3 * a9", notes(9)});
}

TEST(JitVoices, ThreadsAndResets) {
    // threads take the notes one by one
    checkVoices({svf, voiceBody, notes(2), "-j3"}, false);
    Engine cs = engine(JIT_ON);
    for (int round = 0; round < 3; ++round) {
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), (std::string("ksmps = 64\n") + svf + "instr 1\n" +
                                                 voiceBody + "\nendin\n").c_str(), 0));
        const JIT_TEMPLATE *jit = jitCode(cs.get(), "1");
        ASSERT_NE(nullptr, jit);
        EXPECT_EQ(mostTogether > 1 ? 2 : 0, jit->stepCount);
        csoundEventString(cs.get(), notes(5).c_str(), 0);
        ASSERT_EQ(0, csoundStart(cs.get()));
        for (int i = 0; i < 5; ++i) csoundPerformKsmps(cs.get());
        csoundReset(cs.get());
        csoundSetOption(cs.get(), "-n");
        csoundSetOption(cs.get(), "--enable-jit");
    }
}

// Running notes together costs more than it saves if there is little to do in a block.
TEST(JitVoices, OnlyWithEnoughWork) {
    if (mostTogether == 1) GTEST_SKIP() << "notes run one at a time here";
    const std::string tiny = "opcode Test,a,akk\n setksmps 1\n ain,kf,kq xin\n"
                              " xout ain * 0.5\nendop\n";
    struct Case { std::string udo; int ksmps; bool steps; };
    for (const Case &c : {Case{tiny, 1, false}, Case{tiny, 2, false}, Case{tiny, 32, false},
                          Case{svf, 1, false}, Case{svf, 2, false}, Case{svf, 64, true}})
        for (bool always : {false, true}) {
            SCOPED_TRACE(std::to_string(c.ksmps) + (c.udo == tiny ? ", tiny" : ", svf"));
            Engine cs = engine(JIT_ON);
            static_cast<JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"))->alwaysTogether = always;
            ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("sr = 48000\nksmps = " + std::to_string(c.ksmps) +
                "\n0dbfs = 1\n" + c.udo + "instr 1\n a1 oscili 0.5, 330\n a1 Test a1, 0.2, 0.4\n"
                " out a1\nendin\n").c_str(), 0));
            ASSERT_EQ(0, csoundStart(cs.get()));
            ASSERT_NE(nullptr, jitCode(cs.get(), "1"));
            EXPECT_EQ(c.steps || always, jitCode(cs.get(), "1")->stepCount > 0);
        }
}

// What --verbose=0x200 says at the end about notes that ran together.
std::vector<std::string> countLines(const std::string &orchestra, const std::string &score,
                                    int blocks, const std::string &options = "",
                                    const Step &step = nullptr) {
    Engine cs = engine(JIT_ON, "--verbose=0x200 " + options);
    EXPECT_EQ(0, csoundCompileOrc(cs.get(), ("sr = 48000\nksmps = 64\nnchnls = 1\n0dbfs = 1\n" +
                                             orchestra).c_str(), 0)) << messages(cs.get());
    csoundEventString(cs.get(), score.c_str(), 0);
    EXPECT_EQ(0, csoundStart(cs.get()));
    for (int i = 0; i < blocks; ++i) {
        if (step) step(cs.get(), i);
        csoundPerformKsmps(cs.get());
    }
    messages(cs.get());
    csoundReset(cs.get()); // which ends the performance
    std::istringstream log(messages(cs.get()));
    std::vector<std::string> lines;
    for (std::string line; std::getline(log, line);)
        if (line.rfind("JIT ", 0) == 0) lines.push_back(line.substr(4));
    return lines;
}
using Lines = std::vector<std::string>;
std::string instrument(const std::string &body, int number = 1) {
    return "instr " + std::to_string(number) + "\n" + body + "\nendin\n";
}
const std::string countedBody = "a1 oscili 0.5, 330 + p4\na1 Test a1, 0.2, 0.4\nout a1";

TEST(JitCounts, WidthsAndSingleNotes) {
    if (mostTogether == 1) GTEST_SKIP() << "notes run one at a time here";
    const std::string orchestra = svf + instrument(countedBody);
    EXPECT_EQ((Lines{"count instr 1: 150 note blocks, 150 together",
                     mostTogether == 8
                         ? "count instr 1: UDO calls run by 8: 80, by 4: 40, by 2: 20, alone: 10"
                         : "count instr 1: UDO calls run by 8: 0, by 4: 120, by 2: 20, alone: 10"}),
              countLines(orchestra, notes(15, 0, 1), 10));
    EXPECT_EQ((Lines{"count instr 1: 10 note blocks, 0 together",
                     "count instr 1: 10 alone, there was no other note"}),
              countLines(orchestra, notes(1, 0, 1), 10));
    // 64 at a time, and one that is left over
    EXPECT_EQ((Lines{"count instr 1: 650 note blocks, 640 together",
                     mostTogether == 8
                         ? "count instr 1: UDO calls run by 8: 640, by 4: 0, by 2: 0, alone: 0"
                         : "count instr 1: UDO calls run by 8: 0, by 4: 640, by 2: 0, alone: 0",
                     "count instr 1: 10 alone, there was no other note",
                     "count instr 1: 10 of those were next to another note"}),
              countLines(orchestra, notes(65, 0, 1), 10));
    // a note that starts inside a block runs its own call then
    EXPECT_EQ((Lines{"count instr 1: 29 note blocks, 28 together",
                     "count instr 1: UDO calls run by 8: 0, by 4: 0, by 2: 26, alone: 2",
                     "count instr 1: 1 alone, there was no other note"}),
              countLines(orchestra, "i1 0 1 0\ni1 0.0017 1 0\n", 15, "--sample-accurate"));
}

TEST(JitCounts, WhyNotesRunAlone) {
    if (mostTogether == 1) GTEST_SKIP() << "notes run one at a time here";
    const std::string calls = "opcode Slow,a,a\n setksmps 1\n ain xin\n kx tonek k(ain), 900\n"
                              " ky portk kx, 0.1\n kx tonek ky, 9\n xout a(kx + ky)\nendop\n"
                              "opcode Block,a,a\n ain xin\n xout ain * 0.5\nendop\n"
                              "opcode Gives,ak,a\n setksmps 1\n ain xin\n xout ain * 0.5, gk1\nendop\n";
    auto why = [&](const std::string &body) {
        const Lines lines = countLines("gk1 init 0\n" + calls + svf + instrument(body), notes(3, 0, 1), 4);
        EXPECT_EQ(4u, lines.size());
        EXPECT_EQ("count instr 1: 12 note blocks, 0 together", lines.at(0));
        EXPECT_EQ("count instr 1: 12 alone, it cannot run with others", lines.at(1));
        EXPECT_EQ("count instr 1: 12 of those were next to another note", lines.at(2));
        return lines.size() > 3 ? lines[3].substr(sizeof("count instr 1:")) : "";
    };
    EXPECT_EQ("it calls no UDO", why("out oscili(0.1, 330)"));
    EXPECT_EQ("Slow cannot be shared (it calls tonek, portk)",
              why("a1 oscili 0.1, 330\nout Slow(a1)"));
    EXPECT_EQ("Block cannot be shared (it has no setksmps 1)",
              why("a1 oscili 0.1, 330\nout Block(a1)"));
    EXPECT_EQ("Gives cannot be shared (its xin or xout has a global)",
              why("a1 oscili 0.1, 330\na1, k1 Gives a1\nout a1 * k1"));
    EXPECT_EQ("Test is in a branch",
              why("a1 oscili 0.1, 330\nif p4 > 5 then\n a1 Test a1, 0.2, 0.4\nendif\nout a1"));
    EXPECT_EQ("these can reach outside the note: chnget.k, tablew.aa",
              why("a1 oscili 0.1, 330\nk1 chnget \"x\"\nk2 chnget \"y\"\ngi1 ftgen 1, 0, 64, 10, 1\n"
                  "tablew a1, a1, 1\na1 Test a1, 0.2, 0.4\nout a1"));
    EXPECT_EQ("its calls come after output or a global that it writes",
              why("a1 oscili 0.1, 330\ngk1 = 1\na1 Test a1, 0.2, 0.4\nout a1"));
    EXPECT_EQ("it has no code for whole blocks",
              why("setksmps 1\na1 oscili 0.1, 330\na1 Test a1, 0.2, 0.4\nout a1"));
}

TEST(JitCounts, RedefinitionsThreadsAndResets) {
    if (mostTogether == 1) GTEST_SKIP() << "notes run one at a time here";
    const std::string orchestra = svf + instrument(countedBody);
    const std::string slow = "opcode Test,a,akk\n setksmps 1\n ain,kf,kq xin\n"
                             " kx randh kf, 100\n xout ain * a(kx)\nendop\n";
    // new notes get the new UDO, which cannot run with others
    const Lines lines = countLines(orchestra, "i1 0 1 0\ni1 0 1 0\n", 10, "",
                                   [&](CSOUND *cs, int block) {
        if (block != 5) return;
        EXPECT_EQ(0, csoundCompileOrc(cs, slow.c_str(), 0));
        csoundEventString(cs, "i-1 0 1\ni1 0 1 0\ni1 0 1 0\n", 0);
    });
    ASSERT_FALSE(lines.empty());
    EXPECT_EQ(0u, lines[0].find("count instr 1: ")) << lines[0];
    int redefined = 0;
    for (const std::string &line : lines)
        redefined += line.find("a UDO was defined again") != std::string::npos;
    EXPECT_EQ(1, redefined) << testing::PrintToString(lines);
    // an instrument that is defined again has a count of its own
    const Lines both = countLines(orchestra, "f0 1\ni1 0 0.01 0\ni1 0 0.01 0\n", 40, "",
                                  [&](CSOUND *cs, int block) {
        if (block != 20) return;
        EXPECT_EQ(0, csoundCompileOrc(cs, instrument("out oscili(0.1, 330)").c_str(), 0));
        csoundEventString(cs, "i1 0 0.01\n", 0);
    });
    int counts = 0;
    for (const std::string &line : both) counts += line.find("note blocks") != std::string::npos;
    EXPECT_EQ(2, counts) << testing::PrintToString(both);
    EXPECT_EQ((Lines{"runs notes one at a time with -j"}),
              countLines(orchestra, notes(5, 0, 1), 10, "-j2"));
    // nothing is kept without the option, and a reset frees the rest
    Engine cs = engine(JIT_ON);
    for (int round = 0; round < 4; ++round) {
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n" + orchestra).c_str(), 0));
        const auto *state = static_cast<JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
        EXPECT_EQ(round > 1, state->counts != nullptr);
        csoundEventString(cs.get(), notes(3).c_str(), 0);
        ASSERT_EQ(0, csoundStart(cs.get()));
        for (int i = 0; i < 5; ++i) csoundPerformKsmps(cs.get());
        messages(cs.get());
        csoundReset(cs.get());
        csoundSetOption(cs.get(), "-n --enable-jit");
        if (round > 0) csoundSetOption(cs.get(), "--verbose=0x200");
    }
}

TEST(JitCounts, LongListsEndInDots) {
    if (mostTogether == 1) GTEST_SKIP() << "notes run one at a time here";
    std::string udo = "opcode Slow,a,a\n setksmps 1\n ain xin\n k1 = k(ain)\n";
    for (const char *name : {"tonek", "atonek", "resonk", "portk", "port", "lfo", "randh", "randi",
                             "rand", "samphold", "mirror", "wrap", "limit", "ntrpol", "tablei",
                             "table3", "expseg", "linseg", "line", "expon", "metro", "phasor",
                             "poscil", "oscili", "oscil3", "jitter", "timeinstk", "madsr"}) {
        const std::string n = name;
        udo += n == "timeinstk" ? " k2 timeinstk\n"
             : n == "ntrpol" ? " k2 ntrpol k1, 0.1, 0.2\n"
             : n == "madsr" ? " k2 madsr 0.1, 0.1, 0.1, 0.1\n"
             : n == "expseg" || n == "linseg" || n == "line" || n == "expon" ? " k2 " + n + " 1, 1, 2\n"
             : n == "limit" || n == "mirror" || n == "wrap" ? " k2 " + n + " k1, 0, 1\n"
             : n == "resonk" ? " k2 resonk k1, 900, 90\n"
             : n == "jitter" ? " k2 jitter 1, 1, 2\n"
             : n == "port" || n == "portk" ? " k2 " + n + " k1, 0.1\n"
             : n == "rand" || n == "phasor" || n == "metro" ? " k2 " + n + " 1\n"
             : n == "tablei" || n == "table3" ? " k2 " + n + " 1, giT\n"
             : n == "poscil" || n == "oscili" || n == "oscil3" ? " k2 " + n + " 1, 1, giT\n"
             : " k2 " + n + " k1, 9\n";
    }
    udo += " xout ain\nendop\n";
    const Lines lines = countLines("giT ftgen 0, 0, 64, 10, 1\n" + udo +
                                   instrument("a1 oscili 0.1, 330\nout Slow(a1)"), notes(2, 0, 1), 4);
    ASSERT_EQ(4u, lines.size());
    EXPECT_NE(std::string::npos, lines[3].find("(it calls tonek, atonek, resonk, portk, ")) << lines[3];
    EXPECT_EQ(", ...)", lines[3].substr(lines[3].size() - 6)) << lines[3];
}

// Code for a running engine is made before the merge, on the thread that
// compiles.
struct LateCode {
    std::string first; // compiled before the start
    // Each is one block's worth of compilations, which wait together, and then
    // a score event.
    std::vector<std::pair<std::vector<std::string>, std::string>> rounds;
    std::string options;
    bool async = true;
};
struct LateResult {
    std::vector<uint64_t> samples;
    uint64_t adopted = 0;
};
LateResult runLate(int mode, const LateCode &late) {
    LateResult result;
    Engine cs = engine(mode, late.options);
    const auto *state = static_cast<const JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
    EXPECT_EQ(0, csoundCompileOrc(cs.get(), ("sr = 48000\nksmps = 16\nnchnls = 1\n0dbfs = 1\n" +
                                             late.first).c_str(), 0));
    EXPECT_EQ(0, csoundStart(cs.get()));
    for (const auto &round : late.rounds) {
        for (const std::string &orc : round.first) {
            const uint64_t before = state->templates;
            EXPECT_EQ(0, csoundCompileOrc(cs.get(), orc.c_str(), late.async));
            // None of it can be seen until then.
            if (late.async) {
                EXPECT_EQ(before, state->templates);
            }
        }
        csoundEventString(cs.get(), round.second.c_str(), 1);
        for (int i = 0; i < 8; ++i) {
            EXPECT_EQ(0, csoundPerformKsmps(cs.get()));
            for (int j = 0; j < 16; ++j) result.samples.push_back(bits(csoundGetSpout(cs.get())[j]));
        }
        EXPECT_EQ(nullptr, state->ahead);
    }
    result.adopted = state->adopted;
    return result;
}

const char *const everyArgument = R"(
struct LatePair one:k, two:k
gkNew init 0.25
giNew init 3
opcode lateScale(kin, ifactor:i):(k)
  kout = kin * ifactor
  xout kout
endop
opcode lateInit,i,i
  ix xin
  iy = ix * 0.5 + 1
  xout iy
endop
opcode lateFilter,a,ak
  setksmps 1
  ain, kg xin
  aout init 0
  aout = aout + kg * (ain - aout)
  xout aout
endop
instr 20
  pset 0, 0, 0, 0.5, 0.125
  ifive = p5
  iinit lateInit p4
  kloc init 0.75
  Pair:LatePair init 0.5, 0.25
  kindex = 0
again:
  kindex += 1
  if kindex < 4 kgoto again
  klen strlenk gSlate
  a1 vco2 p4, 330
  a2 lateFilter a1 * lateScale(kloc, 0.5), gkNew
  gkOld = gkOld * 0.5 + 0.1
  out a2 * gkOld + kindex * 0.01 + klen * 0.001 + iinit * 1e-3 + Pair.two * ifive / giNew
endin
)";

// Every kind of argument and UDO, defined for the first time and again.
TEST(JitAhead, MergeUsesCodeMadeBefore) {
    LateCode late{"gkOld init 0.5\ngSlate = \"abc\"\n", {}, "", true};
    for (int i = 0; i < 3; ++i) late.rounds.push_back({{everyArgument}, "i 20 0 0.002 0.4"});
    for (bool async : {true, false})
        for (int mode : {int(JIT_ON), JIT_INLINING}) {
            late.async = async;
            const LateResult expected = runLate(JIT_OFF, late), actual = runLate(mode, late);
            EXPECT_EQ(expected.samples, actual.samples);
            EXPECT_EQ(0u, expected.adopted);
            // instr 0, three UDOs and the instrument, all of them each time
            EXPECT_EQ(15u, actual.adopted) << async << " " << mode;
            EXPECT_NE(std::vector<uint64_t>(actual.samples.size()), actual.samples);
        }
}

// Compilations that wait together: the first merge can change what the second
// was compiled against.
TEST(JitAhead, CompilesAgainWhatHasChanged) {
    const std::string caller = "instr 30\n kx init 0.25\n ky lateChange kx\n out a(ky)\nendin\n",
        perf = "opcode lateChange,k,k\n kx xin\n ky init 0\n ky += kx * 0.1\n xout ky\nendop\n",
        init = "opcode lateChange,k,k\n kx xin\n ky init 0.375\n xout ky\nendop\n",
        setksmps = "opcode lateChange,k,k\n setksmps 1\n kx xin\n ky init 0\n ky += kx * 0.1\n xout ky\nendop\n";
    const std::string event = "i 30 0 0.002";
    const std::vector<LateCode> all = {
        // what a UDO is called for
        {perf + caller, {{{init, caller}, event}, {{perf, caller}, event}, {{caller, init}, event}}, "", true},
        {init + caller, {{{perf, caller}, event}, {{setksmps, caller}, event}, {{init, caller, perf}, event}}, "", true},
        // the type of a global: the first to be merged decides
        {"", {{{"gLate@global:i init 0.5\ninstr 31\n out a(k(gLate))\nendin\n",
                "gLate@global:k init 0.25\ninstr 30\n kx = gLate + 0.125\n out a(kx)\nendin\n"}, event}}, "", true},
        // and one that both have
        {"", {{{"gkBoth init 0.5\ninstr 31\n gkBoth += 0.01\nendin\n",
                "gkBoth init 0.5\ninstr 30\n gkBoth += 0.01\n out a(gkBoth)\nendin\n"}, event}}, "", true}};
    for (const LateCode &late : all) {
        const int i = int(&late - &all[0]);
        const LateResult expected = runLate(JIT_OFF, late);
        for (int mode : {int(JIT_ON), JIT_INLINING})
            EXPECT_EQ(expected.samples, runLate(mode, late).samples) << i << " " << mode;
    }
}

TEST(JitAhead, NoticesWhatHasChanged) {
    const std::string udo = "opcode lateRate,i,i\n ix xin\n gkRate = gkRate + 0.01\n xout ix\nendop\n",
        init = "opcode lateRate,i,i\n ix xin\n xout ix + 1\nendop\n",
        caller = "instr 30\n kx init 0.25\n iy lateRate p2\n kx += iy + gkRate\n out a(kx)\nendin\n",
        global = "gkRate init 0\n";
    const LateCode same{global + udo, {{{udo, caller}, "i 30 0 0.001"}}, "", true},
        changed{global + udo, {{{init, caller}, "i 30 0 0.001"}}, "", true};
    // In each, one UDO, one instrument and two times instr 0.
    EXPECT_EQ(4u, runLate(JIT_ON, same).adopted);
    EXPECT_EQ(3u, runLate(JIT_ON, changed).adopted);
    for (const LateCode &late : {same, changed})
        for (int mode : {int(JIT_ON), JIT_INLINING})
            EXPECT_EQ(runLate(JIT_OFF, late).samples, runLate(mode, late).samples) << mode;
}

TEST(JitAhead, FreedIfNeverMerged) {
    const char *orc = "instr 40\n kx init 1\n kx += 1\n out a(kx)\nendin\n";
    Engine cs = engine(JIT_ON);
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), "0dbfs = 1\n", 0));
    ASSERT_EQ(0, csoundStart(cs.get()));
    const auto *state = static_cast<const JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
    // Fill the queue, so that it refuses the last.
    int status = 0, waiting = 0;
    while (status == 0 && waiting < 100000) {
        const JIT_AHEAD *before = state->ahead;
        status = csoundCompileOrc(cs.get(), orc, 1);
        if (status != 0) {
            EXPECT_EQ(before, state->ahead);
        }
        ++waiting;
    }
    EXPECT_NE(0, status);
    EXPECT_NE(nullptr, state->ahead);
    csoundReset(cs.get()); // with all the others still there
    EXPECT_EQ(nullptr, static_cast<const JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"))->ahead);
}

TEST(JitAhead, MessagesComeFromTheMerge) {
    Engine cs = engine(JIT_ON, "--verbose=0x200");
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), "0dbfs = 1\n", 0));
    ASSERT_EQ(0, csoundStart(cs.get()));
    messages(cs.get());
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), "instr 40\n kx init 1\n kx += 1\n out a(kx)\nendin\n", 1));
    EXPECT_EQ(std::string::npos, messages(cs.get()).find("JIT instr 40"));
    ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
    EXPECT_NE(std::string::npos, messages(cs.get()).find("JIT instr 40 compiled"));
}

#ifndef __wasm__ // no threads
// Another thread starts notes, merges and frees old definitions while the performance counts
// notes. What this is for is running it under a thread sanitizer.
TEST(JitCounts, NotesAndDefinitionsComeAndGo) {
    Engine cs = engine(JIT_INLINING, "--realtime --verbose=0x200");
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), "ksmps = 16\n0dbfs = 1\ninstr 30\n freeinactive\nendin\n", 0));
    csoundEventString(cs.get(), "f 0 1000000000\n", 0); // it gets through an hour in seconds
    ASSERT_EQ(0, csoundStart(cs.get()));
    std::atomic<bool> working{true};
    std::thread compiling([&] {
        for (int i = 0; i < 100; ++i) {
            const std::string orc = "opcode Now,k,k\n kx xin\n xout kx + " + std::to_string(i) +
                                    "\nendop\ninstr 20\n kx init 1\n kx Now kx*0.5\n out a(kx)\nendin\n";
            EXPECT_EQ(0, csoundCompileOrc(cs.get(), orc.c_str(), 1));
            for (int note = 0; note < 5; ++note) {
                csoundEventString(cs.get(), "i 20 0 0.05\ni 20 0 0.1\n", 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            csoundEventString(cs.get(), "i 30 0 0.001\n", 1);
        }
        working = false;
    });
    int ended = 0;
    while (working) {
        ended |= csoundPerformKsmps(cs.get());
        messages(cs.get());
    }
    compiling.join();
    EXPECT_EQ(0, ended);
    uint64_t alone = 0; // of the definitions that are freed again
    auto *state = static_cast<JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
    for (auto *counts = static_cast<const JIT_COUNTS *>(LOAD_LINK(state->counts)); counts;
         counts = static_cast<const JIT_COUNTS *>(LOAD_LINK(counts->next)))
        if (!LOAD_LINK(counts->instr))
            for (const uint64_t count : counts->alone) alone += count;
    EXPECT_GT(alone, 0u);
}

// Redefines a UDO and what calls it on one thread while another performs. Every
// other time, the UDO has something to do as its caller performs. No note starts
// meanwhile, as it could find a definition that is not merged yet.
TEST(JitAhead, CompilingWhilePerforming) {
    for (const char *options : {"", "--realtime"}) {
        Engine cs = engine(JIT_INLINING, options);
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), "ksmps = 16\n0dbfs = 1\ngkOld init 0.5\n", 0));
        ASSERT_EQ(0, csoundStart(cs.get()));
        const auto define = [&](int i) {
            const std::string global = "gkNew" + std::to_string(i);
            const std::string orc = global + " init 1\n"
                "opcode lateThread,i,i\n ix xin\n" + (i % 2 ? " gkOld = gkOld * 0.5\n" : "") +
                " xout ix + 1\nendop\n"
                "instr 50\n kx init 0.5\n ix lateThread p2\n kx = kx * 0.5 + " + global +
                "\n gkOld = gkOld * 0.5 + kx * ix\n out a(gkOld)\nendin\n";
            EXPECT_EQ(0, csoundCompileOrc(cs.get(), orc.c_str(), 1));
        };
        auto *state = static_cast<JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
        const auto perform = [&] { // with pauses, as with a sound card
            csoundPerformKsmps(cs.get());
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        };
        // In realtime mode another thread merges what is compiled, and then
        // starts the note. An event that comes before that is lost.
        const auto plays = [&](const char *event, cs_float level) {
            using clock = std::chrono::steady_clock;
            const auto end = clock::now() + std::chrono::seconds(20);
            for (bool waits = true; waits && clock::now() < end; perform()) {
                csoundSpinLock(&state->lock);
                waits = state->ahead != nullptr;
                csoundSpinUnLock(&state->lock);
            }
            while (clock::now() < end) {
                csoundEventString(cs.get(), event, 1);
                const auto next = clock::now() + std::chrono::milliseconds(100);
                while (clock::now() < next) {
                    perform();
                    if (csoundGetSpout(cs.get())[0] > level) return true;
                }
            }
            return false;
        };
        define(0);
        // It settles at x = 0.5 * x + 2.
        ASSERT_TRUE(plays("i 50.1 0 -1", 3)) << options;
        std::atomic<bool> working{true};
        std::thread compiling([&] {
            for (int i = 1; i <= 60; ++i) define(i);
            working = false;
        });
        while (working) perform();
        compiling.join();
        // Another on top of that
        EXPECT_TRUE(plays("i 50.2 0 -1", 5)) << options;
        EXPECT_GT(state->adopted, 0u) << options;
        messages(cs.get());
    }
}

// Merges, all through the time that a long instrument compiles, change whether the UDO
// performs that it calls. This is for ThreadSanitizer.
TEST(JitAhead, MergingWhileCompilingCalls) {
    using clock = std::chrono::steady_clock;
    Engine cs = engine(JIT_ON);
    const auto define = [&](bool performs) {
        return csoundCompileOrc(cs.get(), performs
            ? "opcode lateRate,i,i\n ix xin\n gkRate = gkRate + 1\n xout ix\nendop\n"
            : "opcode lateRate,i,i\n ix xin\n xout ix + 1\nendop\n", 1);
    };
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), "ksmps = 16\n0dbfs = 1\ngkRate init 0\n", 0));
    ASSERT_EQ(0, define(true));
    ASSERT_EQ(0, csoundStart(cs.get()));
    csoundPerformKsmps(cs.get());
    std::string orc = "instr 30\n kx init 0.25\n";
    for (int i = 0; i < 300; ++i) orc += " iy lateRate p2\n kx += iy\n";
    orc += " out a(kx)\nendin\n";
    const auto compile = [&] { EXPECT_EQ(0, csoundCompileOrc(cs.get(), orc.c_str(), 1)); };
    const auto start = clock::now();
    compile();
    const auto length = clock::now() - start;
    csoundPerformKsmps(cs.get());
    const int tries = 60;
    for (int i = 0; i < tries; ++i) {
        ASSERT_EQ(0, define(i % 2));
        std::thread compiling(compile);
        std::this_thread::sleep_for(length * i / tries);
        csoundPerformKsmps(cs.get()); // merges the definition, if not more
        compiling.join();
        csoundPerformKsmps(cs.get());
    }
    EXPECT_GT(static_cast<JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"))->adopted, 0u);
}
#endif

// A merge can change whether the calls of a UDO perform, also in an instrument that was
// compiled before. Notes that play keep the opcodes they have linked, and new ones get
// others, so the code for the first is not for the second.
TEST(JitRates, UdoDefinedAgainWithAnotherRate) {
    const std::string init = "opcode Rate,0,i\n ix xin\n gkSum init ix\nendop\n",
        perf = "opcode Rate,0,i\n ix xin\n gkSum = gkSum*0.9 + ix\nendop\n",
        loop = "opcode Rate,0,i\n setksmps 1\n ix xin\n gkSum = gkSum*0.99 + ix\nendop\n";
    const std::string wrap = "opcode Wrap,0,i\n ix xin\n Rate ix + 0.1\nendop\n";
    for (const char *call : {"Rate", "Wrap"}) {
        const std::string body = std::string("k1 line p4, 0.1, 0.3\n") + call + " p4\nk1 = k1*0.5 + gkSum\n" +
                                 call + " p4*0.5\nout a(k1 + gkSum*0.25)";
        for (const auto &bodies : {std::vector<std::string>{init, perf, init, loop, init, perf},
                                   {perf, init, perf, init, loop, perf}, {loop, init, init, perf, loop, init}}) {
            SCOPED_TRACE(std::string(call) + bodies[0]);
            Program program{"gkSum init 0\n" + bodies[0] + wrap + "instr 2\n Rate p4\n out a(gkSum)\nendin\n",
                            body, "i1.1 0 -1 0.1\ni1.2 0 0.03 0.2\n"};
            program.ksmps = 16;
            program.blocks = 120;
            program.step = [&](CSOUND *cs, int block) {
                if (block == 0 || block % 20 != 0) return;
                const int round = block / 20;
                // as part of this compilation, and with one that says more
                const std::string more = round % 2 ? "" : "instr 2\nRate p4\nout a(gkSum)\nendin\n";
                EXPECT_EQ(0, csoundCompileOrc(cs, (bodies[round % 6] + more).c_str(), round % 3 == 0));
                const std::string held = "i1." + std::to_string(round + 2);
                csoundEventString(cs, (held + " 0 -1 0.3\ni1 0 0.004 0.15\ni2 0.001 0.003 0.2\n").c_str(), 0);
                if (round == 4) csoundEventString(cs, "i-1.1 0 0\n", 0);
            };
            const auto expected = render(program, JIT_OFF);
            EXPECT_TRUE(notSilent(expected));
            for (int mode : {int(JIT_ON), JIT_INLINING}) {
                SCOPED_TRACE(mode);
                expectSame(expected, render(program, mode));
            }
        }
    }
}

// The opcode that reads the argument then performs as well, or no longer does.
TEST(JitRates, ArgumentsReadFromArrays) {
    const std::string init = "opcode Rate,0,k\n kx xin\n ix = i(kx)\n gkSum init ix\nendop\n",
        perf = "opcode Rate,0,k\n kx xin\n gkSum = gkSum*0.9 + kx\nendop\n",
        caller = "instr 1\nkAll[] init 3\nkAll[1] = p4\nkAll[1] = kAll[1]*0.5 + gkSum*0.1\n"
                 "Rate kAll[1]\nout a(kAll[1] + gkSum)\nendin\n";
    for (bool first : {false, true}) {
        Program program{"gkSum init 0\n" + (first ? perf : init) + caller, "", "i1.1 0 -1 0.1\ni1.9 0 0.1 0.2\n"};
        program.bare = true;
        program.ksmps = 16;
        program.blocks = 80;
        program.step = [&](CSOUND *cs, int block) {
            if (block == 0 || block % 10 != 0) return;
            const int round = block / 10;
            const std::string udo = (round % 2 == 0) == first ? perf : init;
            EXPECT_EQ(0, csoundCompileOrc(cs, (udo + (round % 4 == 3 ? caller : "")).c_str(), round % 3 == 0))
                << messages(cs);
            csoundEventString(cs, ("i1." + std::to_string(round + 1) + " 0 -1 0.3\ni1 0 0.002 0.15\n").c_str(), 0);
        };
        const auto expected = render(program, JIT_OFF);
        EXPECT_TRUE(notSilent(expected));
        for (int mode : {int(JIT_ON), JIT_INLINING}) expectSame(expected, render(program, mode));
    }
}

TEST(JitRates, NotesOnlyRunTheCodeForTheirOwnOpcodes) {
    const std::string perf = "opcode Rate,0,i\n ix xin\n gkSum = gkSum*0.5 + ix\nendop\n",
        caller = "instr 1\nk1 init 0.5\nRate 1\nout a(k1*0.5)\nendin\n";
    for (int mode : {int(JIT_ON), JIT_INLINING}) {
        Engine cs = engine(mode);
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("gkSum init 0\nopcode Rate,0,i\n ix xin\n"
                                                 " gkSum init ix\nendop\n" + caller).c_str(), 0));
        ASSERT_EQ(0, csoundStart(cs.get()));
        const auto start = [&](const char *event) {
            csoundEventString(cs.get(), event, 0);
            EXPECT_EQ(0, csoundPerformKsmps(cs.get()));
            const INSDS *ip = cs->actanchor.nxtact;
            while (ip && ip->nxtact) ip = ip->nxtact;
            return ip;
        };
        const INSDS *first = start("i1.1 0 -1");
        ASSERT_NE(nullptr, first);
        JIT_TEMPLATE *code = jitCode(cs.get(), "1");
        ASSERT_NE(nullptr, code);
        EXPECT_EQ(code, jit_of_instance(first));
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), perf.c_str(), 0));
        const INSDS *second = start("i1.2 0 -1");
        ASSERT_NE(first, second);
        EXPECT_EQ(code, jitCode(cs.get(), "1"));
        EXPECT_EQ(code, jit_of_instance(first));
        EXPECT_EQ(nullptr, jit_of_instance(second)); // it performs the call
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), caller.c_str(), 0));
        const INSDS *third = start("i1.3 0 -1");
        ASSERT_NE(nullptr, jitCode(cs.get(), "1"));
        EXPECT_EQ(jitCode(cs.get(), "1"), jit_of_instance(third));
    }
}

// The remove opcode frees the instrument, and so its code.
TEST(JitInstr, RemovedInstruments) {
    for (int mode : {int(JIT_ON), JIT_INLINING}) {
        Engine cs = engine(mode);
        ASSERT_EQ(0, csoundCompileOrc(cs.get(), "0dbfs = 1\nopcode Half,a,a\n a1 xin\n xout a1*0.5\nendop\n"
                                      "instr 2\n remove 1\nendin\n", 0));
        ASSERT_EQ(0, csoundStart(cs.get()));
        const auto *state = static_cast<const JIT_STATE *>(csoundQueryGlobalVariable(cs.get(), "__jit"));
        const auto templates = [&] {
            int count = 0;
            for (const JIT_TEMPLATE *at = state->all; at; at = at->next) ++count;
            return count;
        };
        const int before = templates();
        for (int i = 0; i < 4; ++i) {
            ASSERT_EQ(0, csoundCompileOrc(cs.get(), "instr 1\n k1 init 0.5\n out Half(a(k1))\nendin\n", i % 2));
            ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
            ASSERT_NE(nullptr, jitCode(cs.get(), "1"));
            csoundEventString(cs.get(), "i1 0 0.002", 0);
            ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
            EXPECT_NEAR(0.25, csoundGetSpout(cs.get())[csoundGetKsmps(cs.get()) - 1], 1e-12);
            for (int j = 0; j < 20; ++j) csoundPerformKsmps(cs.get());
            csoundEventString(cs.get(), "i2 0 0.002", 0);
            for (int j = 0; j < 20; ++j) csoundPerformKsmps(cs.get());
            EXPECT_EQ(nullptr, findTemplate(cs.get(), "1"));
            EXPECT_EQ(before, templates());
        }
    }
}

#ifndef __wasm__ // no threads
// What another thread goes by before it starts or ends a note: each that runs together with
// others is shown for as long as that takes.
CSOUND *shownEngine;
JIT_FN shownCode;
int shownRuns, shownMost;
TEST(JitVoices, NotesAreShownAsRendered) {
    Engine cs = engine(JIT_ON, "--realtime");
    ASSERT_EQ(0, csoundCompileOrc(cs.get(), ("ksmps = 64\n0dbfs = 1\n" + std::string(svf) +
                                             "instr 1\n" + voiceBody + "\nendin\n").c_str(), 0));
    JIT_TEMPLATE *jit = jitCode(cs.get(), "1");
    ASSERT_NE(nullptr, jit);
    ASSERT_GT(jit->stepCount, 0);
    ASSERT_NE(nullptr, jit->steps[0].code.fn);
    shownEngine = cs.get();
    shownCode = jit->steps[0].code.fn;
    shownRuns = shownMost = 0;
    jit->steps[0].code.fn = [](JIT_FRAME *frame) -> int32_t {
        int shown = 0;
        for (int i = 0; i < RENDERED_NOTE_GROUP; ++i)
            shown += rendered_slot_get(rendered_group(shownEngine) + i) != nullptr;
        EXPECT_TRUE(note_in_rendered_group(shownEngine, frame->ip));
        ++shownRuns;
        shownMost = std::max(shownMost, shown);
        return shownCode(frame);
    };
    ASSERT_EQ(0, csoundStart(cs.get()));
    csoundEventString(cs.get(), "i1.1 0 -1 10 0.2\ni1.2 0 -1 20 0.3\ni1.3 0 -1 30 0.4\n", 0);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (shownMost < 3 && std::chrono::steady_clock::now() < end) {
        ASSERT_EQ(0, csoundPerformKsmps(cs.get()));
        for (int i = 0; i < RENDERED_NOTE_GROUP; ++i)
            EXPECT_EQ(nullptr, rendered_slot_get(rendered_group(cs.get()) + i));
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    EXPECT_GT(shownRuns, 0);
    EXPECT_EQ(3, shownMost);
    // One that is not ready ends the group.
    INSDS *first = cs->actanchor.nxtact, *second = first ? first->nxtact : nullptr;
    ASSERT_NE(nullptr, second);
    INSDS *voices[JIT_MAX_VOICES];
    second->init_done = 0;
    EXPECT_EQ(1, jit_voices_find(cs.get(), first, voices));
    EXPECT_FALSE(note_in_rendered_group(cs.get(), second));
    second->init_done = 1;
    EXPECT_EQ(3, jit_voices_find(cs.get(), first, voices));
    note_group_render_end(cs.get(), 3);
    EXPECT_FALSE(note_in_rendered_group(cs.get(), first));
}
#endif

class JitVoicesRandom : public testing::TestWithParam<int> {};
TEST_P(JitVoicesRandom, SameSamples) {
    int runs = 0;
    for (int i = 0; i < 50; ++i) {
        const unsigned seed = 5000 + GetParam() * 1000 + i;
        std::mt19937 random(seed);
        auto pick = [&](int n) { return static_cast<int>(random() % n); };
        const int sizes[] = {2, 7, 10, 64, 128, 33};
        Program program{randomUdo(seed, false),
                        "a1 oscili 0.7, 400 + p4\nk1 line -1, 0.05, p5\n"
                        "a1, k2 Test a1, k1\nk1 = k1 * 0.5 + k2\na2 = a1 * p5\n"
                        "a2, k3 Test a2, k1\nouts a1 + a2, a(k2 - k3)"};
        program.channels = 2;
        program.ksmps = sizes[pick(6)];
        program.blocks = 900 / program.ksmps + 1;
        program.score = notes(2 + pick(14), pick(2) * 0.0004, 0.003 + pick(20) * 0.001);
        if (pick(3) == 0) program.options = "--sample-accurate";
        SCOPED_TRACE("seed " + std::to_string(seed) + " ksmps " +
                     std::to_string(program.ksmps) + "\n" + program.udo + program.score);
        const auto expected = render(program, JIT_OFF);
        const auto actual = render(program, JIT_ON,
                                   [](CSOUND *cs) { countVoices(cs, "Test"); });
        if (testing::Test::HasFatalFailure()) return;
        runs += runsTogether() > 0;
        expectSame(expected, actual);
        if (testing::Test::HasFailure()) return;
    }
    if (mostTogether > 1) EXPECT_GE(runs, 48);
}
INSTANTIATE_TEST_SUITE_P(Seeds, JitVoicesRandom, testing::Range(1, 9));

} // namespace
#endif
