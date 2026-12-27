<CsTest>
description = "run of an Opcode array stops when an array it has read or written for some blocks no longer has an element for each object"

[expect]
exit = 2
stderr = ["(opcode run) line 22: opcode object array argument resized since init", "(opcode run) line 38: opcode object array argument resized since init"]
output = ["input: 6 11", "output: 6 11", "the next note ran"]
output_excludes = ["kept running", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

instr 1
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  values:k[] fillarray 2, 12
  a:k[] init 2
  a run objects, 0.5, values, 10
  block:k init 0
  block += 1
  if block == 4 then
    printks "input: %g %g\n", 0, a[0], a[1]
    trim values, 1
  elseif block > 4 then
    printks "input kept running\n", 0
  endif
endin

instr 2
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  values:k[] fillarray 2, 12
  a:k[] init 2
  block:k init 0
  a run objects, 0.5, values, 10
  block += 1
  if block == 4 then
    printks "output: %g %g\n", 0, a[0], a[1]
    trim a, 1
  elseif block > 4 then
    printks "output kept running\n", 0
  endif
endin

instr 3
  prints "the next note ran\n"
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.1 0.1
i 3 0.2 0.1
</CsScore>
</CsoundSynthesizer>
