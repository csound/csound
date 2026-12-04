<CsTest>
description = "A fatal jump out of nested reinit reaches the PARCS caller after workers finish"

[expect]
exit = "nonzero"
stderr = ["exiting from nested reinit"]
stderr_excludes = ["continued after fatal reinit", "wrong mode"]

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

opcode FatalInit():void
  prints "exiting from nested reinit\n"
  exitnow -1
endop

instr 1
  igoto done
  reinit fail
  printks "continued after fatal reinit\n", 0
  kgoto done
fail:
  FatalInit
  rireturn
done:
endin

instr 2
  aSignal init 0.25
  out aSignal
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
i 2 0 0.01
e
</CsScore>
</CsoundSynthesizer>
