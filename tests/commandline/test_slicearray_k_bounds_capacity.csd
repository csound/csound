<CsTest>
description = "k-rate slicearray reports capacity errors instead of allocating"
[expect]
exit = "nonzero"
stderr = ["Array too small"]
output = ["Output unchanged"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 16
nchnls = 1

giSource[] init 4
giSource[0] = 1
giSource[1] = 2
giSource[2] = 3
giSource[3] = 4
gkSlice[] init 2

instr 1
  kStart init 0
  kEnd init 1
  gkSlice slicearray giSource, kStart, kEnd
  ; The next control block needs four slots, but only two were reserved.
  kStart = 0
  kEnd = 3
endin

instr 2
  if lenarray(gkSlice) == 2 then
    if gkSlice[0] == 1 && gkSlice[1] == 2 then
      printks "Output unchanged\n", 0
    endif
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .03125
i 2 .03125 .015625
e
</CsScore>
</CsoundSynthesizer>
