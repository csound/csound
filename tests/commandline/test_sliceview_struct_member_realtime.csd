<CsTest>
description = "a global sliceview of a struct-member array is ordered against its owner across realtime threads"
args = []
[expect]
exit = 0
output = ["sliceview struct member ok"]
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

struct Store values:k[]
gkStore@global:Store = init()

instr 1
  gkStore.values = [10, 20, 30, 40]
  gkView[] sliceview gkStore.values, 0, 2
endin

; The realtime worker may publish a note several periods after init.
; Count rendered blocks so the second block always performs the write.
instr 2
  kCycle init 0
  kCycle += 1
  if kCycle == 2 then
    gkStore.values[1] = 200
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
    if gkView[0] == 100 && gkStore.values[0] == 100 && \
       gkView[1] == 200 && gkStore.values[1] == 200 then
      printks "sliceview struct member ok\n", 0
    else
      printks "sliceview struct member FAILED\n", 0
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
