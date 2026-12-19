#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "gtest/gtest.h"
#include <cstring>
#include <string>
#include <vector>

namespace {
struct AllocationProbe {
    explicit AllocationProbe(CSOUND *cs)
        : csound(cs), hostData(csoundGetHostData(cs)),
          allocate(cs->Malloc), allocateCleared(cs->Calloc),
          reallocate(cs->ReAlloc)
    {
        csoundSetHostData(cs, this);
        cs->Malloc = [](CSOUND *engine, size_t bytes) {
            auto &probe = *static_cast<AllocationProbe *>(csoundGetHostData(engine));
            ++probe.count;
            return probe.allocate(engine, bytes);
        };
        cs->Calloc = [](CSOUND *engine, size_t bytes) {
            auto &probe = *static_cast<AllocationProbe *>(csoundGetHostData(engine));
            ++probe.count;
            return probe.allocateCleared(engine, bytes);
        };
        cs->ReAlloc = [](CSOUND *engine, void *old, size_t bytes) {
            auto &probe = *static_cast<AllocationProbe *>(csoundGetHostData(engine));
            ++probe.count;
            return probe.reallocate(engine, old, bytes);
        };
    }

    ~AllocationProbe()
    {
        csound->Malloc = allocate;
        csound->Calloc = allocateCleared;
        csound->ReAlloc = reallocate;
        csoundSetHostData(csound, hostData);
    }

    CSOUND *csound;
    void *hostData;
    decltype(CSOUND::Malloc) allocate;
    decltype(CSOUND::Calloc) allocateCleared;
    decltype(CSOUND::ReAlloc) reallocate;
    size_t count = 0;
};

/* strsubk's init pass sees an empty range, so the 98-character result only
   appears in performance. A buffer reserved with init(str, capacity) must
   already have room for it when capacity is at least the 99 bytes needed. */
class StringInitCapacityTests : public ::testing::Test {
protected:
    void SetUp() override
    {
        csound = csoundCreate(nullptr, nullptr);
        ASSERT_NE(nullptr, csound);
        csoundSetMessageCallback(csound,
                                 [](CSOUND *, int32_t, const char *, va_list) {});
        csoundSetOption(csound, "-n");
        csoundSetOption(csound, "-d");
    }

    void TearDown() override
    {
        if (csound != nullptr)
            csoundDestroy(csound);
    }

    void start(const std::string &initLine)
    {
        const std::string source =
            "0123456789abcdefghijklmnopqrstuvwxyz"
            "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
            "0123456789abcdefghijklmnopqrstuvwxyz";
        const std::string orchestra =
            "sr=1024\nksmps=32\nnchnls=1\n0dbfs=1\n"
            "instr 1\n" + initLine +
            "  SSource init \"" + source + "\"\n"
            "  kCycle init 0\n"
            "  kEnd init 0\n"
            "  kCycle += 1\n"
            "  if kCycle == 2 then\n"
            "    kEnd = 99\n"
            "  endif\n"
            "  SBuffer strsubk SSource, 0, kEnd\n"
            "  if kCycle == 3 then\n"
            "    chnset SBuffer, \"out\"\n"
            "  endif\n"
            "endin\n";
        ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, orchestra.c_str(), 0));
        ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
        sourceText = source;
    }

    CSOUND *csound = nullptr;
    std::string sourceText;
};

TEST_F(StringInitCapacityTests, ReservesCapacityForPerfGrowth)
{
    start("  SBuffer = init(\"\", 100)\n");
    AllocationProbe allocations(csound);
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    allocations.count = 0;
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(0u, allocations.count);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    char output[256] = {};
    csoundGetStringChannel(csound, "out", output);
    EXPECT_STREQ(sourceText.c_str(), output);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

TEST_F(StringInitCapacityTests, ExactCapacityAvoidsPerfGrowth)
{
    start("  SBuffer = init(\"\", 99)\n");
    AllocationProbe allocations(csound);
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    allocations.count = 0;
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(0u, allocations.count);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

TEST_F(StringInitCapacityTests, SmallerCapacityStillGrowsInPerf)
{
    start("  SBuffer = init(\"\", 98)\n");
    AllocationProbe allocations(csound);
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    allocations.count = 0;
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_GT(allocations.count, 0u);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

TEST_F(StringInitCapacityTests, LegacyStatementFormReservesCapacity)
{
    start("  SBuffer init \"\", 100\n");
    AllocationProbe allocations(csound);
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    allocations.count = 0;
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(0u, allocations.count);
    EXPECT_EQ(0, csoundErrCnt(csound));
}

TEST_F(StringInitCapacityTests, SelfAliasInitReservesAfterGrowth)
{
    start("  SBuffer = init(\"keep\", 50)\n"
          "  SBuffer = init(SBuffer, 100)\n");
    AllocationProbe allocations(csound);
    csoundEventString(csound, "i 1 0 10", 0);
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    allocations.count = 0;
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(0u, allocations.count);
    EXPECT_EQ(0, csoundErrCnt(csound));
}
}
