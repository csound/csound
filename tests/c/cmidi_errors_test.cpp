/*
  cmidi_errors_test.cpp:

  The CoreMIDI module (InOut/cmidi.c) refuses to open MIDI input, with an
  error, when CoreMIDI refuses its client, its port or the one source it is
  to open: it said nothing and reported success, and Csound ran without
  MIDI. Under 'a' and 'm', a source that fails is a warning, and the others
  are open.

  The module runs on stand-in CoreMIDI functions
  (fixtures/cmidi_test_module.c).
*/

#include "gtest/gtest.h"

#include "csound.h"

#include <algorithm>
#include <iterator>
#include <string>

extern "C" {
int32_t csound_test_cmidi_open_input(CSOUND *, void **, const char *);
int32_t csound_test_cmidi_close_input(CSOUND *, void *);
extern int csound_test_cmidi_fail;
extern int csound_test_cmidi_clients;
extern int csound_test_cmidi_ports[3];
}

namespace {

enum { NOTHING, CLIENT, PORT, CONNECTION };

class CoreMidiErrorTests : public ::testing::Test {
 protected:
  CSOUND *csound {nullptr};
  void *data {nullptr};

  void SetUp() override {
    csound_test_cmidi_clients = 0;
    csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(csound, nullptr);
    csoundCreateMessageBuffer(csound, 0);
  }

  void TearDown() override {
    csound_test_cmidi_fail = NOTHING;
    if (csound != nullptr) {
      csound_test_cmidi_close_input(csound, data);
      csoundDestroyMessageBuffer(csound);
      csoundDestroy(csound);
    }
    EXPECT_EQ(csound_test_cmidi_clients, 0);
  }

  /* The buffered messages of one type, emptying the buffer. */
  std::string take(int type) {
    std::string text;
    while (csoundGetMessageCnt(csound) > 0) {
      if ((csoundGetFirstMessageAttr(csound) & CSOUNDMSG_TYPE_MASK) == type)
        text += csoundGetFirstMessage(csound);
      csoundPopFirstMessage(csound);
    }
    return text;
  }

  void refuses(int step, const char *device, const std::string &message) {
    take(CSOUNDMSG_ERROR);
    csound_test_cmidi_fail = step;
    EXPECT_NE(csound_test_cmidi_open_input(csound, &data, device), 0);
    EXPECT_EQ(data, nullptr);
    EXPECT_EQ(csound_test_cmidi_clients, 0);
    EXPECT_NE(take(CSOUNDMSG_ERROR).find(message), std::string::npos);
  }
};

TEST_F(CoreMidiErrorTests, ARefusedClientIsAnError) {
  for (const char *device : {"0", "a", "m"})
    refuses(CLIENT, device, "could not create MIDI client (error -304)");
}

TEST_F(CoreMidiErrorTests, ARefusedPortIsAnError) {
  for (const char *device : {"0", "a", "m"})
    refuses(PORT, device, "could not create input port (error -304)");
}

TEST_F(CoreMidiErrorTests, ARefusedSourceIsAnError) {
  refuses(CONNECTION, "1",
          "could not connect MIDI input device 1 (error -304)");
}

TEST_F(CoreMidiErrorTests, ARefusedSourceAmongAllIsAWarning) {
  for (const char *device : {"a", "m"}) {
    take(CSOUNDMSG_WARNING);
    std::fill(std::begin(csound_test_cmidi_ports),
              std::end(csound_test_cmidi_ports), -1);
    csound_test_cmidi_fail = CONNECTION;
    ASSERT_EQ(csound_test_cmidi_open_input(csound, &data, device), 0);
    ASSERT_NE(data, nullptr);
    EXPECT_NE(take(CSOUNDMSG_WARNING)
                  .find("could not connect MIDI input device 1 (error -304)"),
              std::string::npos);
    /* The sources before and after it are open, each with its own port. */
    EXPECT_EQ(csound_test_cmidi_ports[0], 0) << device;
    EXPECT_EQ(csound_test_cmidi_ports[1], -1) << device;
    EXPECT_EQ(csound_test_cmidi_ports[2], 2) << device;
    csound_test_cmidi_close_input(csound, data);
    data = nullptr;
  }
}

TEST_F(CoreMidiErrorTests, OpensInputWhenNothingFails) {
  EXPECT_EQ(csound_test_cmidi_open_input(csound, &data, "1"), 0);
  EXPECT_NE(data, nullptr);
  EXPECT_EQ(csound_test_cmidi_clients, 1);
  EXPECT_EQ(take(CSOUNDMSG_ERROR), "");
}

}  // namespace
