<CsTest>
description = "SoundFont sample headers' chPitchCorrection tunes a sample like a fineTune generator"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsFileB filename="pitch_correction.sf2">
UklGRvQDAABzZmJrTElTVDoAAABJTkZPaWZpbAQAAAACAAEAaXNuZwgAAABFTVU4MDAwAElOQU0S
AAAAUGl0Y2ggY29ycmVjdGlvbgAATElTVMQBAABzZHRhc21wbLgBAAAg0ZfSDtSF1fzWc9jq2WHb
2NxP3sbfPeG04ivkouUZ55DoB+p+6/XsbO7j71rx0fJI9L/1Nvet+CT6m/sS/Yn+AAB3Ae4CZQTc
BVMHyghBCrgLLw2mDh0QlBELE4IU+RVwF+cYXhrVG0wdwx46ILEhKCOfJBYmjScEKXsq8itpLQAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAINGX0g7UhdX81nPY6tlh29jcT97G3z3h
tOIr5KLlGeeQ6Afqfuv17Gzu4+9a8dHySPS/9Tb3rfgk+pv7Ev2J/gAAdwHuAmUE3AVTB8oIQQq4
Cy8Npg4dEJQRCxOCFPkVcBfnGF4a1RtMHcMeOiCxISgjnyQWJo0nBCl7KvIraS0AAAAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAExJU1TaAQAAcGR0YXBoZHJyAAAAQ29ycmVjdGlvbgAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAABGaW5lIHR1bmUAAAAAAAAAAAAAAAEAAAABAAAAAAAA
AAAAAAAAAEVPUAAAAAAAAAAAAAAAAAAAAAAA/wAAAAIAAAAAAAAAAAAAAAAAcGJhZwwAAAAAAAAA
AQAAAAIAAABwbW9kCgAAAAAAAAAAAAAAAABwZ2VuDAAAACkAAAApAAEAAAAAAGluc3RCAAAAQ29y
cmVjdGlvbgAAAAAAAAAAAAAAAEZpbmUgdHVuZQAAAAAAAAAAAAAAAQBFT0kAAAAAAAAAAAAAAAAA
AAAAAAIAaWJhZwwAAAAAAAAAAgAAAAUAAABpbW9kCgAAAAAAAAAAAAAAAABpZ2VuGAAAADYAAQA1
AAAANADl/zYAAQA1AAEAAAAAAHNoZHKKAAAAUmFtcCAwAAAAAAAAAAAAAAAAAAAAAAAAQAAAAAgA
AAA4AAAAAAQAADzlAAABAFJhbXAgMQAAAAAAAAAAAAAAAAAAbgAAAK4AAAB2AAAApgAAAAAEAAA8
AAAAAQBFT1MAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
</CsFileB>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1
; The embedded bank holds the same looped ramp twice. Preset and instrument 0
; play sample 0, whose header has chPitchCorrection -27 cents; preset and
; instrument 1 play sample 1, with no correction, from a zone with fineTune
; -27 cents. Every opcode must tune them alike (the correction is negative so
; that a header read as unsigned char would show too).
giFont sfload "pitch_correction.sf2"
sfpassign 0, giFont, 0
gkDone init 0

instr 1
  kCycle init 0
  ; Key 67, above the root, so the tuning sets how fast the ramp is read.
  aPL, aPR sfplay 100, 67, 1, 1, 0
  aQL, aQR sfplay 100, 67, 1, 1, 1
  aFL, aFR sfplay 100, 67, 1, 300, 0, 1
  aGL, aGR sfplay 100, 67, 1, 300, 1, 1
  aM sfplaym 100, 67, 1, 1, 0
  aN sfplaym 100, 67, 1, 1, 1
  aIL, aIR sfinstr 100, 67, 1, 1, 0, giFont
  aJL, aJR sfinstr 100, 67, 1, 1, 1, giFont
  aI sfinstrm 100, 67, 1, 1, 0, giFont
  aJ sfinstrm 100, 67, 1, 1, 1, giFont
  ; Scale the 16-bit samples to full scale for the looper comparison.
  iLoopAmp = 1 / 32768
  aLL, aLR sflooper 100, 67, iLoopAmp, 1, 0, .01, .05, .005
  aKL, aKR sflooper 100, 67, iLoopAmp, 1, 1, .01, .05, .005
  kPlay = abs(k(aPL) - k(aQL)) + abs(k(aPR) - k(aQR))
  kFreq = abs(k(aFL) - k(aGL)) + abs(k(aFR) - k(aGR))
  kMono = abs(k(aM) - k(aN))
  kInstr = abs(k(aIL) - k(aJL)) + abs(k(aIR) - k(aJR)) + abs(k(aI) - k(aJ))
  ; The sample copies start at different offsets in the bank, so their
  ; fractional positions can round differently.
  kLoop = abs(k(aLL) - k(aKL)) + abs(k(aLR) - k(aKR))
  ; The ramp is never 0, so a zone that plays is never silent.
  kSound = min(abs(k(aQL)) + abs(k(aQR)), abs(k(aN)), abs(k(aJ)))
  if kPlay != 0 || kFreq != 0 || kMono != 0 || kInstr != 0 || kLoop > 1e-6 || kSound <= 0 then
    printks "SoundFont pitch correction mismatch, cycle %g: %g %g %g %g %g, level %g\n", 0, kCycle, kPlay, kFreq, kMono, kInstr, kLoop, kSound
    exitnowk -1
  endif
  if kCycle == 0 then
    gkDone += 1
  endif
  kCycle += 1
endin

instr 99
  if i(gkDone) != 1 then
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .5
i 99 .55 .001
</CsScore>
</CsoundSynthesizer>
