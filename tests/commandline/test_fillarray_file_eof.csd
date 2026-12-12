<CsTest>
description = "fillarray reads EOF-comment file and long numeric tokens (issue 3797)"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1

instr 1

itest floatsize
if itest == 8 then // only doubles tested
icomp = compilestr({{

instr 2
  ; comment at EOF with no trailing newline
  fprints "fillarray_3797.txt", "1 2 3 ;x"
  ficlose "fillarray_3797.txt"
  iArr[] fillarray "fillarray_3797.txt"
  if lenarray(iArr) != 3 then
    prints "fillarray EOF-comment length failed: %d\n", lenarray(iArr)
    exitnow(-1)
  endif
  i0 = iArr[0]
  i1 = iArr[1]
  i2 = iArr[2]
  if !(abs(i0-1) < .00001 && abs(i1-2) < .00001 && abs(i2-3) < .00001) then
    prints "fillarray EOF-comment values failed: %g %g %g\n", i0, i1, i2
    exitnow(-1)
  endif

  ; long numeric token (within buffer) must keep full value
  SToken = "1"
  iCount = 0
  while iCount < 99 do
    SToken strcat SToken, "1"
    iCount += 1
  od
  fprints "fillarray_3797_long.txt", "%s 2 3", SToken
  ficlose "fillarray_3797_long.txt"
  iLong[] fillarray "fillarray_3797_long.txt"
  if lenarray(iLong) != 3 then
    prints "fillarray long-token length failed: %d\n", lenarray(iLong)
    exitnow(-1)
  endif
  if !(iLong[0] > 1e98 && iLong[0] < 1e100) then
    prints "fillarray long-token value failed: %g\n", iLong[0]
    exitnow(-1)
  endif
  if !(abs(iLong[1]-2) < .00001 && abs(iLong[2]-3) < .00001) then
    prints "fillarray long-token tail failed: %g %g\n", iLong[1], iLong[2]
    exitnow(-1)
  endif

  ; string2array should also handle long tokens
  SNums sprintf "%s 4 5", SToken
  iSArr[] string2array SNums
  if lenarray(iSArr) != 3 then
    prints "string2array long-token length failed: %d\n", lenarray(iSArr)
    exitnow(-1)
  endif
  if !(iSArr[0] > 1e98 && iSArr[0] < 1e100) then
    prints "string2array long-token value failed: %g\n", iSArr[0]
    exitnow(-1)
  endif
  if !(abs(iSArr[1]-4) < .00001 && abs(iSArr[2]-5) < .00001) then
    prints "string2array long-token tail failed: %g %g\n", iSArr[1], iSArr[2]
    exitnow(-1)
  endif
endin

}})

schedule(2, 0, p3)
endif
endin 
</CsInstruments>
<CsScore>
i 1 0 .01
</CsScore>
</CsoundSynthesizer>
