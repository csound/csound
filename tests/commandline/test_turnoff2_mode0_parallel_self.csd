<CsTest>
description = "mode 0 self turnoff2 stops parallel opcode execution of the caller"
[expect]
exit = 0
output = ["parallel self turnoff2 checks passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --num-threads=2
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1

gkPostSelf init 0
gkPostSelfIval init 0
gkPostOther init 0

instr 1
  setksmps 32
  kIval init 0
  kIval = kIval + 1
  if kIval == 1 then
    turnoff2 1, 0, 0
    gkPostSelf = gkPostSelf + 1
  endif
  if kIval > 1 then
    gkPostSelfIval = gkPostSelfIval + 1
  endif
endin

instr 2
endin

instr 3
  kOnce init 0
  if kOnce == 0 then
    kOnce = 1
    turnoff2 4, 0, 0
    gkPostOther = gkPostOther + 1
  endif
endin

instr 4
endin

instr 5
  kOnce init 0
  if kOnce == 0 then
    kOnce = 1
    turnoff2 5, 0, 0
  endif
endin

instr Check
  if i(gkPostSelf) != 0 then
    prints("opcode after self turnoff2 mode 0 ran: %d\n", i(gkPostSelf))
    exitnow(1)
  endif
  if i(gkPostSelfIval) != 0 then
    prints("local interval after self turnoff2 ran: %d\n", i(gkPostSelfIval))
    exitnow(1)
  endif
  if active:i(1) != 0 then
    prints("instr 1 active count not zero: %d\n", active:i(1))
    exitnow(1)
  endif
  if active:i(5) != 0 then
    prints("instr 5 active count not zero: %d\n", active:i(5))
    exitnow(1)
  endif
  if i(gkPostOther) != 1 then
    prints("non-self turnoff2 skipped following opcode: %d\n", i(gkPostOther))
    exitnow(1)
  endif
  if active:i(2) != 1 then
    prints("instr 2 should still be active: %d\n", active:i(2))
    exitnow(1)
  endif
  prints("parallel self turnoff2 checks passed\n")
endin
</CsInstruments>
<CsScore>
i 1 0.01 0.2
i 2 0.01 0.2
i 3 0.02 0.05
i 5 0.01 0.2
i "Check" 0.1 0
e 0.15
</CsScore>
</CsoundSynthesizer>
