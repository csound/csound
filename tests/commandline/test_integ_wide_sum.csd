<CsTest>
description = "integ recovers after a sum exceeds the binary32 output range"
[expect]
exit = 0
output = ["wide sum recovered"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1

instr CheckSum
  kStep timeinstk
  kInput = kStep <= 2 ? 2e38 : kStep <= 4 ? -2e38 : kStep == 5 ? 1e30 : kStep == 6 ? 1e21 : -1e30
  aInput = kInput
  kSum integ kInput
  aSum integ aInput
  kAudio vaget 0, aSum
  if kStep == 3 && !(abs(kSum / 2e38 - 1) < 1e-6 && abs(kAudio / 2e38 - 1) < 1e-6) then
    exitnowk -1
  elseif kStep == 4 && !(kSum == 0 && kAudio == 0) then
    exitnowk -1
  elseif kStep == 7 then
    if !(abs(kSum / 1e21 - 1) < 1e-6 && abs(kAudio / 1e21 - 1) < 1e-6) then
      exitnowk -1
    endif
    printks "wide sum recovered\n", 0
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i "CheckSum" 0 .02
e
</CsScore>
</CsoundSynthesizer>
