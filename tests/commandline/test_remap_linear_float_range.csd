<CsTest>
description = "linear remap retains representable outputs despite wide distances and products"
[expect]
exit = 0
output = ["linear remap range passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1024
ksmps = 1
nchnls = 1
0dbfs = 1

opcode expect_value(actual:k, expected:k):void
    if !(abs(actual / expected - 1) < 1e-6) then
        printks "Expected %g, got %g\n", 0, expected, actual
        exitnowk(-1)
    endif
endop

instr CheckRange
    wide:i[] = fillarray(-2e38, 2e38)
    positive:i[] = fillarray(0, 2e38)
    large:i[] = fillarray(0, 1e30)
    small:i[] = fillarray(0, 1e-30)

    aquery:a = 1e30
    result:a = remap(aquery, wide, wide, 0, 0)
    expect_value(downsamp(result), 1e30)
    expect_value(remap(k(1e38), positive, positive, 0, 0), 1e38)
    expect_value(remap(k(1e-30), large, large, 0, 0), 1e-30)
    expect_value(remap(k(1e30), small, small, 0, 3), 1e30)

    println("linear remap range passed")
    turnoff
endin
</CsInstruments>
<CsScore>
i "CheckRange" 0 .01
e
</CsScore>
</CsoundSynthesizer>
