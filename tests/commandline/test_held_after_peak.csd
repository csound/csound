<CsTest>
description = "Fractional held notes tie and stop independently after a peak"
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

prealloc 1, 4
giTied init 0

instr 1
  if tival() == 1 then
    giTied = p1
  endif
  if p4 == 1 then
    ihold
  endif
endin

instr Check
  if active:i(1) != p4 || giTied != p5 then
    prints("At %.2f active %d, tied %g, expected %d and %g\n", p2, active:i(1), giTied, p4, p5)
    exitnow(1)
  endif
endin
</CsInstruments>
<CsScore>
; Fill the pool, then reuse its slots.
i 1 0 0.02 0
i 1 0 0.02 0
i 1 0 0.02 0
i 1 0 0.02 0
i "Check" 0.04 0 0 0
i 1.25 0.05 0.02 1
i 1.50 0.05 -1 0
i 1.75 0.05 -1 0
i "Check" 0.09 0 3 0
i 1.25 0.10 0.04 0
i "Check" 0.12 0 3 1.25
i "Check" 0.16 0 2 1.25
i -1.50 0.18 0
i "Check" 0.20 0 1 1.25
d 1.75 0.22 0
i "Check" 0.24 0 0 1.25
e
</CsScore>
</CsoundSynthesizer>
