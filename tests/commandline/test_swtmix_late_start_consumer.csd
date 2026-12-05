<CsTest>
description = "swtmix late-start output restarts cleanly for swtsynth"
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
gkMixBad init 0
gkAddBad init 0

instr 1
  a1 = 0.25
  a2 = 0.75
  gw1@global:swt swtanal a1, 32, 32, 1, 2, 4, 0, 0, 1
  gw2@global:swt swtanal a2, 32, 32, 1, 2, 4, 0, 0, 1
endin

instr 2
  wm:swt swtmix gw1, gw2, 0.5
  aMix swtsynth wm
  kMix downsamp aMix
  wa:swt = gw1 + gw2
  aAdd swtsynth wa
  kAdd downsamp aAdd
  if timeinsts() >= 0.02 then
    if timeinsts() < 0.03 then
      if abs(kMix - 0.5) > 0.001 then
        gkMixBad = 1
      endif
      if abs(kAdd - 0.5) > 0.001 then
        gkAddBad = 1
      endif
    endif
  endif
endin

instr 9
  if i(gkMixBad) != 0 then
    prints "swtmix late-start synthesis did not restart cleanly\n"
    exitnow(-1)
  endif
  if i(gkAddBad) != 0 then
    prints "swtmix + overload late-start synthesis did not restart cleanly\n"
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
