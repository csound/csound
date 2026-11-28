<CsTest>
description = "setp stays bound when a deleted UDO object is created again in the same control period"

[expect]
exit = 0
output = ["cycle 1 result 18", "cycle 2 result 18"]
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

opcode Twice(x:k):k
  xout x * 2
endop

instr 1
  count:k init 0
  override:k init 9
  input:k init 1
again:
  obj:Opcode = create(opcoderef("Twice"))
  initValue:k init obj, input
  rireturn
  if count == 0 then
    delete(obj)
    count = 1
    reinit again
    setp obj, 0, override
  endif
  result:k run obj, 3
  printks "cycle %g result %g\n", 0, count, result
  if count == 1 then
    count = 2
  else
    turnoff
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
