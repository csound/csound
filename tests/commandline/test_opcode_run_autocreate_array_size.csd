<CsTest>
description = "run on an OpcodeDef rejects input arrays shorter than the instance count"
[expect]
exit = "nonzero"
stderr = [
  "run input array argument 1 has length 3, need at least 10",
  "run input array argument 1 has length 1, need at least 2"
]
output_excludes = ["Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
0dbfs = 1

instr 1
  sig:a[] = [oscili(0.1, 100), oscili(0.2, 200), oscili(0.3, 300)]
  outsig:a[] = run(vcomb, 10, sig, 0.1, 0.01, 100)
endin

instr 2
  sig:a[] = [oscili(0.1, 100)]
  outsig:a[] = run(vcomb, 2, sig, 0.1, 0.01, 100)
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.1 0.1
e
</CsScore>
</CsoundSynthesizer>
