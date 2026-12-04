<CsTest>
  description = "swtseamix restarts cleanly when one input stream is replaced"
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
  a1 = 0.3
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  a2 = 0.9
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 3
  wMix:swt swtseamix gw1, gw2, 0, 0
  aOut swtsynth wMix
  kOut downsamp aOut
  kTime = timeinsts()
  ; gw2 restarts at 0.04 as the louder stream (0.6 vs gw1's 0.3), so the
  ; seam must follow it immediately instead of holding the old 0.9 frame
  ; or dropping out.
  if kTime >= 0.043 && kTime < 0.100 then
    if kOut != kOut || abs(kOut - 0.6) > 0.01 then
      gkBad = 1
    endif
  endif
endin

instr 4
  a2 = 0.6
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 9
  if i(gkBad) != 0 then
    prints "swtseamix did not recover after one input restarted\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0 0.04
i 3 0 0.1
i 4 0.04 0.06
i 9 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
