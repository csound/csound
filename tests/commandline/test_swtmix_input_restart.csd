<CsTest>
  description = "swtmix restarts cleanly when one input stream is replaced"
  [expect]
  exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 32000
ksmps = 32
nchnls = 1
0dbfs = 1
gkBad init 0
gCounter init 0

instr 1
  a1 linseg 0.0, 0.04, 0.25, 0.06, 0.25
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  a2 = 0.75
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  wMix:swt swtmix gw1, gw2, 0.5
  aOut swtsynth wMix
  kOut downsamp aOut
  kTime timeinsts()
  if kTime >= 0.0405 && kTime < 0.0415 then
    if kOut != kOut || abs(kOut - 0.5) > 0.01 then
      gkBad = 1
    endif
  endif
endin

instr 3
  a2 step 0.75
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 9
  if i(gkBad) != 0 then
    prints "swtmix did not recover after one input restarted\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0 0.1
i 3 0.04 0.06
i 9 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
