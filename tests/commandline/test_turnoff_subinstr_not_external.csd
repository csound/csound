<CsTest>
description = "score turnoff of subinstr inner instrument is ignored while parent turnoff stops inner"

[expect]
exit = 0
output = ["subinstr turnoff scope checks passed"]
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

gkSubLast init 0

instr 1
  rParent@global:Instr = this
  aSig subinstr 2
  out aSig
endin

instr 2
  rChild@global:Instr = this
  gkSubLast = times:k()
endin

instr CheckBefore
  if (isactive(rParent) ? 1 : 0) == 0 || (isactive(rChild) ? 1 : 0) == 0 then
    prints("parent or child not active initially\n")
    exitnow(1)
  endif
  if i(gkSubLast) < 0.06 then
    prints("child not performing initially\n")
    exitnow(1)
  endif
endin

instr CheckAfterInnerTurnoff
  if (isactive(rParent) ? 1 : 0) == 0 then
    prints("i -2 deactivated parent\n")
    exitnow(1)
  endif
  if (isactive(rChild) ? 1 : 0) == 0 then
    prints("i -2 externally deactivated subinstr child\n")
    exitnow(1)
  endif
  if i(gkSubLast) < 0.2 then
    prints("subinstr child stopped performing after i -2 (last=%g)\n", i(gkSubLast))
    exitnow(1)
  endif
endin

instr CheckAfterParentTurnoff
  if (isactive(rParent) ? 1 : 0) != 0 then
    prints("parent still active after i -1\n")
    exitnow(1)
  endif
  if (isactive(rChild) ? 1 : 0) != 0 then
    prints("subinstr child still active after parent i -1\n")
    exitnow(1)
  endif
  if i(gkSubLast) > 0.32 then
    prints("subinstr child kept performing after parent turnoff (last=%g)\n", i(gkSubLast))
    exitnow(1)
  endif
  prints("subinstr turnoff scope checks passed\n")
endin
</CsInstruments>
<CsScore>
i 1 0 -1
i "CheckBefore" 0.1 0
i -2 0.15 0
i "CheckAfterInnerTurnoff" 0.25 0
i -1 0.3 0
i "CheckAfterParentTurnoff" 0.4 0
e 0.45
</CsScore>
</CsoundSynthesizer>
