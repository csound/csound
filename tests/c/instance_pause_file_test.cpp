#include "csound.h"
#include "gtest/gtest.h"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string read_messages(CSOUND *csound)
{
  std::string out;
  while (csoundGetMessageCnt(csound) > 0) {
    out += csoundGetFirstMessage(csound);
    csoundPopFirstMessage(csound);
  }
  return out;
}

TEST(InstancePauseFileTest, PausedNativeInstanceKeepsOpenFile)
{
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const std::string tag = std::to_string(stamp);
  const std::string dataPath = "instance_pause_file_" + tag + ".dat";
  const std::string csdPath = "instance_pause_file_" + tag + ".csd";
  std::remove(dataPath.c_str());
  {
    std::ofstream csd(csdPath);
    csd << R"(<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr=1000
ksmps=10
nchnls=1
0dbfs=1

gkFinalCycle init 0

instr Voice
  kCycle init 0
  kCycle += 1
  gkFinalCycle = kCycle
  dumpk kCycle, ")" << dataPath << R"(", 7, 0
endin

instr 1
  voice:Instr = create(Voice)
  iErr = init(voice)
  kCycle timeinstk
  if kCycle == 2 then
    pause voice, 1
  endif
  if kCycle == 4 then
    pause voice, 0
  endif
  kErr = perf(voice)
endin

instr 10
  chnset gkFinalCycle, "finalCycle"
endin
</CsInstruments>
<CsScore>
i1 0 0.1
i10 0.15 0.05
e
</CsScore>
</CsoundSynthesizer>
)";
  }

  CSOUND *csound = csoundCreate(nullptr, nullptr);
  ASSERT_NE(nullptr, csound);
  csoundCreateMessageBuffer(csound, 0);
  ASSERT_EQ(CSOUND_SUCCESS,
            csoundCompileCSD(csound, csdPath.c_str(), 0, 0));
  ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));

  for (int i = 0; i < 200; ++i) {
    if (csoundPerformKsmps(csound) != 0)
      break;
  }
  const std::string messages = read_messages(csound);
  const MYFLT finalCycle = csoundGetControlChannel(csound, "finalCycle", nullptr);
  csoundDestroy(csound);
  std::remove(csdPath.c_str());

  EXPECT_DOUBLE_EQ(8.0, static_cast<cs_double>(finalCycle)) << messages;
  EXPECT_EQ(std::string::npos, messages.find("write failure in dumpk"))
      << messages;

  std::ifstream file(dataPath);
  ASSERT_TRUE(file.is_open());
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(file, line))
    lines.push_back(line);
  std::remove(dataPath.c_str());
  ASSERT_EQ(8u, lines.size()) << messages;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::istringstream ss(lines[i]);
    cs_double value = 0.0;
    ASSERT_TRUE(static_cast<bool>(ss >> value)) << lines[i];
    EXPECT_DOUBLE_EQ(static_cast<cs_double>(i + 1), value);
  }
}

}
