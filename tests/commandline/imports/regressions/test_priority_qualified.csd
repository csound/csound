<CsTest>
description = "Module priority instruments and qualified statements bind"
expect.exit = 0
expect.output = ["QUALIFIED_VALUE=62", "QUALIFIED_VALUE=-3", "QUALIFIED_NO_INPUT",
                 "QUALIFIED_VALUE=5", "QUALIFIED_VALUE=65", "PLAIN_INSTRUMENT",
                 "PRIORITY_INSTRUMENT"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 2
0dbfs = 1

import "binding_fixture.orc" as probe
from "binding_fixture.orc" import PriorityVoice as FirstVoice
instr 1
  probe.ProbePrint 62
  iValue = -3
  probe.ProbePrint iValue
  probe.ProbePrint probe.giProbeValue - 3
  probe.ProbePrint, 65
  probe.ProbeNoInput
  schedule FirstVoice, 0, .002
  schedule probe.PlainVoice, 0, .002
endin
</CsInstruments>
<CsScore>
i 1 0 .01
e
</CsScore>
</CsoundSynthesizer>
