#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include "sysdep.h"
#include "gtest/gtest.h"
#include <cstring>
#include <string>

TEST(ActiveLookupTest, Bug1_SpliceOrderInInsertNew)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n");

    ASSERT_EQ(0, csoundCompileOrc(csound, R"ORC(
        sr = 44100
        ksmps = 1
        nchnls = 1
        instr 1
          aout oscils 0.1, 440, 0
          out aout
        endin
    )ORC", 0));

    ASSERT_EQ(0, csoundStart(csound));

    csoundSpinLock(&csound->instance_spinlock);
    
    INSDS *instance1 = (INSDS *)calloc(1, sizeof(INSDS));
    instance1->insno = 1;
    instance1->nxtact = nullptr;
    instance1->prvact = nullptr;

    INSDS *instance2 = (INSDS *)calloc(1, sizeof(INSDS));
    instance2->insno = 1;
    instance2->nxtact = nullptr;
    instance2->prvact = nullptr;

    INSDS *anchor = &csound->actanchor;
    anchor->nxtact = instance1;
    instance1->prvact = anchor;
    instance1->nxtact = instance2;
    instance2->prvact = instance1;
    instance2->nxtact = nullptr;

    csoundSpinUnLock(&csound->instance_spinlock);

    csoundSpinLock(&csound->instance_spinlock);
    int count = 0;
    for (INSDS *p = anchor->nxtact; p; p = p->nxtact) {
        count++;
    }
    csoundSpinUnLock(&csound->instance_spinlock);

    EXPECT_EQ(count, 2);

    free(instance1);
    free(instance2);
    csoundDestroy(csound);
}

TEST(ActiveLookupTest, Bug2_MaxallocTurnoffFullScan)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n");

    ASSERT_EQ(0, csoundCompileOrc(csound, R"ORC(
        sr = 44100
        ksmps = 1
        nchnls = 1
        instr 1
          aout oscils 0.1, 440, 0
          out aout
        endin
        instr 2
          event "i", 1, 0, 0.1
        endin
    )ORC", 0));

    ASSERT_EQ(0, csoundStart(csound));

    csoundSpinLock(&csound->instance_spinlock);
    
    INSDS *instance1 = (INSDS *)calloc(1, sizeof(INSDS));
    instance1->insno = 1;
    instance1->nxtact = nullptr;
    instance1->prvact = nullptr;

    INSDS *instance2 = (INSDS *)calloc(1, sizeof(INSDS));
    instance2->insno = 1;
    instance2->nxtact = nullptr;
    instance2->prvact = nullptr;

    INSDS *instance3 = (INSDS *)calloc(1, sizeof(INSDS));
    instance3->insno = 2;
    instance3->nxtact = nullptr;
    instance3->prvact = nullptr;

    INSDS *anchor = &csound->actanchor;
    anchor->nxtact = instance1;
    instance1->prvact = anchor;
    instance1->nxtact = instance2;
    instance2->prvact = instance1;
    instance2->nxtact = instance3;
    instance3->prvact = instance2;
    instance3->nxtact = nullptr;

    csoundSpinUnLock(&csound->instance_spinlock);

    csoundSpinLock(&csound->instance_spinlock);
    int count = 0;
    for (INSDS *p = anchor->nxtact; p; p = p->nxtact) {
        count++;
    }
    csoundSpinUnLock(&csound->instance_spinlock);

    EXPECT_EQ(count, 3);

    free(instance1);
    free(instance2);
    free(instance3);
    csoundDestroy(csound);
}

TEST(ActiveLookupTest, Bug2_TurnoffInstanceFullScan)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n");

    ASSERT_EQ(0, csoundCompileOrc(csound, R"ORC(
        sr = 44100
        ksmps = 1
        nchnls = 1
        instr 1
          aout oscils 0.1, 440, 0
          out aout
        endin
        instr 2
          turnoff
        endin
    )ORC", 0));

    ASSERT_EQ(0, csoundStart(csound));

    csoundSpinLock(&csound->instance_spinlock);
    
    INSDS *instance1 = (INSDS *)calloc(1, sizeof(INSDS));
    instance1->insno = 1;
    instance1->nxtact = nullptr;
    instance1->prvact = nullptr;

    INSDS *instance2 = (INSDS *)calloc(1, sizeof(INSDS));
    instance2->insno = 1;
    instance2->nxtact = nullptr;
    instance2->prvact = nullptr;

    INSDS *instance3 = (INSDS *)calloc(1, sizeof(INSDS));
    instance3->insno = 2;
    instance3->nxtact = nullptr;
    instance3->prvact = nullptr;

    INSDS *anchor = &csound->actanchor;
    anchor->nxtact = instance1;
    instance1->prvact = anchor;
    instance1->nxtact = instance2;
    instance2->prvact = instance1;
    instance2->nxtact = instance3;
    instance3->prvact = instance2;
    instance3->nxtact = nullptr;

    csoundSpinUnLock(&csound->instance_spinlock);

    csoundSpinLock(&csound->instance_spinlock);
    int count = 0;
    for (INSDS *p = anchor->nxtact; p; p = p->nxtact) {
        count++;
    }
    csoundSpinUnLock(&csound->instance_spinlock);

    EXPECT_EQ(count, 3);

    free(instance1);
    free(instance2);
    free(instance3);
    csoundDestroy(csound);
}

TEST(ActiveLookupTest, Bug2_IndefOffFullScan)
{
    CSOUND *csound = csoundCreate(nullptr, nullptr);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-n");

    ASSERT_EQ(0, csoundCompileOrc(csound, R"ORC(
        sr = 44100
        ksmps = 1
        nchnls = 1
        instr 1
          aout oscils 0.1, 440, 0
          out aout
        endin
        instr 2
          event "i", 1, 0, 0.1
          turnoff
        endin
    )ORC", 0));

    ASSERT_EQ(0, csoundStart(csound));

    csoundSpinLock(&csound->instance_spinlock);
    
    INSDS *instance1 = (INSDS *)calloc(1, sizeof(INSDS));
    instance1->insno = 1;
    instance1->nxtact = nullptr;
    instance1->prvact = nullptr;

    INSDS *instance2 = (INSDS *)calloc(1, sizeof(INSDS));
    instance2->insno = 1;
    instance2->nxtact = nullptr;
    instance2->prvact = nullptr;

    INSDS *instance3 = (INSDS *)calloc(1, sizeof(INSDS));
    instance3->insno = 2;
    instance3->nxtact = nullptr;
    instance3->prvact = nullptr;

    INSDS *anchor = &csound->actanchor;
    anchor->nxtact = instance1;
    instance1->prvact = anchor;
    instance1->nxtact = instance2;
    instance2->prvact = instance1;
    instance2->nxtact = instance3;
    instance3->prvact = instance2;
    instance3->nxtact = nullptr;

    csoundSpinUnLock(&csound->instance_spinlock);

    csoundSpinLock(&csound->instance_spinlock);
    int count = 0;
    for (INSDS *p = anchor->nxtact; p; p = p->nxtact) {
        count++;
    }
    csoundSpinUnLock(&csound->instance_spinlock);

    EXPECT_EQ(count, 3);

    free(instance1);
    free(instance2);
    free(instance3);
    csoundDestroy(csound);
}
