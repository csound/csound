<CsTest>
  description = "swtmix restarts cleanly when either input stream is replaced"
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

instr 1
  a1 = 0.25
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  a2 = 0.75
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 3
  wMix:swt swtmix gw1, gw2, 0.5
  aOut swtsynth wMix
  kOut downsamp aOut
  kTime = timeinsts()
  ; gw2 restarts at 0.04 with a new value (0.25): output must settle at
  ; 0.5*0.25 + 0.5*0.25 = 0.25 right after the restart, not stay at the
  ; pre-restart value or drop out.
  if kTime >= 0.042 && kTime < 0.070 then
    if kOut != kOut || abs(kOut - 0.25) > 0.01 then
      gkBad = 1
    endif
  endif
  ; gw1 restarts at 0.07 with a new value (0.5): output must settle at
  ; 0.5*0.5 + 0.5*0.25 = 0.375.
  if kTime >= 0.072 && kTime < 0.100 then
    if kOut != kOut || abs(kOut - 0.375) > 0.01 then
      gkBad = 1
    endif
  endif
endin

instr 4
  a2 = 0.25
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 5
  a1 = 0.5
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 9
  if i(gkBad) != 0 then
    prints "swtmix did not recover after an input restarted\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.07
i 2 0 0.04
i 3 0 0.1
i 4 0.04 0.06
i 5 0.07 0.03
i 9 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
