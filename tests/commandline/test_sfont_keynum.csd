<CsTest>
description = "SoundFont keynum generator: a zone sounds as its keynum, whatever key chose it"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsFileB filename="keynum.sf2">
UklGRkADAABzZmJrTElTVDAAAABJTkZPaWZpbAQAAAACAAEAaXNuZwgAAABFTVU4MDAwAElOQU0I
AAAAS2V5bnVtAABMSVNU6AAAAHNkdGFzbXBs3AAAAN6pmqxWrxKyzrSKt0a6Ar2+v3rCNsXyx67K
as0m0OLSntVa2Bbb0t2O4ErjBubC6H7rOu728LLzbvYq+eb7ov5eARoE1gaSCU4MCg/GEYIUPhf6
GbYcch8uIuokpidiKh4t2i+WMlI1DjjKOoY9QkD+QrpFdkgyS+5NqlBmUyJWAAAAAAAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAABMSVNUDAIAAHBkdGFwaGRymAAAAEtleW51bQAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAUGxhaW4AAAAAAAAAAAAAAAAAAAABAAAAAQAAAAAAAAAA
AAAAAABHbG9iYWwga2V5bnVtAAAAAAAAAAIAAAACAAAAAAAAAAAAAAAAAEVPUAAAAAAAAAAAAAAA
AAAAAAAA/wAAAAMAAAAAAAAAAAAAAAAAcGJhZxAAAAAAAAAAAQAAAAIAAAADAAAAcG1vZAoAAAAA
AAAAAAAAAAAAcGdlbhAAAAApAAAAKQABACkAAgAAAAAAaW5zdFgAAABLZXludW0AAAAAAAAAAAAA
AAAAAAAAUGxhaW4AAAAAAAAAAAAAAAAAAAABAEdsb2JhbCBrZXludW0AAAAAAAAAAgBFT0kAAAAA
AAAAAAAAAAAAAAAAAAQAaWJhZxQAAAAAAAAABAAAAAYAAAAHAAAACgAAAGltb2QKAAAAAAAAAAAA
AAAAAGlnZW4sAAAAKwBBfzYAAQAuAEAANQAAADYAAQA1AAAALgBAACsAQX82AAEANQAAAAAAAABz
aGRyXAAAAFJhbXAAAAAAAAAAAAAAAAAAAAAAAAAAAEAAAAAIAAAAOAAAAAAEAAA8AAAAAQBFT1MA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
</CsFileB>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1
; The embedded bank holds one looped ramp, root key 60, in three presets and
; instruments. 0 plays it from a zone with keynum 64, 1 from a plain zone, 2
; from a zone whose instrument's global zone has keynum 64. The keynum zones
; cover keys 65-127 only, so they must still be chosen by the key played.
; Key 67 on 0 and 2 must sound exactly like key 64 on 1, with every opcode.
giFont sfload "keynum.sf2"
sfpassign 0, giFont, 0
gkDone init 0
gkLoopPeak0 init 0
gkLoopPeak2 init 0

instr 1
  kCycle init 0
  aPL, aPR sfplay 100, 67, 1, 1, 0
  aQL, aQR sfplay 100, 64, 1, 1, 1
  aRL, aRR sfplay 100, 67, 1, 1, 2
  aM sfplaym 100, 67, 1, 1, 0
  aN sfplaym 100, 64, 1, 1, 1
  aO sfplaym 100, 67, 1, 1, 2
  aIL, aIR sfinstr 100, 67, 1, 1, 0, giFont
  aJL, aJR sfinstr 100, 64, 1, 1, 1, giFont
  aKL, aKR sfinstr 100, 67, 1, 1, 2, giFont
  aI sfinstrm 100, 67, 1, 1, 0, giFont
  aJ sfinstrm 100, 64, 1, 1, 1, giFont
  aK sfinstrm 100, 67, 1, 1, 2, giFont
  ; Scale the 16-bit samples to full scale for the looper comparison.
  iLoopAmp = 1 / 32768
  aLL, aLR sflooper 100, 67, iLoopAmp, 1, 0, .01, .05, .005
  aSL, aSR sflooper 100, 64, iLoopAmp, 1, 1, .01, .05, .005
  aTL, aTR sflooper 100, 67, iLoopAmp, 1, 2, .01, .05, .005
  kPlay = abs(k(aPL) - k(aQL)) + abs(k(aPR) - k(aQR)) + abs(k(aRL) - k(aQL)) + abs(k(aRR) - k(aQR))
  kMono = abs(k(aM) - k(aN)) + abs(k(aO) - k(aN))
  kInstr = abs(k(aIL) - k(aJL)) + abs(k(aIR) - k(aJR)) + abs(k(aKL) - k(aJL)) + abs(k(aKR) - k(aJR))
  kInstrM = abs(k(aI) - k(aJ)) + abs(k(aK) - k(aJ))
  kLoop = abs(k(aLL) - k(aSL)) + abs(k(aLR) - k(aSR)) + abs(k(aTL) - k(aSL)) + abs(k(aTR) - k(aSR))
  ; The ramp is never 0, so a zone that plays is never silent.
  kSound = min(abs(k(aPL)) + abs(k(aPR)), abs(k(aRL)) + abs(k(aRR)), abs(k(aM)), abs(k(aO)), abs(k(aIL)) + abs(k(aIR)), abs(k(aKL)) + abs(k(aKR)), abs(k(aI)), abs(k(aK)))
  ; The looper fades in, so it may start at 0: check its peak at the end.
  gkLoopPeak0 = max(gkLoopPeak0, abs(k(aLL)) + abs(k(aLR)))
  gkLoopPeak2 = max(gkLoopPeak2, abs(k(aTL)) + abs(k(aTR)))
  if kPlay != 0 || kMono != 0 || kInstr != 0 || kInstrM != 0 || kLoop != 0 || kSound <= 0 then
    printks "SoundFont keynum mismatch, cycle %g: %g %g %g %g %g, level %g\n", 0, kCycle, kPlay, kMono, kInstr, kInstrM, kLoop, kSound
    exitnowk -1
  endif
  if kCycle == 0 then
    gkDone += 1
  endif
  kCycle += 1
endin

instr 99
  if i(gkDone) != 1 || i(gkLoopPeak0) <= 0 || i(gkLoopPeak2) <= 0 then
    prints "SoundFont keynum: done %g, looper peaks %g %g\n", i(gkDone), i(gkLoopPeak0), i(gkLoopPeak2)
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .5
i 99 .55 .001
</CsScore>
</CsoundSynthesizer>
