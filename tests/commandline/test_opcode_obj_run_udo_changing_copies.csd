<CsTest>
description = "running one Opcode object of a UDO with a variable, with its own output, with a constant and with a literal in turn copies what each needs"

[expect]
exit = 0
output_excludes = ["PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 16
nchnls = 1
0dbfs = 1

; Which inputs a new-style UDO reads through a copy, and which outputs it
; gives by one, is worked out once for each binding. Running one Opcode object
; with other arguments has to work it out again, for the UDO and for one its
; body calls.

gkRuns init 0

; writes its first output before it reads its input
opcode Order(kin):(k,k)
  kfirst = 100
  ksecond = kin + 1
  xout kfirst, ksecond
endop

; writes its input
opcode Bump(kin):k
  kin = kin + 1
  kout = kin * 10
  xout kout
endop

opcode Outer(kin):(k,k)
  ka, kb Order kin
  xout ka, kb
endop

opcode Length(Sin):k
  kout strlenk Sin
  xout kout
endop


instr 1
  kblock init 0
  kblock += 1
  ; Two blocks of each, as binding itself copies for the first. Nothing to
  ; copy comes first, so that a stale answer would leave a copy out.
  kturn = int((kblock - 1) / 2) % 3

  oorder:Opcode = create(Order)
  oouter:Opcode = create(Outer)
  obump:Opcode = create(Bump)
  olength:Opcode = create(Length)
  kin init 0
  k1 init 0
  k2 init 0
  k3 init 0
  k4 init 0
  k5 init 0
  Svar = "four"

  k1, k2 init oorder, kin
  k3, k4 init oouter, kin
  k5 init obump, kin
  k6 init olength, Svar

  kin = kblock
  if kturn == 0 then
    k1, k2 run oorder, kin
    if k1 != 100 || k2 != kblock + 1 then
      printks "order apart: %f %f\n", 0, k1, k2
      exitnowk(1)
    endif
    k3, k4 run oouter, kin
    if k3 != 100 || k4 != kblock + 1 then
      printks "outer apart: %f %f\n", 0, k3, k4
      exitnowk(1)
    endif
    k5 run obump, kin
    if k5 != (kblock + 1) * 10 then
      printks "bump variable: %f\n", 0, k5
      exitnowk(1)
    endif
    k6 run olength, Svar
    if k6 != 4 then
      printks "length variable: %f\n", 0, k6
      exitnowk(1)
    endif
  elseif kturn == 1 then
    ; the input is also the first output
    kin, k2 run oorder, kin
    if kin != 100 || k2 != kblock + 1 then
      printks "order shared: %f %f\n", 0, kin, k2
      exitnowk(1)
    endif
    kin = kblock
    kin, k4 run oouter, kin
    if kin != 100 || k4 != kblock + 1 then
      printks "outer shared: %f %f\n", 0, kin, k4
      exitnowk(1)
    endif
    kin = kblock
    kin run obump, kin
    if kin != (kblock + 1) * 10 then
      printks "bump shared: %f\n", 0, kin
      exitnowk(1)
    endif
    k6 run olength, "one"
    if k6 != 3 then
      printks "length literal: %f\n", 0, k6
      exitnowk(1)
    endif
  else
    ; a constant, which the body must not write
    k1, k2 run oorder, 7
    k3, k4 run oouter, 7
    k5 run obump, 7
    if k2 != 8 || k4 != 8 || k5 != 80 then
      printks "constant: %f %f %f\n", 0, k2, k4, k5
      exitnowk(1)
    endif
  endif
  gkRuns += 1
endin

instr 2
  if i(gkRuns) < 30 then
    exitnow(1)
  endif
endin
</CsInstruments>
<CsScore>
i1 0 0.02
i2 0.03 0
</CsScore>
</CsoundSynthesizer>
