<CsTest>
description = "for-in over a literal range matches the equivalent counter loop"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 1
nchnls = 1
#include "libassert.orc"

calls@global:i = 0

opcode counter():(i)
  calls = calls + 1
  xout 4
endop


// ascending, stepped, descending and single-value ranges
instr 1
  isum:i = 0
  icount:i = 0
  for i in [0 ... 5] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 6)
  assertEquals(isum, 15)
  // after a normal exit the loop variable keeps the last value iterated
  assertEquals(i, 5)

  isum = 0
  icount = 0
  for i in [1 ... 9, 2] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 5)
  assertEquals(isum, 25)
  assertEquals(i, 9)

  isum = 0
  icount = 0
  for i in [3 ... 0, -1] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 4)
  assertEquals(isum, 6)
  assertEquals(i, 0)

  // a range with a single value, ascending and descending
  icount = 0
  for i in [7 ... 7] do
    icount += 1
  od
  assertEquals(icount, 1)
  assertEquals(i, 7)
  icount = 0
  for i in [7 ... 7, -1] do
    icount += 1
  od
  assertEquals(icount, 1)
  assertEquals(i, 7)

  // a step larger than the span runs once
  icount = 0
  for i in [0 ... 5, 10] do
    icount += 1
  od
  assertEquals(icount, 1)
  assertEquals(i, 0)

  // a large integer step keeps its positive sign even though the lexer's
  // 32-bit integer cache overflows at this value
  icount = 0
  for i in [0 ... 20, 2147483648] do
    icount += 1
  od
  assertEquals(icount, 1)
  assertEquals(i, 0)
endin

// negative bounds
instr 2
  isum:i = 0
  icount:i = 0
  for x in [-3 ... -1] do
    isum += x
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(isum, -6)
  assertEquals(x, -1)

  isum = 0
  icount = 0
  for x in [-1 ... -3, -1] do
    isum += x
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(isum, -6)
  assertEquals(x, -3)

  // crossing zero
  isum = 0
  icount = 0
  for x in [-2 ... 2] do
    isum += x
    icount += 1
  od
  assertEquals(icount, 5)
  assertEquals(isum, 0)
endin

// fractional bounds and steps
instr 3
  isum:i = 0
  icount:i = 0
  for x in [0 ... 1, 0.25] do
    isum += x
    icount += 1
  od
  assertEquals(icount, 5)
  assert(abs(isum - 2.5) < 1e-9, "fractional ascending sum\n")

  isum = 0
  icount = 0
  for x in [1 ... 0, -0.25] do
    isum += x
    icount += 1
  od
  assertEquals(icount, 5)
  assert(abs(isum - 2.5) < 1e-9, "fractional descending sum\n")

  // a fraction that does not divide the span exactly
  icount = 0
  for x in [0 ... 1, 0.3] do
    icount += 1
  od
  assertEquals(icount, 4)

  // after a normal exit the loop variable is exactly the value the last
  // iteration saw, not that value reconstructed from the stepped counter
  lastSeen:i = -1
  for x in [0 ... 0.3, 0.1] do
    lastSeen = x
  od
  assertEquals(x, lastSeen)
endin

// bounds may be variables, array elements or expressions
instr 4
  istart:i = 2
  iend:i = 5
  isum:i = 0
  icount:i = 0
  for i in [istart ... iend] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 4)
  assertEquals(isum, 14)

  bounds:i[] = [3, 6]
  isum = 0
  icount = 0
  for i in [bounds[0] ... bounds[1]] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 4)
  assertEquals(isum, 18)

  len:i = 4
  icount = 0
  for i in [0 ... len-1] do
    icount += 1
  od
  assertEquals(icount, 4)

  icount = 0
  for i in [0 ... len] do
    icount += 1
  od
  assertEquals(icount, 5)

  // the bound expression is evaluated once, at loop entry
  icount = 0
  for i in [0 ... counter() - 1] do
    icount += 1
  od
  assertEquals(calls, 1)
  assertEquals(icount, 4)
endin

// ranges that cannot reach the end run zero times
instr 5
  icount:i = 0
  for i in [3 ... 2] do
    icount += 1
  od
  for i in [3 ... 5, -1] do
    icount += 1
  od
  for i in [0 ... 4, -1] do
    icount += 1
  od
  for i in [0 ... -1] do
    icount += 1
  od
  for i in [5 ... 4] do
    icount += 1
  od
  assertEquals(icount, 0)
endin

// break and continue
instr 6
  isum:i = 0
  icount:i = 0
  for i in [0 ... 9] do
    if (i == 2) then
      continue
    elseif (i == 5) then
      break
    endif
    isum += i
    icount += 1
  od
  assertEquals(icount, 4)
  assertEquals(isum, 8)
  // break leaves the loop variable on the iteration it left from
  assertEquals(i, 5)

  // continue on the last iteration still finishes the loop
  icount = 0
  for i in [0 ... 3] do
    if (i == 3) then
      continue
    endif
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(i, 3)

  // break on the first iteration
  icount = 0
  for i in [0 ... 3] do
    break
  od
  assertEquals(icount, 0)
  assertEquals(i, 0)
endin

// two variables: value first, then the iteration index from zero
instr 7
  isum:i = 0
  idxsum:i = 0
  icount:i = 0
  for v, idx in [10 ... 20, 5] do
    isum += v
    idxsum += idx
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(isum, 45)
  assertEquals(idxsum, 3)
  assertEquals(v, 20)
  assertEquals(idx, 2)

  // descending stepped two-variable range
  idxsum = 0
  icount = 0
  for v, idx in [4 ... 0, -2] do
    idxsum += idx
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(idxsum, 3)
  assertEquals(v, 0)
  assertEquals(idx, 2)

  // continue keeps the iteration index in step
  icount = 0
  for v, idx in [0 ... 5] do
    if (idx == 2) then
      continue
    endif
    icount += 1
  od
  assertEquals(icount, 5)
  assertEquals(idx, 5)

  // break keeps the value and index it left from
  icount = 0
  for v, idx in [0 ... 9] do
    if (idx == 3) then
      break
    endif
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(v, 3)
  assertEquals(idx, 3)
endin

// when the step cannot move the counter the loop exits and keeps the value it
// last iterated, without reconstructing it by inverse arithmetic
instr 16
  ibig:i = 10000000000000000.0
  for v in [ibig ... ibig, 1] do
  od
  assertEquals(v, ibig)

  // the indexed form restores the value and the index separately
  for iv, ij in [ibig ... ibig, 1] do
  od
  assertEquals(iv, ibig)
  assertEquals(ij, 0)
endin

// the loop variable is the control variable, as in the equivalent while loop:
// writing it changes the remaining iterations. It is also why writing a value
// the range can still reach loops forever, exactly as the while form would.
instr 8
  icount:i = 0
  for i in [0 ... 5] do
    icount += 1
    i = i + 1
  od
  // visits 0, 2 and 4
  assertEquals(icount, 3)
  assertEquals(i, 5)

  // the indexed form uses the value variable as the counter as well, while the
  // index keeps counting completed iterations
  icount = 0
  for v, idx in [0 ... 5] do
    icount += 1
    v = v + 1
  od
  // visits 0, 2 and 4
  assertEquals(icount, 3)
  assertEquals(v, 5)
  assertEquals(idx, 2)
endin

// nested loops
instr 9
  isum:i = 0
  for a in [0 ... 2] do
    for b in [0 ... 1] do
      isum += a * 10 + b
    od
  od
  assertEquals(isum, 63)

  // break leaves only the inner loop
  isum = 0
  for a in [0 ... 3] do
    for b in [0 ... 5] do
      if (b == 2) then
        break
      endif
      isum += a + b
    od
  od
  assertEquals(isum, 16)
endin

// a large range runs every iteration; the count and the final value are
// exactly representable in single and double precision alike
instr 10
  icount:i = 0
  for i in [0 ... 999999] do
    icount += 1
  od
  assertEquals(icount, 1000000)
  assertEquals(i, 999999)
endin

// a literal step avoids the array path; any other step expression keeps it
instr 11
  isum:i = 0
  icount:i = 0
  for i in [0 ... 6, 2*1] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 4)
  assertEquals(isum, 12)

  // a parenthesised literal is still a literal
  icount = 0
  for i in [0 ... 4, (2)] do
    icount += 1
  od
  assertEquals(icount, 3)

  // an explicitly signed literal
  icount = 0
  for i in [0 ... 4, +2] do
    icount += 1
  od
  assertEquals(icount, 3)

  // a step held in an i-rate variable keeps the array path but is correct
  istep:i = 2
  isum = 0
  icount = 0
  for i in [0 ... 6, istep] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 4)
  assertEquals(isum, 12)

  // a step passed as a p-field keeps the array path but is correct
  isum = 0
  icount = 0
  for i in [0 ... 6, p5] do
    isum += i
    icount += 1
  od
  assertEquals(icount, 3)
  assertEquals(isum, 9)
endin

// the empty body still terminates and leaves the loop variable alone
instr 12
  i = 42
  for i in [3 ... 2] do
  od
  assertEquals(i, 42)
  for i in [0 ... 0] do
  od
  assertEquals(i, 0)

  // neither direction of a range with a NaN bound can reach its end
  inan:i = strtod("nan")
  icount:i = 0
  for i in [0 ... inan] do
    icount += 1
  od
  assertEquals(icount, 0)
  assertEquals(i, 0)
  icount = 0
  for i in [inan ... 0, -1] do
    icount += 1
  od
  assertEquals(icount, 0)
  assertEquals(i, 0)
endin

// a range is still an ordinary array expression outside a for-in loop
instr 13
  values:i[] = [0 ... 4]
  assertEquals(lenarray(values), 5)
  assertEquals(values[0], 0)
  assertEquals(values[4], 4)
  assert(strcmp(typeof(values), "i[]") == 0, "unexpected type for values\n")
endin

// global-scope loop over a range
sumAll@global:i = 0
for j in [1 ... 4] do
  sumAll += j
od
instr 14
  assertEquals(sumAll, 10)
endin

// range loops inside user-defined opcodes
opcode totalOf(imin:i, imax:i):(i)
  isum:i = 0
  for i in [imin ... imax] do
    isum += i
  od
  xout isum
endop

opcode totalK(kmin:k, kmax:k):(k)
  ksum:k = 0
  for k:k in [kmin ... kmax] do
    ksum += k
  od
  xout ksum
endop

instr 15
  assertEquals(totalOf(1, 4), 10)
  chnset totalK(1, 4), "udoK"
endin

// k-rate loops run once per control period and keep the last value
instr 20
  kcount:k init 0
  ksum:k init 0
  for kidx in [0 ... 2] do
    kcount += 1
    ksum += kidx
  od
  chnset kcount, "kcount"
  chnset ksum, "ksum"
  chnset kidx, "klast"
endin

// k-rate break and continue inside a range loop
instr 22
  kbreakSum:k init 0
  kbreakCount:k init 0
  for kidx in [0 ... 9] do
    if (kidx == 2) then
      continue
    elseif (kidx == 5) then
      break
    endif
    kbreakSum += kidx
    kbreakCount += 1
  od
  chnset kbreakSum, "kbreakSum"
  chnset kbreakCount, "kbreakCount"
endin

// the note above lasts three control periods, so the loop ran three times
instr 21
  icount:i = chnget("kcount")
  isum:i = chnget("ksum")
  ilast:i = chnget("klast")
  iudo:i = chnget("udoK")
  assertEquals(icount, 9)
  assertEquals(isum, 9)
  assertEquals(ilast, 2)
  assertEquals(iudo, 10)
  // 0+1+3+4 per cycle over three cycles
  icount = chnget("kbreakSum")
  isum = chnget("kbreakCount")
  assertEquals(icount, 24)
  assertEquals(isum, 12)
endin

</CsInstruments>
<CsScore>
i1 0 0.001
i2 0.001 0.001
i3 0.002 0.001
i4 0.003 0.001
i5 0.004 0.001
i6 0.005 0.001
i7 0.006 0.001
i8 0.007 0.001
i9 0.008 0.001
i10 0.009 0.001
i11 0.010 0.001 0 3
i12 0.011 0.001
i13 0.012 0.001
i14 0.013 0.001
i15 0.014 0.001
i16 0.015 0.001
i20 0.020 0.003
i22 0.020 0.003
i21 0.030 0.001
e
</CsScore>
</CsoundSynthesizer>
