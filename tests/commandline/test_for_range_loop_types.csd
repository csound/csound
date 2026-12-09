<CsTest>
description = "for-in loop variables take their type from the annotation, the declaration or the name prefix"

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

// a named element type whose name starts with i
struct item x:i, y:i

// an undeclared, unannotated k-prefixed name takes the rate of its prefix,
// even when the range holds i values
instr 1
  for kidx in [0 ... 2] do
    assert(strcmp(typeof(kidx), "k") == 0, "kidx should be control rate\n")
  od
  assert(strcmp(typeof(kidx), "k") == 0, "kidx type after loop\n")

  // an i-prefixed name stays init rate
  for iidx in [0 ... 2] do
    assert(strcmp(typeof(iidx), "i") == 0, "iidx should be init rate\n")
  od
  assert(strcmp(typeof(iidx), "i") == 0, "iidx type after loop\n")

  // a name without a rate prefix follows the range element type
  for j in [0 ... 2] do
    assert(strcmp(typeof(j), "i") == 0, "j should follow the element type\n")
  od
endin

// an explicit annotation wins over the name prefix
instr 2
  for kidx:i in [0 ... 2] do
    assert(strcmp(typeof(kidx), "i") == 0, "annotated i should win\n")
  od
  for iidx:k in [0 ... 2] do
    assert(strcmp(typeof(iidx), "k") == 0, "annotated k should win\n")
  od
endin

// a prior declaration wins over the name prefix
instr 3
  kk:i = 0
  for kk in [0 ... 2] do
    assert(strcmp(typeof(kk), "i") == 0, "declared i should win\n")
  od
  jj:k = 0
  for jj in [0 ... 2] do
    assert(strcmp(typeof(jj), "k") == 0, "declared k should win\n")
  od
endin

// non-numeric ranges keep the element type even for k-prefixed names
instr 4
  for k in ["a", "b"] do
    assert(strcmp(typeof(k), "S") == 0, "string range should stay a string\n")
  od

  for kfoo in [poscil:a(1, 440), poscil:a(1, 220)] do
    assert(strcmp(typeof(kfoo), "a") == 0, "audio range should stay audio\n")
  od

  // a-prefixed and p-prefixed names keep following the element type, so a
  // legacy name that only looks like a rate or p-field does not change meaning
  for attempt in [0 ... 2] do
    assert(strcmp(typeof(attempt), "i") == 0, "attempt should follow the element type\n")
  od
  for partials in [0 ... 2] do
    assert(strcmp(typeof(partials), "i") == 0, "partials should follow the element type\n")
  od
endin

// the array path honours the prefix too
instr 5
  for kidx in [1, 2, 3] do
    assert(strcmp(typeof(kidx), "k") == 0, "static array with k prefix\n")
  od
  for kidx2 in genarray(0, 3) do
    assert(strcmp(typeof(kidx2), "k") == 0, "genarray with k prefix\n")
  od
endin

// a k-rate range keeps k even for an i-prefixed name, which cannot hold it
instr 6
  kend:k = 2
  ksum:k = 0
  for iidx in [0 ... kend] do
    assert(strcmp(typeof(iidx), "k") == 0, "k range should stay control rate\n")
    ksum += iidx
  od
  chnset ksum, "krange"
endin

// both variables of the two-variable form follow the loop rate
instr 7
  for kv, kidx in [10 ... 20, 5] do
    assert(strcmp(typeof(kv), "k") == 0, "kv should be control rate\n")
    assert(strcmp(typeof(kidx), "k") == 0, "kidx should be control rate\n")
  od

  for iv, iidx in [10 ... 20, 5] do
    assert(strcmp(typeof(iv), "i") == 0, "iv should be init rate\n")
    assert(strcmp(typeof(iidx), "i") == 0, "iidx should be init rate\n")
  od

  // an undeclared k-prefixed index name asks for control rate, even when the
  // value variable is i-rate
  for iv2:i, kidx2 in [0 ... 2] do
    assert(strcmp(typeof(iv2), "i") == 0, "iv2 should be init rate\n")
    assert(strcmp(typeof(kidx2), "k") == 0, "kidx2 should be control rate\n")
  od

  // an ambiguous index name follows the loop rate
  for iv3:i, idx in [0 ... 2] do
    assert(strcmp(typeof(idx), "i") == 0, "idx should follow the loop rate\n")
  od
endin

// a loop variable that is a UDO argument keeps the argument type
opcode sumIt(kmax:k):(k)
  ksum:k = 0
  for kidx in [0 ... kmax] do
    ksum += kidx
  od
  xout ksum
endop

instr 8
  chnset sumIt(2), "udoarg"
endin

// named element types keep their declared type, even when the name of the
// type starts with the letter of an i-rate scalar; only a plain i element
// takes control rate from a k-prefixed variable name
instr 10
  pairs:item[] init 2
  pairs[0].x = 3
  pairs[0].y = 4
  pairs[1].x = 5
  pairs[1].y = 6
  isum:i = 0
  for kpair in pairs do
    assert(strcmp(typeof(kpair), "item") == 0, "struct elements keep their type\n")
    isum += kpair.x + kpair.y
  od
  assertEquals(isum, 18)
  assert(strcmp(typeof(kpair), "item") == 0, "struct type after loop\n")
endin

// printtype reports the type of a loop variable without asserting on its text
instr 9
  for kidx in [0 ... 0] do
  od
  printtype kidx
  prints "typeof=%s\n", typeof(kidx)
endin

// a k-prefixed loop runs once per control period; an i-prefixed one runs once
instr 20
  kcount:k init 0
  icount:i init 0
  kidxsum:k init 0
  for kidx in [0 ... 2] do
    kcount += 1
  od
  for iidx in [0 ... 2] do
    icount += 1
  od
  // the index-variable prefix also makes this a control-rate loop
  for iv:i, kidx2 in [0 ... 2] do
    kidxsum += kidx2
  od
  chnset kcount, "kcount"
  chnset icount, "icount"
  chnset kidxsum, "kidxsum"
endin

// three control periods at ksmps = 1, sr = 1000
instr 21
  kc:i = chnget("kcount")
  ic:i = chnget("icount")
  kr:i = chnget("krange")
  ua:i = chnget("udoarg")
  // 3 iterations per cycle over 3 cycles
  assertEquals(kc, 9)
  // the index-prefixed loop also ran once per cycle (0+1+2 per cycle)
  assertEquals(chnget("kidxsum"), 9)
  // the init-rate loop runs once
  assertEquals(ic, 3)
  assertEquals(kr, 3)
  assertEquals(ua, 3)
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
i20 0.020 0.003
i21 0.030 0.001
e
</CsScore>
</CsoundSynthesizer>
