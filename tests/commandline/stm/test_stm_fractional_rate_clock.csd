<CsTest>
description = "stmadvance accumulates local periods at a fractional engine sample rate"
[expect]
exit = 0
output = ["fractional clock passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 32.5
ksmps = 8
nchnls = 1
0dbfs = 1

opcode advance(runner:i):void
    oversample(3)
    status:k, from_id:k, to_id:k = stmadvance(runner)
endop

instr CheckClock
    builder:i = stmcreate()
    stmaddnode(builder, "A")
    runner:i = stminstance(stmcompile(builder))
    cycle:k = timeinstk()
    advance(runner)
    elapsed:k = stmtime(runner)
    if stmtick(runner) != cycle * 3 || !(abs(elapsed - cycle * ksmps / sr) < 1e-5) then
        exitnowk(-1)
    endif
    if cycle == 8 then
        println("fractional clock passed")
        turnoff
    endif
endin
</CsInstruments>
<CsScore>
i "CheckClock" 0 3
e
</CsScore>
</CsoundSynthesizer>
