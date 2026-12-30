<CsTest>
description = "declare and its UDO definition can spell input and output array ranks differently"

[expect]
exit = 0
stderr = ["Total assertions: 6", "Failed: 0"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0 --run-unit-tests
</CsOptions>
<CsInstruments>
declare CopyGrid(x:i[]):i[]
declare CopyValues(x:i[][]):i[][]

instr 1
  grid:i[][] init 2, 3
  grid[1][2] = 42
  first:i[][] = CopyGrid(grid)
  assert(first[1][2] == 42)
  copy:i[][] = CopyValues(first)
  assert(lenarray(copy, 0) == 2)
  assert(copy[1][2] == 42)
endin

opcode CopyGrid(x:i[][]):i[][]
  xout x
endop

opcode CopyValues(x:i[]):i[]
  xout x
endop

instr 2
  values:i[] fillarray 3, 5, 7
  first:i[] = CopyValues(values)
  assert(first[2] == 7)
  copy:i[] = CopyGrid(first)
  assert(lenarray(copy, 0) == 1)
  assert(copy[2] == 7)
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
i 2 0 0.01
e
</CsScore>
</CsoundSynthesizer>
