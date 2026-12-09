<CsTest>
description = "testing genarray shorthand"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
0dbfs = 1

instr 1
  for j in [1 ... 10] do
    print j
  od
  arr:S[] = ["a","b","c","d","e"]
  // idx is i-rate by its name prefix, matching the i-time printf_i below
  for idx in [0 ... lenarray(arr)-1] do
    printf_i("element %d = '%s'\n",idx+1,idx,arr[idx])
  od
endin


</CsInstruments>
<CsScore>
i1 0 0
</CsScore>
</CsoundSynthesizer>
