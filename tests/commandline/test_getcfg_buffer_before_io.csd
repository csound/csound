<CsTest>
description = "getcfg buffer queries reject pre-I/O global initialization"
args = ["-d", "-m0", "-b", "128"]

[expect]
exit = "nonzero"
stderr = ["getcfg: command 'outputbuffer' requires audio I/O"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

ioutputbuffer getcfg "outputbuffer"
</CsInstruments>
<CsScore>
e
</CsScore>
</CsoundSynthesizer>
