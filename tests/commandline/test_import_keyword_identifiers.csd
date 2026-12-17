<CsTest>
description = "Import syntax preserves existing identifier uses"
expect.exit = 0
expect.output = ["IMPORT_IDENTIFIERS_PASS"]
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

instr 1
  import init 5
  assert import == 5
  import = 7
  assert import == 7
  import=9
  assert import == 9
  from:i = 11
  from = 13
  assert from == 13
  prints "IMPORT_IDENTIFIERS_PASS\n"
endin
</CsInstruments>
<CsScore>
i 1 0 .01
e
</CsScore>
</CsoundSynthesizer>
