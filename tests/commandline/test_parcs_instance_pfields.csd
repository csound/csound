<CsTest>
description = "Parallel perf calls keep each instance's p-fields through init and reinit"

[expect]
exit = 0
output = ["Voice ran reinit"]
output_excludes = ["p4 mismatch", "INIT ERROR"]

[profiles.wasm]
skip = "WASI builds disable PARCS (--num-threads)."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 -j4
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

instr Voice
  iInitial pindex 4
  kOnce init 0
  igoto done
  if kOnce == 0 then
    kOnce = 1
    reinit check
  endif
  kgoto done
check:
  iAgain pindex 4
  if iInitial != p4 || iAgain != p4 then
    prints "p4 mismatch for %d, init %d, reinit %d\n", p4, iInitial, iAgain
  endif
  if p4 == 100 then
    prints "Voice ran reinit\n"
  endif
  rireturn
done:
endin

instr 1
  ; Let each worker initialize its own instance on the first perf call.
  voice:Instr = create(Voice)
  err:k = perf(voice, p4)
  delete voice
endin
</CsInstruments>
<CsScore>
{ 128 N
i 1 0 .02 [100 + $N]
}
e
</CsScore>
</CsoundSynthesizer>
