<CsTest>
description = "Array overloads prefer the element rate regardless of rank and definition order"

[expect]
exit = 0
stderr = ["Total assertions: 12", "Failed: 0"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --run-unit-tests
</CsOptions>
<CsInstruments>
opcode KFirst(x:k[]):i
  xout 2
endop

opcode KFirst(x:i[]):i
  xout 1
endop

opcode IFirst, i, i[]
  iValues[] xin
  xout 1
endop

opcode IFirst, i, k[]
  kValues[] xin
  xout 2
endop

opcode WithScale(x:k[], scale:i):i
  xout scale * 2
endop

opcode WithScale(x:i[], scale:i):i
  xout scale
endop

opcode Result(x:k[]):S
  xout "control"
endop

opcode Result(x:i[]):i
  xout lenarray(x, 0)
endop

instr 1
  grid:i[] = init(2, 3)
  matrix:i[][] = init(2, 3)
  controls:k[][] = init(2, 3)
  assert(KFirst(grid) == 1)
  assert(KFirst(matrix) == 1)
  assert(IFirst(grid) == 1)
  assert(IFirst(matrix) == 1)
  assert(KFirst(controls) == 2)
  assert(IFirst(controls) == 2)

  ; Both overloads need the same conversion from a literal to i.
  scaled:i WithScale matrix, 3
  assert(scaled == 3)

  ; A nested call must infer its result from the same overload.
  assert(strcmp(typeof(Result(grid)), "i") == 0)
  assert(strcmp(typeof(Result(matrix)), "i") == 0)
  assert(strcmp(typeof(Result(controls)), "S") == 0)
  assert(Result:i(matrix) == 2)
  assert(strcmp(Result:S(matrix), "control") == 0)
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
