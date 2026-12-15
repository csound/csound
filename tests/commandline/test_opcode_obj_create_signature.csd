<CsTest>
description = "create selects an OpcodeDef overload by its type signature"
[expect]
exit = 0
output = ["lincos k result=", "lincos i result=", "hello from signature", "array signature ok", "polymorphic signature ok", "array results=", "array polymorphic signature ok, len=2"]
output_excludes = ["INIT ERROR", "no overload"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

instr 1
  ; lincos has two overloads: kkkOP->k and iiiop->i
  kobj:Opcode = create(lincos, "kkkOP->k")
  x:k init 0.5
  y0:k init 0
  y1:k init 10
  kresult:k init kobj, x, y0, y1
  prints "lincos k result=%f\n", kresult

  iobj:Opcode = create(lincos, "iiiop->i")
  iresult:i init iobj, 0.5, 0, 10
  prints "lincos i result=%f\n", iresult

  ; print has no outputs; both "()" and "void" denote an empty output list
  pobj:Opcode = create(print, "S->()")
  run pobj, "hello from signature\n"

  ; array types in a signature keep their brackets
  arrsig:Opcode = create(centroid, "i[]->i")
  values:i[] = [1, 2, 3]
  center:i init arrsig, values
  prints "array signature ok\n"

  ; vcomb's akxioo->a overload accepts k for x and omits the optional inputs
  comb:Opcode = create(vcomb, "akki->a")
  prints "polymorphic signature ok\n"
  turnoff
endin

instr 2
  objs:Opcode[] = create(lincos, 2, "iiiop->i")
  r0:i init objs[0], 0.5, 0, 10
  r1:i init objs[1], 0.25, 0, 10
  prints "array results=%f %f\n", r0, r1

  combs:Opcode[] = create(vcomb, 2, "akki->a")
  prints "array polymorphic signature ok, len=%d\n", lenarray(combs)
  turnoff
endin

instr 3
  ; A single arrow remains valid.
  runObj:Opcode = create(opcoderef("run"), ":Opcode;i->a")
  turnoff
endin

</CsInstruments>
<CsScore>
i 1 0 0.1
i 2 0.1 0.1
i 3 0.2 0.1
e
</CsScore>
</CsoundSynthesizer>
