<CsTest>
description = "Reinit past an init-only UDO object leaves its no-op perf pass valid"

[expect]
exit = 0
output = ["Init-only objects survived reinit"]
output_excludes = ["opcode object UDO instance has ended"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 32
nchnls = 1
0dbfs = 1

giCalls init 0

opcode InitOnly(value:i):void
  giCalls += value
endop

instr 1
  one:Opcode = create(opcoderef("InitOnly"))
  run one, 1
  two:Opcode = create(opcoderef("InitOnly"))
  init two, 2
  perf two, 2

  kOnce init 0
  if kOnce == 0 then
    kOnce = 1
    reinit AGAIN
  endif
AGAIN:
  rireturn
endin

instr 2
  if giCalls != 3 then
    prints "Expected init total 3, got %g\n", giCalls
    exitnow -1
  endif
  prints "Init-only objects survived reinit\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.125
i 2 0.1875 0
e
</CsScore>
</CsoundSynthesizer>
