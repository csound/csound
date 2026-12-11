<CsTest>
description = "a perf-time loop rejects an i-time iteration index"

[expect]
exit = "nonzero"
stderr = ["cannot run a perf-time loop with an i-time index"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 1
nchnls = 1

// The k value makes the loop run per control period; the index cannot follow
// at init rate.
instr 1
  for kv:k, idx:i in [0 ... 2] do
  od
endin

</CsInstruments>
<CsScore>
i1 0 0.001
e
</CsScore>
</CsoundSynthesizer>
