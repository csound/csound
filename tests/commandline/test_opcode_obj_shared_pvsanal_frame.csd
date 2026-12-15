<CsTest>
description = "recreating a pvsanal Opcode object keeps the output frame shared with another object"
[expect]
exit = 0
output = ["shared pvsanal frame ok"]
output_excludes = ["INIT ERROR", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1

#include "loops/libinstanced.orc"

instr 1
  aSig = oscili(0.1, 440)
  first:Opcode = create(opcoderef("pvsanal"))
  second:Opcode = create(opcoderef("pvsanal"))
  ; Both objects initialise against the same caller-owned f-signal frame.
  fOut init first, aSig, 128, 32, 128, 1
  fOut init second, aSig, 128, 32, 128, 1
  ; Deleting and recreating the first object releases its dataspace;
  ; reclaiming that dataspace must not free or clear the frame still used
  ; by the second object.
  delete(first)
  first = create(opcoderef("pvsanal"))
  fOut perf second, aSig, 128, 32, 128, 1
  aOut = pvsynth(fOut)
  fRef pvsanal aSig, 128, 32, 128, 1
  aRef = pvsynth(fRef)
  assertSameSignal(aOut, aRef, "shared pvsanal frame")
  assertNotSilent(aOut, "shared pvsanal frame")
  prints "shared pvsanal frame ok\n"
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.05
e
</CsScore>
</CsoundSynthesizer>
