<CsTest>
description = "swtmix resumes after skipped calls without exposing stale output"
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
  a1 = (timeinsts() < 0.02 ? 0.25 : 0)
  a2 = (timeinsts() < 0.02 ? 0.75 : 0)
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  if timeinsts() < 0.02 || timeinsts() >= 0.05 then
    gwm@global:swt swtmix gw1, gw2, 0.5
  endif
  aOut swtsynth gwm
  kOut downsamp aOut
  if timeinsts() >= 0.05 then
    if timeinsts() < 0.052 then
      if abs(kOut) > 0.001 then
        gkBad = 1
      endif
    endif
  endif
endin

instr 9
  if i(gkBad) != 0 then
    prints "swtmix replayed a skipped output frame after resuming\n"
    exitnow(-1)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0 0.1
i 9 0.11 0.01
e
</CsScore>
</CsoundSynthesizer>
