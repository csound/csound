<CsTest>
description = "loop opcodes exit when the step does not move the counter"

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

// A step below the spacing of the bounds leaves the counter unchanged, so the
// limit test stays true. The back edge must then be dropped and the loop must
// end normally instead of spinning forever.
instr 1
  icount:i = 0
  for v in [10000000000000000.0 ... 10000000000000000.0, 1] do
    icount += 1
    if (icount > 5) then
      prints "range loop did not exit\n"
      exitnow(-1)
    endif
  od
  assertEquals(icount, 1)

  icount = 0
  for v in [10000000000000000.0 ... 20000000000000000.0, 1] do
    icount += 1
    if (icount > 5) then
      prints "range loop did not exit\n"
      exitnow(-1)
    endif
  od
  assertEquals(icount, 1)

  icount = 0
  for v in [10000000000000000.0 ... 0, -1] do
    icount += 1
    if (icount > 5) then
      prints "descending range loop did not exit\n"
      exitnow(-1)
    endif
  od
  assertEquals(icount, 1)
endin

// The same for the init-rate loop opcodes. The body drifts the counter so a
// missing guard still terminates, and the count tells the two behaviours
// apart: one pass with the guard, about ten without it.
instr 2
  icount:i = 0
  v:i = 10000000000000000.0
  lim:i = 20000000000000000.0
lt_l:
  icount += 1
  v = v + 1000000000000000.0
  looplt v, 1, lim, lt_l
  assertEquals(icount, 1)

  icount = 0
  v = 10000000000000000.0
  lim = 20000000000000000.0
le_l:
  icount += 1
  v = v + 1000000000000000.0
  loople v, 1, lim, le_l
  assertEquals(icount, 1)

  icount = 0
  v = 1000000000000000000.0
  lim = 0
gt_l:
  icount += 1
  v = v - 100000000000000000.0
  loopgt v, 1, lim, gt_l
  assertEquals(icount, 1)

  icount = 0
  v = 1000000000000000000.0
  lim = 0
ge_l:
  icount += 1
  v = v - 100000000000000000.0
  loopge v, 1, lim, ge_l
  assertEquals(icount, 1)
endin

// The same rule applies to the control-rate loop opcodes.
instr 3
  kcount:k = 0
  kv:k = 10000000000000000.0
  klim:k = 20000000000000000.0
klt_l:
  kcount += 1
  kv = kv + 1000000000000000.0
  looplt kv, 1, klim, klt_l
  chnset kcount, "klt"

  kcount = 0
  kv = 10000000000000000.0
  klim = 20000000000000000.0
kle_l:
  kcount += 1
  kv = kv + 1000000000000000.0
  loople kv, 1, klim, kle_l
  chnset kcount, "kle"

  kcount = 0
  kv = 1000000000000000000.0
  klim = 0
kgt_l:
  kcount += 1
  kv = kv - 100000000000000000.0
  loopgt kv, 1, klim, kgt_l
  chnset kcount, "kgt"

  kcount = 0
  kv = 1000000000000000000.0
  klim = 0
kge_l:
  kcount += 1
  kv = kv - 100000000000000000.0
  loopge kv, 1, klim, kge_l
  chnset kcount, "kge"
  turnoff
endin

// Ordinarary loops still take their back edges and run to completion.
instr 4
  icount:i = 0
  j:i = 0
nlt_l:
  icount += 1
  looplt j, 1, 3, nlt_l
  assertEquals(icount, 3)

  icount = 0
  j = 0
nle_l:
  icount += 1
  loople j, 1, 3, nle_l
  assertEquals(icount, 4)

  icount = 0
  j = 3
ngt_l:
  icount += 1
  loopgt j, 1, 0, ngt_l
  assertEquals(icount, 3)

  kcount:k = 0
  kk:k = 0
nk_l:
  kcount += 1
  looplt kk, 1, 3, nk_l
  chnset kcount, "normal"
endin

instr 5
  assertEquals(chnget("klt"), 1)
  assertEquals(chnget("kle"), 1)
  assertEquals(chnget("kgt"), 1)
  assertEquals(chnget("kge"), 1)
  assertEquals(chnget("normal"), 3)
endin

</CsInstruments>
<CsScore>
i1 0 0.001
i2 0.001 0.001
i3 0.002 0.001
i4 0.003 0.001
i5 0.010 0.001
e
</CsScore>
</CsoundSynthesizer>
