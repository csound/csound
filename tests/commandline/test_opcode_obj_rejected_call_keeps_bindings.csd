<CsTest>
description = "A rejected Opcode object call must not rebind an existing live call"

[expect]
exit = 1
stderr = ["mismatching arguments"]
output = ["mid result: 21", "final result: 49", "the next note ran"]
output_excludes = ["final result: 19", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
0dbfs = 1

shared@global:Opcode = create(opcoderef("line"))

instr 1
  result:k init -1
  cycle:k timeinstk
  if cycle == 23 then
    printks "mid result: %d\n", 0, int(result)
  endif
  result run shared, 0, 0.5, 50
  if cycle == 50 then
    printks "final result: %d\n", 0, int(result)
  endif
endin

instr 2
  other:k init shared, 0, "wrong type", 1
endin

instr 3
  prints "the next note ran\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.5
i 2 0.21 0.1
i 3 0.7 0.1
e
</CsScore>
</CsoundSynthesizer>
