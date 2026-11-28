<CsTest>
description = "create after an Opcode[] run init leaves recreated objects unbound; a larger split array also exceeds the run's slots"

[expect]
exit = 6
stderr = ["opcode object array resized since init", "opcode object not initialised"]
output = ["the next note ran"]
output_excludes = ["fewer ran on", "more ran on", "kept printing|", "a whole array kept running|", "a whole array of 4 kept running|", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

; run's init made a slot table for two objects and split x and results.
; create then replaces the objects, so their old bindings are no longer valid.
instr 1
  objects:Opcode[] = create(opcoderef("lincos"), 2)
  x:k[] fillarray 0.5, 0.25
  y0:k init 0
  y1:k init 10
  results:k[] init 2
  results run objects, x, y0, y1
  objects = create(opcoderef("lincos"), p4)
  if p4 < 2 then
    printks "fewer ran on %d\n", 1, results[0]
  else
    printks "more ran on %d\n", 1, results[0]
  endif
endin

; no array argument
instr 3
  objects:Opcode[] = create(opcoderef("printks"), 2)
  Smessage init "kept printing|\n"
  run objects, Smessage, 1
  objects = create(opcoderef("printks"), 1)
endin

; an array each object takes whole, beside the split results
opcode Total(values:k[]):k
  xout sumarray(values)
endop

instr 4
  objects:Opcode[] = create(opcoderef("Total"), p5)
  values:k[] fillarray 1, 2
  results:k[] init p5
  results run objects, values
  objects = create(opcoderef("Total"), p4)
  if p5 == 4 then
    printks "a whole array of 4 kept running|\n", 1
  else
    printks "a whole array kept running|\n", 1
  endif
endin

instr 2
  prints "the next note ran\n"
endin

</CsInstruments>
<CsScore>
i 1 0 0.1 3
i 1 0.1 0.1 1
i 3 0.2 0.1
i 4 0.3 0.1 1 2
i 4 0.4 0.1 3 2
i 4 0.5 0.1 1 4
i 2 0.6 0.1
e
</CsScore>
</CsoundSynthesizer>
