<CsTest>
description = "run of an Opcode array follows its objects when, after some blocks, another note swaps two of them or puts one in both places"

[expect]
exit = 0
output = [
  "4: 0.395 3.947",
  "swapped 5: 3.599 1.528",
  "swapped 7: 3.022 3.408",
  "swapped back 8: 3.124 3.845",
  "swapped back 9: 2.874 4.571",
  "one object 10: 2.653 3.519",
  "one object 12: 3.665 4.412",
]
output_excludes = ["PERF ERROR", "INIT ERROR", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

; each filter keeps its own state, and takes the input of the place it is in
filters@global:Opcode[] = create(opcoderef("tonek"), 2)
gSname init ""

instr 1
  block:k init 0
  block += 1
  inputs:k[] fillarray 1, 10
  a:k[] init 2
  a run filters, inputs, 2
  printks "%s%d: %.3f %.3f\n", 0, gSname, block, a[0], a[1]
endin

instr 2
  kept:Opcode = filters[0]
  filters[0] = filters[1]
  filters[1] = kept
  gSname = p4
endin

instr 3
  filters[1] = filters[0]
  gSname = p4
endin

</CsInstruments>
<CsScore>
i 1 0 0.12
i 2 0.04 0.01 "swapped "
i 2 0.07 0.01 "swapped back "
i 3 0.09 0.01 "one object "
</CsScore>
</CsoundSynthesizer>
