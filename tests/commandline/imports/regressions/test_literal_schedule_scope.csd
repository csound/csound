<CsTest>
description = "Literal scheduling in a module binds to its own instrument"
expect.exit = 0
expect.output = ["MODULE_SCHEDULE_PASS"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --run-unit-tests
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 2
0dbfs = 1

from "literal_schedule_fixture.orc" import Caller, giLocalHits
giRootHits init 0
giRootFallback init 0

instr Voice
  giRootHits += p4
endin

instr gExternal
  giRootFallback += p4
endin

instr 1
  schedule Caller, 0, .02
  schedule "Voice", 0, .002, 1
endin

instr 2
  assert giLocalHits == 15
  assert giRootHits == 3
  assert giRootFallback == 2
  prints "MODULE_SCHEDULE_PASS\n"
endin
</CsInstruments>
<CsScore>
i 1 0 .02
i "Voice" .025 .002 2
i 2 .03 .002
e
</CsScore>
</CsoundSynthesizer>
