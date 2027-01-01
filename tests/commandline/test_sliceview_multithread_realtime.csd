<CsTest>
description = "a global sliceview and its source are ordered across realtime threads"
macos_smoke = true
args = []
[expect]
exit = 0
output = ["sliceview multi-instrument ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
[profiles.wasm]
skip = "The command-line WASI runtime does not support --realtime or -j."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-odac -+rtaudio=null -d -m4 --realtime -j 2
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1
0dbfs = 1

instr 1
  gkSource[] fillarray 10, 20, 30, 40
  gkView[] sliceview gkSource, 0, 2
endin

; The realtime worker may publish a note several periods after init.
; Count rendered blocks so the second block always performs the write.
instr 2
  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    gkSource[1] = 200
  endif
  if kCycle == 5 then
    turnoff
  endif
endin

instr 3
  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    gkView[0] = 100
  endif
  if kCycle == 5 then
    turnoff
  endif
endin

instr 4
  kCycle init 0
  kCycle += 1
  if kCycle == 4 then
    if gkView[0] == 100 && gkSource[0] == 100 && \
       gkView[1] == 200 && gkSource[1] == 200 then
      printks "sliceview multi-instrument ok\n", 0
    else
      printks "sliceview multi-instrument FAILED %f %f %f %f\n", 0, \
              gkView[0], gkSource[0], gkView[1], gkSource[1]
      exitnowk -1
    endif
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0 0.5
i 3 0 0.5
i 4 0 0.5
e
</CsScore>
</CsoundSynthesizer>
