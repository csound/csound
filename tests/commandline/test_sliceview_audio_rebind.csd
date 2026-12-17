<CsTest>
description = "sample-accurate assignment to an audio-array view rebinds it instead of writing through"
[expect]
exit = 0
output = ["sliceview audio rebind ok"]
output_excludes = ["FAILED", "PERF ERROR", "INIT ERROR"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d --sample-accurate
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 16
nchnls = 1
0dbfs = 1

instr 1
  aSource[] init 2
  aSource[0] = 1
  aSource[1] = 2
  aView[] sliceview aSource, 0, 0
  aOther[] init 1
  aOther[0] = 3

  kCycle timeinstk
  if kCycle == 2 then
    ; Sample-accurate assignment must not overwrite aSource[0].
    aView = aOther
    kSrc downsamp aSource[0]
    kView downsamp aView[0]
    ; A rebinding assignment shares the new source, so this write reaches it.
    aView[0] = 4
    kOther downsamp aOther[0]
    if kSrc == 1 && kView == 3 && kOther == 4 then
      printks "sliceview audio rebind ok\n", 0
    else
      printks "sliceview audio rebind FAILED src=%f view=%f other=%f\n", 0, \
              kSrc, kView, kOther
    endif
    turnoff
  endif
endin

</CsInstruments>
<CsScore>
i 1 0 0.2
</CsScore>
</CsoundSynthesizer>
