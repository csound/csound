<CsTest>
description = "getcfg string commands and numeric outputs"
args = ["-d", "-m0", "-o", "getcfg_out.wav", "-i", "fox.wav", "-b", "128"]

[expect]
exit = 0
</CsTest>
<CsoundSynthesizer>
<CsOptions>
</CsOptions>
<CsInstruments>
sr = 44100
ksmps = 32
nchnls = 1
0dbfs = 1

opcode Fail, 0, S
  Smsg xin
  prints "getcfg test failed: %s\n", Smsg
  exitnow -1
endop

instr 1
  Sin getcfg "input"
  Sout getcfg "output"
  Sos getcfg "os"
  SlegacyOs getcfg 6
  Sversion getcfg "version"
  Sapi getcfg "apiversion"
  irealtime getcfg "realtime"
  ibeatmode getcfg "beatmode"
  ioutputbuffer getcfg "outputbuffer"
  iinputbuffer getcfg "inputbuffer"

  if strcmp(Sin, "fox.wav") != 0 then
    Fail sprintf("input was '%s'", Sin)
  endif
  if strcmp(Sout, "getcfg_out.wav") != 0 then
    Fail sprintf("output was '%s'", Sout)
  endif
  if strlen(Sos) == 0 || strcmp(Sos, SlegacyOs) != 0 then
    Fail sprintf("os was '%s'", Sos)
  endif

  if strlen(Sversion) == 0 || strindex(Sversion, ".") <= 0 ||
     strrindex(Sversion, ".") <= strindex(Sversion, ".") then
    Fail sprintf("version was '%s'", Sversion)
  endif
  if strlen(Sapi) == 0 || strindex(Sapi, ".") <= 0 ||
     strindex(Sversion, Sapi) != 0 then
    Fail sprintf("apiversion was '%s' (version '%s')", Sapi, Sversion)
  endif

  if irealtime != 0 then
    Fail sprintf("realtime was %d", irealtime)
  endif
  if ibeatmode != 0 then
    Fail sprintf("beatmode was %d", ibeatmode)
  endif
  if ioutputbuffer != 128 then
    Fail sprintf("outputbuffer was %d", ioutputbuffer)
  endif
  if iinputbuffer != 128 then
    Fail sprintf("inputbuffer was %d", iinputbuffer)
  endif
endin
</CsInstruments>
<CsScore>
i 1 0 0
e
</CsScore>
</CsoundSynthesizer>
