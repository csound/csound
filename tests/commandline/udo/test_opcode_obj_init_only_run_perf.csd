<CsTest>
description = "Init-only UDO objects keep init results through scalar and array perf passes"

[expect]
exit = 0
output = ["Init-only objects ran once each"]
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
giLeft init 0
giRight init 0

opcode InitOnly(value:i):void
  giCalls += value
endop

opcode Square(value:i):i
  xout value * value
endop

instr 1
  one:Opcode = create(opcoderef("InitOnly"))
  run one, 1

  two:Opcode = create(opcoderef("InitOnly"))
  init two, 2
  perf two, 2

  many:Opcode[] = create(opcoderef("InitOnly"), 2)
  values:i[] fillarray 3, 4
  run many, values

  squares:Opcode[] = create(opcoderef("Square"), 2)
  squareInputs:i[] fillarray 2, 3
  squareOutputs:i[] init 2
  squareOutputs run squares, squareInputs
  giLeft = squareOutputs[0]
  giRight = squareOutputs[1]
endin

instr 2
  if giCalls != 10 then
    prints "Expected init total 10, got %g\n", giCalls
    exitnow -1
  endif
  if giLeft != 4 || giRight != 9 then
    prints "Expected array outputs 4 and 9, got %g and %g\n", giLeft, giRight
    exitnow -1
  endif
  prints "Init-only objects ran once each\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.0625
i 2 0.125 0
e
</CsScore>
</CsoundSynthesizer>
