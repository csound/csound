<CsTest>
description = "a failed setp rebind keeps its old input live and the next run retries the UDO binding"
args = []
[expect]
exit = "nonzero"
stderr = ["could not rebind arguments"]
output = ["later: short/new"]
output_excludes = ["later: short/old", "AddressSanitizer", "runtime error:"]
[profiles.wasm]
skip = "The command-line WASI runtime does not support --realtime."
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-odac -+rtaudio=null -d -m4 --realtime
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 32
nchnls = 1
0dbfs = 1

opcode Echo(Sin:S, SOther:S):S
  Sout sprintfk "%s/%s", Sin, SOther
  xout Sout
endop

gSshared init "short"
gSold init "old"
gSnew init "new"
shared@global:Opcode = create(opcoderef("Echo"))

instr 1
  gSshared init shared, gSshared, gSold
  kOnce init 0
  if kOnce == 0 then
    event "i", 2, 0, 0.02
    event "i", 3, 0.04, 0.05
    kOnce = 1
  endif
endin

instr 2
  gSshared strcpyk "short"
  setp shared, 1, gSold
  gSshared strcpyk "a long text, longer than the sixty-four bytes the input variable has from init, by far"
  setp shared, 1, gSnew
  printf "second setp returned\n", 1
endin

instr 3
  gSshared strcpyk "short"
  gSshared perf shared, gSshared, gSold
  printf "later: %s\n", 1, gSshared
endin
</CsInstruments>
<CsScore>
i 1 0 2
e
</CsScore>
</CsoundSynthesizer>
