<CsTest>
description = "swtseamix late-start output restarts cleanly for swtsynth"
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
  a2 = 0.75
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  ws:swt swtseamix gw1, gw2, 0, 0
  aOut swtsynth ws
  kOut downsamp aOut
  if timeinsts() >= 0.02 then
    if timeinsts() < 0.03 then
      if kOut != kOut then
        gkBad = 1
      elseif abs(kOut - 0.75) > 0.001 then
        gkBad = 1
      endif
    endif
  endif
endin

instr 9
  if i(gkBad) != 0 then
    prints "swtseamix late-start synthesis did not restart cleanly\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.02 0.08
i 9 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
