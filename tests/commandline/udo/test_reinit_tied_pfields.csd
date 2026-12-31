<CsTest>
description = "A UDO skipped on a tie reads the current host event during reinit"

[expect]
exit = 0
output = [
  "fields=5 code=first index=first assigned=first",
  "fields=4 code=second index=second assigned=second",
  "fields=6 code=third index=third assigned=third",
  "fields=6 code=child index=third assigned=third"
]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 32
nchnls = 1
0dbfs = 1

opcode ReadHost, 0, 0
  kCycle init 0
  kCycle += 1
  igoto done
  if kCycle == 1 || kCycle == 6 || kCycle == 10 then
    reinit read
  endif
  kgoto done
read:
  iCount pcount
  iCode pindex 4
  SCode strget iCode
  SIndexed pindex 4
  SAssigned passign 4, 4
  prints "fields=%d code=%s index=%s assigned=%s\n", iCount, SCode, SIndexed, SAssigned
  rireturn
done:
endop

instr 1
  ; Both UDOs keep running across ties. Only the UDOs use reinit.
  tigoto done
  ReadHost
  aChild subinstr 2, "child"
done:
endin

instr 2
  ; strget uses our strings, but pindex and passign read the host event.
  ReadHost
  aZero = 0
  out aZero
endin
</CsInstruments>
<CsScore>
C 0
i 1 0 -1 "first" "extra"
i 1 0.125 -1 "second"
; Grow the shared event while both children still use it.
i 1 0.25 0.125 "third" 42 "a much longer string than the first event"
e
</CsScore>
</CsoundSynthesizer>
