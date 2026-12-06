<CsTest>
description = "realtime i-rate slicearray rejects a string buffer that would grow"
args = []
[expect]
exit = "nonzero"
stderr = ["slicearray: destination string buffer too small"]
output = ["Output unchanged"]
output_excludes = ["realloc"]
[profiles.wasm]
skip = "The command-line WASI runtime does not support --realtime."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-odac -+rtaudio=null -d -m4 --realtime
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1

instr 1
  SSource[] fillarray "a", "a"
  SSlice[] init 2
  prints "Output unchanged\n"
  kCycle timeinstk

  SSlice slicearray SSource, 0, 1

  if kCycle == 1 then
    SSource[0] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
</CsScore>
</CsoundSynthesizer>
