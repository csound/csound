<CsTest>
description = "range for-in keeps genarray diagnostics when the step is not a literal constant"

[expect]
exit = "nonzero"
stderr = ["genarray: increment must be non-zero",
          "genarray: sequence length out of range"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 1
nchnls = 1

// A literal zero step is not optimised away: the array path reports it.
instr 1
  for i in [0 ... 4, 0] do
  od
endin

// A zero step supplied at run time is diagnosed by the array path too.
instr 2
  for i in [0 ... 4, p4] do
  od
endin

// A run-time step cannot be checked for sign at compile time, so a step that
// points away from the end keeps the array path's range diagnostic. A literal
// step in the same position instead runs zero times.
instr 3
  for i in [0 ... 4, p4] do
  od
endin

</CsInstruments>
<CsScore>
i1 0 0.001
i2 0.001 0.001 0
i3 0.002 0.001 -1
e
</CsScore>
</CsoundSynthesizer>
