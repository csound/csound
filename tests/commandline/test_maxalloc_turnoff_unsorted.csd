<CsTest>
description = "maxalloc turnoff modes find first/last match on non-contiguous actanchor chain"

[expect]
exit = 0
output = ["maxalloc non-contiguous checks passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
nchnls = 1
0dbfs = 1

maxalloc 1, 2, 2
maxalloc 3, 2, 1

gkLast[] init 40

instr 1
  gkLast[p4] = times:k()
  if p4 == 11 then
    rN11@global:Instr = this
  elseif p4 == 12 then
    rN12@global:Instr = this
  elseif p4 == 13 then
    rN13@global:Instr = this
  endif
endin

instr 3
  gkLast[p4] = times:k()
  if p4 == 31 then
    rN31@global:Instr = this
  elseif p4 == 32 then
    rN32@global:Instr = this
  endif
endin

instr SpliceMode2
  ; put insno=3 N31 between N11 and N12 on actanchor -> [N11(1), N31(3), N12(1), ...]
  i1:i = splice(rN31, rN12, 0)
  if i1 != 0 then
    prints("splice for mode 2 failed: %d\n", i1)
    exitnow(1)
  endif
endin

instr SpliceMode1
  ; place N11 between N31 and N32 on actanchor -> [..., N31(3), N11(1), N32(3), ...]
  i1:i = splice(rN32, rN31, 1)
  i2:i = splice(rN11, rN31, 1)
  if i1 != 0 || i2 != 0 then
    prints("splice for mode 1 failed: %d %d\n", i1, i2)
    exitnow(1)
  endif
endin

instr CheckBefore2
  if active:i(1) != 2 || active:i(3) != 2 then
    prints("initial active counts wrong: 1=%d 3=%d\n", active:i(1), active:i(3))
    exitnow(1)
  endif
  if i(gkLast, 11) < 0.03 || i(gkLast, 12) < 0.03 || i(gkLast, 31) < 0.03 || i(gkLast, 32) < 0.03 then
    prints("initial notes not all performing\n")
    exitnow(1)
  endif
endin

instr CheckMode2
  ; N12 (last insno=1 on actanchor) must be turned off; N11 and new N13 survive
  if active:i(1) != 2 then
    prints("after mode 2 insertion active(1)=%d, expected 2\n", active:i(1))
    exitnow(1)
  endif
  if i(gkLast, 12) > 0.07 then
    prints("mode 2 turned off wrong note or N12 still playing (last=%g)\n", i(gkLast, 12))
    exitnow(1)
  endif
  if i(gkLast, 11) < 0.11 || i(gkLast, 13) < 0.11 then
    prints("mode 2 survivor stopped (last11=%g last13=%g)\n", i(gkLast, 11), i(gkLast, 13))
    exitnow(1)
  endif
  if active:i(3) != 2 || i(gkLast, 31) < 0.11 || i(gkLast, 32) < 0.11 then
    prints("mode 2 maxalloc on 1 disturbed instr 3 notes\n")
    exitnow(1)
  endif
endin

instr CheckMode1
  ; N31 (first insno=3 on actanchor) must be turned off; N32 and new N33 survive, N11 untouched
  if active:i(3) != 2 then
    prints("after mode 1 insertion active(3)=%d, expected 2\n", active:i(3))
    exitnow(1)
  endif
  if i(gkLast, 31) > 0.27 then
    prints("mode 1 turned off wrong note or N31 still playing (last31=%g)\n", i(gkLast, 31))
    exitnow(1)
  endif
  if i(gkLast, 32) < 0.28 || i(gkLast, 33) < 0.28 then
    prints("mode 1 survivor stopped (last32=%g last33=%g)\n", i(gkLast, 32), i(gkLast, 33))
    exitnow(1)
  endif
  if active:i(1) != 2 || i(gkLast, 11) < 0.28 then
    prints("mode 1 maxalloc on 3 turned off instr 1 note between 3s (last11=%g)\n", i(gkLast, 11))
    exitnow(1)
  endif
  prints("maxalloc non-contiguous checks passed\n")
endin
</CsInstruments>
<CsScore>
i 1 0 10 11
i 3 0 10 31
i 1 0 10 12
i 3 0 10 32
i "SpliceMode2" 0.02 0
i "CheckBefore2" 0.04 0
i 1 0.06 10 13
i "CheckMode2" 0.15 0
i "SpliceMode1" 0.2 0
i 3 0.25 10 33
i "CheckMode1" 0.3 0
e 0.4
</CsScore>
</CsoundSynthesizer>
