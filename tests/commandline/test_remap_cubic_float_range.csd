<CsTest>
description = "Cubic remap preserves shape and extrapolation across sample ranges"

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 8000
ksmps = 1
nchnls = 1
0dbfs = 1
gkChecks init 0

instr 1
  iX[] fillarray 0, 1e-30, 4e-30
  iY[] fillarray 0, 1e30, 2e30
  kX[] fillarray -1e-30, .5e-30, 1e-30, 2.5e-30, 4e-30, 5.5e-30
  kExpected[] fillarray -25/33, 305/528, 1, 75/44, 2, 71/44
  kY[] remap kX, iX, iY, 4, 3

  kIndex timeinstk
  kIndex -= 1
  if kIndex >= 0 && kIndex < lenarray(kX) then
    kQuery = kX[kIndex]
    kScalar remap kQuery, iX, iY, 4, 3
    aResult remap a(kQuery), iX, iY, 4, 3
    kAudio downsamp aResult
    kWant = kExpected[kIndex]
    kError = abs(kScalar/1e30-kWant) + abs(kY[kIndex]/1e30-kWant) + abs(kAudio/1e30-kWant)
    if !(kError < .00004) then
      printks "Tiny-x cubic at index %d expected %g, got %g/%g/%g\n", 0, \
        kIndex, kWant, kScalar/1e30, kY[kIndex]/1e30, kAudio/1e30
      exitnowk -1
    endif
    gkChecks += 1
  endif
endin

instr 2
  iX[] fillarray -3e38, 1e38, 2e38
  iY[] fillarray -3e38, 1e38, 2e38
  kX[] fillarray -3e38, -2e38, 0, 1e38, 1.5e38, 2e38, 2.5e38
  kY[] remap kX, iX, iY, 4, 3
  kIndex = 0
  while kIndex < lenarray(kX) do
    if !(abs(kY[kIndex]/1e38-kX[kIndex]/1e38) < .00001) then
      printks "Wide cubic at index %d expected %g, got %g\n", 0, kIndex, kX[kIndex], kY[kIndex]
      exitnowk -1
    endif
    kIndex += 1
  od

  iTinyY[] fillarray 0, 1e-30, 1e-30
  iSmallX[] fillarray 0, 1, 2
  kTail remap k(-1e20), iSmallX, iTinyY, 4, 3
  if !(abs(kTail/5e29-1) < .00001) then
    printks "Cubic extrapolation expected 5e29, got %g\n", 0, kTail
    exitnowk -1
  endif

  iMidX[] fillarray -232.6424560546875, -226.26727294921875, -127.90888214111328, \
    -121.18482971191406, 224.55377197265625
  iMidY[] fillarray -.0003826193860732019, -.00005815659824293107, .0001334529952146113, \
    .0009392259526066482, .001429879805073142
  kNearMid[] fillarray -177.0880889892578, -177.08807373046875, -177.0880584716797
  kMapped[] remap kNearMid, iMidX, iMidY, 4, 3
  if !(kMapped[0] <= kMapped[1] && kMapped[1] <= kMapped[2]) then
    printks "Cubic remap reversed direction at the midpoint: %g %g %g\n", 0, \
      kMapped[0], kMapped[1], kMapped[2]
    exitnowk -1
  endif

  iSteepX[] fillarray -.01, 0, 1, 1.01
  iSteepY[] fillarray -1, 0, 1, 2
  iFallingY[] fillarray 1, 0, -1, -2
  kNearQuarter[] fillarray .25000035762786865, .25000038743019104
  kRising[] remap kNearQuarter, iSteepX, iSteepY, 4, 3
  kFalling[] remap kNearQuarter, iSteepX, iFallingY, 4, 3
  if !(kRising[0] <= kRising[1] && kFalling[0] >= kFalling[1]) then
    printks "Cubic remap reversed direction on adjacent steep inputs\n", 0
    exitnowk -1
  endif

  iLineX[] fillarray 0, .25
  iLineY[] fillarray .25, .26
  kNearLine[] fillarray .015625007450580597, .015625009313225746
  kLine[] remap kNearLine, iLineX, iLineY, 4, 3
  if !(kLine[0] <= kLine[1]) then
    printks "Two-point cubic remap reversed direction on adjacent inputs\n", 0
    exitnowk -1
  endif

  iWideX[] fillarray -2.1365689151553981e33, -2.1365686056703883e33, \
    2.1365686056703883e33, 2.1365689151553981e33
  iWideY[] fillarray -5.9354488623547257e31, -3.611096632291751e28, \
    3.611096632291751e28, 5.9354488623547257e31
  kAboutZero[] fillarray -1, 0, 1
  kWide[] remap kAboutZero, iWideX, iWideY, 4, 3
  if !(kWide[0] <= kWide[1] && kWide[1] <= kWide[2]) then
    printks "Wide cubic remap reversed direction at its center: %g %g %g\n", 0, \
      kWide[0], kWide[1], kWide[2]
    exitnowk -1
  endif

  if timeinstk() == 1 then
    gkChecks += 1
  endif
endin

instr 99
  if i(gkChecks) != 7 then
    prints "Cubic remap checks did not complete\n"
    exitnow -1
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 .002
i 2 0 .002
i 99 .003 .001
e
</CsScore>
</CsoundSynthesizer>
