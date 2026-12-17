/*
 * File:   main.c
 * Author: stevenyi
 *
 * Created on June 7, 2012, 4:03 PM
 */

#include "csound.h"
#include "csound_circular_buffer.h"
#include "gtest/gtest.h"
#include <limits>

class CircularBufferTests : public ::testing::Test {
public:
    CircularBufferTests ()
    {
        csoundSetGlobalEnv ("OPCODE6DIR64", "../../");
        csound = csoundCreate (NULL,NULL);
        csoundCreateMessageBuffer (csound, 0);
        csoundSetOption (csound, "--logfile=NULL");
    }

    virtual ~CircularBufferTests ()
    {
        csoundDestroyMessageBuffer (csound);
        csoundDestroy (csound);
        csound = nullptr;
    }

    virtual void SetUp ()
    {
        rb = csoundCreateCircularBuffer (csound, 512, sizeof (cs_float32));
        ASSERT_TRUE (rb != 0);
    }

    virtual void TearDown ()
    {
        csoundDestroyCircularBuffer (csound, rb);
    }

    CSOUND* csound = nullptr;
    void* rb = nullptr;
};

TEST_F (CircularBufferTests, testReadWrite)
{
    int32_t i;
    int32_t written;

    // Write test
    for (i = 0 ; i <256; i++) {
        cs_float32 val = i;
        written = csoundWriteCircularBuffer(csound, rb, &val, 1);
        if (written != 1) {
            break;
        }
    }

    ASSERT_TRUE (written == 1);

    // Read test
    cs_float32 invals[256];
    int32_t read = csoundReadCircularBuffer(csound, rb, invals, 256);
    ASSERT_EQ (read, 256);

    for (i = 0 ; i <256; i++) {
        ASSERT_EQ (invals[i], i);
    }
}

TEST_F (CircularBufferTests, testRequestedCapacity)
{
    cs_float32 outvals[512];
    cs_float32 invals[512];
    cs_float32 val = 512.0f;

    for (int32_t i = 0; i < 512; i++) {
        outvals[i] = (cs_float32) i;
    }

    int32_t written = csoundWriteCircularBuffer(csound, rb, outvals, 512);
    ASSERT_EQ (written, 512);

    written = csoundWriteCircularBuffer(csound, rb, &val, 1);
    ASSERT_EQ (written, 0);

    int32_t read = csoundReadCircularBuffer(csound, rb, invals, 512);
    ASSERT_EQ (read, 512);

    for (int32_t i = 0; i < 512; i++) {
        ASSERT_EQ (invals[i], i);
    }

    read = csoundReadCircularBuffer(csound, rb, &val, 1);
    ASSERT_EQ (read, 0);
}

TEST_F (CircularBufferTests, RejectsInvalidDimensions)
{
    EXPECT_EQ(csoundCreateCircularBuffer(csound, 0, sizeof(cs_float32)), nullptr);
    EXPECT_EQ(csoundCreateCircularBuffer(csound, -1, sizeof(cs_float32)), nullptr);
    EXPECT_EQ(csoundCreateCircularBuffer(csound, 1, 0), nullptr);
    EXPECT_EQ(csoundCreateCircularBuffer(csound, 1, -1), nullptr);
    EXPECT_EQ(csoundCreateCircularBuffer(
                  csound, std::numeric_limits<int32_t>::max(), sizeof(cs_float32)),
              nullptr);
}

TEST_F (CircularBufferTests, RejectsNonPositiveTransferCounts)
{
    cs_float32 value = 1.0f;
    EXPECT_EQ(csoundWriteCircularBuffer(csound, rb, &value, -1), 0);
    EXPECT_EQ(csoundReadCircularBuffer(csound, rb, &value, -1), 0);
    EXPECT_EQ(csoundPeekCircularBuffer(csound, rb, &value, -1), 0);
    EXPECT_EQ(csoundCheckCircularBuffer(csound, rb, 0), 0);
    EXPECT_EQ(csoundCheckCircularBuffer(csound, rb, 1), 512);
}

TEST_F (CircularBufferTests, testReadWriteDiffSizes)
{
    int32_t i, j;

    for (i = 0 ; i <256; i++) {
        cs_float32 val = i;
        csoundWriteCircularBuffer(csound, rb, &val, 1);
    }

    cs_float32 invals[512];
    cs_float32 outvals[512];

    for (i = 256 ; i <512; i++) {
        invals[i] = i;
    }

    int32_t writeindex = 0;
    int32_t readindex = 0;

    for (i = 1 ; i < 16; i++) {
      int32_t read = csoundReadCircularBuffer(csound, rb, outvals, 17 - i);
        ASSERT_EQ (read, 17-i);
        for (j = 0; j < read; j++) {
            ASSERT_EQ (outvals[j], readindex++);
        }
        int32_t written = csoundWriteCircularBuffer(csound, rb, &(invals[writeindex]), i );
        ASSERT_EQ (written, i);
        writeindex += i;
    }
}

TEST_F (CircularBufferTests, testPeeking)
{
    int32_t i, j;

    for (i = 0 ; i <256; i++) {
        cs_float32 val = i;
        csoundWriteCircularBuffer(csound, rb, &val, 1);
    }

    cs_float32 invals[512];
    cs_float32 outvals[512];

    for (i = 256 ; i <512; i++) {
        invals[i] = i;
    }

    int32_t writeindex = 0;
    int32_t readindex = 0;

    for (i = 1 ; i < 16; i++) {
        int32_t read = csoundPeekCircularBuffer(csound, rb, outvals, 17 - i);
        ASSERT_EQ (read, 17-i);

        for (j = 0; j < read; j++) {
            ASSERT_EQ (outvals[j], readindex++);
        }

        readindex -= read;
        read = csoundReadCircularBuffer(csound, rb, outvals, 17 - i);
        ASSERT_EQ (read, 17-i);

        for (j = 0; j < read; j++) {
            ASSERT_EQ (outvals[j], readindex++);
        }

        int32_t written = csoundWriteCircularBuffer(csound, rb, &(invals[writeindex]), i );
        ASSERT_EQ (written, i);
        writeindex += i;
    }
}

#define SIZ 128
TEST_F (CircularBufferTests, testCheckSpace)
{
    int32_t i;
    cs_float32 buf[SIZ] = {};
    i = csoundWriteCircularBuffer(csound, rb, buf, SIZ);
    ASSERT_EQ(i, SIZ);
    i = csoundCheckCircularBuffer(csound, rb, 1);
    ASSERT_EQ(i, 512 - SIZ);
    i = csoundCheckCircularBuffer(csound, rb, 0);
    ASSERT_EQ(i, SIZ);    
}


TEST_F (CircularBufferTests, testWraping)
{
    int32_t i;

    for (i = 0 ; i <16; i++) {
        cs_float32 val = i;
        csoundWriteCircularBuffer(csound, rb, &val, 1);
    }

    for (i = 0 ; i < 65; i++) {
        cs_float32 val;
        int32_t read = csoundReadCircularBuffer(csound, rb, &val, 1);
        ASSERT_EQ (read, 1);
        ASSERT_EQ (val, i);
        val = i + 16;
        int32_t written = csoundWriteCircularBuffer(csound, rb, &val, 1);
        ASSERT_EQ (written, 1);
    }
}



extern "C" {
void csoundFree(CSOUND *, void *);
void *csoundCallocAligned(CSOUND *, size_t, size_t);
}

TEST_F (CircularBufferTests, testAlignedMemory) {
  cs_float *p = (cs_float *) csoundCallocAligned(csound,sizeof(cs_float)*10, 32);
  for(int32_t i = 0; i < 10; i++) {
    p[i] = (cs_float) i;
  }

  for(int32_t i = 0; i < 10; i++) {
    ASSERT_EQ(i, (int32_t) p[i]);
    }
  csoundFree(csound, p);
}
