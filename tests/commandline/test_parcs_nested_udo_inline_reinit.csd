<CsTest>
description = "Parallel inline reinit can initialize the same nested UDO in several voices"

[expect]
exit = 0
stderr_regex = ['(?s)(?:nested UDO initialized.*?){8}']

[profiles.wasm]
skip = "WASI builds disable PARCS (--num-threads)."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 -j4
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1

opcode NestedInitDuringPerf():i
  if !isactive(this) || nstrnum(this_instr) <= 0 then
    prints "nested UDO lost its instance during reinit\n"
    exitnow 1
  endif
  prints "nested UDO initialized\n"
  xout 7
endop

instr 1
  kReady init 0
  igoto done
  if kReady == 0 then
    kReady = 1
    reinit again
  endif
  kgoto done
again:
  iRet NestedInitDuringPerf
  if iRet != 7 then
    exitnow 1
  endif
  rireturn
done:
endin

instr 2
  kReady init 0
  igoto done
  if kReady == 0 then
    kReady = 1
    reinit again
  endif
  kgoto done
again:
  iRet NestedInitDuringPerf
  if iRet != 7 then
    exitnow 1
  endif
  rireturn
done:
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
i 1 0 0.01
i 1 0 0.01
i 1 0 0.01
i 2 0 0.01
i 2 0 0.01
i 2 0 0.01
i 2 0 0.01
e
</CsScore>
</CsoundSynthesizer>
